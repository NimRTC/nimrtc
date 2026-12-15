/**
 * @file examples/wasm-demo/engine-demo.cpp
 * @brief wasm-engine-demo -- the engine's public API on wasm32.
 *
 * The native examples (demo-p2p, loopback-p2p, ...) link modules that have
 * no wasm32 platform layer (WebTransport/msquic, the capture devices), so
 * they cannot be configured for Emscripten.  This example is the wasm
 * counterpart: it drives only the engine's public API, which is what a
 * wasm consumer actually sees.
 *
 * It runs two engines in one process and exercises:
 *
 *   1. construction + open/close (the lifecycle),
 *   2. SDP generation: A creates an offer, B answers it, A applies it,
 *   3. the stats snapshot and the ICE state strings,
 *   4. std::thread (the engine's internals) by ticking both engines.
 *
 * ICE never *connects* here: wasm runtimes expose no UDP datagram path
 * (Emscripten's sockets are WebSocket-backed TCP, in Node and in the
 * browser), so the example asserts the SDP plumbing and the lifecycle,
 * not a live media path.  The runtime smoke (tests/wasm) covers the
 * socket-free DTLS/SRTP path.
 *
 * Build (wasm preset, examples on):
 *   cmake --build build-wasm --target wasm-engine-demo
 * Run under Node:
 *   node build-wasm/examples/wasm-demo/wasm-engine-demo.js
 *
 * Exit code: 0 all checks passed, 1 otherwise.
 */
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

#include <nimrtc/engine/engine.hpp>

namespace {

int g_failures = 0;

void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++g_failures;
}

nimrtc::engine::EngineConfig loopback_config() {
    nimrtc::engine::EngineConfig cfg;
    cfg.local_bind_address = "127.0.0.1";
    cfg.pcm_sample_rate_hz = 48000;
    cfg.pcm_channels       = 1;
    return cfg;
}

} // namespace

int main() {
    std::printf("wasm-engine-demo: start (sizeof(void*)=%u)\n",
                static_cast<unsigned>(sizeof(void*)));

    nimrtc::engine::NimRTCEngine a(loopback_config());
    check(!a.is_open(), "engine A starts closed");
    check(a.open() == 0, "engine A opens");
    check(a.is_open(), "engine A reports open");

    const auto offer = a.create_offer();
    check(!offer.empty(), "engine A produces an SDP offer");
    if (offer.empty()) return 1;

    nimrtc::engine::NimRTCEngine b(loopback_config());
    check(b.open() == 0, "engine B opens");
    const auto answer = b.process_remote_sdp(offer);
    check(answer.has_value() && !answer->empty(), "engine B answers the offer");

    if (answer && !answer->empty()) {
        const auto applied = a.process_remote_sdp(*answer);
        check(applied.has_value(), "engine A applies the answer");
    }

    // Tick both engines for ~half a second: this exercises the internal
    // threads and the timer wheel on the wasm platform layer.
    for (int i = 0; i < 50; ++i) {
        a.tick();
        b.tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    const auto stats = a.stats();
    // ice=... is informational: without a UDP datagram path the ICE agent
    // never connects on wasm (Node or browser), which is expected here.
    std::printf("INFO A ice=%s (no UDP on wasm: expected) dtls=%d audio_rx_frames=%llu\n",
                a.ice_state_string(),
                a.dtls_connected() ? 1 : 0,
                static_cast<unsigned long long>(stats.audio_frames_received));

    a.close();
    b.close();
    check(!a.is_open(), "engine A closes cleanly");

    std::printf("wasm-engine-demo: %s (%d failure%s)\n",
                g_failures == 0 ? "OK" : "FAILED", g_failures,
                g_failures == 1 ? "" : "s");
    return g_failures == 0 ? 0 : 1;
}
