/**
 * turn_tls.cpp — the wolfSSL side of the TURN-over-TLS transport seam.
 *
 * See turn_tls.hpp for the contract.  The three things this file has to
 * get right:
 *
 *   1. The socket is non-blocking.  wolfSSL reports a would-block as
 *      WOLFSSL_ERROR_WANT_READ / WANT_WRITE, which is translated into
 *      the seam's "0 = would block" return value.
 *
 *   2. The handshake is incremental.  wolfSSL_connect() returns
 *      WANT_READ/WANT_WRITE until it completes; the seam's handshake()
 *      returns 0 in that case so libjuice can retry.
 *
 *   3. The socket is owned by the session once it is wrapped, and is
 *      closed exactly once.
 */

#include "turn_tls.hpp"

#include <nimrtc/core/log.hpp>

#ifdef _WIN32
#define _WIN32_WINNT 0x0601
#endif

// wolfSSL headers use anonymous structs (a GNU extension); suppress
// -Wpedantic for these third-party headers.  Must push BEFORE the first
// wolfSSL include because ssl.h transitively pulls in random.h which
// contains the offending anonymous struct.
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#endif

#include <wolfssl/options.h>
#include <wolfssl/ssl.h>
#include <wolfssl/error-ssl.h>

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <cerrno>
#include <climits>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

namespace nimrtc::ice {

namespace {

/// The socket type differs between Windows and POSIX.
#ifdef _WIN32
using RawSocket = SOCKET;
constexpr RawSocket kInvalidSocket = INVALID_SOCKET;
#else
using RawSocket = int;
constexpr RawSocket kInvalidSocket = -1;
#endif

void close_raw_socket(RawSocket sock) {
    if (sock == kInvalidSocket) return;
#ifdef _WIN32
    ::closesocket(sock);
#else
    ::close(sock);
#endif
}

} // namespace

bool TurnTlsClient::reference_is_ip_literal(const std::string& name) {
    if (name.empty()) return false;

    // An IPv6 literal may be bracketed ("[::1]").
    std::string s = name;
    if (s.size() >= 2 && s.front() == '[' && s.back() == ']') {
        s = s.substr(1, s.size() - 2);
    }

    struct in_addr v4 {};
    if (::inet_pton(AF_INET, s.c_str(), &v4) == 1) return true;

    struct in6_addr v6 {};
    if (::inet_pton(AF_INET6, s.c_str(), &v6) == 1) return true;

    return false;
}

std::string TurnTlsClient::sni_name_for(const std::string& reference) {
    // RFC 6066 §3: the extension carries a `HostName`, so an IP literal
    // is not a legal value.  The peer identity is still checked -- by
    // `connect_impl`, against the `iPAddress` SAN -- but no SNI is sent.
    if (reference.empty() || reference_is_ip_literal(reference)) return {};

    // A bracketed IPv6 literal never gets here; anything else is a name.
    return reference;
}

void TurnTlsClient::set_last_error(std::string message) const {
    const std::lock_guard<std::mutex> gate(mu_);
    last_error_ = std::move(message);
}

std::string TurnTlsClient::last_error() const {
    const std::lock_guard<std::mutex> gate(mu_);
    return last_error_;
}

/// The per-connection state behind the `session` handle.
struct TurnTlsClient::Session {
    WOLFSSL* ssl = nullptr;
    RawSocket sock = kInvalidSocket;

    /// The client that created this session.  Held so a handshake or I/O
    /// failure can be reported back through `last_error()` instead of
    /// dying in a log line only libjuice's reader thread would ever see.
    TurnTlsClient* owner = nullptr;

    /// The name the certificate is verified against.
    std::string server_name;
};

TurnTlsClient::TurnTlsClient(Config config) : config_(std::move(config)) {
    if (config_.version == Config::TlsVersion::Tls13 && !tls13_available()) {
        // Saying "unusable, and here is why" is the same discipline the
        // empty-`ca_file` path follows: a build that cannot honour the
        // requested version must not fall back to a weaker one behind
        // the caller's back.
        set_last_error(
            "TLS 1.3 was requested but this wolfSSL build has no TLS 1.3 "
            "(WOLFSSL_TLS13 is off)");
        NIMRTC_LOG_ERROR("TURN/TLS: " << last_error());
        return;
    }

    WOLFSSL_METHOD* method = config_.version == Config::TlsVersion::Tls13
#ifdef WOLFSSL_TLS13
                                 ? wolfTLSv1_3_client_method()
#else
                                 ? nullptr
#endif
                                 : wolfTLSv1_2_client_method();
    if (method == nullptr) {
        set_last_error("wolfSSL has no client method for the requested TLS version");
        NIMRTC_LOG_ERROR("TURN/TLS: " << last_error());
        return;
    }

    WOLFSSL_CTX* ctx = wolfSSL_CTX_new(method);
    if (!ctx) {
        set_last_error("wolfSSL_CTX_new failed");
        NIMRTC_LOG_ERROR("TURN/TLS: " << last_error());
        return;
    }

    if (config_.verify_peer) {
        if (!config_.ca_file.empty()) {
            if (wolfSSL_CTX_load_verify_locations(ctx, config_.ca_file.c_str(), nullptr) !=
                WOLFSSL_SUCCESS) {
                set_last_error("failed to load the CA file " + config_.ca_file);
                NIMRTC_LOG_ERROR("TURN/TLS: " << last_error());
                wolfSSL_CTX_free(ctx);
                return;
            }
            trust_anchors_ = TrustAnchors::CaFile;
        } else {
            // An empty `ca_file` means "use the operating system's trust
            // store" -- and that has to be loaded *explicitly*.
            // wolfSSL_CTX_new does not populate the anchor set: with
            // verify_peer on and no call to the system loader, the
            // context holds zero anchors, so every public-CA certificate
            // fails to verify while verify_peer still advertises
            // verification.  That is a silent dead end, which is why a
            // failure here makes the client unusable instead of being
            // ignored.
#ifdef WOLFSSL_SYS_CA_CERTS
            if (wolfSSL_CTX_load_system_CA_certs(ctx) != WOLFSSL_SUCCESS) {
                set_last_error("failed to load the system trust store (ca_file is empty)");
                NIMRTC_LOG_ERROR("TURN/TLS: " << last_error());
                wolfSSL_CTX_free(ctx);
                return;
            }
            trust_anchors_ = TrustAnchors::SystemStore;
#else
            // Built without the system-CA reader: an empty ca_file cannot
            // mean anything, so say so instead of silently verifying
            // against zero anchors.
            set_last_error(
                "ca_file is empty but this build has no system trust store "
                "(WOLFSSL_SYS_CA_CERTS is off); set Config::ca_file");
            NIMRTC_LOG_ERROR("TURN/TLS: " << last_error());
            wolfSSL_CTX_free(ctx);
            return;
#endif
        }

        wolfSSL_CTX_set_verify(ctx, WOLFSSL_VERIFY_PEER, nullptr);
    } else {
        // Explicitly insecure, for local experiments only.  The log
        // line is not optional: a silently unverified TLS connection is
        // exactly the kind of defect this transport exists to avoid.
        NIMRTC_LOG_WARN(
            "TURN/TLS: certificate verification is DISABLED - the TURN credentials "
            "can be intercepted");
        wolfSSL_CTX_set_verify(ctx, WOLFSSL_VERIFY_NONE, nullptr);
    }

    if (!config_.client_cert_file.empty()) {
        if (wolfSSL_CTX_use_certificate_file(ctx, config_.client_cert_file.c_str(),
                                             WOLFSSL_FILETYPE_PEM) != WOLFSSL_SUCCESS) {
            set_last_error("failed to load the client certificate " +
                           config_.client_cert_file);
            NIMRTC_LOG_ERROR("TURN/TLS: " << last_error());
            wolfSSL_CTX_free(ctx);
            return;
        }
    }

    if (!config_.client_key_file.empty()) {
        if (wolfSSL_CTX_use_PrivateKey_file(ctx, config_.client_key_file.c_str(),
                                            WOLFSSL_FILETYPE_PEM) != WOLFSSL_SUCCESS) {
            set_last_error("failed to load the client key " + config_.client_key_file);
            NIMRTC_LOG_ERROR("TURN/TLS: " << last_error());
            wolfSSL_CTX_free(ctx);
            return;
        }
    }

    ctx_ = ctx;
    usable_ = true;

    ops_.ctx = this;
    ops_.connect = &TurnTlsClient::connect_impl;
    ops_.handshake = &TurnTlsClient::handshake_impl;
    ops_.read = &TurnTlsClient::read_impl;
    ops_.write = &TurnTlsClient::write_impl;
    ops_.close = &TurnTlsClient::close_impl;
}

bool TurnTlsClient::tls13_available() noexcept {
#ifdef WOLFSSL_TLS13
    return true;
#else
    return false;
#endif
}

TurnTlsClient::~TurnTlsClient() {
    if (ctx_) {
        wolfSSL_CTX_free(static_cast<WOLFSSL_CTX*>(ctx_));
        ctx_ = nullptr;
    }
}

void* TurnTlsClient::connect_impl(void* ctx, int socket_fd, const char* host, std::uint16_t port,
                                  const char* server_name) {
    auto* self = static_cast<TurnTlsClient*>(ctx);
    if (!self || !self->ctx_) return nullptr;

    // The seam's contract: "the implementation takes ownership of the
    // socket: on success the session owns the socket, and on failure the
    // implementation must close it."  Every exit path below therefore
    // closes the socket exactly once, and the guard makes that hard to
    // get wrong.
    struct SocketGuard {
        RawSocket sock;
        ~SocketGuard() { close_raw_socket(sock); }
    } socket_guard{static_cast<RawSocket>(socket_fd)};

    // The WOLFSSL and the session are owned by the caller only once this
    // function returns, so each is held by a guard until then.  That
    // matters for more than the early returns: `server_name` is a
    // std::string, its assignment can throw, and a throw between
    // wolfSSL_new and the hand-off would otherwise leak both.
    struct SslGuard {
        WOLFSSL* ssl;
        ~SslGuard() {
            if (ssl) wolfSSL_free(ssl);
        }
    } ssl_guard{wolfSSL_new(static_cast<WOLFSSL_CTX*>(self->ctx_))};

    if (!ssl_guard.ssl) {
        self->set_last_error("wolfSSL_new failed");
        NIMRTC_LOG_ERROR("TURN/TLS: " << self->last_error());
        return nullptr;
    }
    WOLFSSL* ssl = ssl_guard.ssl;

    std::unique_ptr<Session> session(new (std::nothrow) Session());
    if (!session) return nullptr;

    // The session owns the socket from here on.
    session->sock = socket_guard.sock;
    session->owner = self;

    // wolfSSL's file-descriptor setter takes an `int` on every
    // platform.  A Windows SOCKET is a 64-bit handle, so a value above
    // INT_MAX would be truncated to some *other* descriptor -- fail
    // loudly instead of handing wolfSSL a number that means nothing.
    if (socket_fd < 0 || static_cast<unsigned long long>(socket_fd) >
                             static_cast<unsigned long long>(INT_MAX)) {
        self->set_last_error("socket descriptor " + std::to_string(socket_fd) +
                             " does not fit wolfSSL_set_fd's int");
        NIMRTC_LOG_ERROR("TURN/TLS: " << self->last_error());
        return nullptr;
    }
    if (wolfSSL_set_fd(ssl, socket_fd) != WOLFSSL_SUCCESS) {
        self->set_last_error("wolfSSL_set_fd failed");
        NIMRTC_LOG_ERROR("TURN/TLS: " << self->last_error());
        return nullptr;
    }

    // The name the certificate is checked against.  An explicit server
    // name wins; otherwise the host that was resolved is used, which is
    // what a TURN client configured with a host name expects.
    const char* name = server_name && *server_name ? server_name : host;
    session->server_name = name ? name : "";

    if (self->config_.check_hostname && !session->server_name.empty()) {
        // The certificate may carry the name in two different SAN forms:
        // a `dNSName` for a host name, and an `iPAddress` for an IP
        // literal.  RFC 6125 §6.4.4 says the IP form must be used when
        // the reference identity is an IP address -- and a client that
        // points at 127.0.0.1 is *not* allowed to fall back to matching
        // the `dNSName` "localhost", because that would let a
        // certificate for a different name satisfy an IP reference.
        if (reference_is_ip_literal(session->server_name)) {
            // The IP literal is passed unbracketed: wolfSSL compares the
            // ASCII form against the `iPAddress` SAN bytes, and "[::1]"
            // is not the form the certificate carries.
            std::string ip = session->server_name;
            if (ip.size() >= 2 && ip.front() == '[' && ip.back() == ']') {
                ip = ip.substr(1, ip.size() - 2);
            }
            if (wolfSSL_X509_VERIFY_PARAM_set1_ip_asc(wolfSSL_get0_param(ssl), ip.c_str()) !=
                WOLFSSL_SUCCESS) {
                self->set_last_error("failed to set the peer IP " + session->server_name);
                NIMRTC_LOG_ERROR("TURN/TLS: " << self->last_error());
                return nullptr;
            }
        } else {
            // wolfSSL_set1_host checks the certificate's SAN dNSName entries
            // against the given name.  It is the TLS 1.3 / wolfSSL-native
            // spelling of X509_VERIFY_PARAM_set1_host.
            if (wolfSSL_set1_host(ssl, session->server_name.c_str()) != WOLFSSL_SUCCESS) {
                self->set_last_error("failed to set the peer name " + session->server_name);
                NIMRTC_LOG_ERROR("TURN/TLS: " << self->last_error());
                return nullptr;
            }
        }
    }

    // SNI: the middlebox may only route the connection if the SNI
    // matches what it is configured for.  An IP reference gets no SNI
    // (RFC 6066 §3 forbids it, and the address is verified through the
    // iPAddress SAN instead).
    const std::string sni = sni_name_for(session->server_name);
    if (!sni.empty()) {
        if (wolfSSL_UseSNI(ssl, WOLFSSL_SNI_HOST_NAME, sni.c_str(),
                            static_cast<word16>(sni.size())) != WOLFSSL_SUCCESS) {
            self->set_last_error("failed to set SNI " + sni);
            NIMRTC_LOG_ERROR("TURN/TLS: " << self->last_error());
            return nullptr;
        }
    }

    NIMRTC_LOG_INFO("TURN/TLS: session created for " << session->server_name << ":" << port
                        << (sni.empty() ? " (no SNI: IP reference)" : ""));

    session->ssl = ssl;

    // Ownership moves to the caller: the guards must not free either.
    ssl_guard.ssl = nullptr;
    socket_guard.sock = kInvalidSocket;
    return session.release();
}

int TurnTlsClient::handshake_impl(void* handle) {
    auto* session = static_cast<Session*>(handle);
    if (!session || !session->ssl) return -1;

    const int ret = wolfSSL_connect(session->ssl);
    if (ret == WOLFSSL_SUCCESS) {
        NIMRTC_LOG_INFO("TURN/TLS: handshake complete, cipher="
                          << wolfSSL_get_cipher_name(session->ssl));
        return 1;
    }

    const int err = wolfSSL_get_error(session->ssl, ret);
    if (err == WOLFSSL_ERROR_WANT_READ || err == WOLFSSL_ERROR_WANT_WRITE) {
        // Not an error: the handshake needs another round trip.
        return 0;
    }

    char buf[WOLFSSL_MAX_ERROR_SZ];
    wolfSSL_ERR_error_string(err, buf);
    // Report it through the client as well: the seam's -1 only tells
    // libjuice "this attempt failed", and the reason would otherwise
    // live in a log line nobody reads when a relay candidate simply
    // never appears.
    session->owner->set_last_error(
        std::string("handshake failed: ") + buf + " (" + std::to_string(err) + ")");
    NIMRTC_LOG_ERROR("TURN/TLS: " << session->owner->last_error());
    return -1;
}

int TurnTlsClient::read_impl(void* handle, char* buf, std::size_t size) {
    auto* session = static_cast<Session*>(handle);
    if (!session || !session->ssl) return -1;
    if (size > static_cast<std::size_t>(INT32_MAX)) {
        session->owner->set_last_error("request of " + std::to_string(size) +
                                       " bytes exceeds the seam's int size");
        NIMRTC_LOG_ERROR("TURN/TLS: " << session->owner->last_error());
        return -1;
    }

    const int ret = wolfSSL_read(session->ssl, buf, static_cast<int>(size));
    if (ret > 0) return ret;

    const int err = wolfSSL_get_error(session->ssl, ret);
    if (err == WOLFSSL_ERROR_WANT_READ || err == WOLFSSL_ERROR_WANT_WRITE) {
        // The seam's "would block" value.
        return 0;
    }

    if (err == WOLFSSL_ERROR_ZERO_RETURN || err == WOLFSSL_ERROR_SYSCALL) {
        // The peer closed the connection.  This is a failure, not a
        // would-block: the seam's 0 means "retry later", and libjuice's
        // reader thread would otherwise poll a dead connection forever.
        session->owner->set_last_error("the peer closed the connection");
        NIMRTC_LOG_INFO("TURN/TLS: " << session->owner->last_error());
        return -1;
    }

    char errbuf[WOLFSSL_MAX_ERROR_SZ];
    wolfSSL_ERR_error_string(err, errbuf);
    session->owner->set_last_error(
        std::string("read failed: ") + errbuf + " (" + std::to_string(err) + ")");
    NIMRTC_LOG_ERROR("TURN/TLS: " << session->owner->last_error());
    return -1;
}

int TurnTlsClient::write_impl(void* handle, const char* buf, std::size_t size) {
    auto* session = static_cast<Session*>(handle);
    if (!session || !session->ssl) return -1;
    if (size > static_cast<std::size_t>(INT32_MAX)) {
        session->owner->set_last_error("request of " + std::to_string(size) +
                                       " bytes exceeds the seam's int size");
        NIMRTC_LOG_ERROR("TURN/TLS: " << session->owner->last_error());
        return -1;
    }

    const int ret = wolfSSL_write(session->ssl, buf, static_cast<int>(size));
    if (ret > 0) return ret;

    const int err = wolfSSL_get_error(session->ssl, ret);
    if (err == WOLFSSL_ERROR_WANT_READ || err == WOLFSSL_ERROR_WANT_WRITE) {
        return 0;
    }

    char errbuf[WOLFSSL_MAX_ERROR_SZ];
    wolfSSL_ERR_error_string(err, errbuf);
    session->owner->set_last_error(
        std::string("write failed: ") + errbuf + " (" + std::to_string(err) + ")");
    NIMRTC_LOG_ERROR("TURN/TLS: " << session->owner->last_error());
    return -1;
}

void TurnTlsClient::close_impl(void* handle) {
    auto* session = static_cast<Session*>(handle);
    if (!session) return;

    if (session->ssl) {
        // A best-effort close_notify: the peer may already be gone, and
        // the shutdown must not block.  WANT_WRITE from a lone
        // wolfSSL_shutdown is dropped on purpose -- there is no one left
        // to flush to, and retrying here would mean blocking in the
        // reader thread's teardown path.
        wolfSSL_shutdown(session->ssl);
        wolfSSL_free(session->ssl);
    }

    close_raw_socket(session->sock);
    delete session;
}

} // namespace nimrtc::ice
