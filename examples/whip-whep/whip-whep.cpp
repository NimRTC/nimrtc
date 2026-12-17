/**
 * @file examples/whip-whep/whip-whep.cpp
 * @brief A WHIP / WHEP signalling client.
 *
 * WHIP (WebRTC-HTTP ingestion protocol, RFC 9725) and WHEP (the egress
 * twin) are the standard way to get a WebRTC media stream into or out of a
 * media server with plain HTTP: POST an SDP offer with
 * `Content-Type: application/sdp`, get the answer back in the 201
 * response body, keep the `Location` URL for trickle ICE (PATCH) and for
 * teardown (DELETE).
 *
 * ## What this program is
 *
 * It is the *signalling* half: it reads an SDP offer, performs the HTTP
 * exchange, and prints the answer.  The SDP itself comes from whatever
 * produced it -- `demo-p2p` in offer mode prints one, or a file saved from
 * a real session:
 *
 * @code
 *   demo-p2p > offer.sdp
 *   whip-whep --mode whip --url http://127.0.0.1:8080/whip --sdp-in offer.sdp
 * @endcode
 *
 * ## What this program is NOT
 *
 * It is **not an SFU**: it does not forward, mix or route any media.  The
 * media server on the other end of the URL does that.  The SFU question
 * was decided NO for NimRTC (`docs/plan/v1.0-plan.md` 7) -- this example
 * only talks the signalling protocol.
 *
 * ## Transport
 *
 * The HTTP client speaks plain HTTP over TCP.  A real media server is
 * usually behind TLS, so point `--url` at an `http://` endpoint -- a local
 * media server, or a TLS-terminating port-forward in front of the remote
 * one.  The example deliberately does not carry a TLS stack: it is the
 * signalling shape that is being demonstrated, not an HTTP library.
 *
 * ## Usage
 *
 * @code
 *   whip-whep --help
 *   whip-whep --mode whip --url <endpoint> [--sdp-in <file>] [--sdp-out <file>]
 *             [--bearer <token>] [--timeout <ms>] [--delete]
 * @endcode
 *
 * With no `--sdp-in` the offer is read from stdin.
 */

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
    #include <winsock2.h>
    #include <ws2tcpip.h>
    using socket_t = SOCKET;
    #define NIMRTC_INVALID_SOCKET INVALID_SOCKET
#else
    #include <arpa/inet.h>
    #include <netdb.h>
    #include <netinet/in.h>
    #include <sys/socket.h>
    #include <sys/time.h>
    #include <unistd.h>
    using socket_t = int;
    #define NIMRTC_INVALID_SOCKET (-1)
    // A function, not `#define closesocket close`: a macro expands to a
    // bare `close(...)`, and inside TcpSocket that name resolves to the
    // member `close()` first -- which takes no arguments -- so every
    // call site fails to compile on POSIX while Windows, where
    // `closesocket` is a real function, is fine.
    inline int closesocket(socket_t s) { return ::close(s); }
#endif

namespace {

// ---------------------------------------------------------------------------
// Usage
// ---------------------------------------------------------------------------

void print_usage(const char* prog) {
    std::fprintf(stderr,
        "Usage:\n"
        "  %s --mode whip|whep --url <endpoint> [options]\n"
        "  %s --help\n"
        "\n"
        "  --mode whip|whep   WHIP (ingest) or WHEP (egress) signalling\n"
        "  --url <endpoint>   The HTTP endpoint, e.g. http://127.0.0.1:8080/whip\n"
        "  --sdp-in <file>    The SDP offer to send (default: read stdin)\n"
        "  --sdp-out <file>   Write the answer SDP here (default: print stdout)\n"
        "  --bearer <token>   Send 'Authorization: Bearer <token>'\n"
        "  --timeout <ms>     Socket timeout (default: 10000)\n"
        "  --delete           DELETE the resource after the exchange\n"
        "  --help             This text\n"
        "\n"
        "This is a signalling example, not an SFU: it forwards no media.\n",
        prog, prog);
}

// ---------------------------------------------------------------------------
// URL
// ---------------------------------------------------------------------------

struct Url {
    std::string scheme;  // "http"
    std::string host;
    std::uint16_t port = 80;
    std::string path;    // "/whip"
};

/** Parse `http://host[:port][/path]`.  `https` is reported, not silently
 *  downgraded: the example has no TLS stack. */
bool parse_url(std::string_view text, Url* out, std::string* error) {
    const auto scheme_end = text.find("://");
    if (scheme_end == std::string_view::npos) {
        *error = "url has no scheme (expected http://host[:port]/path)";
        return false;
    }
    out->scheme = std::string(text.substr(0, scheme_end));
    if (out->scheme != "http") {
        *error = "only http:// is supported by this example (it carries no "
                 "TLS stack); point it at a local endpoint or a "
                 "TLS-terminating forward -- got '" + out->scheme + "://'";
        return false;
    }
    std::string_view rest = text.substr(scheme_end + 3);
    const auto path_at = rest.find('/');
    const std::string_view authority = rest.substr(0, path_at);
    out->path = path_at == std::string_view::npos
        ? "/" : std::string(rest.substr(path_at));

    const auto colon = authority.rfind(':');
    if (colon != std::string_view::npos) {
        out->host = std::string(authority.substr(0, colon));
        out->port = static_cast<std::uint16_t>(
            std::atoi(std::string(authority.substr(colon + 1)).c_str()));
    } else {
        out->host = std::string(authority);
        out->port = 80;
    }
    if (out->host.empty()) {
        *error = "url has no host";
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// A minimal TCP socket
// ---------------------------------------------------------------------------

/** RAII socket that connects and speaks raw bytes. */
class TcpSocket {
public:
    TcpSocket() = default;
    ~TcpSocket() { close(); }

    TcpSocket(const TcpSocket&) = delete;
    TcpSocket& operator=(const TcpSocket&) = delete;

    bool connect_to(const std::string& host, std::uint16_t port,
                    int timeout_ms, std::string* error) {
        addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* result = nullptr;
        const std::string port_str = std::to_string(port);
        const int rc = getaddrinfo(host.c_str(), port_str.c_str(), &hints, &result);
        if (rc != 0 || result == nullptr) {
            *error = "cannot resolve '" + host + "'";
            return false;
        }
        bool ok = false;
        for (addrinfo* ai = result; ai != nullptr && !ok; ai = ai->ai_next) {
            const socket_t s = ::socket(ai->ai_family, ai->ai_socktype,
                                        ai->ai_protocol);
            if (s == NIMRTC_INVALID_SOCKET) {
                continue;
            }
            if (::connect(s, ai->ai_addr,
                          static_cast<int>(ai->ai_addrlen)) == 0) {
                sock_ = s;
                ok = true;
            } else {
                closesocket(s);
            }
        }
        freeaddrinfo(result);
        if (!ok) {
            *error = "cannot connect to " + host + ":" + port_str;
            return false;
        }
        set_timeout(timeout_ms);
        return true;
    }

    bool send_all(std::string_view data, std::string* error) {
        std::size_t sent = 0;
        while (sent < data.size()) {
            const int n = ::send(sock_, data.data() + sent,
                                 static_cast<int>(data.size() - sent), 0);
            if (n <= 0) {
                *error = "send failed";
                return false;
            }
            sent += static_cast<std::size_t>(n);
        }
        return true;
    }

    /** Receive some bytes.  Returns >0 bytes, 0 at end of stream, <0 on
     *  error or timeout. */
    int recv_some(char* buf, int capacity) {
        return ::recv(sock_, buf, capacity, 0);
    }

    void close() {
        if (sock_ != NIMRTC_INVALID_SOCKET) {
            closesocket(sock_);
            sock_ = NIMRTC_INVALID_SOCKET;
        }
    }

private:
    void set_timeout(int timeout_ms) {
#ifdef _WIN32
        DWORD tv = static_cast<DWORD>(timeout_ms);
        setsockopt(sock_, SOL_SOCKET, SO_RCVTIMEO,
                   reinterpret_cast<const char*>(&tv), sizeof(tv));
        setsockopt(sock_, SOL_SOCKET, SO_SNDTIMEO,
                   reinterpret_cast<const char*>(&tv), sizeof(tv));
#else
        timeval tv{};
        tv.tv_sec = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;
        setsockopt(sock_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(sock_, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
    }

    socket_t sock_ = NIMRTC_INVALID_SOCKET;
};

// ---------------------------------------------------------------------------
// A minimal HTTP/1.1 client
// ---------------------------------------------------------------------------

struct HttpResponse {
    int status = 0;
    std::map<std::string, std::string> headers;  // lower-cased keys
    std::string body;
};

/** Lower-case a header name so lookups are case-insensitive (HTTP field
 *  names are). */
std::string lower(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

/** Trim leading/trailing spaces and tabs. */
std::string trim(std::string_view s) {
    std::size_t b = 0;
    std::size_t e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t')) ++b;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t')) --e;
    return std::string(s.substr(b, e - b));
}

/** Decode a `Transfer-Encoding: chunked` body. */
std::string decode_chunked(std::string_view raw) {
    std::string out;
    std::size_t at = 0;
    while (at < raw.size()) {
        const auto line_end = raw.find("\r\n", at);
        if (line_end == std::string_view::npos) {
            break;
        }
        const std::string size_line = trim(raw.substr(at, line_end - at));
        std::size_t size = 0;
        std::istringstream(size_line) >> std::hex >> size;
        at = line_end + 2;
        if (size == 0) {
            break;
        }
        if (at + size > raw.size()) {
            out.append(raw.substr(at));
            break;
        }
        out.append(raw.substr(at, size));
        at += size + 2;  // skip the chunk's trailing CRLF
    }
    return out;
}

/** Perform one HTTP request.  @p method is "POST" / "PATCH" / "DELETE". */
bool http_request(const Url& url, std::string_view method,
                  std::string_view content_type, std::string_view body,
                  const std::map<std::string, std::string>& extra_headers,
                  int timeout_ms, HttpResponse* response, std::string* error) {
    TcpSocket sock;
    if (!sock.connect_to(url.host, url.port, timeout_ms, error)) {
        return false;
    }

    std::ostringstream req;
    req << method << " " << url.path << " HTTP/1.1\r\n";
    req << "Host: " << url.host << ":" << url.port << "\r\n";
    req << "User-Agent: nimrtc-whip-whep/1.0\r\n";
    req << "Accept: application/sdp\r\n";
    req << "Connection: close\r\n";
    if (!body.empty()) {
        req << "Content-Type: " << content_type << "\r\n";
        req << "Content-Length: " << body.size() << "\r\n";
    }
    for (const auto& [name, value] : extra_headers) {
        req << name << ": " << value << "\r\n";
    }
    req << "\r\n";
    req << body;

    if (!sock.send_all(req.str(), error)) {
        return false;
    }

    // Read the header first, then exactly the body the framing announces.
    std::string buffer;
    char chunk[8192];
    std::size_t header_end = std::string::npos;
    while (header_end == std::string::npos) {
        const int n = sock.recv_some(chunk, sizeof(chunk));
        if (n <= 0) {
            *error = "connection closed before the response header";
            return false;
        }
        buffer.append(chunk, static_cast<std::size_t>(n));
        header_end = buffer.find("\r\n\r\n");
    }

    const std::string_view head(buffer.data(), header_end);
    const auto first_line_end = head.find("\r\n");
    const std::string_view status_line = head.substr(0, first_line_end);
    {
        // "HTTP/1.1 201 Created"
        const auto first_space = status_line.find(' ');
        if (first_space == std::string_view::npos) {
            *error = "malformed status line";
            return false;
        }
        response->status = std::atoi(std::string(
            status_line.substr(first_space + 1)).c_str());
    }
    std::size_t at = first_line_end == std::string_view::npos
        ? head.size() : first_line_end + 2;
    while (at < head.size()) {
        const auto line_end = head.find("\r\n", at);
        const std::string_view line = head.substr(
            at, line_end == std::string_view::npos ? std::string_view::npos
                                                  : line_end - at);
        const auto colon = line.find(':');
        if (colon != std::string_view::npos) {
            response->headers[lower(line.substr(0, colon))] =
                trim(line.substr(colon + 1));
        }
        if (line_end == std::string_view::npos) {
            break;
        }
        at = line_end + 2;
    }

    std::string body_raw(buffer.substr(header_end + 4));
    const auto cl = response->headers.find("content-length");
    if (cl != response->headers.end()) {
        const std::size_t want = static_cast<std::size_t>(
            std::strtoull(cl->second.c_str(), nullptr, 10));
        while (body_raw.size() < want) {
            const int n = sock.recv_some(chunk, sizeof(chunk));
            if (n <= 0) {
                break;
            }
            body_raw.append(chunk, static_cast<std::size_t>(n));
        }
        // Parenthesised: winsock2.h pulls in windows.h, whose `min`
        // macro would otherwise eat the template call.
        body_raw.resize((std::min)(body_raw.size(), want));
    } else {
        // No length: the body runs to the end of the stream
        // (we asked for `Connection: close`).
        for (;;) {
            const int n = sock.recv_some(chunk, sizeof(chunk));
            if (n <= 0) {
                break;
            }
            body_raw.append(chunk, static_cast<std::size_t>(n));
        }
    }

    const auto te = response->headers.find("transfer-encoding");
    if (te != response->headers.end()
        && lower(te->second).find("chunked") != std::string::npos) {
        response->body = decode_chunked(body_raw);
    } else {
        response->body = std::move(body_raw);
    }
    return true;
}

// ---------------------------------------------------------------------------
// SDP sanity
// ---------------------------------------------------------------------------

/** True when @p sdp has the shape of an SDP session description: the
 *  version line first, and the mandatory `o=`, `s=`, `t=` lines.  Not a full
 *  parser -- just enough to refuse to POST a file that is clearly not SDP.
 */
bool looks_like_sdp(std::string_view sdp) {
    // The version line, up to the line terminator (CRLF or LF).
    auto first_line = [](std::string_view text) {
        const auto end = text.find_first_of("\r\n");
        return end == std::string_view::npos ? text : text.substr(0, end);
    };
    if (first_line(sdp) != "v=0") {
        return false;
    }
    const bool has_origin = sdp.find("\no=") != std::string_view::npos;
    const bool has_name = sdp.find("\ns=") != std::string_view::npos;
    const bool has_time = sdp.find("\nt=") != std::string_view::npos;
    return has_origin && has_name && has_time;
}

// ---------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------

std::string slurp_file(const std::string& path, bool* ok) {
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        *ok = false;
        return {};
    }
    std::ostringstream oss;
    oss << file.rdbuf();
    *ok = true;
    return oss.str();
}

std::string slurp_stdin() {
    std::ostringstream oss;
    oss << std::cin.rdbuf();
    return oss.str();
}

}  // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    // Winsock has to be initialised before any socket call and torn down
    // on every exit path, so the guard does both.
    struct WsaGuard {
        WsaGuard() : ok(WSAStartup(MAKEWORD(2, 2), &wsa) == 0) {}
        ~WsaGuard() { if (ok) WSACleanup(); }
        WSADATA wsa{};
        bool ok;
    } wsa_guard;
    if (!wsa_guard.ok) {
        std::fprintf(stderr, "whip-whep: WSAStartup failed\n");
        return 70;
    }
#endif
    std::string mode;
    std::string url_text;
    std::string sdp_in;
    std::string sdp_out;
    std::string bearer;
    int timeout_ms = 10000;
    bool do_delete = false;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        auto next = [&](std::string* dst) {
            if (i + 1 < argc) {
                *dst = argv[++i];
                return true;
            }
            std::fprintf(stderr, "whip-whep: %s needs a value\n", argv[i]);
            return false;
        };
        if (arg == "--help" || arg == "-h") {
            print_usage(argv[0]);
            return 0;
        } else if (arg == "--mode") {
            if (!next(&mode)) return 64;
        } else if (arg == "--url") {
            if (!next(&url_text)) return 64;
        } else if (arg == "--sdp-in") {
            if (!next(&sdp_in)) return 64;
        } else if (arg == "--sdp-out") {
            if (!next(&sdp_out)) return 64;
        } else if (arg == "--bearer") {
            if (!next(&bearer)) return 64;
        } else if (arg == "--timeout") {
            std::string v;
            if (!next(&v)) return 64;
            timeout_ms = std::atoi(v.c_str());
        } else if (arg == "--delete") {
            do_delete = true;
        } else {
            std::fprintf(stderr, "whip-whep: unknown argument '%.*s'\n",
                         static_cast<int>(arg.size()), arg.data());
            print_usage(argv[0]);
            return 64;
        }
    }

    if (mode != "whip" && mode != "whep") {
        std::fprintf(stderr, "whip-whep: --mode must be whip or whep\n");
        print_usage(argv[0]);
        return 64;
    }
    if (url_text.empty()) {
        std::fprintf(stderr, "whip-whep: --url is required\n");
        print_usage(argv[0]);
        return 64;
    }

    Url url;
    std::string error;
    if (!parse_url(url_text, &url, &error)) {
        std::fprintf(stderr, "whip-whep: %s\n", error.c_str());
        return 64;
    }

    // ---- the offer ---------------------------------------------------------
    bool ok = false;
    std::string offer = sdp_in.empty() ? slurp_stdin() : slurp_file(sdp_in, &ok);
    if (!sdp_in.empty() && !ok) {
        std::fprintf(stderr, "whip-whep: cannot read '%s'\n", sdp_in.c_str());
        return 66;
    }
    if (!looks_like_sdp(offer)) {
        std::fprintf(stderr,
                     "whip-whep: the input is not an SDP session description "
                     "(no v=0 / o= / s= / t= lines)\n");
        return 65;
    }

    std::map<std::string, std::string> headers;
    if (!bearer.empty()) {
        headers["Authorization"] = "Bearer " + bearer;
    }

    std::fprintf(stderr, "[whip-whep] %s -> http://%s:%u%s (%zu-byte offer)\n",
                 mode.c_str(), url.host.c_str(),
                 static_cast<unsigned>(url.port), url.path.c_str(),
                 offer.size());

    // ---- the exchange ------------------------------------------------------
    HttpResponse response;
    if (!http_request(url, "POST", "application/sdp", offer, headers,
                      timeout_ms, &response, &error)) {
        std::fprintf(stderr, "whip-whep: %s\n", error.c_str());
        return 69;
    }

    if (response.status < 200 || response.status >= 300) {
        std::fprintf(stderr, "whip-whep: the endpoint answered %d\n%s\n",
                     response.status, response.body.c_str());
        return 70;
    }

    // The answer is the response body; the Location header names the
    // session resource (for trickle ICE and teardown).
    const auto location = response.headers.find("location");
    if (location != response.headers.end()) {
        std::fprintf(stderr, "[whip-whep] resource: %s\n",
                     location->second.c_str());
    } else {
        std::fprintf(stderr,
                     "[whip-whep] note: no Location header -- the endpoint "
                     "does not expose a session resource\n");
    }

    if (!looks_like_sdp(response.body)) {
        std::fprintf(stderr,
                     "whip-whep: the answer body is not an SDP session "
                     "description\n%s\n",
                     response.body.c_str());
        return 71;
    }

    if (!sdp_out.empty()) {
        std::ofstream out(sdp_out, std::ios::binary);
        if (!out.is_open()) {
            std::fprintf(stderr, "whip-whep: cannot write '%s'\n",
                         sdp_out.c_str());
            return 66;
        }
        out << response.body;
    } else {
        std::fwrite(response.body.data(), 1, response.body.size(), stdout);
        std::fputc('\n', stdout);
        std::fflush(stdout);
    }

    // ---- teardown ----------------------------------------------------------
    if (do_delete && location != response.headers.end()) {
        Url resource = url;
        std::string resource_error;
        // The Location may be absolute or a path; handle both.
        if (location->second.rfind("http://", 0) == 0) {
            if (!parse_url(location->second, &resource, &resource_error)) {
                std::fprintf(stderr, "whip-whep: %s\n", resource_error.c_str());
                return 0;
            }
        } else {
            resource.path = location->second;
        }
        HttpResponse del;
        if (http_request(resource, "DELETE", "", "", headers, timeout_ms,
                         &del, &error)) {
            std::fprintf(stderr, "[whip-whep] DELETE %s -> %d\n",
                         resource.path.c_str(), del.status);
        } else {
            std::fprintf(stderr, "[whip-whep] DELETE failed: %s\n",
                         error.c_str());
        }
    }
    return 0;
}
