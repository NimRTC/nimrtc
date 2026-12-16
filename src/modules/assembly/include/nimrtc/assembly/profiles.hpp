#pragma once


// Stability classification: NIMRTC_API_STABLE (visual marker;
// see ADR-015 / docs/plan/v0.13-plan.md). Per-symbol sweep is
// a v0.13.x follow-up.
// =============================================================================
// nimrtc::assembly::profiles
// --------------------------------------------------------------------------------
// Pre-defined Profile constants for all built-in NimRTC scenarios.
//
// Each constant corresponds to one entry in the §2.6 Profile Table:
//   https://example.com/docs/zh/architecture.md#_profile-table
//
// These are static objects (link-time constants) that are automatically
// registered by ProfileRegistry::instance() at static-init time.
//
// Applications may also override or add profiles via Builder + JSON files
// (see profiles/ directory).
//
// Scenario summary:
//   call     — 1:1 bidirectional voice call (interactive)
//   live     — live broadcast / watch (server push, minimal latency)
//   transport — raw relay gateway: ICE transport only, no media processing
//   agent    — AI Agent SDK: DataChannel + timeline + low-latency JB
//   teleop   — robot teleoperation: strict priority scheduler + datachannel
//   relay    — relay gateway: skips L2 media processing entirely
//   relay-agent    — relay + AI-Agent hybrid: relay path no-3A, Agent side 3A on
//   agent-gateway — server-side Agent media gateway with PCM tap surface
//   agent-low-latency — Agent SDK's tightest-latency variant (20 ms JB)
//   remote-desktop — remote-desktop scene: screen content + separate control stack
//
// v1.1 (v0.12.0): each kProfile* carries a `transport` section that
// names the use-case strategy per `docs/plan/transport-strategies.md` §2.
//
// v1.2 (v1.4.0): each kProfile* may carry the four additive video-scene
// keys (`video_codec_preference`, `video_resolution_floor`,
// `video_ladder_mode`, `video_content_type`) per
// `profiles/schema/profile-v1.2.json`.
// =============================================================================

#include <nimrtc/core/api_version.hpp>
#include <nimrtc/assembly/assembly.hpp>

namespace nimrtc::assembly {

// ---------------------------------------------------------------------------
// Transport-section helpers (v1.1) — used by kProfile* constants below
// ---------------------------------------------------------------------------
//
// Each helper returns a `TransportSection` populated from one of the
// five named strategies defined in
// `docs/plan/transport-strategies.md` §2. They live in `assembly::detail`
// because they only touch the assembly-layer `TransportSection` struct;
// the transport-layer counterpart `strategy_by_name()` (PR3) maps the
// same strategy id to a `plugins::TransportRequirements`. The two stay
// in sync because the round-trip test in test_assembly.cpp serialises
// each kProfile* to JSON and compares it to profiles/*.json byte-for-byte
// (see `JsonFileMatchesBuiltinConstant`).
// ---------------------------------------------------------------------------
namespace detail {

inline TransportSection ts_browser_call(int media_p99_ms = 200) {
    TransportSection t;
    t.strategy = "browser-call";
    t.media.stack = "webrtc-classic";
    t.media.max_p99_ms = media_p99_ms;
    t.control.enabled = false;
    return t;
}

inline TransportSection ts_sfu_relay() {
    TransportSection t;
    t.strategy = "sfu-relay";
    t.media.stack = "webrtc-classic";
    t.media.max_p99_ms = 200;
    t.control.enabled = false;
    return t;
}

inline TransportSection ts_teleop_ultra_low_latency() {
    TransportSection t;
    t.strategy = "teleop-ultra-low-latency";
    t.media.stack = "raw-udp-arq";
    t.media.max_p99_ms = 100;
    t.control.enabled = true;
    t.control.stack = "raw-udp-arq";
    t.control.max_p99_ms = 50;
    t.control.freq_hz = 200;
    t.control.reliability = "reliable_ordered";
    t.control.ttl_ms = 100;
    return t;
}

inline TransportSection ts_agent_gateway(int control_p99_ms = 80) {
    TransportSection t;
    t.strategy = "agent-gateway";
    t.media.stack = "webrtc-classic";
    t.media.max_p99_ms = 200;
    t.control.enabled = true;
    t.control.stack = "raw-udp-arq";
    t.control.max_p99_ms = control_p99_ms;
    t.control.freq_hz = 100;
    t.control.reliability = "reliable_ordered";
    return t;
}

inline TransportSection ts_cross_network_peer() {
    TransportSection t;
    t.strategy = "cross-network-peer";
    t.media.stack = "webrtc-classic";
    t.media.max_p99_ms = 150;
    t.control.enabled = false;
    return t;
}

// Remote-desktop scene (v1.2): media on "webrtc-classic" (browser
// interop on the operator side), control on a **separate** "raw-udp-arq"
// stack with its own p99 budget, so a saturated video path cannot starve
// the mouse / keyboard stream (RD-5 / G2).
//
// The declared strategy id is "agent-gateway" because that is the
// canonical strategy whose requirements have exactly this shape
// (browser interop + high-frequency control → media on webrtc-classic,
// control on a separate raw-udp-arq stack — transport-strategies.md §2.3,
// the Selector's §5.3 rule 1b).  The control-plane numbers are the
// remote-desktop ones: 200 Hz input events, p99 ≤ 50 ms, and a 100 ms
// TTL for the partial-reliable fallback.
inline TransportSection ts_remote_desktop() {
    TransportSection t;
    t.strategy = "agent-gateway";
    t.media.stack = "webrtc-classic";
    t.media.max_p99_ms = 200;
    t.control.enabled = true;
    t.control.stack = "raw-udp-arq";
    t.control.max_p99_ms = 50;
    t.control.freq_hz = 200;
    t.control.reliability = "reliable_ordered";
    t.control.ttl_ms = 100;
    return t;
}

inline TransportSection ts_sfu_agent() {
    // Composite: SFU media path = sfu-relay; Agent side control = raw-udp-arq.
    // The composite resolution is handled by the engine at open() time
    // (see transport-strategies.md §6 #2 — pre-1.0 decision window).
    TransportSection t;
    t.strategy = "sfu-relay";
    t.media.stack = "webrtc-classic";
    t.media.max_p99_ms = 200;
    t.control.enabled = true;
    t.control.stack = "raw-udp-arq";
    t.control.max_p99_ms = 100;
    t.control.freq_hz = 50;
    t.control.reliability = "reliable_ordered";
    return t;
}

}  // namespace detail

// ---------------------------------------------------------------------------
// kProfileCall — 1:1 bidirectional voice/video call
// ---------------------------------------------------------------------------
// Design notes:
//   - LowLatency jitter buffer: minimises round-trip delay.
//   - WebRTC 3A (AEC/ANR/AGC) enabled for clean audio.
//   - AIMD BWE: standard TCP-friendly congestion control.
//   - No timeline instrumentation: reduces overhead for voice-only paths.
//   - No DataChannel: not needed for standard VoIP call.
// ---------------------------------------------------------------------------
inline const Profile kProfileCall = Profile{
    .name                 = "call",
    .transport_name       = "ice",
    .sdp_name             = "webrtc",
    .rtp_name             = "webrtc",
    .jb_name              = "adaptive",
    .audio3a_name         = "webrtc_apm",
    .codec_name           = "opus",
    .bwe_name             = "aimd",
    .scheduler_name       = "default",
    .timeline_enabled     = false,
    .datachannel_enabled  = false,
    .scheduler            = {
        .enabled  = true,
        .strategy = SchedulerConfig::Strategy::kStrictPriority,
        .control_weight     = 10,
        .audio_weight       = 8,
        .video_weight       = 4,
        .best_effort_weight = 1,
    },
    .bwe = {
        .impl   = "aimd",
        .params = {
            .initial_bitrate_bps = 1'000'000,   // 1 Mbps
            .max_bitrate_bps     = 10'000'000,  // 10 Mbps
        },
    },
    .jitter_buffer = {
        .impl           = "adaptive",
        .mode           = JitterBufferConfig::Mode::kLowLatency,
        .initial_delay_ms = 40,
        .min_delay_ms   = 10,
        .max_delay_ms   = 200,
    },
    .audio_sample_rate_hz = 48'000,
    .audio_channels      = 1,
    .audio_payload_type  = 111,  // Opus
    .transport           = detail::ts_browser_call(200),
    // v1.2 additive: the declared per-stream bandwidth shares
    // (remote-desktop plan D5).  Empty means "no declared
    // split", which is the zero value and the right default
    // for a profile that does not declare one.
    .video_stream_weights = {},
};

// ---------------------------------------------------------------------------
// kProfileLive — live broadcast / one-way streaming
// ---------------------------------------------------------------------------
// Design notes:
//   - Live-mode jitter buffer: higher depth than kLowLatency to absorb
//     burst packet re-ordering common in CDN/UDP paths.
//   - No 3A: sender side typically already processed; receiver may run its own.
//   - DataChannel disabled: broadcast is send-only.
//   - Timeline instrumentation disabled: not needed for CDN-style push.
// ---------------------------------------------------------------------------
inline const Profile kProfileLive = Profile{
    .name                 = "live",
    .transport_name       = "ice",
    .sdp_name             = "webrtc",
    .rtp_name             = "webrtc",
    .jb_name              = "adaptive",
    .audio3a_name         = "webrtc_apm",
    .codec_name           = "opus",
    .bwe_name             = "aimd",
    .scheduler_name       = "default",
    .timeline_enabled     = false,
    .datachannel_enabled  = false,
    .scheduler            = {
        .enabled  = true,
        .strategy = SchedulerConfig::Strategy::kWeightedFair,
        .control_weight     = 10,
        .audio_weight       = 8,
        .video_weight       = 4,
        .best_effort_weight = 1,
        .impl               = "weighted_fair",
    },
    .bwe = {
        .impl   = "aimd",
        .params = {
            .initial_bitrate_bps = 2'000'000,   // 2 Mbps (higher for video)
            .max_bitrate_bps     = 20'000'000,  // 20 Mbps
        },
    },
    .jitter_buffer = {
        .impl           = "adaptive",
        .mode           = JitterBufferConfig::Mode::kLive,
        .initial_delay_ms = 80,             // more headroom than call
        .min_delay_ms   = 30,
        .max_delay_ms   = 500,
    },
    .audio_sample_rate_hz = 48'000,
    .audio_channels      = 1,
    .audio_payload_type  = 111,
    .transport           = detail::ts_browser_call(300),  // live = looser budget,
    // v1.2 additive: the declared per-stream bandwidth shares
    // (remote-desktop plan D5).  Empty means "no declared
    // split", which is the zero value and the right default
    // for a profile that does not declare one.
    .video_stream_weights = {},
};

// ---------------------------------------------------------------------------
// kProfileTransport — embedded ICE transport gateway (no media processing)
// ---------------------------------------------------------------------------
// Design notes:
//   - All media plugin names are empty strings: no JB, no 3A, no BWE.
//     This makes the engine act as a pure DTLS-SRTP passthrough.
//   - Suitable for: embedded gateways, protocol translators, test harnesses.
//   - Scheduler is disabled: no priority logic needed for raw relay.
// ---------------------------------------------------------------------------
inline const Profile kProfileTransport = Profile{
    .name                 = "transport",
    .transport_name       = "ice",
    .sdp_name             = "webrtc",
    .rtp_name             = "webrtc",
    .jb_name              = "",             // no jitter buffer
    .audio3a_name         = "",             // no 3A
    .codec_name           = "",             // no codec
    .bwe_name             = "",             // no bandwidth estimator
    .scheduler_name       = "default",
    .timeline_enabled     = false,
    .datachannel_enabled  = false,
    .scheduler            = {
        .enabled  = false,
        .strategy = SchedulerConfig::Strategy::kStrictPriority,
    },
    .bwe = {},  // all defaults overridden by empty impl string
    .jitter_buffer = {
        .impl           = "",
        .mode           = JitterBufferConfig::Mode::kLowLatency,
        .initial_delay_ms = 0,
        .min_delay_ms   = 0,
        .max_delay_ms   = 0,
    },
    .audio_sample_rate_hz = 48'000,
    .audio_channels      = 1,
    .audio_payload_type  = 111,
    .transport           = detail::ts_sfu_relay(),
    // v1.2 additive: the declared per-stream bandwidth shares
    // (remote-desktop plan D5).  Empty means "no declared
    // split", which is the zero value and the right default
    // for a profile that does not declare one.
    .video_stream_weights = {},
};

// ---------------------------------------------------------------------------
// kProfileAgent — AI Agent SDK (voice/text interaction)
// ---------------------------------------------------------------------------
// Design notes:
//   - LowLatency JB: interactive voice requires minimal buffering.
//   - DataChannel enabled: SDK uses it for control messages and state sync.
//   - Timeline enabled: per-frame timestamps are required for latency
//     observability in agent pipelines.
//   - WebRTC 3A enabled: clean audio input for ASR/STT models.
//   - AIMD BWE: standard TCP-friendly rate control.
// ---------------------------------------------------------------------------
inline const Profile kProfileAgent = Profile{
    .name                 = "agent",
    .transport_name       = "ice",
    .sdp_name             = "webrtc",
    .rtp_name             = "webrtc",
    .jb_name              = "adaptive",
    .audio3a_name         = "webrtc_apm",
    .codec_name           = "opus",
    .bwe_name             = "aimd",
    .scheduler_name       = "default",
    .timeline_enabled     = true,           // required for agent latency observability
    .datachannel_enabled  = true,           // SDK control channel
    .scheduler            = {
        .enabled  = true,
        .strategy = SchedulerConfig::Strategy::kStrictPriority,
        .control_weight     = 10,
        .audio_weight       = 8,
        .video_weight       = 4,
        .best_effort_weight = 1,
    },
    .bwe = {
        .impl   = "aimd",
        .params = {
            .initial_bitrate_bps = 500'000,     // lower than call; agent may be low-bandwidth
            .max_bitrate_bps     = 5'000'000,
        },
    },
    .jitter_buffer = {
        .impl           = "adaptive",
        .mode           = JitterBufferConfig::Mode::kLowLatency,
        .initial_delay_ms = 30,             // tighter than call for agent
        .min_delay_ms   = 5,
        .max_delay_ms   = 150,
    },
    .audio_sample_rate_hz = 48'000,
    .audio_channels      = 1,
    .audio_payload_type  = 111,
    .transport           = detail::ts_agent_gateway(80),
    // v1.2 additive: the declared per-stream bandwidth shares
    // (remote-desktop plan D5).  Empty means "no declared
    // split", which is the zero value and the right default
    // for a profile that does not declare one.
    .video_stream_weights = {},
};

// ---------------------------------------------------------------------------
// kProfileTeleop — robot teleoperation
// ---------------------------------------------------------------------------
// Design notes:
//   - StrictPriority scheduler: control/emergency packets MUST preempt all else.
//   - No 3A: audio path may be disabled entirely for pure teleop scenarios.
//   - DataChannel enabled: robot state telemetry, sensor streams.
//   - Timeline enabled: frame timing is critical for closed-loop control.
//   - LowLatency JB: minimises motion-to-video delay.
// ---------------------------------------------------------------------------
inline const Profile kProfileTeleop = Profile{
    .name                 = "teleop",
    .transport_name       = "ice",
    .sdp_name             = "webrtc",
    .rtp_name             = "webrtc",
    .jb_name              = "adaptive",
    .audio3a_name         = "",             // 3A may be disabled in pure teleop
    .codec_name           = "opus",
    .bwe_name             = "aimd",
    .scheduler_name       = "default",
    .timeline_enabled     = true,           // required for closed-loop control
    .datachannel_enabled  = true,           // robot telemetry
    .scheduler            = {
        .enabled  = true,
        .strategy = SchedulerConfig::Strategy::kStrictPriority,
        .control_weight     = 20,           // control messages get higher weight
        .audio_weight       = 8,
        .video_weight       = 4,
        .best_effort_weight = 1,
    },
    .bwe = {
        .impl   = "aimd",
        .params = {
            .initial_bitrate_bps = 2'000'000,   // 2 Mbps (video + telemetry)
            .max_bitrate_bps     = 20'000'000,
        },
    },
    .jitter_buffer = {
        .impl           = "adaptive",
        .mode           = JitterBufferConfig::Mode::kLowLatency,
        .initial_delay_ms = 20,             // lowest possible for teleop
        .min_delay_ms   = 5,
        .max_delay_ms   = 100,
    },
    .audio_sample_rate_hz = 48'000,
    .audio_channels      = 1,
    .audio_payload_type  = 111,
    .transport           = detail::ts_teleop_ultra_low_latency(),
    // v1.2 additive: the declared per-stream bandwidth shares
    // (remote-desktop plan D5).  Empty means "no declared
    // split", which is the zero value and the right default
    // for a profile that does not declare one.
    .video_stream_weights = {},
    // v1.2 additive (embodied-AI P0, plan G6): the dead-man watchdog is
    // ON for teleop.  A robot that keeps executing the last command after
    // the operator link dies is the failure this exists to prevent; 500 ms
    // is tight enough to stop a moving robot yet loose enough to ride out
    // a normal jitter spike without a false trip.
    .deadman_enabled    = true,
    .deadman_timeout_ms = 500,
};

// ---------------------------------------------------------------------------
// kProfileRelay — server-side relay gateway (no L2 processing)
// ---------------------------------------------------------------------------

// Design notes:
//   - All media processing plugins are disabled: the relay only forwards SRTP
//     packets without touching the media — no JB, no 3A, no BWE.
//   - No audio format needed: the relay is format-agnostic.
//   - Scheduler disabled: the relay operates at the transport layer.
//   - Suitable for: relay middlebox, media recorder, protocol bridge.
//   - Note: This describes relay capabilities. To compose an SFU, combine
//     multiple relay engines with a routing layer. The naming "relay" vs
//     "SFU" is intentional — we describe what we ship rather than implying
//     we deliver a full conference server.
// ---------------------------------------------------------------------------
inline const Profile kProfileRelay = Profile{
    .name                 = "relay",
    .transport_name       = "ice",
    .sdp_name             = "webrtc",
    .rtp_name             = "webrtc",
    .jb_name              = "",             // no jitter buffer
    .audio3a_name         = "",             // no 3A
    .codec_name           = "",             // no codec
    .bwe_name             = "",             // no bandwidth estimator
    .scheduler_name       = "default",
    .timeline_enabled     = false,
    .datachannel_enabled  = false,
    .scheduler            = {
        .enabled  = false,
        .strategy = SchedulerConfig::Strategy::kStrictPriority,
    },
    .bwe = {},
    .jitter_buffer = {
        .impl           = "",
        .mode           = JitterBufferConfig::Mode::kLowLatency,
        .initial_delay_ms = 0,
        .min_delay_ms   = 0,
        .max_delay_ms   = 0,
    },
    .audio_sample_rate_hz = 0,              // not applicable for SFU
    .audio_channels      = 0,
    .audio_payload_type  = 0,
    .transport           = detail::ts_sfu_relay(),
    // v1.2 additive: the declared per-stream bandwidth shares
    // (remote-desktop plan D5).  Empty means "no declared
    // split", which is the zero value and the right default
    // for a profile that does not declare one.
    .video_stream_weights = {},
};

// ---------------------------------------------------------------------------
// kProfileAgentGateway — server-side AI-Agent media gateway
// ---------------------------------------------------------------------------
// Design notes (PROFILE-1 / v0.11.0; matches profiles/agent-gateway.json):
//   - audio3a_name = "webrtc_apm": the gateway runs WebRTC APM so the
//     Agent pipeline can subscribe to the cleaned (post-3A) PCM via
//     set_post_process_tap, and to the raw mic (pre-3A) via
//     set_pre_process_tap for wake-word / VAD self-training.
//   - jitter_buffer.mode = "low_latency", initial_delay_ms = 30: matches
//     agent.json so swapping in/out is transparent for Agent clients.
//   - datachannel_enabled = true: model ↔ engine control/signalling
//     rides on DC. Plus timeline_enabled for mouth-to-ASR observability.
//   - codec_name = "opus" — Opus is mandatory at the wire (Chrome
//     interop); the gateway never transcodes, it taps decoded PCM.
//   - agent_gateway_enabled = true: v1.1 schema marker (see ADR-010).
// ---------------------------------------------------------------------------
inline const Profile kProfileAgentGateway = Profile{
    .name                 = "agent-gateway",
    .transport_name       = "ice",
    .sdp_name             = "webrtc",
    .rtp_name             = "webrtc",
    .jb_name              = "adaptive",
    .audio3a_name         = "webrtc_apm",
    .codec_name           = "opus",
    .bwe_name             = "aimd",
    .scheduler_name       = "default",
    .timeline_enabled     = true,
    .datachannel_enabled  = true,
    .scheduler            = {
        .enabled  = true,
        .strategy = SchedulerConfig::Strategy::kStrictPriority,
        .control_weight     = 10,
        .audio_weight       = 8,
        .video_weight       = 4,
        .best_effort_weight = 1,
    },
    .bwe = {
        .impl   = "aimd",
        .params = {
            .initial_bitrate_bps = 500'000,
            .max_bitrate_bps     = 5'000'000,
        },
    },
    .jitter_buffer = {
        .impl           = "adaptive",
        .mode           = JitterBufferConfig::Mode::kLowLatency,
        .initial_delay_ms = 30,
        .min_delay_ms   = 5,
        .max_delay_ms   = 150,
    },
    .audio_sample_rate_hz = 48'000,
    .audio_channels      = 1,
    .audio_payload_type  = 111,
    .transport           = detail::ts_agent_gateway(80),
    // v1.2 additive: the declared per-stream bandwidth shares
    // (remote-desktop plan D5).  Empty means "no declared
    // split", which is the zero value and the right default
    // for a profile that does not declare one.
    .video_stream_weights = {},
};

// ---------------------------------------------------------------------------
// kProfileRelayAgent — relay gateway + AI-Agent hybrid (PROFILE-1)
// ---------------------------------------------------------------------------
// Design notes (matches profiles/relay-agent.json):
//   - The relay side (relay between human peers) skips L2 media processing;
//     the Agent side keeps WebRTC APM + PCM tap so the Agent pipeline can
//     subscribe to the cleaned PCM.
//   - jb_name = "" / codec_name = "" / bwe_name = "": the relay path is
//     pure SRTP forwarding; the Agent session (if instantiated as a
//     separate engine) carries its own jb/codec/bwe under agent.json.
//   - timeline_enabled = true: the relay re-calibrates NTP↔RTP-TS on egress
//     so the downstream Agent pipeline sees a stable mapping across
//     the hop (docs/zh/architecture.md §7.1).
//   - datachannel_enabled = true: Agent control + forwarding semantics.
//   - scheduler.control_weight = 20 (higher than agent.json's 10): relay + Agent
//     mixes scheduling across both relay and Agent streams; control
//     messages preempt every other class on either side.
//   - relay_enabled + agent_gateway_enabled = true: v1.1 markers (ADR-010).
// ---------------------------------------------------------------------------
inline const Profile kProfileRelayAgent = Profile{
    .name                 = "relay-agent",
    .transport_name       = "ice",
    .sdp_name             = "webrtc",
    .rtp_name             = "webrtc",
    .jb_name              = "",
    .audio3a_name         = "webrtc_apm",
    .codec_name           = "",
    .bwe_name             = "",
    .scheduler_name       = "default",
    .timeline_enabled     = true,
    .datachannel_enabled  = true,
    .scheduler            = {
        .enabled  = true,
        .strategy = SchedulerConfig::Strategy::kStrictPriority,
        .control_weight     = 20,
        .audio_weight       = 8,
        .video_weight       = 4,
        .best_effort_weight = 1,
    },
    .bwe = {
        .impl   = "aimd",
        .params = {
            .initial_bitrate_bps = 1'000'000,
            .max_bitrate_bps     = 10'000'000,
        },
    },
    .jitter_buffer = {
        .impl           = "",
        .mode           = JitterBufferConfig::Mode::kLowLatency,
        .initial_delay_ms = 0,
        .min_delay_ms   = 0,
        .max_delay_ms   = 0,
    },
    .audio_sample_rate_hz = 48'000,
    .audio_channels      = 1,
    .audio_payload_type  = 111,
    .transport           = detail::ts_sfu_agent(),
    // v1.2 additive: the declared per-stream bandwidth shares
    // (remote-desktop plan D5).  Empty means "no declared
    // split", which is the zero value and the right default
    // for a profile that does not declare one.
    .video_stream_weights = {},
};

// ---------------------------------------------------------------------------
// kProfileAgentLowLatency — Agent SDK's lowest-latency variant (PROFILE-1)
// ---------------------------------------------------------------------------
// Design notes (matches profiles/agent-low-latency.json):
//   - jitter_buffer.mode = "low_latency", initial_delay_ms = 20 (the
//     tightest v1.0 option; same as teleop.json). Mouth → ASR latency
//     budget is the design priority; any extra buffer depth is rejected.
//   - audio3a_name = "webrtc_apm" with the agent_low_latency marker
//     telling consumers to opt out of AGC's RNN-based level estimator
//     (its variable compute cost breaks sub-frame latency tracking).
//     AEC / ANS / HPF stay on — those have negligible processing-time
//     jitter.
//   - codec_name = "opus" with the same marker telling consumers to
//     disable Opus FEC. Application-layer retransmission has lower
//     latency cost than in-band FEC for this profile.
//   - timeline_enabled + datachannel_enabled = true: per-frame timing
//     for sub-frame observability; DC for Agent control/state/partials.
//   - agent_low_latency = true: v1.1 schema marker (ADR-010).
// ---------------------------------------------------------------------------
inline const Profile kProfileAgentLowLatency = Profile{
    .name                 = "agent-low-latency",
    .transport_name       = "ice",
    .sdp_name             = "webrtc",
    .rtp_name             = "webrtc",
    .jb_name              = "adaptive",
    .audio3a_name         = "webrtc_apm",
    .codec_name           = "opus",
    .bwe_name             = "aimd",
    .scheduler_name       = "default",
    .timeline_enabled     = true,
    .datachannel_enabled  = true,
    .scheduler            = {
        .enabled  = true,
        .strategy = SchedulerConfig::Strategy::kStrictPriority,
        .control_weight     = 10,
        .audio_weight       = 8,
        .video_weight       = 4,
        .best_effort_weight = 1,
    },
    .bwe = {
        .impl   = "aimd",
        .params = {
            .initial_bitrate_bps = 500'000,
            .max_bitrate_bps     = 5'000'000,
        },
    },
    .jitter_buffer = {
        .impl           = "adaptive",
        .mode           = JitterBufferConfig::Mode::kLowLatency,
        .initial_delay_ms = 20,
        .min_delay_ms   = 5,
        .max_delay_ms   = 120,
    },
    .audio_sample_rate_hz = 48'000,
    .audio_channels      = 1,
    .audio_payload_type  = 111,
    .transport           = detail::ts_agent_gateway(60),  // tighter than agent.json,
    // v1.2 additive: the declared per-stream bandwidth shares
    // (remote-desktop plan D5).  Empty means "no declared
    // split", which is the zero value and the right default
    // for a profile that does not declare one.
    .video_stream_weights = {},
};

// ---------------------------------------------------------------------------
// kProfileRemoteDesktop — remote-desktop scene (v1.2)
// ---------------------------------------------------------------------------
// Design notes (matches profiles/remote-desktop.json):
//   - video_content_type = "screen": a screen capture is NOT "a camera
//     with a huge resolution" — the content type selects the
//     screen-coding tools and the content hint (ADR-022, RD-3).
//   - video_codec_preference = "h264": the screen-content codec
//     preference. A preference, not a requirement — the negotiated codec
//     is the one both peers support (remote-desktop plan B8).
//   - video_resolution_floor = "720p": the ladder never steps below
//     720p. A remote-desktop user reads text; dropping to 480p destroys
//     the product. The floor is per-scene configuration, not a
//     hard-coded ladder constant (remote-desktop plan D2).
//   - video_ladder_mode = "smoothness": smoothness-first adaptation —
//     a late-but-fresh frame beats a sharp-but-stale one while the
//     operator drags a window (video-pipeline-v2-plan §B.7.3 / OD-3(a)).
//   - video_stream_weights: the declared per-stream bandwidth shares
//     (remote-desktop plan D5). The screen gets 3, a camera thumbnail 1:
//     the picture the operator reads must survive the link, the
//     thumbnail need not. The declaration is a *starting* weight —
//     NimRTCEngine::set_video_stream_weight() overrides it.
//   - timeline_enabled = true: the input ↔ frame binding (G5) and the
//     per-frame latency measurement (J1 / J5) need frame timestamps.
//   - datachannel_enabled = true: out-of-band session data.
//   - audio3a_name = "webrtc_apm": the operator may talk back and the
//     remote machine's audio may come back, so AEC matters.
//   - transport: media on "webrtc-classic" (browser interop on the
//     operator side), control on a **separate** "raw-udp-arq" stack with
//     its own p99 budget — a saturated video path cannot starve the
//     mouse / keyboard stream (RD-5 / G2). The declared strategy id is
//     "agent-gateway" because that is the canonical strategy whose
//     requirements have exactly this shape (browser interop +
//     high-frequency control → media on webrtc-classic, control on a
//     separate raw-udp-arq stack; transport-strategies.md §2.3, the
//     Selector's §5.3 rule 1b).
// ---------------------------------------------------------------------------
inline const Profile kProfileRemoteDesktop = Profile{
    .name                 = "remote-desktop",
    .transport_name       = "ice",
    .sdp_name             = "webrtc",
    .rtp_name             = "webrtc",
    .jb_name              = "adaptive",
    .audio3a_name         = "webrtc_apm",
    .codec_name           = "opus",
    .bwe_name             = "aimd",
    .scheduler_name       = "default",
    .timeline_enabled     = true,
    .datachannel_enabled  = true,
    .scheduler            = {
        .enabled  = true,
        .strategy = SchedulerConfig::Strategy::kStrictPriority,
        .control_weight     = 10,
        .audio_weight       = 8,
        .video_weight       = 4,
        .best_effort_weight = 1,
    },
    .bwe = {
        .impl   = "aimd",
        .params = {
            .initial_bitrate_bps = 2'000'000,
            .max_bitrate_bps     = 20'000'000,
        },
    },
    .jitter_buffer = {
        .impl           = "adaptive",
        .mode           = JitterBufferConfig::Mode::kLowLatency,
        .initial_delay_ms = 30,
        .min_delay_ms   = 5,
        .max_delay_ms   = 150,
    },
    .audio_sample_rate_hz = 48'000,
    .audio_channels      = 1,
    .audio_payload_type  = 111,
    .transport           = detail::ts_remote_desktop(),
    // v1.2 additive: video scene configuration.
    .video_codec_preference = "h264",
    .video_resolution_floor = "720p",
    .video_ladder_mode      = "smoothness",
    .video_content_type     = "screen",
    // v1.2 additive: the declared per-stream bandwidth shares (plan D5).
    // The screen is the picture the operator reads, so it gets the
    // larger share; a camera thumbnail is a convenience and takes the
    // smaller one.  A weight of 3 : 1 gives the screen three quarters
    // of the elastic pool once the reserved audio has taken its share.
    .video_stream_weights = {
        {"default", 3},
        {"camera",  1},
    },
    // v1.3 additive: the nested `video` block.  This is the *richer*
    // spelling of the same scene: the codec **order** (AV1's screen
    // tools first, then HEVC, then H.264), the backend policy, and the
    // resolution floor in pixels (a 720p floor is the smallest picture
    // in which text stays readable — plan D2).
    //
    // The colour description is the desktop one: a compositor delivers
    // full-range BT.709, and coding it as limited-range BT.601 is what
    // makes a "correct" stream look washed out (plan C5).
    .video = {
        .codec_name       = "",
        .codec_preference = {"av1", "h265", "h264"},
        .codec_backend    = "auto",
        .content_type     = VideoContentType::kScreen,
        .ladder_mode      = VideoLadderMode::kQuality,
        .resolution_floor_width  = 1280,
        .resolution_floor_height = 720,
        .pixel_format     = "i420",
        .color_range      = "full",
        .color_matrix     = "bt709",
    },
};

}  // namespace nimrtc::assembly
