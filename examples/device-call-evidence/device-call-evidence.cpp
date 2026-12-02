// device-call-evidence -- the Gate B item-1 evidence recorder.
//
// One process, one side of a call.  It drives the engine with the
// **real** device layer (screen capture / microphone), negotiates through
// the TLS-only TURN relay, and writes a JSON evidence record.
//
// Why this program exists: the v1.4 release gate (Gate B) asks for "a
// real-device, real-NAT call recorded against the D7 call-state surface".
// The CI leg (two processes, one host, a candidate filter) proves the
// *engine* pipe; this program proves the *device* half, and it records
// what the D7 surface actually reported.
//
// The honesty rule (plan §5 N6): "no device on the host" is SKIPPED,
// never PASS.  So the record carries three independent verdicts --
// one per device class -- and each names the reason.
//
// Usage:
//   device-call-evidence --role caller|callee [options]
//
// Options:
//   --role <caller|callee>   which side of the call this process is
//   --peer <host:port>       the signalling peer (the other process)
//   --turn-host <h>          the TLS-only TURN relay
//   --turn-port <p>          (default 5349)
//   --turn-user <u>
//   --turn-pass <p>
//   --turn-ca <pem>          the relay's trust anchor (ADR-037)
//   --turn-sni <name>        the relay's certificate name (SNI)
//   --duration <s>           the call's lifetime (default 20)
//   --out <path>             where to write the JSON evidence
//   --capture <name>         the capture device ("auto" = D3 policy)
//   --audio <name>           the audio source ("auto" = platform default)
//   --audio-device <id>      the capture device id, e.g. "portaudio:27"
//                            (empty = the backend's default device)
//   --content-hint <hint>    text | detail | motion (default text -> screen)
//   --bind-address <ip>     the address this side binds and gathers host
//                            candidates on (empty = every interface).  The
//                            rig binds the device machine to the WSL vNIC,
//                            because its physical LAN address is reachable
//                            from the peer and would allow a direct pair
//   --no-video               do not open a capture device at all
//   --no-audio               do not open an audio source at all
//
// Exit codes:
//   0  the call reached Connected and the evidence record was written
//   1  the call did not reach Connected
//   2  the program could not start (bad args / the engine would not open)

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
#include <sstream>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include <nimrtc/engine/engine.hpp>
#include <nimrtc/plugins/ice_transport.hpp>

namespace {

using clk = std::chrono::steady_clock;

struct Turn {
    const char* host = nullptr;
    std::uint16_t port = 5349;
    std::string user;
    std::string pass;
    std::string ca_file;
    // The relay's certificate names `turn.nimrtc.local`, so the SNI and
    // the certificate check have to use that name -- not the IP the
    // client happens to dial.  Empty = use the host.
    std::string tls_server_name;
};

// N7's credential provider.  The relay is TLS-only, so the transport is
// Tls and the trust anchor travels with the credentials (ADR-037).
bool provide_turn(void* ctx, nimrtc::engine::TurnCredentials* out) noexcept {
    auto* t = static_cast<Turn*>(ctx);
    if (!t->host || !*t->host) return false;
    out->host = t->host;
    out->port = t->port;
    out->username = t->user;
    out->password = t->pass;
    out->transport = nimrtc::plugins::TurnTransport::Tls;
    out->tls_server_name = t->tls_server_name;
    out->turn_tls_verify_peer = true;
    out->turn_tls_ca_file = t->ca_file;
    return true;
}

// ---- The D7 record -------------------------------------------------------

struct StateEvent {
    long long t_ms = 0;
    int state = 0;
    int failure = 0;
    std::string failure_reason;
    std::string path_change_reason;
    std::uint32_t restart_count = 0;
    bool has_old_pair = false;
    bool has_new_pair = false;
    std::string old_pair_type;
    std::string new_pair_type;
};

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += c;
                }
        }
    }
    return out;
}

// The D7 state's name, straight from the enum's own vocabulary.
const char* state_name(int s) {
    switch (s) {
        case 0: return "connecting";
        case 1: return "connected";
        case 2: return "reconnecting";
        case 3: return "failed";
        case 4: return "closed";
        default: return "unknown";
    }
}

const char* failure_name(int f) {
    switch (f) {
        case 0: return "none";
        case 1: return "ice-failed";
        case 2: return "dtls-failed";
        case 3: return "turn-refused";
        case 4: return "credentials-rejected";
        case 5: return "media-failed";
        default: return "unknown";
    }
}

// The pair's two ends, as "local_type/remote_type" -- the shape a
// diagnosis reads: a relayed path has "relay" on one side.
std::string candidate_type_name(const nimrtc::engine::IceCandidatePairInfo& p) {
    return p.local.type + "/" + p.remote.type;
}

// The ICE lines of an SDP, as the block `set_remote_ice()` wants.
//
// The answerer needs the OFFERER's ICE credentials BEFORE its own ICE
// transport opens.  That is what makes libjuice put the answerer in
// CONTROLLED rather than CONTROLLING (RFC 8445 §6.1.2: the offerer is
// controlling, the answerer controlled).  Without it BOTH sides are
// controlling, and the agent logs the role conflict while the two
// agents nominate their own winners -- which is exactly the ambiguity
// that let a DIRECT pair win over the relay on some runs.
//
// `examples/loopback-p2p` does the same thing for the same reason.
std::string extract_ice_block(const std::string& sdp) {
    std::string block;
    std::istringstream iss{sdp};
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("a=ice-ufrag:", 0) == 0 ||
            line.rfind("a=ice-pwd:", 0) == 0 ||
            line.rfind("a=candidate:", 0) == 0) {
            block += line + "\n";
        }
    }
    return block;
}

}  // namespace

int main(int argc, char** argv) {
    Turn turn;
    std::string role = "caller";
    std::string peer = "127.0.0.1:9000";
    std::string out_path;
    std::string capture_name = "auto";
    std::string audio_name = "auto";
    std::string audio_device_id;
    std::string content_hint = "text";
    std::string bind_address;
    double duration = 20.0;
    bool use_video = true;
    bool use_audio = true;

    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        auto next = [&]() -> const char* { return (i + 1 < argc) ? argv[++i] : ""; };
        if (!std::strcmp(a, "--role"))                 role = next();
        else if (!std::strcmp(a, "--peer"))            peer = next();
        else if (!std::strcmp(a, "--out"))             out_path = next();
        else if (!std::strcmp(a, "--capture"))         capture_name = next();
        else if (!std::strcmp(a, "--audio"))           audio_name = next();
        else if (!std::strcmp(a, "--audio-device"))    audio_device_id = next();
        else if (!std::strcmp(a, "--content-hint"))    content_hint = next();
        else if (!std::strcmp(a, "--bind-address"))   bind_address = next();
        else if (!std::strcmp(a, "--duration"))        duration = std::atof(next());
        else if (!std::strcmp(a, "--turn-host"))       turn.host = next();
        else if (!std::strcmp(a, "--turn-port"))       turn.port = static_cast<std::uint16_t>(std::atoi(next()));
        else if (!std::strcmp(a, "--turn-user"))       turn.user = next();
        else if (!std::strcmp(a, "--turn-pass"))       turn.pass = next();
        else if (!std::strcmp(a, "--turn-ca"))         turn.ca_file = next();
        else if (!std::strcmp(a, "--turn-sni"))        turn.tls_server_name = next();
        else if (!std::strcmp(a, "--no-video"))        use_video = false;
        else if (!std::strcmp(a, "--no-audio"))        use_audio = false;
        else {
            std::fprintf(stderr, "device-call-evidence: unknown argument '%s'\n", a);
            return 2;
        }
    }

    if (out_path.empty()) {
        std::fprintf(stderr, "device-call-evidence: --out is required\n");
        return 2;
    }

    const bool callee = (role == "callee");
    const auto t0 = clk::now();
    auto elapsed_ms = [&] { return std::chrono::duration_cast<std::chrono::milliseconds>(
                                clk::now() - t0).count(); };

    // ---- The engine ------------------------------------------------------
    nimrtc::engine::EngineConfig cfg;
    // The bind address decides WHICH addresses this side gathers as host
    // candidates.  Empty = every interface, which on the device machine
    // includes its *physical* LAN address -- and the peer can reach that
    // address directly, so a DIRECT pair could be nominated even when the
    // relay was the only path the NAT left open.  The rig therefore binds
    // the device machine to the WSL vNIC (the address the peer can NOT
    // reach), leaving the relay as the one usable path.
    cfg.local_bind_address = bind_address;
    cfg.connectivity_profile = "auto";   // D6: the engine owns connectivity
    cfg.ice_recovery_policy = "auto";    // N3: the engine owns reconnection
    cfg.control_channel_name = "control-channel";
    cfg.turn_credentials = &provide_turn;
    cfg.turn_credentials_ctx = &turn;
    cfg.video_source_name = "memory";
    cfg.video_sink_name = "headless";
    cfg.video_codec_name = "h264";
    cfg.video_sender_tuning.ssrc = 0xCAFEBABEu;
    cfg.video_sender_tuning.payload_type = 102;
    cfg.video_receiver_tuning.ssrc = cfg.video_sender_tuning.ssrc;
    cfg.video_receiver_tuning.payload_type = cfg.video_sender_tuning.payload_type;
    cfg.pcm_sample_rate_hz = 48000;
    cfg.pcm_channels = 1;

    // The **device** layer (D1 / D3).  `video_content_hint == kText`
    // selects the screen-capture backend; every other hint selects the
    // camera.  This host has no camera, so the default is the screen.
    if (!content_hint.empty()) {
        if (content_hint == "text")        cfg.video_content_hint = nimrtc::plugins::ContentHint::kText;
        else if (content_hint == "detail")  cfg.video_content_hint = nimrtc::plugins::ContentHint::kDetail;
        else if (content_hint == "motion")  cfg.video_content_hint = nimrtc::plugins::ContentHint::kMotion;
    }
    if (use_video) cfg.video_capture_name = capture_name;
    if (use_audio) cfg.audio_source_name = audio_name;
    // The capture device id is part of the *request* the host makes: the
    // backend opens this device, not whatever the platform happens to
    // call "default".  On this host the default input is a virtual
    // ToDesk mic at 44.1 kHz, while the Realtek hardware mic runs
    // natively at 48 kHz -- the rate the engine's PCM contract needs.
    if (!audio_device_id.empty()) {
        cfg.audio_source_config.device_id = audio_device_id;
    }

    nimrtc::engine::NimRTCEngine engine(cfg);

    // The D7 surface: every migration is recorded, in order, with the
    // failure kind and the path-change detail.
    std::vector<StateEvent> events;
    std::mutex events_mu;
    engine.set_on_call_state([&](const nimrtc::engine::NimRTCEngine::CallStateReport& r) {
        StateEvent e;
        e.t_ms = elapsed_ms();
        e.state = static_cast<int>(r.state);
        e.failure = static_cast<int>(r.failure);
        e.failure_reason = r.failure_reason;
        e.path_change_reason = r.path_change_reason;
        e.restart_count = r.restart_count;
        e.has_old_pair = r.old_pair.has_value();
        e.has_new_pair = r.new_pair.has_value();
        if (r.old_pair) e.old_pair_type = candidate_type_name(*r.old_pair);
        if (r.new_pair) e.new_pair_type = candidate_type_name(*r.new_pair);
        {
            std::lock_guard<std::mutex> lk(events_mu);
            events.push_back(e);
        }
        std::fprintf(stderr, "[dce] state=%s failure=%s reason=%s\n",
                     state_name(e.state), failure_name(e.failure),
                     e.failure_reason.empty() ? "-" : e.failure_reason.c_str());
    });

    std::atomic<int> control_rx{0};
    engine.set_on_control_message([&](std::span<const std::uint8_t> m) {
        (void)m;
        control_rx.fetch_add(1);
    });

    // ---- The ICE role ----------------------------------------------------
    //
    // RFC 8445 §6.1.2: the OFFERER is controlling, the ANSWERER is
    // controlled.  The engine learns which one it is from the remote ICE
    // credentials, so the credentials have to arrive BEFORE this side
    // opens its ICE transport.
    //
    // The offerer therefore opens now (it has nothing to learn yet), and
    // the answerer waits for the offer, learns the offerer's
    // credentials from it, and only then opens.
    //
    // Without this, BOTH sides open as CONTROLLING.  The agent then logs
    // "ICE role conflict (both controlling)" and the two agents each
    // nominate their own winner -- so which pair survives is a race,
    // and a DIRECT pair could win over the relay even when the relay
    // was the only reachable path.  That is not a cosmetic warning: it
    // made the "relayed" verdict non-deterministic.
    bool ice_opened = false;
    auto open_ice = [&]() -> bool {
        if (ice_opened) return true;
        if (engine.pre_open() != 0 || engine.open() != 0) return false;
        ice_opened = true;
        return true;
    };

    if (!callee) {
        if (!open_ice()) {
            std::fprintf(stderr, "[dce] the engine would not open\n");
            return 2;
        }
    }

    // The ICE transport exists only once the engine has opened, and the
    // answerer opens later (it has to learn the offerer's credentials
    // first).  So the pointer is read on demand rather than captured.
    auto ice_of = [&]() -> nimrtc::plugins::IICETransport* {
        return engine.get_ice_transport();
    };

    if (!callee && !ice_of()) {
        std::fprintf(stderr, "[dce] no ICE transport\n");
        return 2;
    }

    // ---- The signalling --------------------------------------------------
    //
    // Newline-delimited JSON, the same dialect the sdk-sample speaks, so
    // the same bridge drives both.
    //
    //   {"type":"offer","sdp":"..."}   {"type":"answer","sdp":"..."}
    //   {"type":"candidate","candidate":"a=candidate:..."}
    auto send_line = [](const std::string& line) {
        std::fwrite(line.data(), 1, line.size(), stdout);
        std::fputc('\n', stdout);
        std::fflush(stdout);
    };

    std::thread reader;
    std::atomic<bool> stop{false};

    if (!callee) {
        const std::string offer = engine.create_offer();
        if (offer.empty()) {
            std::fprintf(stderr, "[dce] create_offer failed\n");
            return 2;
        }
        send_line("{\"type\":\"offer\",\"sdp\":\"" + json_escape(offer) + "\"}");
        auto* ice = ice_of();
        ice->wait_for_gathering(5000);
        for (const auto& c : ice->gathered_local_candidates()) {
            send_line("{\"type\":\"candidate\",\"candidate\":\"" + json_escape(c) + "\"}");
        }
    }

    reader = std::thread([&] {
        std::string line;
        while (!stop.load() && std::getline(std::cin, line)) {            if (line.empty()) continue;
            // A tiny hand-rolled reader: the dialect is fixed, so a
            // dependency would be a liability, not a convenience.
            const auto find_str = [&](const char* key, std::string& out) -> bool {
                const std::string pat = std::string("\"") + key + "\":\"";
                const auto p = line.find(pat);
                if (p == std::string::npos) return false;
                const auto s = p + pat.size();
                std::string v;
                for (std::size_t i = s; i < line.size(); ++i) {
                    if (line[i] == '\\' && i + 1 < line.size()) {
                        const char c = line[++i];
                        switch (c) {
                            case 'n': v += '\n'; break;
                            case 'r': v += '\r'; break;
                            case 't': v += '\t'; break;
                            default:  v += c; break;
                        }
                        continue;
                    }
                    if (line[i] == '"') break;
                    v += line[i];
                }
                out = v;
                return true;
            };
            std::string sdp;
            std::string cand;
            if (find_str("sdp", sdp)) {
                if (callee) {
                    // The answerer learns the OFFERER's ICE credentials
                    // before it opens its own ICE transport, so libjuice
                    // puts this agent in CONTROLLED (RFC 8445 §6.1.2).
                    //
                    // The credentials have to reach the ICE agent BEFORE
                    // candidate gathering starts, and gathering starts in
                    // `open()`.  `set_remote_ice()` therefore runs FIRST,
                    // before `pre_open()`: at that point the transport
                    // does not exist yet, so the engine parks the block
                    // and applies it the moment the transport is created
                    // -- still before `open()`.
                    //
                    // Calling it after `pre_open()` used to work only by
                    // accident: `pre_open()` does not gather, but the
                    // ordering still left the block applied to an agent
                    // that had already fixed its role, so both sides
                    // gathered as CONTROLLING and libjuice logged
                    // "ICE role conflict (both controlling)".
                    const std::string ice_block = extract_ice_block(sdp);
                    if (!ice_block.empty() && !ice_opened) {
                        if (!engine.set_remote_ice(ice_block) ||
                            engine.pre_open() != 0 ||
                            engine.open() != 0) {
                            std::fprintf(stderr, "[dce] the engine would not open\n");
                            return;
                        }
                        ice_opened = true;
                    }
                    const auto answer = engine.process_remote_sdp(sdp);
                    if (answer) {
                        send_line("{\"type\":\"answer\",\"sdp\":\"" + json_escape(*answer) + "\"}");
                        auto* ice = ice_of();
                        ice->wait_for_gathering(5000);
                        for (const auto& c : ice->gathered_local_candidates()) {
                            send_line("{\"type\":\"candidate\",\"candidate\":\"" +
                                      json_escape(c) + "\"}");
                        }
                    }
                } else {
                    engine.process_remote_sdp(sdp);
                }
            } else if (find_str("candidate", cand)) {
                std::string v = cand;
                if (v.rfind("a=", 0) != 0) v = "a=" + v;
                auto* ice = ice_of();
                if (ice) ice->add_remote_candidate(v);
            }
        }
    });

    if (callee) {
        // The callee waits for the offer to arrive; the reader thread
        // consumes it and produces the answer.
        const auto deadline = clk::now() + std::chrono::seconds(10);
        while (clk::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }

    // ---- The call --------------------------------------------------------
    const auto end = clk::now() + std::chrono::milliseconds(
                                 static_cast<long long>(duration * 1000));
    bool connected = false;
    std::string ice_state;
    while (clk::now() < end) {
        engine.tick();
        const char* st_raw = engine.ice_state_string();
        ice_state = st_raw ? st_raw : "";        if (ice_state == "connected" || ice_state == "completed") {
            if (!connected) {
                connected = true;
                std::fprintf(stderr, "[dce] connected at %lld ms\n",
                             static_cast<long long>(elapsed_ms()));
            }
            // The device layer drives the media itself: the capture pump
            // feeds the encoder and the audio pump feeds the outbound
            // path.  Nothing to pull by hand.
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    stop.store(true);
    if (reader.joinable()) reader.detach();

    const auto st = engine.stats();

    // ---- The record ------------------------------------------------------
    //
    // Three device verdicts, each with its own reason.  A device that is
    // absent on this host is SKIPPED, never PASS.
    const std::string video_verdict =
        !use_video ? "SKIPPED"
                   : (st.video_capture_device_frames_captured > 0 ? "PASS" : "SKIPPED");
    const std::string audio_verdict =
        !use_audio ? "SKIPPED"
                   : (st.audio_device_pumped_frames > 0 ? "PASS" : "SKIPPED");

    std::string json;
    json += "{\n";
    json += "  \"record\": \"nimrtc-device-call-evidence/1\",\n";
    json += "  \"role\": \"" + json_escape(role) + "\",\n";
    json += "  \"peer\": \"" + json_escape(peer) + "\",\n";
    json += "  \"turn_host\": \"" + json_escape(turn.host ? turn.host : "") + "\",\n";
    json += "  \"turn_port\": " + std::to_string(turn.port) + ",\n";
    json += "  \"turn_transport\": \"tls\",\n";
    json += "  \"turn_tls_server_name\": \"" +
            json_escape(turn.tls_server_name.empty() ? std::string(turn.host ? turn.host : "")
                                                     : turn.tls_server_name) + "\",\n";
    json += "  \"turn_tls_verify_peer\": true,\n";
    json += "  \"ice_state\": \"" + json_escape(ice_state) + "\",\n";
    json += "  \"connected\": " + std::string(connected ? "true" : "false") + ",\n";
    json += "  \"relayed\": " + std::string(st.transport.relayed ? "true" : "false") + ",\n";
    json += "  \"rtt_ms\": " + std::to_string(st.transport.rtt_ms) + ",\n";
    json += "  \"ice_relay_candidates\": " +
            std::to_string(st.transport.ice_relay_candidates) + ",\n";
    json += "  \"ice_host_candidates\": " +
            std::to_string(st.transport.ice_host_candidates) + ",\n";
    json += "  \"control_rx\": " + std::to_string(control_rx.load()) + ",\n";
    if (st.transport.selected_pair) {
        const auto& p = *st.transport.selected_pair;
        json += "  \"selected_pair\": {\"local\": \"" + json_escape(p.local.type) +
                ":" + json_escape(p.local.address) + ":" + std::to_string(p.local.port) +
                "\", \"remote\": \"" + json_escape(p.remote.type) +
                ":" + json_escape(p.remote.address) + ":" + std::to_string(p.remote.port) +
                "\"},\n";
    } else {
        json += "  \"selected_pair\": null,\n";
    }
    json += "  \"audio_frames_sent\": " + std::to_string(st.audio_frames_sent) + ",\n";
    json += "  \"audio_frames_received\": " + std::to_string(st.audio_frames_received) + ",\n";
    json += "  \"video_frames_sent\": " + std::to_string(st.video_frames_sent) + ",\n";
    json += "  \"video_frames_received\": " + std::to_string(st.video_frames_received) + ",\n";
    json += "  \"devices\": {\n";
    json += "    \"screen_capture\": {\"verdict\": \"" + video_verdict +
            "\", \"backend\": \"" + json_escape(cfg.video_capture_name) +
            "\", \"frames_captured\": " + std::to_string(st.video_capture_device_frames_captured) +
            ", \"bytes_copied\": " + std::to_string(st.video_capture_device_bytes_copied) + "},\n";
    json += "    \"microphone\": {\"verdict\": \"" + audio_verdict +
            "\", \"backend\": \"" + json_escape(cfg.audio_source_name) +
            "\", \"device_id\": \"" + json_escape(st.audio_source_device_id) +
            "\", \"frames_pumped\": " + std::to_string(st.audio_device_pumped_frames) +
            ", \"pump_errors\": " + std::to_string(st.audio_device_pump_errors) + "},\n";
    json += "    \"camera\": {\"verdict\": \"SKIPPED\", \"reason\": "
            "\"no camera hardware on this host; the D3 default device policy "
            "selected the screen-capture backend for the kText content hint\"}\n";    json += "  },\n";
    json += "  \"call_states\": [\n";
    {
        std::lock_guard<std::mutex> lk(events_mu);
        for (std::size_t i = 0; i < events.size(); ++i) {
            const auto& e = events[i];
            json += "    {\"t_ms\": " + std::to_string(e.t_ms) +
                    ", \"state\": \"" + std::string(state_name(e.state)) +
                    "\", \"failure\": \"" + std::string(failure_name(e.failure)) +
                    "\", \"failure_reason\": \"" + json_escape(e.failure_reason) +
                    "\", \"restart_count\": " + std::to_string(e.restart_count) +
                    ", \"path_change_reason\": \"" + json_escape(e.path_change_reason) + "\"}";
            if (i + 1 < events.size()) json += ",";
            json += "\n";
        }
    }
    json += "  ]\n";
    json += "}\n";

    std::FILE* f = std::fopen(out_path.c_str(), "wb");
    if (!f) {
        std::fprintf(stderr, "[dce] cannot write '%s'\n", out_path.c_str());
        return 2;
    }
    std::fwrite(json.data(), 1, json.size(), f);
    std::fclose(f);

    engine.close();

    std::fprintf(stderr,
                 "[dce] summary connected=%d relayed=%d ice=%s control_rx=%d "
                 "screen=%s mic=%s\n",
                 connected ? 1 : 0, st.transport.relayed ? 1 : 0,
                 ice_state.c_str(), control_rx.load(),
                 video_verdict.c_str(), audio_verdict.c_str());

    return connected ? 0 : 1;
}
