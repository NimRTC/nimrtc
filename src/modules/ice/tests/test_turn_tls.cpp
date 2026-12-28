// modules/ice/tests/test_turn_tls.cpp
// =============================================================================
// TURN over TLS (RFC 6062) tests.
//
// ## What this file proves
//
// TURN-over-TLS is TURN-over-TCP (RFC 8656 § 12) with the *control
// connection* wrapped in TLS (RFC 6062 § 3.2).  The relayed transport
// address the server allocates stays UDP towards the peer — only the
// control stream is protected.
//
// The transport is implemented in two halves:
//
//   - the TLS client (wolfSSL) lives in `src/modules/ice/src/turn_tls.cpp`
//     and is handed to libjuice through a narrow transport seam;
//   - libjuice keeps the TURN protocol (Allocate / Permission /
//     ChannelBind) and the RFC 8656 § 12.4/§ 12.5 framing.
//
// The tests below are deliberately **negative-heavy**: the whole point
// of the TLS transport is that a client which cannot speak TLS must
// *fail*, never quietly fall back to plain TCP.  A fallback would send
// the TURN credentials in the clear, which is exactly the defect the
// transport exists to prevent.
//
// Covered here:
//   - the transport surface reports TLS as supported
//   - a TLS client with no usable trust anchor does not fall back to
//     plain TCP
//   - a TLS client pointed at a plain-TCP server fails to allocate
//   - the seam itself: the TLS ops are wired into libjuice and a
//     handshake failure is reported as a failure, not as a downgrade
// =============================================================================

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include <juice/juice.h>

// The positive test below stands a wolfSSL *server* up in the same
// process, so this translation unit includes wolfSSL's own headers.  The
// ICE module links wolfSSL privately (turn_tls.cpp is the only consumer),
// which is why the test target names `nimrtc_vendor_wolfssl` itself.
#include <wolfssl/options.h>
#include <wolfssl/ssl.h>

#include <nimrtc/ice/ice.hpp>
#include <nimrtc/plugins/base.hpp>
#include <nimrtc/plugins/transport.hpp>

// The TLS client is an internal collaborator of the ICE module, but the
// reference-identity classification it performs (RFC 6125 §6.4.4) is
// part of the behaviour this file pins, so the header is included
// directly.
#include "../src/turn_tls.hpp"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

using nimrtc::ice::Candidate;
using nimrtc::ice::CandidateType;
using nimrtc::ice::IceConfig;
using nimrtc::ice::IceTransport;
using nimrtc::ice::Role;
using nimrtc::ice::TurnServer;
using nimrtc::ice::TurnTransport;

using namespace std::chrono_literals;

constexpr const char* kTurnUser = "nimrtc";
constexpr const char* kTurnPass = "nimrtc-test-secret";

/// Find a bindable TCP port on the loopback interface.
///
/// The TURN-over-TLS control connection is a TCP stream, so the port has
/// to be probed with a *TCP* socket: Windows keeps a separate exclusion
/// range per protocol, and a UDP-probed port number can sit inside a TCP
/// block reserved for the hypervisor — binding it then fails with
/// WSAEACCES (errno 10013).
std::uint16_t find_bindable_tcp_port() noexcept {
#ifdef _WIN32
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 0;
#endif
    for (int attempt = 0; attempt < 16; ++attempt) {
        const int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) return 0;

        sockaddr_in addr{};
        addr.sin_family      = AF_INET;
        addr.sin_port        = 0;   // let the kernel pick
        addr.sin_addr.s_addr = htonl(0x7F000001); // 127.0.0.1

        if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
            sockaddr_in bound{};
#ifdef _WIN32
            int len = static_cast<int>(sizeof(bound));
#else
            socklen_t len = sizeof(bound);
#endif
            if (::getsockname(fd, reinterpret_cast<sockaddr*>(&bound), &len) == 0) {
                const auto port = ntohs(bound.sin_port);
#ifdef _WIN32
                closesocket(fd);
#else
                ::close(fd);
#endif
                if (port != 0) return port;
                continue;
            }
        }
#ifdef _WIN32
        closesocket(fd);
#else
        ::close(fd);
#endif
    }
    return 0;
}

/// Find a run of consecutive bindable UDP ports, for a TURN server's
/// relay-port range.
std::uint16_t find_bindable_udp_port_run(std::uint16_t count) noexcept {
    for (int attempt = 0; attempt < 16; ++attempt) {
        // Probe the first port.
        std::uint16_t first = 0;
        {
            const int fd = socket(AF_INET, SOCK_DGRAM, 0);
            if (fd < 0) return 0;
            sockaddr_in addr{};
            addr.sin_family      = AF_INET;
            addr.sin_port        = 0;
            addr.sin_addr.s_addr = htonl(0x7F000001);
            if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
                sockaddr_in bound{};
#ifdef _WIN32
                int len = static_cast<int>(sizeof(bound));
#else
                socklen_t len = sizeof(bound);
#endif
                if (::getsockname(fd, reinterpret_cast<sockaddr*>(&bound), &len) == 0) {
                    first = ntohs(bound.sin_port);
                }
            }
#ifdef _WIN32
            closesocket(fd);
#else
            ::close(fd);
#endif
        }
        if (first == 0) continue;
        if (static_cast<std::uint32_t>(first) + count > 0xFFFF) continue;

        bool all_free = true;
        for (std::uint16_t i = 0; i < count && all_free; ++i) {
            const std::uint16_t port = static_cast<std::uint16_t>(first + i);
            const int fd = socket(AF_INET, SOCK_DGRAM, 0);
            if (fd < 0) { all_free = false; break; }
            sockaddr_in addr{};
            addr.sin_family      = AF_INET;
            addr.sin_port        = htons(port);
            addr.sin_addr.s_addr = htonl(0x7F000001);
            all_free = ::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0;
#ifdef _WIN32
            closesocket(fd);
#else
            ::close(fd);
#endif
        }
        if (all_free) return first;
    }
    return 0;
}

/// The relay-port range is small: the tests make at most one allocation.
constexpr std::uint16_t kRelayPortCount = 8;

/// A plain-TCP TURN server (the negative control).
///
/// It is libjuice's own TURN server, which speaks TURN-over-TCP
/// (RFC 8656 § 12) and *no* TLS.  A TLS client pointed at it must fail
/// to allocate: the TLS handshake never completes, so there is no
/// Allocate response and therefore no relay candidate.
///
/// This is the control that makes the positive test meaningful.  Without
/// it, a client that silently fell back to plain TCP would pass the
/// positive test too.
class PlainTcpTurnServer {
public:
    PlainTcpTurnServer()
        : tcp_port_(find_bindable_tcp_port()),
          relay_port_begin_(find_bindable_udp_port_run(kRelayPortCount)) {
        if (tcp_port_ == 0 || relay_port_begin_ == 0) return;

        juice_server_credentials_t creds{};
        creds.username          = kTurnUser;
        creds.password          = kTurnPass;
        creds.allocations_quota = 4;

        juice_server_config_t cfg{};
        cfg.credentials            = &creds;
        cfg.credentials_count      = 1;
        cfg.max_allocations        = 8;
        cfg.max_peers              = 4;
        cfg.bind_address           = "127.0.0.1";
        cfg.port                   = 0;   // UDP listener is not needed
        cfg.tcp_port               = tcp_port_;
        cfg.relay_port_range_begin = relay_port_begin_;
        cfg.relay_port_range_end   = static_cast<std::uint16_t>(
            relay_port_begin_ + kRelayPortCount - 1);
        cfg.realm                  = "nimrtc.local";

        server_ = juice_server_create(&cfg);
    }

    ~PlainTcpTurnServer() {
        if (server_) juice_server_destroy(server_);
    }

    PlainTcpTurnServer(const PlainTcpTurnServer&)            = delete;
    PlainTcpTurnServer& operator=(const PlainTcpTurnServer&) = delete;

    bool ok() const noexcept { return server_ != nullptr; }

    std::uint16_t tcp_port() const noexcept { return tcp_port_; }

private:
    juice_server_t*   server_           = nullptr;
    std::uint16_t     tcp_port_         = 0;
    std::uint16_t     relay_port_begin_ = 0;
};

/// Find the relay candidate among the gathered local candidates.
std::vector<Candidate> relay_candidates(const IceTransport& t) {
    std::vector<Candidate> out;
    for (const auto& line : t.gathered_local_candidates()) {
        auto c = nimrtc::ice::parse_candidate(line);
        if (c && c->type == CandidateType::Relay) out.push_back(*c);
    }
    return out;
}

/// Winsock has to be started before *any* socket call on Windows.
///
/// `find_bindable_tcp_port()` and `OneShotTlsEchoServer` do it for
/// their own calls, but the tests below create sockets directly -- and
/// on Windows a `socket()` before `WSAStartup` returns `INVALID_SOCKET`
/// (which is the CI failure this guard exists for).
bool ensure_wsa() {
#ifdef _WIN32
    WSADATA wsa{};
    return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
#else
    return true;
#endif
}

/// The certificate pair `scripts/build_dtls_cert.py` produces.
///
/// `tests/wolfssl_dtls/certs/` is a build artefact (gitignored), so the
/// paths are resolved at runtime: first the copy CMake stages next to
/// the test binary (`<target-dir>/certs/`), then the generator's output
/// in the source tree.
std::string test_cert_path(const char* name) {
    const std::vector<std::string> candidates = {
        std::string("certs/") + name,
#if defined(NIMRTC_WOLFSSL_CERT_DIR)
        std::string(NIMRTC_WOLFSSL_CERT_DIR) + "/" + name,
#endif
    };
    for (const auto& path : candidates) {
        std::ifstream probe(path);
        if (probe.good()) return path;
    }
    return {};
}

/// A one-shot TLS echo server, for the positive test.
///
/// TURN-over-TLS needs a *TLS* server to be tested positively; without
/// one the suite can only ever prove that failure paths fail.  This
/// stands a minimal `wolfSSL_accept` up on loopback with the tree's
/// self-signed certificate (SAN: `DNS:localhost`, `IP:127.0.0.1`),
/// echoes one chunk, and records whether the client sent any SNI.
class OneShotTlsEchoServer {
public:
    /// @param tls13 pin the server to TLS 1.3 instead of TLS 1.2.
    OneShotTlsEchoServer(std::string cert_file, std::string key_file, bool tls13 = false)
        : cert_file_(std::move(cert_file)), key_file_(std::move(key_file)) {
#ifdef _WIN32
        WSADATA wsa{};
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return;
#endif
        WOLFSSL_METHOD* method = wolfTLSv1_2_server_method();
#ifdef WOLFSSL_TLS13
        if (tls13) method = wolfTLSv1_3_server_method();
#else
        if (tls13) return;   // no TLS 1.3 in this build: `ok()` reports false
#endif
        ctx_ = wolfSSL_CTX_new(method);
        if (ctx_ == nullptr) return;
        if (wolfSSL_CTX_use_certificate_file(ctx_, cert_file_.c_str(), WOLFSSL_FILETYPE_PEM) !=
                WOLFSSL_SUCCESS ||
            wolfSSL_CTX_use_PrivateKey_file(ctx_, key_file_.c_str(), WOLFSSL_FILETYPE_PEM) !=
                WOLFSSL_SUCCESS) {
            return;
        }

        listen_fd_ = static_cast<int>(::socket(AF_INET, SOCK_STREAM, 0));
        if (listen_fd_ < 0) return;

        sockaddr_in addr{};
        addr.sin_family      = AF_INET;
        addr.sin_port        = 0;
        addr.sin_addr.s_addr = htonl(0x7F000001);
        if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
            ::listen(listen_fd_, 1) != 0) {
            return;
        }

        sockaddr_in bound{};
#ifdef _WIN32
        int len = static_cast<int>(sizeof(bound));
#else
        socklen_t len = sizeof(bound);
#endif
        if (::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&bound), &len) != 0) return;
        port_ = ntohs(bound.sin_port);

        thread_ = std::thread([this] { serve(); });
    }

    ~OneShotTlsEchoServer() {
        if (listen_fd_ >= 0) {
#ifdef _WIN32
            closesocket(listen_fd_);
#else
            ::close(listen_fd_);
#endif
            listen_fd_ = -1;
        }
        if (thread_.joinable()) thread_.join();
        if (ctx_) wolfSSL_CTX_free(ctx_);
    }

    OneShotTlsEchoServer(const OneShotTlsEchoServer&) = delete;
    OneShotTlsEchoServer& operator=(const OneShotTlsEchoServer&) = delete;

    [[nodiscard]] bool ok() const noexcept { return ctx_ != nullptr && port_ != 0; }
    [[nodiscard]] std::uint16_t port() const noexcept { return port_; }

    /// The size the client's SNI request reported (0 = no SNI at all).
    [[nodiscard]] unsigned short sni_request_size() const noexcept {
        return sni_request_size_.load();
    }

private:
    void serve() {
        const int fd = static_cast<int>(::accept(listen_fd_, nullptr, nullptr));
        if (fd < 0) return;

        WOLFSSL* ssl = wolfSSL_new(ctx_);
        if (ssl == nullptr) {
#ifdef _WIN32
            closesocket(fd);
#else
            ::close(fd);
#endif
            return;
        }
        wolfSSL_set_fd(ssl, fd);

        int ret = 0;
        while ((ret = wolfSSL_accept(ssl)) != WOLFSSL_SUCCESS) {
            const int err = wolfSSL_get_error(ssl, ret);
            if (err != WOLFSSL_ERROR_WANT_READ && err != WOLFSSL_ERROR_WANT_WRITE) break;
        }

        if (ret == WOLFSSL_SUCCESS) {
#ifdef HAVE_SNI
            void* sni = nullptr;
            sni_request_size_.store(wolfSSL_SNI_GetRequest(ssl, WOLFSSL_SNI_HOST_NAME, &sni));
#endif
            char buf[64];
            const int n = wolfSSL_read(ssl, buf, sizeof(buf));
            if (n > 0) {
                int written = 0;
                while (written < n) {
                    const int w = wolfSSL_write(ssl, buf + written, n - written);
                    if (w <= 0) break;
                    written += w;
                }
            }
        }

        wolfSSL_shutdown(ssl);
        wolfSSL_free(ssl);
#ifdef _WIN32
        closesocket(fd);
#else
        ::close(fd);
#endif
    }

    std::string cert_file_;
    std::string key_file_;
    WOLFSSL_CTX* ctx_ = nullptr;
    int listen_fd_ = -1;
    std::uint16_t port_ = 0;
    std::thread thread_;
    std::atomic<unsigned short> sni_request_size_{0};
};

/// Wait until the transport has a relay candidate (or the deadline passes).
std::vector<Candidate> wait_for_relay_candidate(IceTransport& t,
                                                 std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        auto relays = relay_candidates(t);
        if (!relays.empty()) return relays;
        t.recv();
        std::this_thread::sleep_for(50ms);
    }
    return {};
}

IceConfig make_agent_config() {
    IceConfig cfg;
    cfg.role = Role::Controlling;
    cfg.bind_address = "127.0.0.1";
    return cfg;
}

} // namespace

// -----------------------------------------------------------------------------
// The transport surface
// -----------------------------------------------------------------------------

TEST(TurnTls, TransportSurfaceReportsTlsSupported) {
    // TURN over TLS (RFC 6062 § 3.2) is implemented: the TLS client
    // lives in the ICE module and is handed to libjuice through the
    // transport seam.  The surface must say so.
    EXPECT_TRUE(IceTransport::turn_transport_supported(TurnTransport::Udp));
    EXPECT_TRUE(IceTransport::turn_transport_supported(TurnTransport::Tcp));
    EXPECT_TRUE(IceTransport::turn_transport_supported(TurnTransport::Tls));

    // And the plugin seam must agree, because the engine only ever sees
    // the interface.
    IceTransport t{make_agent_config()};
    EXPECT_TRUE(t.turn_transport_supported(nimrtc::plugins::TurnTransport::Tls));
}

// -----------------------------------------------------------------------------
// The negative control: a TLS client must NOT fall back to plain TCP
// -----------------------------------------------------------------------------

TEST(TurnTls, TlsClientAgainstPlainTcpServerDoesNotAllocate) {
    // The server speaks plain TURN-over-TCP only.  A client that asked
    // for TLS must fail to allocate — if it fell back to plain TCP it
    // would succeed, and the whole "the credentials stay encrypted"
    // claim would be void.
    PlainTcpTurnServer server;
    ASSERT_TRUE(server.ok()) << "the in-tree TURN server did not start";

    IceConfig cfg = make_agent_config();
    // No CA file: the handshake cannot succeed anyway, which is the
    // point.  The server has no TLS listener at all.
    cfg.turn_tls_verify_peer = false;

    IceTransport t{cfg};
    TurnServer ts;
    ts.host      = "127.0.0.1";
    ts.port      = server.tcp_port();
    ts.username  = kTurnUser;
    ts.password  = kTurnPass;
    ts.transport = TurnTransport::Tls;
    t.add_turn_server(ts);

    ASSERT_EQ(t.open(), 0u) << "open() failed";

    // Give the TLS client ample time to fail the handshake.
    const auto relays = wait_for_relay_candidate(t, 8s);
    EXPECT_TRUE(relays.empty())
        << "a TLS client allocated a relay against a plain-TCP TURN server: "
           "the TLS request was silently downgraded to plain TCP";

    t.close();
}

TEST(TurnTls, TlsClientAgainstUnreachableServerDoesNotAllocate) {
    // Nothing is listening at all.  The transport must not wedge: the
    // host candidates are still gathered and no relay candidate is
    // invented.
    IceConfig cfg = make_agent_config();
    cfg.turn_tls_verify_peer = false;

    IceTransport t{cfg};
    TurnServer ts;
    ts.host      = "127.0.0.1";
    ts.port      = 64997;   // nothing listening
    ts.username  = kTurnUser;
    ts.password  = kTurnPass;
    ts.transport = TurnTransport::Tls;
    t.add_turn_server(ts);

    ASSERT_EQ(t.open(), 0u) << "open() failed even though the TURN server is unreachable";

    const auto hosts = t.gathered_local_candidates();
    bool has_host = false;
    for (const auto& line : hosts) {
        auto c = nimrtc::ice::parse_candidate(line);
        if (c && c->type == CandidateType::Host) { has_host = true; break; }
    }
    EXPECT_TRUE(has_host) << "an unreachable TURN server cost us the host candidates";

    EXPECT_TRUE(relay_candidates(t).empty());

    t.close();
}

// -----------------------------------------------------------------------------
// The TLS client's own failure modes
// -----------------------------------------------------------------------------

TEST(TurnTls, MissingTrustAnchorDoesNotProduceARelayCandidate) {
    // The CA file points at something that is not a certificate.  The
    // TLS client cannot build a context, so the allocation must fail.
    // The host candidates must survive: a broken TURN configuration
    // must not take the whole session down.
    PlainTcpTurnServer server;
    ASSERT_TRUE(server.ok()) << "the in-tree TURN server did not start";

    IceConfig cfg = make_agent_config();
    cfg.turn_tls_ca_file = "this-file-does-not-exist.pem";

    IceTransport t{cfg};
    TurnServer ts;
    ts.host      = "127.0.0.1";
    ts.port      = server.tcp_port();
    ts.username  = kTurnUser;
    ts.password  = kTurnPass;
    ts.transport = TurnTransport::Tls;
    t.add_turn_server(ts);

    ASSERT_EQ(t.open(), 0u) << "open() failed";

    const auto relays = wait_for_relay_candidate(t, 8s);
    EXPECT_TRUE(relays.empty())
        << "a relay candidate appeared despite the unusable trust anchor";

    const auto hosts = t.gathered_local_candidates();
    bool has_host = false;
    for (const auto& line : hosts) {
        auto c = nimrtc::ice::parse_candidate(line);
        if (c && c->type == CandidateType::Host) { has_host = true; break; }
    }
    EXPECT_TRUE(has_host) << "the broken TLS configuration cost us the host candidates";

    t.close();
}

// -----------------------------------------------------------------------------
// The reference identity: RFC 6125 §6.4.4 splits the check by shape
// -----------------------------------------------------------------------------

TEST(TurnTls, ReferenceIdentityShapeSelectsTheVerificationPath) {
    // A TURN server is often reached *by address*.  RFC 6125 §6.4.4
    // requires an IP reference identity to be matched against the
    // certificate's `iPAddress` SAN entries, and a host name against
    // the `dNSName` entries -- and the two are exclusive.  A client
    // that pointed at 127.0.0.1 and fell back to matching the
    // `dNSName` "localhost" would let a certificate issued for a
    // different name satisfy an IP reference.
    //
    // The classification is what decides which wolfSSL call is made, so
    // it is worth pinning directly.
    using nimrtc::ice::TurnTlsClient;

    EXPECT_TRUE(TurnTlsClient::reference_is_ip_literal("127.0.0.1"));
    EXPECT_TRUE(TurnTlsClient::reference_is_ip_literal("::1"));
    EXPECT_TRUE(TurnTlsClient::reference_is_ip_literal("[::1]"));
    EXPECT_TRUE(TurnTlsClient::reference_is_ip_literal("192.0.2.10"));
    EXPECT_TRUE(TurnTlsClient::reference_is_ip_literal("2001:db8::1"));

    EXPECT_FALSE(TurnTlsClient::reference_is_ip_literal("turn.nimrtc.local"));
    EXPECT_FALSE(TurnTlsClient::reference_is_ip_literal("localhost"));
    EXPECT_FALSE(TurnTlsClient::reference_is_ip_literal(""));
    // A name that merely *starts* with digits is not an IP literal.
    EXPECT_FALSE(TurnTlsClient::reference_is_ip_literal("127.0.0.1.example.com"));
    EXPECT_FALSE(TurnTlsClient::reference_is_ip_literal("not-an-ip"));
}

TEST(TurnTls, PlainTcpTransportIsUnaffectedByTheTlsConfiguration) {
    // The TLS machinery must not disturb the plain transports: a TURN
    // server configured over plain TCP still allocates when a TLS
    // configuration is present but unused.
    PlainTcpTurnServer server;
    ASSERT_TRUE(server.ok()) << "the in-tree TURN server did not start";

    IceConfig cfg = make_agent_config();
    // A deliberately broken CA file: it must not affect the plain-TCP
    // transport, because the TLS client is never consulted there.
    cfg.turn_tls_ca_file = "this-file-does-not-exist.pem";

    IceTransport t{cfg};
    TurnServer ts;
    ts.host      = "127.0.0.1";
    ts.port      = server.tcp_port();
    ts.username  = kTurnUser;
    ts.password  = kTurnPass;
    ts.transport = TurnTransport::Tcp;
    t.add_turn_server(ts);

    ASSERT_EQ(t.open(), 0u) << "open() failed";

    const auto relays = wait_for_relay_candidate(t, 15s);
    ASSERT_FALSE(relays.empty())
        << "the plain TURN/TCP transport stopped working once a TLS "
           "configuration was present";

    t.close();
}

// -----------------------------------------------------------------------------
// The trust anchors: an empty CA file means the *system* store, loaded
// -----------------------------------------------------------------------------

TEST(TurnTls, EmptyCaFileLoadsTheSystemTrustStore) {
    // `ca_file` empty has always been documented as "the system trust
    // store".  wolfSSL does not populate a context's anchor set on its
    // own, so that promise only holds if the client loads the store
    // explicitly; without it verify_peer is on and nothing can ever
    // verify.  Either the store loads, or the client must be unusable
    // and say why -- never "usable, verifying, with zero anchors".
    using nimrtc::ice::TurnTlsClient;

    TurnTlsClient::Config cfg;  // verify_peer = true, ca_file empty
    const TurnTlsClient client{cfg};

    if (client.usable()) {
        EXPECT_EQ(client.trust_anchors(), TurnTlsClient::TrustAnchors::SystemStore);
        EXPECT_TRUE(client.last_error().empty());
    } else {
        EXPECT_EQ(client.trust_anchors(), TurnTlsClient::TrustAnchors::None);
        EXPECT_FALSE(client.last_error().empty())
            << "an unusable client with an empty ca_file must explain itself";
    }
}

TEST(TurnTls, UnusableCaFileIsNamedInTheDiagnostic) {
    // A path that is not a certificate must leave a diagnostic that
    // names it: "the relay candidate never appeared" is not actionable,
    // the path is.
    using nimrtc::ice::TurnTlsClient;

    TurnTlsClient::Config cfg;
    cfg.ca_file = "this-file-does-not-exist.pem";

    const TurnTlsClient client{cfg};
    EXPECT_FALSE(client.usable());
    EXPECT_EQ(client.trust_anchors(), TurnTlsClient::TrustAnchors::None);
    EXPECT_NE(client.last_error().find(cfg.ca_file), std::string::npos)
        << "the diagnostic does not name the file: " << client.last_error();
}

// -----------------------------------------------------------------------------
// SNI: an IP reference identity must not be sent as `HostName`
// -----------------------------------------------------------------------------

TEST(TurnTls, IpReferenceIdentityGetsNoSni) {
    // RFC 6066 §3: the server_name extension carries a `HostName`, so an
    // IP literal is not a legal value.  It is inert at best and rejected
    // by strict middleboxes at worst, and the address is verified
    // through the iPAddress SAN instead.
    using nimrtc::ice::TurnTlsClient;

    EXPECT_EQ(TurnTlsClient::sni_name_for("127.0.0.1"), "");
    EXPECT_EQ(TurnTlsClient::sni_name_for("192.0.2.10"), "");
    EXPECT_EQ(TurnTlsClient::sni_name_for("::1"), "");
    EXPECT_EQ(TurnTlsClient::sni_name_for("[::1]"), "");

    // A host name is a legal SNI value and is passed through unchanged.
    EXPECT_EQ(TurnTlsClient::sni_name_for("turn.nimrtc.local"), "turn.nimrtc.local");
    EXPECT_EQ(TurnTlsClient::sni_name_for("localhost"), "localhost");
}

// -----------------------------------------------------------------------------
// The positive test: a real TLS handshake against a trusted server
// -----------------------------------------------------------------------------

TEST(TurnTls, HandshakeSucceedsAndVerifiesTheIpSanWithoutSendingSni) {
    // Every other test here is a negative one, which leaves the claim
    // "TURN over TLS is implemented" resting on the failure paths alone.
    // This one completes a handshake against a wolfSSL server that
    // presents the tree's self-signed certificate (SAN `IP:127.0.0.1`),
    // with verify_peer on and the IP reference identity verified
    // through the `iPAddress` SAN -- and asserts the client sent no SNI
    // for that IP reference.
    using nimrtc::ice::TurnTlsClient;

    const std::string cert = test_cert_path("server-ecc.pem");
    const std::string key = test_cert_path("ecc-key.pem");
    if (cert.empty() || key.empty()) {
        GTEST_SKIP() << "the DTLS certificate pair is not staged; "
                        "run `python3 scripts/build_dtls_cert.py` first";
    }

    ASSERT_TRUE(ensure_wsa());
    OneShotTlsEchoServer server{cert, key};
    ASSERT_TRUE(server.ok()) << "the in-process TLS server did not start";

    TurnTlsClient::Config cfg;
    cfg.ca_file = cert;   // the self-signed certificate is its own anchor
    cfg.check_hostname = true;

    TurnTlsClient client{cfg};
    ASSERT_TRUE(client.usable()) << client.last_error();
    EXPECT_EQ(client.trust_anchors(), TurnTlsClient::TrustAnchors::CaFile);

    const int fd = static_cast<int>(::socket(AF_INET, SOCK_STREAM, 0));
    ASSERT_GE(fd, 0);
    sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons(server.port());
    addr.sin_addr.s_addr = htonl(0x7F000001);
    ASSERT_EQ(::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)), 0)
        << "connect to the in-process TLS server failed";

    const auto* ops = client.ops();
    void* session = ops->connect(ops->ctx, fd, "127.0.0.1", server.port(), nullptr);
    ASSERT_NE(session, nullptr) << client.last_error();

    int ret = 0;
    const auto deadline = std::chrono::steady_clock::now() + 8s;
    while (std::chrono::steady_clock::now() < deadline) {
        ret = ops->handshake(session);
        if (ret != 0) break;
        std::this_thread::sleep_for(20ms);
    }
    ASSERT_EQ(ret, 1) << "the handshake did not complete: " << client.last_error();

    // The IP reference identity reaches the server as *no* SNI at all.
    EXPECT_EQ(server.sni_request_size(), 0)
        << "an IP reference identity was sent as SNI";

    // And the connection actually carries data in both directions.
    const char payload[] = "nimrtc-turn-tls";
    int sent = 0;
    const auto write_deadline = std::chrono::steady_clock::now() + 8s;
    while (std::chrono::steady_clock::now() < write_deadline) {
        sent = ops->write(session, payload, sizeof(payload));
        if (sent != 0) break;
        std::this_thread::sleep_for(20ms);
    }
    EXPECT_GT(sent, 0) << "write over the established TLS session failed: "
                       << client.last_error();

    char echoed[64] = {};
    int received = 0;
    const auto read_deadline = std::chrono::steady_clock::now() + 8s;
    while (std::chrono::steady_clock::now() < read_deadline) {
        received = ops->read(session, echoed, sizeof(echoed));
        if (received != 0) break;
        std::this_thread::sleep_for(20ms);
    }
    ASSERT_GT(received, 0) << "read over the established TLS session failed: "
                           << client.last_error();
    EXPECT_EQ(std::string(echoed, static_cast<std::size_t>(received)),
              std::string(payload, sizeof(payload)));

    ops->close(session);
}

// -----------------------------------------------------------------------------
// A handshake failure must reach the client, not just the log
// -----------------------------------------------------------------------------

TEST(TurnTls, HandshakeFailureIsReportedThroughLastError) {
    // The seam's -1 only tells libjuice "this attempt failed".  When a
    // relay candidate silently never appears, the reason has to be
    // readable from the client, otherwise the operator has nothing to
    // act on.
    using nimrtc::ice::TurnTlsClient;

    // A listener that accepts one connection and closes it: no TLS can
    // ever happen, so the handshake must end in failure.
    ASSERT_TRUE(ensure_wsa());
    const int listen_fd = static_cast<int>(::socket(AF_INET, SOCK_STREAM, 0));
    ASSERT_GE(listen_fd, 0);
    sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_port        = 0;
    addr.sin_addr.s_addr = htonl(0x7F000001);
    ASSERT_EQ(::bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)), 0);
    ASSERT_EQ(::listen(listen_fd, 1), 0);
    sockaddr_in bound{};
#ifdef _WIN32
    int len = static_cast<int>(sizeof(bound));
#else
    socklen_t len = sizeof(bound);
#endif
    ASSERT_EQ(::getsockname(listen_fd, reinterpret_cast<sockaddr*>(&bound), &len), 0);
    const std::uint16_t port = ntohs(bound.sin_port);

    std::thread closer([listen_fd] {
        const int c = static_cast<int>(::accept(listen_fd, nullptr, nullptr));
        if (c >= 0) {
#ifdef _WIN32
            shutdown(c, SD_BOTH);
            closesocket(c);
#else
            ::shutdown(c, SHUT_RDWR);
            ::close(c);
#endif
        }
#ifdef _WIN32
        closesocket(listen_fd);
#else
        ::close(listen_fd);
#endif
    });

    TurnTlsClient::Config cfg;
    cfg.verify_peer = false;  // the peer is not a TLS server at all

    TurnTlsClient client{cfg};
    ASSERT_TRUE(client.usable()) << client.last_error();

    const int fd = static_cast<int>(::socket(AF_INET, SOCK_STREAM, 0));
    ASSERT_GE(fd, 0);
    sockaddr_in peer{};
    peer.sin_family      = AF_INET;
    peer.sin_port        = htons(port);
    peer.sin_addr.s_addr = htonl(0x7F000001);
    ASSERT_EQ(::connect(fd, reinterpret_cast<sockaddr*>(&peer), sizeof(peer)), 0);

    const auto* ops = client.ops();
    void* session = ops->connect(ops->ctx, fd, "127.0.0.1", port, nullptr);
    ASSERT_NE(session, nullptr) << client.last_error();

    int ret = 0;
    const auto deadline = std::chrono::steady_clock::now() + 8s;
    while (std::chrono::steady_clock::now() < deadline) {
        ret = ops->handshake(session);
        if (ret != 0) break;
        std::this_thread::sleep_for(20ms);
    }
    EXPECT_EQ(ret, -1) << "the handshake against a closing peer did not fail";
    EXPECT_FALSE(client.last_error().empty())
        << "the handshake failure left no diagnostic on the client";

    ops->close(session);
    closer.join();
}

// -----------------------------------------------------------------------------
// The TLS version is a deployment policy, not a hidden constant
// -----------------------------------------------------------------------------

TEST(TurnTls, TheClientPinsTls12ByDefault) {
    // The knob must not change the default: TLS 1.2 is what every TURN
    // server in the field speaks, and a silent switch to 1.3 on an
    // upgrade is exactly the kind of behaviour change that shows up as
    // "the relay stopped working" with nothing in the log.
    using nimrtc::ice::TurnTlsClient;

    TurnTlsClient::Config cfg;
    cfg.verify_peer = false;   // no anchors needed for a construction test
    TurnTlsClient client{cfg};

    EXPECT_EQ(client.tls_version(), TurnTlsClient::Config::TlsVersion::Tls12);
    EXPECT_TRUE(client.usable()) << client.last_error();
}

TEST(TurnTls, RequestingTls13EitherPinsItOrSaysTheBuildCannot) {
    // Two builds exist in this tree (wolfSSL pinned with WOLFSSL_TLS13,
    // and a hypothetical build without it).  Whichever this is, the
    // client must be honest: usable if the build can honour 1.3, and
    // unusable *with a reason* if it cannot.  A fallback to 1.2 would be
    // the same class of defect as the empty-`ca_file` silent dead end.
    using nimrtc::ice::TurnTlsClient;

    TurnTlsClient::Config cfg;
    cfg.verify_peer = false;
    cfg.version = TurnTlsClient::Config::TlsVersion::Tls13;
    TurnTlsClient client{cfg};

#ifdef WOLFSSL_TLS13
    EXPECT_TRUE(client.usable()) << client.last_error();
    EXPECT_EQ(client.tls_version(), TurnTlsClient::Config::TlsVersion::Tls13);
#else
    EXPECT_FALSE(client.usable());
    EXPECT_NE(client.last_error().find("TLS 1.3"), std::string::npos)
        << "the reason a 1.3 request was refused must name TLS 1.3: "
        << client.last_error();
#endif
}

TEST(TurnTls, HandshakeSucceedsWhenTls13IsPinnedAtBothEnds) {
    // Proves the pin reaches wolfSSL: the server offers TLS 1.3 only, so
    // a client that silently stayed on 1.2 could not complete this
    // handshake at all.
    using nimrtc::ice::TurnTlsClient;

#ifndef WOLFSSL_TLS13
    GTEST_SKIP() << "this wolfSSL build has no TLS 1.3 (WOLFSSL_TLS13 is off)";
#else
    const std::string cert = test_cert_path("server-ecc.pem");
    const std::string key = test_cert_path("ecc-key.pem");
    if (cert.empty() || key.empty()) {
        GTEST_SKIP() << "the DTLS certificate pair is not staged; "
                        "run `python3 scripts/build_dtls_cert.py` first";
    }

    ASSERT_TRUE(ensure_wsa());
    OneShotTlsEchoServer server{cert, key, /*tls13=*/true};
    ASSERT_TRUE(server.ok()) << "the in-process TLS 1.3 server did not start";

    TurnTlsClient::Config cfg;
    cfg.ca_file = cert;
    cfg.check_hostname = true;
    cfg.version = TurnTlsClient::Config::TlsVersion::Tls13;

    TurnTlsClient client{cfg};
    ASSERT_TRUE(client.usable()) << client.last_error();

    const int fd = static_cast<int>(::socket(AF_INET, SOCK_STREAM, 0));
    ASSERT_GE(fd, 0);
    sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons(server.port());
    addr.sin_addr.s_addr = htonl(0x7F000001);
    ASSERT_EQ(::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)), 0)
        << "connect to the in-process TLS 1.3 server failed";

    const auto* ops = client.ops();
    void* session = ops->connect(ops->ctx, fd, "127.0.0.1", server.port(), nullptr);
    ASSERT_NE(session, nullptr) << client.last_error();

    int ret = 0;
    const auto deadline = std::chrono::steady_clock::now() + 8s;
    while (std::chrono::steady_clock::now() < deadline) {
        ret = ops->handshake(session);
        if (ret != 0) break;
        std::this_thread::sleep_for(20ms);
    }
    EXPECT_EQ(ret, 1) << "the TLS 1.3 handshake did not complete: "
                      << client.last_error();

    ops->close(session);
#endif
}
