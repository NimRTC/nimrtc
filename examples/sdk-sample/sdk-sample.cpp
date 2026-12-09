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

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <nimrtc/engine/engine.hpp>
#include "sdk_signalling.hpp"

namespace {

struct Turn {
    const char* host = nullptr; std::uint16_t port = 3478;
    std::string user, pass, ca_file, sni;
    bool no_verify = false;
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
    out->host = t->host; out->port = t->port; out->username = t->user;
    out->password = t->pass; out->transport = nimrtc::plugins::TurnTransport::Tls;
    out->turn_tls_verify_peer = !t->no_verify; out->turn_tls_ca_file = t->ca_file; out->tls_server_name = t->sni;
    return true;
}

// The state the signalling reader, the engine's callbacks and the main
// thread all touch.  It is heap-allocated and shared, so it outlives every
// user: the reader thread may still be blocked on stdin when `main` returns,
// and the engine's callbacks fire while the engine is being torn down.
//
// `pending_sdp` is the peer's offer (callee) or answer (caller);
// `pending_candidates` are the trickled candidates.
struct Shared {
    std::mutex mu;
    std::string pending_sdp;
    std::vector<std::string> pending_candidates;
    std::atomic<std::uint64_t> control_rx{0};
    std::atomic<bool> ping_done{false};
};

struct App {
    nimrtc::engine::NimRTCEngine* engine;
    nimrtc::plugins::IICETransport* ice;
    std::shared_ptr<Shared> sh;
    bool callee;
    std::uint64_t audio_tx = 0, video_tx = 0;
    double phase = 0.0; std::int64_t next_audio_ns = 0, next_video_ns = 0;
    int rc = 1;
};

// ICE lines for set_remote_ice(): the answerer must install these before
// open() starts gathering, or both agents gather as CONTROLLING.
std::string ice_block_of(const std::string& sdp) {
    std::string out; std::istringstream iss{sdp};
    for (std::string l; std::getline(iss, l);)
        if (l.rfind("a=ice-", 0) == 0 || l.rfind("a=candidate:", 0) == 0) out += l + "\n";
    return out;
}

// Opens the engine and installs the video callback.
//
// The video source only exists **after** open() (it is one of the video
// plugins the open creates), so a callback registered before the open is
// silently dropped -- and the callee, whose open happens later, would
// never send video at all.
//
// The ICE block (@p b) carries the offerer's credentials; the answerer
// must install them before open() starts gathering, or both agents gather
// as CONTROLLING and ICE fails with a role conflict (RFC 8445 §6.1.2).
bool open_ice(nimrtc::engine::NimRTCEngine& e, App& a, const std::string& b) {
    if (!b.empty() && !e.set_remote_ice(b)) return false;
    if (e.pre_open() || e.open()) return false;
    if ((a.ice = e.get_ice_transport()) == nullptr) return false;
    auto* eng = &e;   // by value: the callback outlives this function
    if (auto* src = e.video_source()) src->set_callback([eng](const nimrtc::plugins::VideoSourceFrame& f) { eng->send_video(f); });
    return true;
}

// Emits the candidates the local ICE agent gathered.
void emit_gathered(App& a) {
    if (!a.ice) return;
    a.ice->wait_for_gathering(3000);
    for (const auto& c : a.ice->gathered_local_candidates()) sdk::emit(stdout, "candidate", "candidate", c);
}

// Drains the signalling queue and applies it to the engine.
//
// This is the **only** place the callee opens the engine and answers the
// offer, and it runs on the main thread -- the thread that owns the
// engine.  The reader thread only queues the lines; it never calls into
// the engine, so there is no concurrent access to the engine's state.
//
// The offer is handled **before** the trickled candidates: the callee's
// engine does not exist until the offer opens it, so a candidate applied
// first would have nowhere to go.
void drain_signalling(App& a) {
    std::vector<std::string> cands; std::string sdp;
    { std::lock_guard<std::mutex> lk(a.sh->mu); cands.swap(a.sh->pending_candidates); sdp.swap(a.sh->pending_sdp); }
    if (!sdp.empty()) {
        if (a.callee && !a.ice) {
            if (!open_ice(*a.engine, a, ice_block_of(sdp))) { std::fprintf(stderr, "[sdk-sample] open failed\n"); a.rc = 2; return; }
        }
        if (!a.callee) { a.engine->process_remote_sdp(sdp); }
        else {
            const auto answer = a.engine->process_remote_sdp(sdp);
            if (answer) { sdk::emit(stdout, "answer", "sdp", *answer); emit_gathered(a); }
        }
    }
    for (const auto& c : cands) if (a.ice) a.ice->add_remote_candidate(c);
}

// Drives tick(), the audio sine and the video source until 10 s elapses,
// then prints the summary the acceptance test asserts on.
void tick_loop(App& a, int sec) {
    using namespace std::chrono;
    const auto end = steady_clock::now() + seconds(sec);
    std::vector<float> pcm(960);                     // 20 ms @ 48 kHz
    while (steady_clock::now() < end) {
        drain_signalling(a);
        a.engine->tick();
        const std::string st = a.engine->ice_state_string();
        if (st == "connected" || st == "completed") {
            // The callee opens the control exchange: it sends "ping" once
            // the transport is up, and the caller answers with "pong".
            if (a.callee && !a.sh->ping_done) { a.engine->send_control_message({reinterpret_cast<const std::uint8_t*>("ping"), 4}); a.sh->ping_done = true; }
            const auto now_ns = steady_clock::now().time_since_epoch().count();
            if (now_ns >= a.next_audio_ns) {
                for (float& s : pcm) { s = 0.2f * static_cast<float>(std::sin(a.phase)); a.phase += 0.0575955f; }
                a.engine->send_audio(pcm.data(), pcm.size()); ++a.audio_tx;
                a.next_audio_ns = now_ns + 20'000'000;
            }
            if (now_ns >= a.next_video_ns) { if (auto* src = a.engine->video_source()) { src->produce_one(); ++a.video_tx; } a.next_video_ns = now_ns + 66'666'667; }
        }
        std::this_thread::sleep_for(milliseconds(10));
    }
    a.rc = (a.sh->control_rx > 0 && a.audio_tx > 0 && a.video_tx > 0) ? 0 : 1;
    const auto st = a.engine->stats();
    // `relayed=1` says the **selected** ICE pair goes through the TURN
    // relay -- without it the summary cannot tell "the call went through
    // the TLS-only relay" from "the two processes talked over the
    // loopback host candidates", and the second is NOT what N6 claims.
    std::fprintf(stderr, "[sdk-sample] summary au_tx=%llu au_rx=%llu v_tx=%llu v_rx=%llu c_rx=%llu relayed=%d rc=%d\n",
                 (unsigned long long)a.audio_tx, (unsigned long long)st.audio_frames_received,
                 (unsigned long long)a.video_tx, (unsigned long long)st.video_frames_received,
                 (unsigned long long)a.sh->control_rx.load(), st.transport.relayed ? 1 : 0, a.rc);
}

}  // namespace

int main(int argc, char** argv) {
    Turn turn; std::string bind_address = "127.0.0.1";
    bool callee = false;
    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        if (!std::strcmp(a, "--turn-no-verify")) turn.no_verify = true;
        else if (!std::strncmp(a, "--turn-", 7) && i + 1 < argc) {
            if (!std::strcmp(a + 7, "host")) turn.host = argv[++i];
            else if (!std::strcmp(a + 7, "port")) turn.port = (std::uint16_t)std::atoi(argv[++i]);
            else if (!std::strcmp(a + 7, "user")) turn.user = argv[++i];
            else if (!std::strcmp(a + 7, "pass")) turn.pass = argv[++i];
            else if (!std::strcmp(a + 7, "ca")) turn.ca_file = argv[++i];
            else if (!std::strcmp(a + 7, "sni")) turn.sni = argv[++i];
        } else if ((!std::strcmp(a, "--bind-address") || !std::strcmp(a, "--bind")) && i + 1 < argc) bind_address = argv[++i];
        else if (!std::strcmp(a, "--role") && i + 1 < argc) callee = !std::strcmp(argv[++i], "callee");
    }

    nimrtc::engine::EngineConfig cfg;
    cfg.local_bind_address = bind_address; cfg.connectivity_profile = "auto";
    cfg.ice_recovery_policy = "auto"; cfg.control_channel_name = "control-channel";
    cfg.turn_credentials = &provide_turn; cfg.turn_credentials_ctx = &turn;
    cfg.video_source_name = "memory"; cfg.video_sink_name = "headless"; cfg.video_codec_name = "h264";
    cfg.video_sender_tuning.ssrc = 0xCAFEBABEu; cfg.video_sender_tuning.payload_type = 102;
    cfg.video_receiver_tuning.ssrc = cfg.video_sender_tuning.ssrc; cfg.video_receiver_tuning.payload_type = 102;

    auto sh = std::make_shared<Shared>();
    nimrtc::engine::NimRTCEngine engine(cfg);
    App app{&engine, nullptr, sh, callee};

    engine.set_on_call_state([](const auto& r) { std::fprintf(stderr, "[sdk-sample] state=%d %s\n", (int)r.state, r.failure_reason.c_str()); });
    engine.set_on_ice_recovery([](const auto& r) { std::fprintf(stderr, "[sdk-sample] recovery=%u %s\n", r.restart_count, r.reason.c_str()); });
    engine.set_on_control_message([&engine, sh](auto m) {
        ++sh->control_rx;
        if (std::string_view((const char*)m.data(), m.size()) == "ping" && !sh->ping_done) { engine.send_control_message({(const std::uint8_t*)"pong", 4}); sh->ping_done = true; }
    });

    // The caller opens the engine here, on the main thread -- the same
    // thread that later drives tick().  The callee opens it in
    // drain_signalling(), also on the main thread, because its open can
    // only happen once the offer has arrived.
    if (!callee) {
        if (!open_ice(engine, app, "")) { std::fprintf(stderr, "[sdk-sample] open failed\n"); return 2; }
        const std::string offer = engine.create_offer();
        if (offer.empty()) return 2;
        sdk::emit(stdout, "offer", "sdp", offer);
        emit_gathered(app);
    }

    // The signalling reader runs on its own thread, but it must NOT touch
    // the engine.
    //
    // Why a thread at all: the call has a *fixed* lifetime (10 s, the tick
    // loop's budget), and the process must exit when it is over.  If the
    // reader owned the main thread, the process would sit blocked in
    // fgetc(stdin) waiting for a line that never comes -- the tick loop
    // would finish, print the summary, and the process would still be
    // alive, hanging the acceptance test until its timeout.
    //
    // Why the reader may not touch the engine: `NimRTCEngine` is **not**
    // thread-safe.  Driving `open()` / `process_remote_sdp()` from the
    // reader while the main thread drives `tick()` is a data race on the
    // engine's session state, its plugin slots and the ICE transport --
    // on Windows/MSVC that race was observed as a 0xC0000005 crash or a
    // 30 s hang (the callee never got past its own open).  The reader
    // therefore only *parses* stdin and queues what it found; the main
    // thread drains that queue and owns every engine call.
    //
    // The reader is detached because it is blocked in fgetc(stdin) and
    // there is no portable way to wake it: the shared state it writes to
    // is heap-allocated, so it stays valid even if the reader is still
    // running when `main` returns.  The reader never reaches the engine.
    std::thread reader([sh] {
        std::string line, v;
        while (sdk::read_line(stdin, line)) {
            const bool cand = sdk::get_string(line, "candidate", v);
            if (cand) { if (v.rfind("a=", 0) != 0) v = "a=" + v; }
            else if (!sdk::get_string(line, "sdp", v)) continue;
            std::lock_guard<std::mutex> lk(sh->mu);
            if (cand) sh->pending_candidates.push_back(v); else sh->pending_sdp = v;
        }
    });
    reader.detach();

    // The call runs on the main thread: this is the process's lifetime.
    tick_loop(app, 10);
    engine.close();
    return app.rc;
}
