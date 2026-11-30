#pragma once
// conference_ws.hpp -- a minimal RFC 6455 WebSocket *client* for the
// conference sample's signalling glue.
//
// The reference signalling service (examples/remote-desktop/signalling.py)
// speaks JSON text frames over WebSocket; its Python side implements the
// client role in wsproto.py.  This header is the C++ counterpart of
// wsproto.py's client half: a plain TCP connect, the HTTP/1.1 upgrade
// handshake, text frames with the mandatory client-side masking, and the
// ping/pong/close control frames the hub may send.  Like wsproto.py it is
// deliberately not a general-purpose WebSocket library -- no extension
// negotiation, no binary frames, and a 1 MiB payload cap.
//
// The sample owns this glue; the engine does not speak WebSocket.

#include <cstdint>
#include <cstddef>
#include <cstring>
#include <string>
#include <vector>
#include <chrono>
#include <thread>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
using SOCKET = int;
constexpr SOCKET INVALID_SOCKET = -1;
constexpr int SOCKET_ERROR = -1;
#define closesocket ::close
#endif

namespace conf {

// ---- URL parsing ------------------------------------------------------------

struct WsUrl {
    std::string host;
    std::string port;
    std::string path = "/";
};

// Parse "ws://host[:port][/path]".  IPv4/IPv6 (bracketed) hosts accepted;
// a missing port defaults to 80.  Returns false on a malformed URL.
inline bool parse_ws_url(const std::string& url, WsUrl& out) {
    if (url.rfind("ws://", 0) != 0) return false;
    const std::string rest = url.substr(5);
    const std::size_t slash = rest.find('/');
    const std::string authority = slash == std::string::npos ? rest : rest.substr(0, slash);
    std::string path = slash == std::string::npos ? "/" : rest.substr(slash);

    std::string host = authority;
    std::string port = "80";
    if (!authority.empty() && authority[0] == '[') {
        const std::size_t close = authority.find(']');
        if (close == std::string::npos) return false;
        host = authority.substr(1, close - 1);
        if (close + 1 < authority.size() && authority[close + 1] == ':')
            port = authority.substr(close + 2);
    } else {
        const std::size_t colon = authority.rfind(':');
        if (colon != std::string::npos) {
            host = authority.substr(0, colon);
            port = authority.substr(colon + 1);
        }
    }
    if (host.empty() || port.empty()) return false;
    out = WsUrl{host, port, path};
    return true;
}

// ---- tiny helpers (base64 + PRNG; the handshake nonce needs no crypto) ------

inline void b64_encode(const unsigned char* in, std::size_t n, std::string& out) {
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    out.clear();
    for (std::size_t i = 0; i < n; i += 3) {
        const unsigned b0 = in[i];
        const unsigned b1 = i + 1 < n ? in[i + 1] : 0;
        const unsigned b2 = i + 2 < n ? in[i + 2] : 0;
        out += T[b0 >> 2];
        out += T[((b0 & 3) << 4) | (b1 >> 4)];
        out += (i + 1 < n) ? T[((b1 & 15) << 2) | (b2 >> 6)] : '=';
        out += (i + 2 < n) ? T[b2 & 63] : '=';
    }
}

inline std::uint64_t ws_rand64(std::uint64_t& s) {
    s ^= s << 13; s ^= s >> 7; s ^= s << 17;
    return s;
}

// ---- the client --------------------------------------------------------------

class WsClient {
public:
    WsClient() = default;
    ~WsClient() { close(); }
    WsClient(const WsClient&) = delete;
    WsClient& operator=(const WsClient&) = delete;

    bool connect(const std::string& url);
    bool send_text(const std::string& text);
    // Read one complete text message.  Returns false on timeout (<=0 blocks),
    // on a close/error, or when a non-text frame ends the message.
    bool recv_text(std::string& out, int timeout_ms);
    void close();
    bool is_open() const { return fd_ != INVALID_SOCKET; }

private:
    bool read_exact(char* buf, std::size_t n);
    bool write_all(const char* buf, std::size_t n);
    bool read_frame(bool& fin, int& opcode, std::string& payload);
    bool send_pong(const std::string& payload);

    SOCKET fd_ = INVALID_SOCKET;
    std::uint64_t rng_ = 0;
};

inline bool WsClient::connect(const std::string& url) {
#ifdef _WIN32
    static const bool ws_init = [] {
        WSADATA d;
        return WSAStartup(MAKEWORD(2, 2), &d) == 0;
    }();
    if (!ws_init) return false;
#endif

    WsUrl u;
    if (!parse_ws_url(url, u)) return false;
    rng_ = 0x9E3779B97F4A7C15ull
         ^ static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());

    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    if (getaddrinfo(u.host.c_str(), u.port.c_str(), &hints, &res) != 0) return false;

    for (addrinfo* ai = res; ai; ai = ai->ai_next) {
        fd_ = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd_ == INVALID_SOCKET) continue;
#ifdef _WIN32
        u_long nonblock = 1;
        ioctlsocket(fd_, FIONBIO, &nonblock);
#else
        const int flags = fcntl(fd_, F_GETFL, 0);
        fcntl(fd_, F_SETFL, flags | O_NONBLOCK);
#endif
        if (::connect(fd_, ai->ai_addr, static_cast<int>(ai->ai_addrlen)) != 0) {
#ifdef _WIN32
            const int err = WSAGetLastError();
            if (err != WSAEWOULDBLOCK && err != WSAEINPROGRESS) { close(); continue; }
#else
            if (errno != EINPROGRESS) { close(); continue; }
#endif
        }
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(fd_, &wfds);
        timeval tv{10, 0};
        const int s = ::select(static_cast<int>(fd_) + 1, nullptr, &wfds, nullptr, &tv);
        if (s <= 0) { close(); continue; }
        int soerr = 0;
        socklen_t slen = sizeof(soerr);
        getsockopt(fd_, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soerr), &slen);
        if (soerr != 0) { close(); continue; }
        break;
    }
    freeaddrinfo(res);
    if (fd_ == INVALID_SOCKET) return false;
#ifdef _WIN32
    u_long blocking = 0;
    ioctlsocket(fd_, FIONBIO, &blocking);
#else
    const int flags = fcntl(fd_, F_GETFL, 0);
    fcntl(fd_, F_SETFL, flags & ~O_NONBLOCK);
#endif

    unsigned char nonce[16];
    for (unsigned char& b : nonce) b = static_cast<unsigned char>(ws_rand64(rng_) & 0xFF);
    std::string key;
    b64_encode(nonce, sizeof(nonce), key);
    const std::string req =
        "GET " + u.path + " HTTP/1.1\r\n"
        "Host: " + u.host + ":" + u.port + "\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: " + key + "\r\n"
        "Sec-WebSocket-Version: 13\r\n"
        "\r\n";
    if (!write_all(req.data(), req.size())) { close(); return false; }

    std::string response;
    char c;
    while (response.size() < 65536) {
        if (!read_exact(&c, 1)) { close(); return false; }
        response += c;
        if (response.size() >= 4 && response.compare(response.size() - 4, 4, "\r\n\r\n") == 0) break;
    }
    if (response.find(" 101 ") == std::string::npos) { close(); return false; }
    return true;
}

inline bool WsClient::send_text(const std::string& text) {
    if (fd_ == INVALID_SOCKET) return false;
    unsigned char hdr[14];
    std::size_t hlen = 2;
    const std::size_t len = text.size();
    hdr[0] = 0x81;  // FIN + text
    if (len < 126) {
        hdr[1] = 0x80 | static_cast<unsigned char>(len);
    } else if (len < 65536) {
        hdr[1] = 0x80 | 126;
        hdr[2] = static_cast<unsigned char>(len >> 8);
        hdr[3] = static_cast<unsigned char>(len & 0xFF);
        hlen = 4;
    } else {
        hdr[1] = 0x80 | 127;
        const std::uint64_t n = len;
        for (int i = 0; i < 8; ++i) hdr[2 + i] = static_cast<unsigned char>(n >> (56 - 8 * i));
        hlen = 10;
    }
    unsigned char mask[4];
    for (unsigned char& b : mask) b = static_cast<unsigned char>(ws_rand64(rng_) & 0xFF);
    for (int i = 0; i < 4; ++i) hdr[hlen + i] = mask[i];
    hlen += 4;

    std::vector<unsigned char> frame(hlen + len);
    std::memcpy(frame.data(), hdr, hlen);
    for (std::size_t i = 0; i < len; ++i)
        frame[hlen + i] = static_cast<unsigned char>(text[i]) ^ mask[i % 4];
    return write_all(reinterpret_cast<const char*>(frame.data()), frame.size());
}

inline bool WsClient::recv_text(std::string& out, int timeout_ms) {
    out.clear();
    if (fd_ == INVALID_SOCKET) return false;
    const auto deadline = std::chrono::steady_clock::now()
                        + (timeout_ms > 0 ? std::chrono::milliseconds(timeout_ms)
                                          : std::chrono::hours(1));
    bool in_message = false;
    while (true) {
        if (timeout_ms > 0 && std::chrono::steady_clock::now() >= deadline) return false;
        long rem = -1;
        timeval tv{};
        if (timeout_ms > 0) {
            rem = static_cast<long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                        deadline - std::chrono::steady_clock::now())
                                        .count());
            if (rem <= 0) return false;
            tv.tv_sec = rem / 1000;
            tv.tv_usec = (rem % 1000) * 1000;
        }
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(fd_, &rfds);
        const int s = ::select(static_cast<int>(fd_) + 1, &rfds, nullptr, nullptr,
                               timeout_ms > 0 ? &tv : nullptr);
        if (s <= 0) return false;

        bool fin = false;
        int opcode = 0;
        std::string payload;
        if (!read_frame(fin, opcode, payload)) return false;
        if (opcode == 0x8) { close(); return false; }                       // close
        if (opcode == 0x9) { send_pong(payload); continue; }                // ping
        if (opcode == 0xA) continue;                                        // pong
        if (opcode == 0x1) { in_message = true; out = std::move(payload); }
        else if (opcode == 0x0 && in_message) out += payload;               // continuation
        else return false;                                                   // binary/unknown
        if (fin) return in_message;
    }
}

inline bool WsClient::read_frame(bool& fin, int& opcode, std::string& payload) {
    unsigned char h[2];
    if (!read_exact(reinterpret_cast<char*>(h), 2)) return false;
    fin = (h[0] & 0x80) != 0;
    opcode = h[0] & 0x0F;
    const bool masked = (h[1] & 0x80) != 0;
    std::uint64_t len = h[1] & 0x7F;
    if (len == 126) {
        unsigned char e[2];
        if (!read_exact(reinterpret_cast<char*>(e), 2)) return false;
        len = (static_cast<std::uint64_t>(e[0]) << 8) | e[1];
    } else if (len == 127) {
        unsigned char e[8];
        if (!read_exact(reinterpret_cast<char*>(e), 8)) return false;
        len = 0;
        for (int i = 0; i < 8; ++i) len = (len << 8) | e[i];
    }
    if (len > (1u << 20)) return false;  // 1 MiB cap, mirroring wsproto.py
    unsigned char mask[4];
    if (masked && !read_exact(reinterpret_cast<char*>(mask), 4)) return false;
    payload.assign(static_cast<std::size_t>(len), '\0');
    if (len && !read_exact(&payload[0], static_cast<std::size_t>(len))) return false;
    if (masked)
        for (std::size_t i = 0; i < static_cast<std::size_t>(len); ++i)
            payload[i] = static_cast<char>(static_cast<unsigned char>(payload[i]) ^ mask[i % 4]);
    return true;
}

inline bool WsClient::send_pong(const std::string& payload) {
    if (fd_ == INVALID_SOCKET) return false;
    unsigned char hdr[10];
    std::size_t hlen = 2;
    const std::size_t len = payload.size();
    hdr[0] = 0x8A;  // FIN + pong (server side sends unmasked)
    if (len < 126) {
        hdr[1] = static_cast<unsigned char>(len);
    } else if (len < 65536) {
        hdr[1] = 126;
        hdr[2] = static_cast<unsigned char>(len >> 8);
        hdr[3] = static_cast<unsigned char>(len & 0xFF);
        hlen = 4;
    } else {
        hdr[1] = 127;
        const std::uint64_t n = len;
        for (int i = 0; i < 8; ++i) hdr[2 + i] = static_cast<unsigned char>(n >> (56 - 8 * i));
        hlen = 10;
    }
    std::vector<unsigned char> frame(hlen + len);
    std::memcpy(frame.data(), hdr, hlen);
    if (len) std::memcpy(frame.data() + hlen, payload.data(), len);
    return write_all(reinterpret_cast<const char*>(frame.data()), frame.size());
}

inline bool WsClient::read_exact(char* buf, std::size_t n) {
    std::size_t got = 0;
    while (got < n) {
        const int r = ::recv(fd_, buf + got, static_cast<int>(n - got), 0);
        if (r <= 0) return false;
        got += static_cast<std::size_t>(r);
    }
    return true;
}

inline bool WsClient::write_all(const char* buf, std::size_t n) {
    std::size_t sent = 0;
    while (sent < n) {
        const int r = ::send(fd_, buf + sent, static_cast<int>(n - sent), 0);
        if (r <= 0) return false;
        sent += static_cast<std::size_t>(r);
    }
    return true;
}

inline void WsClient::close() {
    if (fd_ != INVALID_SOCKET) {
        closesocket(fd_);
        fd_ = INVALID_SOCKET;
    }
}

}  // namespace conf
