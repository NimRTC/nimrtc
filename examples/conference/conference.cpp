// conference.cpp -- the multi-party (mesh) conference sample.
//
// N processes join the same `--room` through the room-hub glue
// (conference_signalling.py) and form a full mesh.  The engine is a
// single-remote-peer model (`create_offer()` / `process_remote_sdp()`),
// so the sample assembles the mesh itself: **one `NimRTCEngine` per
// remote peer** (spec v5-n6-conference-sample, design 1).  Media (audio +
// video) and control messages flow over each engine's own session, and
// the lower room index is the offerer of a pair (glare rule, design risk 1).
//
// The sample is deliberately thread-free: every engine is ticked, and its
// media produced, in the one main loop (spec acceptance 6) -- no per-peer
// message pump, no per-peer render loop.
//
// Usage:
//   conference --role host|guest --room R --peers N --signal ws://HOST:PORT
//              [--duration SEC]
//              [--turn-host H --turn-port P --turn-user U --turn-pass K
//               [--turn-ca FILE | --turn-no-verify]]
// The host joins first (it is assigned index 0); the room semantics and the
// arrival-order index live in the sample's glue layer, not in the engine.

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "conference_ws.hpp"
#include <nimrtc/engine/engine.hpp>

namespace {

// ---- flat-JSON helpers (the hub speaks the same dialect as wsproto.py) ------

namespace js {

std::string esc(std::string_view v) {
    std::string e;
    e.reserve(v.size());
    for (char c : v) {
        if (c == '"') e += "\\\"";
        else if (c == '\\') e += "\\\\";
        else if (c == '\n') e += "\\n";
        else if (c == '\r') e += "\\r";
        else if (c == '\t') e += "\\t";
        else e += c;
    }
    return e;
}

std::string object(std::initializer_list<std::pair<const char*, std::string>> fields) {
    std::string s = "{";
    bool first = true;
    for (const auto& kv : fields) {
        if (!first) s += ',';
        first = false;
        s += '"';
        s += kv.first;
        s += "\":\"";
        s += esc(kv.second);
        s += '"';
    }
    s += '}';
    return s;
}

bool get_string(std::string_view line, const char* key, std::string& out) {
    const std::string n = std::string("\"") + key + "\":";
    const std::size_t p = line.find(n);
    if (p == std::string_view::npos) return false;
    std::size_t i = p + n.size();
    while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;  // JSON may pad after ':'
    if (i < line.size() && line[i] == '"') ++i;  // skip the opening quote
    out.clear();
    for (; i < line.size(); ++i) {
        const char c = line[i];
        if (c == '"') return true;
        if (c == '\\' && i + 1 < line.size()) {
            const char e = line[++i];
            out += e == 'n' ? '\n' : e == 'r' ? '\r' : e == 't' ? '\t' : e;
        } else out += c;
    }
    return false;
}

bool get_int(std::string_view line, const char* key, int& out) {
    const std::string n = std::string("\"") + key + "\":";
    const std::size_t p = line.find(n);
    if (p == std::string_view::npos) return false;
    std::size_t i = p + n.size();
    while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;  // JSON may pad after ':'
    long v = 0;
    bool neg = false;
    if (i < line.size() && line[i] == '-') { neg = true; ++i; }
    while (i < line.size() && line[i] >= '0' && line[i] <= '9') { v = v * 10 + (line[i] - '0'); ++i; }
    out = static_cast<int>(neg ? -v : v);
    return true;
}

}  // namespace js

// ---- TURN (N7 provider; optional relay, mirroring sdk-sample) ----------------

struct Turn {
    const char* host = nullptr;
    std::uint16_t port = 3478;
    std::string user, pass, ca_file;
    bool no_verify = false;
};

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

// ---- per-remote-peer session -------------------------------------------------

struct PeerEngine {
    std::unique_ptr<nimrtc::engine::NimRTCEngine> engine;
    nimrtc::plugins::IICETransport* ice = nullptr;
    bool offerer = false;        // self < peer index  ->  we create the offer
    bool sdp_sent = false;       // our offer/answer was sent
    bool sdp_done = false;       // the peer's SDP was processed
    bool connected = false;      // ICE reached connected/completed
    bool dead = false;           // peer_left received
    std::uint64_t control_rx = 0;
    std::uint64_t video_tx = 0;      // produce_one() calls (frames offered to the engine)
    std::uint64_t video_tx_ok = 0;   // send_video() returned kOk (encoder consumed them)
    int video_tx_err = 0;            // first non-kOk status from send_video()
    double phase = 0.0;
    std::int64_t next_audio_ns = 0;
    std::int64_t next_video_ns = 0;
    std::vector<std::string> pending_candidates;  // until sdp_done
};

struct App {
    int self = -1;
    int n = 0;
    bool room_ready = false;
    bool control_sent = false;
    std::vector<PeerEngine> peers;
    int duration_sec = 25;
};

// ---- negotiation -------------------------------------------------------------

void open_peer(App& app, int j, const Turn& turn) {
    PeerEngine& p = app.peers[j];
    if (p.engine) return;

    nimrtc::engine::EngineConfig cfg;
    cfg.local_bind_address = "127.0.0.1";
    cfg.connectivity_profile = "auto";       // D6: the engine owns connectivity
    cfg.ice_recovery_policy = "auto";        // N3: the engine owns reconnection
    cfg.control_channel_name = "control-channel";
    cfg.turn_credentials = &provide_turn;    // N7
    cfg.turn_credentials_ctx = const_cast<Turn*>(&turn);
    cfg.video_source_name = "memory";
    cfg.video_sink_name = "auto";            // D2: real render, or headless + reason
    cfg.video_codec_name = "h264";
    // One SSRC per (i, j) pair, agreed by both processes of the pair.
    const int lo = app.self < j ? app.self : j;
    const int hi = app.self < j ? j : app.self;
    const std::uint32_t ssrc = 0xC0FFEE00u + static_cast<std::uint32_t>(lo * 128u + hi);
    cfg.video_sender_tuning.ssrc = ssrc;
    cfg.video_sender_tuning.payload_type = 102;
    cfg.video_receiver_tuning.ssrc = ssrc;
    cfg.video_receiver_tuning.payload_type = 102;

    auto engine = std::make_unique<nimrtc::engine::NimRTCEngine>(cfg);
    engine->set_on_call_state([](const nimrtc::engine::NimRTCEngine::CallStateReport& r) {
        std::fprintf(stderr, "[conference] call-state=%d %s\n", (int)r.state, r.failure_reason.c_str());
    });
    engine->set_on_ice_recovery([](const nimrtc::engine::NimRTCEngine::IceRecoveryReport& r) {
        std::fprintf(stderr, "[conference] recovery=%u %s\n", r.restart_count, r.reason.c_str());
    });
    engine->set_on_control_message([&app, j](std::span<const std::uint8_t> m) {
        ++app.peers[j].control_rx;
    });
    engine->set_on_video_frame([](const std::uint8_t*, std::size_t, bool) {});

    if (engine->pre_open() != 0 || engine->open() != 0) {
        std::fprintf(stderr, "[conference] open of engine for peer %d failed\n", j);
        return;  // this pair simply never connects
    }
    p.ice = engine->get_ice_transport();
    if (auto* src = engine->video_source()) {
        src->set_callback([&app, j](const nimrtc::plugins::VideoSourceFrame& f) {
            if (!app.peers[j].dead) {
                const auto st = app.peers[j].engine->send_video(f);
                if (st == nimrtc::plugins::kOk) ++app.peers[j].video_tx_ok;
                else if (app.peers[j].video_tx_err == 0) {
                    app.peers[j].video_tx_err = static_cast<int>(st);
                    std::fprintf(stderr, "[conference] send_video peer %d status=%d\n",
                                 j, app.peers[j].video_tx_err);
                }
            }
        });
    }
    p.phase = static_cast<double>(j) * 0.5;
    p.engine = std::move(engine);
}

void send_offer(App& app, conf::WsClient& ws, int j) {
    PeerEngine& p = app.peers[j];
    const std::string offer = p.engine->create_offer();
    if (offer.empty()) {
        std::fprintf(stderr, "[conference] create_offer to peer %d failed\n", j);
        return;
    }
    if (!ws.send_text(js::object({{"type", "offer"}, {"to", std::to_string(j)}, {"sdp", offer}}))) {
        std::fprintf(stderr, "[conference] ws send offer failed\n");
        return;
    }
    p.sdp_sent = true;
    if (p.ice) {
        p.ice->wait_for_gathering(3000);
        for (const auto& c : p.ice->gathered_local_candidates())
            ws.send_text(js::object({{"type", "candidate"}, {"to", std::to_string(j)}, {"candidate", c}}));
    }
}

void flush_candidates(App& app, int from) {
    PeerEngine& p = app.peers[from];
    for (auto& c : p.pending_candidates) p.ice->add_remote_candidate(c);
    p.pending_candidates.clear();
}

void on_offer(App& app, conf::WsClient& ws, int from, std::string_view sdp) {
    PeerEngine& p = app.peers[from];
    if (!p.engine || p.offerer) return;  // glare: only the lower index offers
    const auto answer = p.engine->process_remote_sdp(sdp);
    if (!answer) return;
    if (!ws.send_text(js::object({{"type", "answer"}, {"to", std::to_string(from)}, {"sdp", *answer}}))) {
        std::fprintf(stderr, "[conference] ws send answer failed\n");
        return;
    }
    p.sdp_sent = true;
    p.sdp_done = true;
    flush_candidates(app, from);
    if (p.ice) {
        p.ice->wait_for_gathering(3000);
        for (const auto& c : p.ice->gathered_local_candidates())
            ws.send_text(js::object({{"type", "candidate"}, {"to", std::to_string(from)}, {"candidate", c}}));
    }
}

void on_answer(App& app, conf::WsClient&, int from, std::string_view sdp) {
    PeerEngine& p = app.peers[from];
    if (!p.engine || !p.offerer) return;
    p.engine->process_remote_sdp(sdp);
    p.sdp_done = true;
    flush_candidates(app, from);
}

void on_candidate(App& app, conf::WsClient&, int from, std::string_view candidate) {
    PeerEngine& p = app.peers[from];
    if (!p.engine || !p.ice) return;
    std::string c(candidate);
    if (c.rfind("a=", 0) != 0) c = "a=" + c;
    if (p.sdp_done) p.ice->add_remote_candidate(c);
    else p.pending_candidates.push_back(std::move(c));
}

// ---- hub messages ------------------------------------------------------------

void on_welcome(App& app, const std::string& line) {
    int idx = -1, peers = 0;
    js::get_int(line, "index", idx);
    js::get_int(line, "peers", peers);
    if (idx < 0 || peers < 2) return;
    app.self = idx;
    app.n = peers;
    app.peers.resize(static_cast<std::size_t>(peers));
    std::fprintf(stderr, "[conference] welcome index=%d peers=%d\n", idx, peers);
}

void on_room_ready(App& app, conf::WsClient& ws, const std::string& line, const Turn& turn) {
    if (app.room_ready || app.self < 0) return;
    int peers = 0;
    js::get_int(line, "peers", peers);
    if (peers != app.n) return;
    app.room_ready = true;
    std::fprintf(stderr, "[conference] room_ready peers=%d\n", peers);
    for (int j = 0; j < app.n; ++j) {
        if (j == app.self) continue;
        open_peer(app, j, turn);
        app.peers[j].offerer = app.self < j;
        if (app.peers[j].offerer && app.peers[j].engine) send_offer(app, ws, j);
    }
}

bool handle_message(App& app, conf::WsClient& ws, const std::string& line, const Turn& turn) {
    std::string type;
    if (!js::get_string(line, "type", type)) return true;
    if (type == "welcome") {
        on_welcome(app, line);
    } else if (type == "room_ready") {
        on_room_ready(app, ws, line, turn);
    } else if (type == "peer_joined") {
        int idx = -1;
        js::get_int(line, "index", idx);
        std::fprintf(stderr, "[conference] peer_joined index=%d\n", idx);
    } else if (type == "peer_left") {
        int idx = -1;
        if (js::get_int(line, "index", idx) && idx >= 0 && idx < static_cast<int>(app.peers.size())) {
            app.peers[idx].dead = true;
            std::fprintf(stderr, "[conference] peer_left index=%d\n", idx);
        }
    } else if (type == "offer") {
        int from = -1;
        std::string sdp;
        if (js::get_int(line, "from", from) && js::get_string(line, "sdp", sdp)
            && from >= 0 && from < static_cast<int>(app.peers.size()))
            on_offer(app, ws, from, sdp);
    } else if (type == "answer") {
        int from = -1;
        std::string sdp;
        if (js::get_int(line, "from", from) && js::get_string(line, "sdp", sdp)
            && from >= 0 && from < static_cast<int>(app.peers.size()))
            on_answer(app, ws, from, sdp);
    } else if (type == "candidate") {
        int from = -1;
        std::string cand;
        if (js::get_int(line, "from", from) && js::get_string(line, "candidate", cand)
            && from >= 0 && from < static_cast<int>(app.peers.size()))
            on_candidate(app, ws, from, cand);
    } else if (type == "error") {
        std::string code, msg;
        js::get_string(line, "code", code);
        js::get_string(line, "message", msg);
        std::fprintf(stderr, "[conference] hub error %s: %s\n", code.c_str(), msg.c_str());
    } else {
        std::fprintf(stderr, "[conference] unknown message type %s\n", type.c_str());
    }
    return true;
}

// ---- the one media loop (drives every engine; no per-peer threads) -----------

void pump_media(App& app, std::vector<float>& pcm) {
    const auto now_ns = std::chrono::steady_clock::now().time_since_epoch().count();
    for (int j = 0; j < app.n; ++j) {
        PeerEngine& p = app.peers[j];
        if (!p.engine) continue;
        p.engine->tick();
        if (p.dead) continue;
        const std::string st = p.engine->ice_state_string();
        const bool up = st == "connected" || st == "completed";
        if (up && !p.connected) {
            p.connected = true;
            p.next_audio_ns = now_ns;
            p.next_video_ns = now_ns;
            std::fprintf(stderr, "[conference] connected to peer %d\n", j);
            // Criterion 4: peer 0 sends one control message to peer N-1; the
            // receiving side counts it, and every other per-peer c_rx stays 0.
            if (app.self == 0 && j == app.n - 1 && !app.control_sent) {
                constexpr char hello[] = "conference-control";
                p.engine->send_control_message(
                    {reinterpret_cast<const std::uint8_t*>(hello), sizeof(hello) - 1});
                app.control_sent = true;
                std::fprintf(stderr, "[conference] control -> peer %d\n", j);
            }
        }
        if (up && now_ns >= p.next_audio_ns) {
            for (float& s : pcm) {
                s = 0.2f * static_cast<float>(std::sin(p.phase));
                p.phase += 0.0575955f;
            }
            p.engine->send_audio(pcm.data(), pcm.size());
            p.next_audio_ns = now_ns + 20'000'000;      // 20 ms @ 48 kHz
        }
        if (up && now_ns >= p.next_video_ns) {
            if (auto* src = p.engine->video_source()) {
                src->produce_one();
                ++p.video_tx;
            }
            p.next_video_ns = now_ns + 66'666'667;      // ~15 fps
        }
    }
}

// ---- summary ------------------------------------------------------------------

int print_summary(App& app) {
    std::string au, vr, cr;
    int alive = 0;
    for (int j = 0; j < app.n; ++j) {
        if (j > 0) { au += ':'; vr += ':'; cr += ':'; }
        if (j == app.self || !app.peers[j].engine) {
            au += '0'; vr += '0'; cr += '0';
            continue;
        }
        const auto st = app.peers[j].engine->stats();
        au += std::to_string(st.audio_frames_received);
        vr += std::to_string(st.video_frames_received);
        cr += std::to_string(app.peers[j].control_rx);
        if (!app.peers[j].dead && st.audio_frames_received > 0 && st.video_frames_received > 0)
            ++alive;
    }

    std::string sink, reason;
    std::uint64_t rendered = 0;
    for (int j = 0; j < app.n; ++j) {
        if (j == app.self || !app.peers[j].engine) continue;
        const auto st = app.peers[j].engine->stats();
        if (st.video_sink_frames_rendered > 0 && !st.video_sink_backend.empty()) {
            sink = st.video_sink_backend;
            reason = st.video_sink_backend_reason;
            rendered = st.video_sink_frames_rendered;
            break;
        }
    }

    std::string vtx, vok;
    for (int j = 0; j < app.n; ++j) {
        if (j > 0) { vtx += ':'; vok += ':'; }
        vtx += std::to_string(app.peers[j].video_tx);
        vok += std::to_string(app.peers[j].video_tx_ok);
    }
    std::fprintf(stderr, "[conference] debug vtx=%s sendok=%s\n", vtx.c_str(), vok.c_str());

    std::fprintf(stderr,
        "[conference] summary peers=%d au_rx=%s v_rx=%s c_rx=%s rc=%d sink=%s sink_reason=%s sink_frames=%llu\n",
        app.n, au.c_str(), vr.c_str(), cr.c_str(), alive,
        sink.c_str(), reason.c_str(), static_cast<unsigned long long>(rendered));
    return alive;
}

}  // namespace

int main(int argc, char** argv) {
    std::string role = "host", room, signal;
    int n = 0, duration_sec = 25;
    Turn turn;
    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        auto value = [&](const char*) { return i + 1 < argc ? argv[++i] : nullptr; };
        if (std::strcmp(a, "--role") == 0) { if (const char* v = value(a)) role = v; }
        else if (std::strcmp(a, "--room") == 0) { if (const char* v = value(a)) room = v; }
        else if (std::strcmp(a, "--peers") == 0) { if (const char* v = value(a)) n = std::atoi(v); }
        else if (std::strcmp(a, "--signal") == 0) { if (const char* v = value(a)) signal = v; }
        else if (std::strcmp(a, "--duration") == 0) { if (const char* v = value(a)) duration_sec = std::atoi(v); }
        else if (std::strncmp(a, "--turn-", 7) == 0) {
            if (std::strcmp(a + 7, "host") == 0) { if (const char* v = value(a)) turn.host = v; }
            else if (std::strcmp(a + 7, "port") == 0) { if (const char* v = value(a)) turn.port = static_cast<std::uint16_t>(std::atoi(v)); }
            else if (std::strcmp(a + 7, "user") == 0) { if (const char* v = value(a)) turn.user = v; }
            else if (std::strcmp(a + 7, "pass") == 0) { if (const char* v = value(a)) turn.pass = v; }
            else if (std::strcmp(a + 7, "ca") == 0) { if (const char* v = value(a)) turn.ca_file = v; }
            else if (std::strcmp(a + 7, "no-verify") == 0) turn.no_verify = true;
        }
    }
    if (room.empty() || signal.empty() || n < 2) {
        std::fprintf(stderr,
            "usage: conference --role host|guest --room R --peers N --signal ws://HOST:PORT"
            " [--duration SEC] [--turn-host H --turn-port P --turn-user U --turn-pass K]\n");
        return 2;
    }

    conf::WsClient ws;
    std::fprintf(stderr, "[conference] role=%s room=%s peers=%d signal=%s duration=%d\n",
                 role.c_str(), room.c_str(), n, signal.c_str(), duration_sec);
    if (!ws.connect(signal)) {
        std::fprintf(stderr, "[conference] cannot connect to %s\n", signal.c_str());
        return 2;
    }
    if (!ws.send_text(js::object({{"type", "join"}, {"room", room}, {"peers", std::to_string(n)}}))) {
        std::fprintf(stderr, "[conference] join send failed\n");
        return 2;
    }

    App app;
    app.duration_sec = duration_sec;
    const std::int64_t run_start_ns = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::int64_t run_end = run_start_ns + static_cast<std::int64_t>(duration_sec) * 1'000'000'000LL;
    const std::int64_t join_deadline = run_start_ns + 20'000'000'000LL;
    std::vector<float> pcm(960);

    while (std::chrono::steady_clock::now().time_since_epoch().count() < run_end) {
        if (!app.room_ready && std::chrono::steady_clock::now().time_since_epoch().count() > join_deadline)
            break;
        std::string msg;
        while (ws.recv_text(msg, 5)) {
            if (!handle_message(app, ws, msg, turn)) break;
            if (!ws.is_open()) break;
        }
        if (!ws.is_open()) break;
        pump_media(app, pcm);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    if (!app.room_ready) {
        std::fprintf(stderr, "[conference] room_ready not received within 20s (index=%d)\n", app.self);
        return 2;
    }
    if (!ws.is_open()) std::fprintf(stderr, "[conference] signalling connection closed\n");

    const int alive = print_summary(app);
    return alive >= 1 ? 0 : 1;
}
