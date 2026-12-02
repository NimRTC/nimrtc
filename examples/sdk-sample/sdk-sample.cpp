// sdk-sample.cpp -- the ≤200-line SDK sample: one audio+video+control call
// between two processes, with everything but signalling left to the engine.
//
// Usage: sdk-sample --role caller|callee [--turn-host H --turn-port P
//                                          --turn-user U --turn-pass K]
// The host writes only the four hooks the slice names (call-state, control,
// ICE-recovery, TURN credentials) plus the stdin/stdout signalling client.
// Device, codec, BWE, RTX, recovery and render all live in the engine.  Each
// process runs 10 s, then prints one `summary` line the acceptance test
// asserts on; exit 0 means the control exchange completed.

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <nimrtc/engine/engine.hpp>
#include "sdk_signalling.hpp"

namespace {

struct Turn {
    const char* host = nullptr;
    std::uint16_t port = 3478;
    std::string user;
    std::string pass;
    std::string ca_file;              // --turn-ca (PEM trust anchor)
    bool no_verify = false;           // --turn-no-verify (test relay only)
};

// N7 provider: pulled at open() and after every N3 restart.  The relay is
// TLS-only, so the transport names Tls.
//
// The trust seam (ADR-037) travels with the credentials: the relay's
// certificate is verified against `turn_tls_ca_file` unless the host
// explicitly turns verification off.  A self-signed test relay therefore
// needs either `--turn-ca <pem>` or `--turn-no-verify`; without either the
// handshake fails and no relay candidate is ever produced.
bool provide_turn(void* ctx, nimrtc::engine::TurnCredentials* out) noexcept {
    auto* t = static_cast<Turn*>(ctx);
    if (!t->host || !*t->host) return false;
    out->host = t->host;
    out->port = t->port;
    out->username = t->user;
    out->password = t->pass;
    out->transport = nimrtc::plugins::TurnTransport::Tls;
    out->turn_tls_verify_peer = !t->no_verify;
    out->turn_tls_ca_file = t->ca_file;
    return true;
}

struct App {
    nimrtc::engine::NimRTCEngine* engine;
    nimrtc::plugins::IICETransport* ice;
    bool callee, ping_done = false;
    std::uint64_t control_rx = 0, audio_tx = 0, video_tx = 0;
    double phase = 0.0;
    std::int64_t next_audio_ns = 0, next_video_ns = 0;
    int rc = 1;
};

// ICE lines for set_remote_ice(): the answerer must install these before
// open() starts gathering, or both agents gather as CONTROLLING.
std::string ice_block_of(const std::string& sdp) {
    std::string out;
    std::istringstream iss{sdp};
    for (std::string line; std::getline(iss, line);)
        if (line.rfind("a=ice-", 0) == 0 || line.rfind("a=candidate:", 0) == 0)
            out += line + "\n";
    return out;
}

bool open_ice(nimrtc::engine::NimRTCEngine& e, App& a, const std::string& b) {
    if (!b.empty() && !e.set_remote_ice(b)) return false;
    if (e.pre_open() != 0 || e.open() != 0) return false;
    a.ice = e.get_ice_transport();
    return a.ice != nullptr;
}

// Drives tick(), the audio sine and the video source until 10 s elapses,
// then prints the summary the acceptance test asserts on.
void tick_loop(App& a, int sec) {
    using namespace std::chrono;
    const auto end = steady_clock::now() + seconds(sec);
    std::vector<float> pcm(960);                     // 20 ms @ 48 kHz
    while (steady_clock::now() < end) {
        a.engine->tick();
        const std::string st = a.engine->ice_state_string();
        if (st == "connected" || st == "completed") {
            // The callee opens the control exchange: it sends "ping" once
            // the transport is up, and the caller answers with "pong".
            if (a.callee && !a.ping_done) {
                a.engine->send_control_message({reinterpret_cast<const std::uint8_t*>("ping"), 4});
                a.ping_done = true;
            }
            const auto now_ns = steady_clock::now().time_since_epoch().count();
            if (now_ns >= a.next_audio_ns) {
                for (float& s : pcm) { s = 0.2f * static_cast<float>(std::sin(a.phase)); a.phase += 0.0575955f; }
                a.engine->send_audio(pcm.data(), pcm.size());
                ++a.audio_tx;
                a.next_audio_ns = now_ns + 20'000'000;
            }
            if (now_ns >= a.next_video_ns) {
                if (auto* src = a.engine->video_source()) { src->produce_one(); ++a.video_tx; }
                a.next_video_ns = now_ns + 66'666'667;  // ~15 fps
            }
        }
        std::this_thread::sleep_for(milliseconds(10));
    }
    a.rc = (a.control_rx > 0 && a.audio_tx > 0 && a.video_tx > 0) ? 0 : 1;
    const auto st = a.engine->stats();
    // `relayed=1` says the **selected** ICE pair goes through the TURN
    // relay -- without it the summary cannot tell "the call went through
    // the TLS-only relay" from "the two processes talked over the
    // loopback host candidates", and the second is NOT what N6 claims.
    std::fprintf(stderr, "[sdk-sample] summary au_tx=%llu au_rx=%llu v_tx=%llu "
                 "v_rx=%llu c_rx=%llu relayed=%d rc=%d\n",
                 (unsigned long long)a.audio_tx, (unsigned long long)st.audio_frames_received,
                 (unsigned long long)a.video_tx, (unsigned long long)st.video_frames_received,
                 (unsigned long long)a.control_rx, st.transport.relayed ? 1 : 0, a.rc);
}

}  // namespace

int main(int argc, char** argv) {
    Turn turn;
    bool callee = false;
    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        if (i + 1 < argc && std::strncmp(a, "--turn-", 7) == 0) {
            if (std::strcmp(a + 7, "host") == 0) turn.host = argv[++i];
            else if (std::strcmp(a + 7, "port") == 0) turn.port = static_cast<std::uint16_t>(std::atoi(argv[++i]));
            else if (std::strcmp(a + 7, "user") == 0) turn.user = argv[++i];
            else if (std::strcmp(a + 7, "pass") == 0) turn.pass = argv[++i];
            else if (std::strcmp(a + 7, "ca") == 0) turn.ca_file = argv[++i];
        } else if (std::strcmp(a, "--turn-no-verify") == 0) {
            turn.no_verify = true;
        } else if (std::strcmp(a, "--role") == 0 && i + 1 < argc) {
            callee = std::strcmp(argv[++i], "callee") == 0;
        }
    }

    nimrtc::engine::EngineConfig cfg;
    cfg.local_bind_address = "127.0.0.1";
    cfg.connectivity_profile = "auto";           // D6: engine owns connectivity
    cfg.ice_recovery_policy = "auto";            // N3: engine owns reconnection
    cfg.control_channel_name = "control-channel";
    cfg.turn_credentials = &provide_turn;        // N7
    cfg.turn_credentials_ctx = &turn;
    cfg.video_source_name = "memory";
    cfg.video_sink_name = "headless";
    cfg.video_codec_name = "h264";
    cfg.video_sender_tuning.ssrc = 0xCAFEBABEu;
    cfg.video_sender_tuning.payload_type = 102;
    cfg.video_receiver_tuning.ssrc = cfg.video_sender_tuning.ssrc;
    cfg.video_receiver_tuning.payload_type = cfg.video_sender_tuning.payload_type;

    nimrtc::engine::NimRTCEngine engine(cfg);
    App app{&engine, nullptr, callee};

    engine.set_on_call_state([](const nimrtc::engine::NimRTCEngine::CallStateReport& r) {
        std::fprintf(stderr, "[sdk-sample] state=%d %s\n", (int)r.state, r.failure_reason.c_str());
    });
    engine.set_on_ice_recovery([](const nimrtc::engine::NimRTCEngine::IceRecoveryReport& r) {
        std::fprintf(stderr, "[sdk-sample] recovery=%u %s\n", r.restart_count, r.reason.c_str());
    });
    engine.set_on_control_message([&](std::span<const std::uint8_t> m) {
        ++app.control_rx;
        if (std::string_view(reinterpret_cast<const char*>(m.data()), m.size()) == "ping" && !app.ping_done) {
            engine.send_control_message({reinterpret_cast<const std::uint8_t*>("pong"), 4});
            app.ping_done = true;
        }
    });

    if (!callee && !open_ice(engine, app, "")) {
        std::fprintf(stderr, "[sdk-sample] open failed\n");
        return 2;
    }
    if (auto* src = engine.video_source())
        src->set_callback([&](const nimrtc::plugins::VideoSourceFrame& f) { engine.send_video(f); });

    auto emit_gathered = [&] {
        if (!app.ice) return;
        app.ice->wait_for_gathering(3000);
        for (const auto& c : app.ice->gathered_local_candidates())
            sdk::emit(stdout, "candidate", "candidate", c);
    };
    if (!callee) {
        const std::string offer = engine.create_offer();
        if (offer.empty()) return 2;
        sdk::emit(stdout, "offer", "sdp", offer);
        emit_gathered();
    }

    // The signalling reader runs on its own thread.
    //
    // Why: the call has a *fixed* lifetime (10 s, the tick loop's budget),
    // and the process must exit when it is over.  If the reader owned the
    // main thread, the process would sit blocked in fgetc(stdin) waiting
    // for a line that never comes -- the tick loop would finish, print the
    // summary, and the process would still be alive, hanging the
    // acceptance test until its timeout.
    //
    // The reader therefore blocks on stdin while the *tick loop* is the
    // one that ends the process: after 10 s the ticker stops, the reader
    // is detached, and main returns.
    std::thread reader([&] {
        std::string line;
        while (sdk::read_line(stdin, line)) {
            std::string v;
            if (sdk::get_string(line, "candidate", v)) {
                if (v.rfind("a=", 0) != 0) v = "a=" + v;
                if (app.ice) app.ice->add_remote_candidate(v);
            } else if (sdk::get_string(line, "sdp", v)) {
                if (callee && !app.ice && !open_ice(engine, app, ice_block_of(v))) {
                    std::fprintf(stderr, "[sdk-sample] open failed\n");
                    break;
                }
                if (!callee) { engine.process_remote_sdp(v); continue; }
                const auto answer = engine.process_remote_sdp(v);
                if (!answer) break;
                sdk::emit(stdout, "answer", "sdp", *answer);
                emit_gathered();
            }
        }
    });
    reader.detach();

    // The call runs on the main thread: this is the process's lifetime.
    tick_loop(app, 10);
    engine.close();
    return app.rc;
}
