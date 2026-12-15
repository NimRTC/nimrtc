/**
 * @file wt_browser_client.cpp
 * @brief Browser WebTransport client smoke -- the wasm side of Case E.
 *
 * Runs the `nimrtc::web_transport_browser` backend inside a real browser
 * against a real WebTransport server (`demo-wtserver`, msquic):
 *
 *   1. create a WebTransportBrowserSession for a URL,
 *   2. poll `state()` until connected (or the budget runs out),
 *   3. send one datagram and wait for its echo,
 *   4. open one bidirectional stream, send a payload, read the echo,
 *   5. report each step on stdout as `WT-CLIENT ...` lines.
 *
 * The page shell reads those lines and the process exit code (0 = all
 * steps passed) and posts them back to the harness, the same contract
 * `shell.html` uses for the browser smoke.
 *
 * Arguments (from `arguments` in the shell page's query string, or
 * argv[1..] under node):
 *   argv[1] = WebTransport URL (default https://localhost:9443/webtransport)
 */

#include <nimrtc/web_transport/web_transport_wasm_session.hpp>
#include <nimrtc/web_transport/bidi_stream_iface.hpp>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace wt = nimrtc::web_transport;

namespace {

constexpr int kConnectTimeoutMs = 15'000;
constexpr int kEchoTimeoutMs = 8'000;

int g_failures = 0;

void report(const char* tag, bool ok, const std::string& detail) {
    std::printf("WT-CLIENT %s %s %s\n", ok ? "PASS" : "FAIL", tag, detail.c_str());
    std::fflush(stdout);
    if (!ok) ++g_failures;
}

void tick(wt::WebTransportBrowserSession& s) {
    s.pump();
#ifdef __EMSCRIPTEN__
    // Yield to the browser event loop: the JS bridge's promise callbacks
    // (transport.ready, the reader/writer tasks) only run while wasm is
    // not executing, so a blocking sleep would starve them forever.
    emscripten_sleep(10);
#else
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
#endif
}

} // namespace

int main(int argc, char** argv) {
    const std::string url =
        argc > 1 ? argv[1] : "https://localhost:9443/webtransport";

    wt::WebTransportConfig cfg;
    cfg.url = url;

    wt::WebTransportBrowserSessionFactory factory;
    auto base = factory.create(cfg);
    report("factory", base != nullptr,
           base ? std::string(factory.id()) : std::string("null"));

    auto* session = dynamic_cast<wt::WebTransportBrowserSession*>(base.get());
    if (session == nullptr) {
        report("session", false, "factory did not return a browser session");
        return 1;
    }

    // ---- 1. connect -------------------------------------------------------
    bool connected = false;
    for (int waited = 0; waited < kConnectTimeoutMs; waited += 10) {
        const auto st = session->state();
        if (st == wt::WebTransportState::kConnected) { connected = true; break; }
        if (st == wt::WebTransportState::kFailed ||
            st == wt::WebTransportState::kClosed) break;
        tick(*session);
    }
    report("connect", connected, url);
    if (!connected) return 1;

    // ---- 2. datagram round-trip ------------------------------------------
    const std::string dg = "NIMRTC-WT-CLIENT-DGRAM-01";
    std::vector<std::uint8_t> dg_echo;
    session->set_on_datagram(
        [&dg_echo](std::span<const std::uint8_t> b) {
            dg_echo.assign(b.begin(), b.end());
        });
    const auto sent = session->send_datagram(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(dg.data()), dg.size()));
    report("datagram-send", sent == static_cast<nimrtc::plugins::Status>(dg.size()),
           "status=" + std::to_string(sent));
    for (int waited = 0; waited < kEchoTimeoutMs && dg_echo.empty(); waited += 10) {
        tick(*session);
    }
    report("datagram-echo",
           std::string(dg_echo.begin(), dg_echo.end()) == dg,
           std::string(dg_echo.begin(), dg_echo.end()));

    // ---- 3. bidirectional stream round-trip -------------------------------
    const std::string st = "NIMRTC-WT-CLIENT-STREAM-01";
    std::vector<std::uint8_t> st_echo;
    auto* stream = session->open_bidi_stream();
    report("stream-open", stream != nullptr, "");
    if (stream != nullptr) {
        stream->set_on_data(
            [&st_echo](std::span<const std::uint8_t> b) {
                st_echo.insert(st_echo.end(), b.begin(), b.end());
            });
        const auto rc = stream->send(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(st.data()), st.size()));
        report("stream-send", rc == static_cast<nimrtc::plugins::Status>(st.size()),
               "status=" + std::to_string(rc));
        // Wait until the echo holds at least the payload, then a little
        // longer in case the server's framing arrives in more chunks.
        for (int waited = 0;
             waited < kEchoTimeoutMs && st_echo.size() < st.size(); waited += 10) {
            tick(*session);
        }
        for (int waited = 0; waited < 500; waited += 10) tick(*session);
        // Chrome's readable side of a WebTransport-initiated bidi stream
        // may hand back the stream framing itself (0x40 bidi, 0x41
        // WebTransport, then the session id varint) before the payload.
        // Strip that prefix so the comparison is about the payload.
        std::size_t off = 0;
        if (st_echo.size() >= 3 && st_echo[0] == 0x40 && st_echo[1] == 0x41) {
            off = 2;
            while (off < st_echo.size() && (st_echo[off] & 0x80)) ++off;  // varint
            if (off < st_echo.size()) ++off;
        }
        const std::string echoed(st_echo.begin() + static_cast<std::ptrdiff_t>(off),
                                 st_echo.end());
        std::string hex;
        char buf[4];
        for (auto byte : st_echo) {
            std::snprintf(buf, sizeof buf, "%02x ", static_cast<unsigned>(byte));
            hex += buf;
        }
        report("stream-echo", echoed == st,
               "len=" + std::to_string(st_echo.size()) + " hex=" + hex);
        stream->close();
    }

    session->close();
    std::printf("WT-CLIENT DONE failures=%d\n", g_failures);
    std::fflush(stdout);
    return g_failures == 0 ? 0 : 1;
}
