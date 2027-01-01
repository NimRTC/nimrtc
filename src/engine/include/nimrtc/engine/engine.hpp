/**
 * @file nimrtc/engine/engine.hpp
 * @brief NimRTCEngine — top-level composable engine that wires modules.
 *
 * P1.1 implementation:
 *   - Uses PluginRegistry to create ICE transport + SDP + RTP + JB + Audio3A
 *     plugin instances at open() time (ADR-001 wiring).
 *   - BWE (AIMD) and Scheduler (strict-priority) plugins are created via
 *     PluginRegistry and injected into the ICE transport.
 *   - H.264 video codec plugin is resolved via PluginRegistry at open().
 *   - Generates RFC 8829-conformant SDP offers and parses answers.
 *   - Drives the wire protocol on tick() / drain callbacks.
 *   - Wires DTLS handshake + SRTP encryption + Opus codec.
 *
 * ## Plugin wiring (ADR-001)
 *
 * Plugins are selected by string ID via EngineConfig fields. The
 * default IDs match what the built-in plugins register under in their
 * `register_default_plugins()` entry points:
 *
 *   cfg.transport_name    = "ice";       // nimrtc::ice::register_default_plugins()
 *   cfg.jb_name         = "adaptive";   // nimrtc::jb::register_default_plugins()
 *   cfg.audio3a_name    = "webrtc_apm";// nimrtc::audio3a::register_default_plugins()
 *   cfg.codec_name      = "opus";      // nimrtc::opus::register_default_plugins() (if enabled)
 *   cfg.bwe_name        = "aimd";      // nimrtc::bwe::register_default_plugins()
 *   cfg.scheduler_name   = "strict_priority"; // nimrtc::sched::register_default_plugins()
 *   cfg.video_codec_name = "h264";     // nimrtc::h264::register_default_plugins()
 *
 * ## Modules that are NOT pluggable (v1.2.0, remediation plan §2.1)
 *
 * RTP and SDP are **not** replaceable.  `plugins::IRTP` / `plugins::ISDP`
 * and their registry slots still exist (removing published public
 * headers is a breaking change that needs its own version cycle), but
 * the engine does not route through them:
 *
 *   - RTP packetisation runs on the concrete `rtp::PacketBuilder` on
 *     the per-packet hot path, so the compiler can inline it.
 *   - SDP handling uses `sdp::Munger`'s per-attribute API, which the
 *     `ISDP` interface does not express.
 *
 * Therefore `EngineConfig` has **no** `rtp_name` / `sdp_name` knob —
 * a knob that is never read is a lie.  See ADR-025.
 *
 * Open() calls `core::register_all_default_plugins()` first, so callers
 * normally do not need to do anything to populate the registry.
 *
 * ## Per-symbol stability annotations (v0.14.x PER-SYMBOL-CLASSIFY)
 *
 * The v0.13.0 sweep marked this header at the file level
 * (`NIMRTC_API_STABLE` once on `EngineConfig` / `AudioCodecConfig` /
 * `NimRTCEngine`). The v0.14.x follow-up annotates the
 * most-instantiated public methods of `NimRTCEngine` individually
 * so callers can reason about per-symbol stability:
 *
 *   - Lifecycle (`open()` / `pre_open()` / `close()` / `is_open()`) —
 *     STABLE. The four fundamental engine lifecycle entry points; every
 *     caller invokes at least one of them.
 *   - Core payload (`send_audio()` / `create_offer()` /
 *     `process_remote_sdp()` / `create_data_channel()`) — STABLE.
 *     The core SDP / data-channel / audio emission contract.
 *   - Video (`start_video()` / `stop_video()` / `send_video()`) —
 *     UNSTABLE. The video API is still P1.1 / R3 scope; the surface
 *     may shift in a v0.15.x follow-up before v1.0.0 final.
 *   - Accessors (`set_on_*()` / ICE diagnostics / state inspect) —
 *     STABLE. Simple std::function setters and diagnostic readbacks.
 *
 * The macro expands to nothing in default builds; it becomes load-bearing
 * when the host app opts into `NIMRTC_ENABLE_API_STABILITY_ANNOTATIONS=1`,
 * at which point `NIMRTC_API_UNSTABLE` emits the cross-compiler
 * `[[deprecated]]` attribute. Per ADR-015 §Decision 3: v0.x → v1.0.0
 * may mark symbols DEPRECATED but does not REMOVE any.
 *
 * @note P1 — DTLS-SRTP keying material is now derived after the DTLS
 *       handshake completes; SRTP protects RTP in both directions.
 */

#ifndef NIMRTC_ENGINE_ENGINE_HPP
#define NIMRTC_ENGINE_ENGINE_HPP

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <nimrtc/core/api_version.hpp>
#include <nimrtc/core/bytes.hpp>          // core::ByteSpan (the DTMF receive seam)
#include <nimrtc/core/stats_registry.hpp>  // core::StatSnapshot / StatsDelta
                                           // (plan Track S / S1)
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Plugin-seam headers only — engine is a composition layer and must NOT
// pull in concrete module headers (Layout Invariant 4 + ADR-001).
// Applications get the full set transitively via nimrtc::engine's CMake
// PUBLIC deps on the concrete modules, so callers that want concrete
// types can still include them themselves.
#include <nimrtc/core/registry.hpp>     // PluginRegistry (Layout Invariant 6)
#include <nimrtc/plugins/transport.hpp>
#include <nimrtc/plugins/ice_transport.hpp>
#include <nimrtc/plugins/audio3a.hpp>
#include <nimrtc/plugins/audio_decoder.hpp>
#include <nimrtc/plugins/audio_receiver.hpp>
// v1.4 D1 (ADR-040): the two audio-device seams — the capture device
// (microphone) and the playback device (loudspeaker).  The engine
// resolves both through the registry's typed slots and pumps the frames
// itself; it never includes the `audio_device` module's headers
// (Layout Invariant 4).
#include <nimrtc/plugins/audio_sink.hpp>
#include <nimrtc/plugins/audio_source.hpp>
#include <nimrtc/plugins/codec.hpp>
#include <nimrtc/plugins/dtmf.hpp>          // v1.2.0 (session plan D1/D2) — RFC 4733 seam
#include <nimrtc/plugins/net_feedback.hpp>   // v1.2.0 M1 (F2) — feedback collector seam
#include <nimrtc/plugins/session.hpp>         // v1.2.0 (session plan N1/T1) — session seam
// Remote-desktop plan A1: the capture-*device* seam.  Distinct from the
// source seam below: a capture device enumerates and negotiates, while a
// source is a plain frame stream.
#include <nimrtc/plugins/video_capture.hpp>
#include <nimrtc/plugins/video_source.hpp>
#include <nimrtc/plugins/video_sink.hpp>
// Remote-desktop plan D1: the video rate-controller seam.
#include <nimrtc/plugins/video_bitrate_controller.hpp>
#include <nimrtc/plugins/video_pipeline.hpp>
#include <nimrtc/plugins/video_codec.hpp>
// The borrowed combined view over the split codec seam — it is what the
// deprecated `video_codec()` accessor hands out (remote-desktop plan B1 /
// ADR-015 Decision 3).
#include <nimrtc/plugins/video_codec_view.hpp>
// Remote-desktop plan A10: the capture-*device* seam.  The engine
// resolves an `IVideoCaptureFactory` through the registry and pumps the
// device's frames into the encoder on its tick thread.
#include <nimrtc/plugins/video_capture.hpp>
#include <nimrtc/plugins/datachannel.hpp>
// Remote-desktop plan G1: the control-channel seam.  The engine drives
// the control plane through this interface and never includes the
// `rd_input` module's headers (Layout Invariant 4 / ADR-025).
#include <nimrtc/plugins/control_channel.hpp>
#include <nimrtc/plugins/qoe_collector.hpp>      // plan J3 / J6 — QoE seam
#include <nimrtc/plugins/xr_report.hpp>        // v1.2.0 (session plan X1) — RTCP XR seam

// The per-feature configuration owner headers (v1.4x V5 — the
// parallel-enablement slice).  Each holds the *grouped, read-only* view
// of one feature's configuration keys.
//
// Why they are separate headers: before V5 every feature's keys lived
// in `EngineConfig` right here, so `engine.hpp` was the one file that
// **every** slice had to touch — the R1–R6 write sets all named it, and
// slices the plan intended to run in parallel had to run serially.
// Moving each feature's keys to an owner header lets a later slice
// change that feature's configuration **without** naming `engine.hpp`
// in its write set.
//
// The flat `EngineConfig` fields stay where callers write them (moving
// them would be a breaking change — ADR-015); the grouped views below
// are **derived** from those flat fields and are read-only.
//
// @see docs/plan/v1.4x-loss-layers-plan.md §2 V5, §3.2.1
// @see specs/slices/v1-4x-parallel-enablement.md
#include <nimrtc/engine/fec_config.hpp>          // v1.4 R2 — FEC protection
#include <nimrtc/engine/redundancy_config.hpp>   // v1.4 R1 — RFC 2198 RED
#include <nimrtc/engine/simulcast_config.hpp>    // v1.4 R4 — RFC 8853 simulcast
#include <nimrtc/engine/svc_config.hpp>          // v1.4 R6 — VP9 SVC receive

// Forward declarations of concrete module types — full definitions live
// in module headers (e.g. <nimrtc/dtls/dtls.hpp>) and are pulled in by
// src/engine/src/engine.cpp.  This keeps engine.hpp free of concrete
// module dependency surface (Layout Invariant 4).
namespace nimrtc::sdp {
struct NIMRTC_API_STABLE SessionDescription;
} // namespace nimrtc::sdp

namespace nimrtc::rtp    { struct NIMRTC_API_STABLE PacketView; }
namespace nimrtc::jb     { class NIMRTC_API_STABLE JitterBuffer; }
namespace nimrtc::audio3a { class NIMRTC_API_STABLE IAudio3A; }
namespace nimrtc::dtls   {
enum class NIMRTC_API_STABLE DtlsState : std::uint8_t;
class NIMRTC_API_STABLE DtlsSession;
class NIMRTC_API_STABLE DtlsSessionWolfSSL;
}
namespace nimrtc::srtp   { class NIMRTC_API_STABLE SrtpContext; }
#ifdef NIMRTC_HAS_OPUS
namespace nimrtc::opus   { class NIMRTC_API_STABLE Encoder; class Decoder; }
#endif
namespace nimrtc::plugins {
class NIMRTC_API_STABLE IVideoCodec;
}

// Forward declaration of the engine-internal per-stream state.  The
// definition lives in the PRIVATE header `src/engine/src/video_stream_set.hpp`
// (remote-desktop plan H1 / H2); the public header only needs the name so
// that a private helper can take a pointer to it (Layout Invariant 4 — the
// public header includes no engine-internal header).
namespace nimrtc::engine::detail {
struct VideoStream;
struct VideoEncoding;

/** The engine's FEC state (v1.4 R2 — FEC slice).
 *
 *  The sender's budget and the receiver's group buffer, in one
 *  engine-private state behind the `plugins::IRedundancyCodec` seam.
 *  The definition lives in `src/engine/src/engine_fec_state.hpp`; the
 *  public header only needs the name so that the engine can hold a
 *  pointer to it (Layout Invariant 4 — no concrete module header). */
struct FecState;

/**
 * @brief Which door raised a receiver feedback report.
 *
 * The two doors mean different things:
 *
 *   - **the loss door** — the jitter buffer saw a frame it could not
 *     assemble, so the picture is incomplete;
 *   - **the decode-failure door** — the decoder refused a frame that
 *     assembled perfectly, so the bitstream is undecodable.
 *
 * Before v1.3 Q4 both doors vanished into the same merged pending
 * report, so a host could not tell "the network is lossy" from "the
 * decoder cannot decode what it is being sent" — the two call for
 * completely different fixes.
 *
 * The definition (and the enumerators) live in the engine-private
 * `src/engine/src/engine_feedback_guard.hpp`; this is only the
 * forward declaration the public header needs.
 */
enum class FeedbackSource : std::uint8_t;
} // namespace nimrtc::engine::detail

namespace nimrtc::engine {

/** The plugin id of the built-in QoE collector (plan J3 / J6).
 *
 *  The `rd_qoe` module registers its factory under this id.  It is the
 *  default value of `EngineConfig::qoe_collector_name`, so a session
 *  that says nothing about QoE still gets the metrics a remote-desktop
 *  session is judged by.
 *
 *  The module is **optional**: a build without it has no factory under
 *  this id, and the engine degrades gracefully instead of failing
 *  `open()`.  A host that wants to be explicit about the degradation
 *  can check `core::PluginRegistry::get_qoe_collector(...)` before
 *  opening the engine. */
NIMRTC_API_STABLE inline constexpr std::string_view kDefaultQoeCollectorId =
    "rd-qoe";

// ---------------------------------------------------------------------------
// Config
// ---------------------------------------------------------------------------

/** Parameters for the audio codec advertised in the SDP and used for
 *  encoding / decoding.  Defaults match RFC 7587 Opus.
 *  When NIMRTC_HAS_OPUS is not defined, the engine ignores codec_name and
 *  falls back to the first statically-linked codec plugin (e.g. PCMU). */
struct NIMRTC_API_STABLE AudioCodecConfig {
    /** RTP payload type number.  RFC 7587 uses 111 for Opus.
     *  WebRTC mandatory: 0 (PCMU) and 8 (PCMA). */
    std::uint8_t  payload_type  = 111;

    /** Encoding name per RFC 4855 / IANA registry, e.g. "opus", "PCMU", "PCMA". */
    std::string   encoding      = "opus";

    /** Audio sampling rate in Hz. Opus = 48000; PCMU/PCMA = 8000. */
    std::uint32_t clock_rate    = 48000;

    /** Number of audio channels. Opus stereo = 2; narrowband codecs = 1. */
    std::uint8_t  channels      = 2;

    /** fmtp (format parameters) string, e.g. "minptime=10;useinbandfec=1".
     *  Empty string means no a=fmtp line is emitted. */
    std::string   fmtp;
};

/** One TURN credential set, as the host's provider hands it to the engine.
 *
 *  This is the engine's own shape — deliberately **not** `nimrtc::ice::TurnServer`:
 *  the engine's public header must not include the ICE module's concrete
 *  headers (Layout Invariant 4 / ADR-025), so the seam the slice adds lives
 *  here, and `src/engine/src` translates it to the plugin seam when it
 *  applies the credentials.
 */
struct NIMRTC_API_STABLE TurnCredentials {
    /** TURN server address (hostname or IP). */
    std::string host;

    /** TURN server port.  0 = the default (TURN/UDP 3478). */
    std::uint16_t port = 3478;

    /** Username.  Empty = anonymous allocation (RFC 5766 allows it). */
    std::string username;

    /** Password.  Empty = anonymous allocation. */
    std::string password;

    /** The transport the server is reached over.  Default `Udp` (every
     *  TURN server supports it). */
    plugins::TurnTransport transport = plugins::TurnTransport::Udp;

    /** TURN/TLS SNI / certificate hostname.  Empty = use `host`. */
    std::string tls_server_name;

    /** TURN/TLS peer-certificate verification switch (v1-turn-tls-trust,
     *  ADR-037).  Default `true`.
     *
     *  `false` = **explicitly** skip verifying the server's certificate.
     *  Only for test relays / self-signed relays / a trusted network: the
     *  host that switches it off gives up the "the relay is who it says
     *  it is" guarantee and can never get it back for that credential set.
     *  Setting `false` with a non-empty `turn_tls_ca_file` is
     *  contradictory — the `ca_file` is ignored (verification is off, so
     *  there is nothing to anchor it to). */
    bool turn_tls_verify_peer = true;

    /** TURN/TLS trust-anchor file (a PEM path, v1-turn-tls-trust,
     *  ADR-037).  Empty = load no trust anchors.
     *
     *  With `turn_tls_verify_peer = true`, an empty value means "no
     *  certificate is accepted" — the failure mode is a **rejected
     *  handshake**, which is different from `verify_peer = false`
     *  (which does not verify at all).  A host that wants to trust a
     *  self-signed relay hands it a `ca_file` holding that relay's
     *  certificate as a trust anchor. */
    std::string turn_tls_ca_file;
};

/** The credentials-provider callback type (v1.4 N7, ADR-032).
 *
 *  The engine calls it when it **needs** credentials — before candidate
 *  gathering (`open()`) and after every N3 reconnection restart.  Return
 *  `false` to say "no credentials right now" (the engine continues without
 *  TURN); return `true` with a non-empty `out->host` to hand one set over.
 *
 *  A raw function pointer (not `std::function`), because this public
 *  header must stay ABI-stable across releases (ADR-015): the ABI of
 *  `std::function` is not part of the stability promise.  This matches the
 *  shape of the engine's other callback seams.
 *
 *  **Threading**: the callback runs on the engine's tick thread — the same
 *  thread set_on_ice_recovery fires on.  It must not block, and must not
 *  re-enter the engine.
 */
using NIMRTC_API_STABLE TurnCredentialsProvider = bool (*)(void* ctx,
                                                           TurnCredentials* out) noexcept;

struct NIMRTC_API_STABLE EngineConfig
    : public RedundancyConfigKeys,
      public FecConfigKeys,
      public SimulcastConfigKeys,
      public SvcConfigKeys {
    // ---- Plugin selection (ADR-001: look up by string ID in PluginRegistry) ----

    /** ITransport plugin name. Default = "ice". */
    std::string transport_name = "ice";

    /** Transport-stack factory id (the `ITransportStackFactory` seam).
     *
     *  Default = "webrtc-classic".  When this is non-empty it acts as an
     *  **explicit user override**: it wins over the `CapabilitySelector`
     *  rule that `transport_strategy_name` would otherwise resolve to.
     *  Set it to "" to let the Selector decide (the normal case).
     *
     *  @see `EngineConfig::transport_strategy_name`. */
    std::string transport_stack_name;

    /** SCTP socket factory id (the `sctp::ISctpSocketFactory` seam).
     *  Default = "stub" — the only registered SCTP backend since v1.2.0
     *  (plan E7 deleted the usrsctp backend and its vendored tree).
     *  (The former default "usrsctp" resolved to no registered factory,
     *  so every stack was built with a null SCTP component.) */
    std::string sctp_socket_name = "stub";

    /** Raw-UDP datagram factory id (the `raw_udp::IRawUdpFactory` seam).
     *  Empty = the raw-UDP bypass is disabled (the default). */
    std::string raw_udp_name;

    /** SRTP crypto backend factory id (the `plugins::ISrtpBackendFactory`
     *  seam).  Default = "libsrtp" — the vendored libsrtp2 backend.
     *  A third-party backend (e.g. an SM4-GCM national-crypto backend)
     *  registers under its own id and is selected here.
     *
     *  An unknown id is a **hard failure** at `open()` time
     *  (`kEngineInvalidParam`) — the engine does not fall back to
     *  libsrtp behind the user's back.
     *
     *  **Empty = "do not resolve a crypto backend"** — the host drives the
     *  SRTP layer itself.  This is a pre-existing contract, and
     *  `srtp_profile` does not change it: a known profile never switches
     *  the backend back on behind the host's back.
     *
     *  @see `plugins/srtp_backend.hpp`. */
    std::string srtp_backend_name = "libsrtp";

    /** SRTP protection profile (RFC 5764 wire profile name).
     *  Default = "SRTP_AES128_CM_SHA1_80" (RFC 5764's mandatory profile).
     *
     *  **This is a wire profile name, not a backend id** and not a seam
     *  id.  The three are different namespaces:
     *
     *  | wire profile name        | seam id              | backend id   |
     *  |--------------------------|----------------------|--------------|
     *  | `SRTP_AES128_CM_SHA1_80` | `kAes128CmSha1_80=0` | `"libsrtp"`  |
     *  | `SRTP_AES128_GCM`        | `kAes128Gcm_128=2`   | `"libsrtp"`  |
     *  | `SRTP_SM4_GCM`           | `kSm4Gcm=4`          | `"gmssl-sm4"`|
     *
     *  The engine resolves the wire profile name to a (backend, suite)
     *  pair and **requires them to agree**; the same profile name is
     *  what the DTLS handshake must negotiate (RFC 5764 `use_srtp`).
     *
     *  **When `srtp_profile` names a known profile, `srtp_backend_name`
     *  is ignored** -- the profile decides the backend.  (The engine
     *  cannot tell "the user explicitly set `libsrtp`" from "the user
     *  left it at its default", so it does not attempt to detect the
     *  contradiction; the profile wins and `srtp_backend_name` only
     *  applies to profiles the engine does not know.)
     *
     *  The one exception: an **empty** `srtp_backend_name` keeps its
     *  pre-existing meaning ("do not resolve a crypto backend -- the
     *  host drives the SRTP layer itself"); a known profile does not
     *  switch the backend back on behind the host's back.
     *
     *  An unknown name is a **hard failure** at `open()` time
     *  (`kEngineInvalidParam`) -- the engine does not fall back to
     *  AES-128-CM behind the user's back.
     *
     *  @see `docs/adr/ADR-081-sm4-gcm-srtp-profile.md` §5.
     *  @see `docs/adr/ADR-082-dtls-use-srtp-negotiation-and-gmssl-patch-carrier.md`.
     */
    std::string srtp_profile = "SRTP_AES128_CM_SHA1_80";

    /** IJB plugin name. Default = "adaptive". */
    std::string jb_name = "adaptive";

    /** IAudio3A plugin name.
     *  Default = "webrtc_apm" (real WebRTC Audio Processing Module —
     *  AEC/ANS/AGC2/VAD/HPF via webrtc_audio_processing).
     *  When NIMRTC_VENDORED_WEBRTC_APM is OFF or the prebuilt `.a` is
     *  missing, WebRtcPluginFactory transparently falls back to
     *  NullAudio3A so the engine still works.  Set to "" to disable 3A
     *  entirely (raw passthrough). */
    std::string audio3a_name = "webrtc_apm";

    /** ICodec plugin name. Default = "opus". */
    std::string codec_name = "opus";

    /** Audio codec parameters for the SDP offer and send_audio().
     *  Defaults to RFC 7587 Opus (payload type 111, 48 kHz, stereo).
     *  When opus is not available (NIMRTC_HAS_OPUS undefined), set to
     *  { .payload_type=0, .encoding="PCMU", .clock_rate=8000, .channels=1 }
     *  for WebRTC-mandatory narrowband fallback. */
    AudioCodecConfig audio_codec;

    // ---- DTLS backend selector (Transport PAL Slice 4 / TPAL-4, v0.11.0) ----
    //
    // Resolved at engine.open() time through the typed
    // `core::PluginRegistry::get_dtls_session(id)` slot populated by
    // `nimrtc::dtls::register_default_plugins()` (and any user-registered
    // `IDtlsSessionFactory`). When empty, the engine falls back to the
    // built-in wolfSSL factory at id="wolfssl", so every v0.10.x caller
    // that left this field default-valued stays source-compatible.
    //
    // To plug in a 国密 / OpenSSL / BoringSSL / mbedTLS / custom backend:
    //   1. Provide an IDtlsSessionFactory (matching the contract in
    //      <nimrtc/dtls/dtls_session_factory.hpp>) that hands out
    //      unique_ptr<IDtlsSession> instances.
    //   2. Register it once at program startup:
    //        core::PluginRegistry::instance().register_dtls_session(
    //            "guomi_sm4", &my_factory);
    //   3. Select it per-engine via the field below — empty means
    //      the default ("wolfssl") wins:
    //        EngineConfig cfg;
    //        cfg.dtls_name = "guomi_sm4";   // selects the 国密 backend
    //
    // Unknown ids surface as `kEngineInternal` via `on_error_` and
    // `open()` returns non-zero — the engine does NOT silently fall
    // back to "wolfssl" (that would mask integrator typos).
    std::string dtls_name;

    // ---- The remote-desktop control channel (plan G1 / G2) --------------
    //
    // The control plane — the operator's mouse moves, key presses and the
    // liveness heartbeat — needs a path of its own, because a control
    // message that sits behind a 15 Mbps video stream is a control
    // message that arrives too late to be useful.
    //
    // The plan names two paths:
    //
    //   - **G1** — a NimRTC-native control channel over the DTLS
    //     application-data seam.  The DTLS session already exposes
    //     `send_app_data()` / `take_app_data()`, and the record layer
    //     keeps the record boundaries intact, so the channel costs no
    //     transport work at all.  This is the interim path, and it is
    //     the default.
    //   - **G2** — the same channel riding the transport session's
    //     **control stack**, so the control plane has its own
    //     ICE-selected pair and therefore its own congestion-control
    //     domain.
    //
    // The channel itself is resolved through the registry's
    // control-channel slot, so the engine never includes a concrete
    // module's header (Layout Invariant 4 / ADR-025).  The built-in
    // implementation lives in `src/modules/rd_input/` and registers
    // under the id `"control-channel"`.

    /** The control-channel plugin id (plan G1).
     *
     *  The id names the *factory* the engine resolves through
     *  `core::PluginRegistry::get_control_channel(...)`.  The built-in
     *  implementation registers under `"control-channel"`.
     *
     *  Empty means "no control channel": the control plane is disabled
     *  and `send_control_message()` reports `kErrNotReady`.  It is empty
     *  by default, so a session that does not want a control plane does
     *  not pay for one.
     *
     *  An unknown id is a hard error at `open()` time — the engine does
     *  not silently fall back to another backend (a typo'd id would
     *  otherwise mask an integrator error). */
    std::string control_channel_name;

    // ---- The QoE collector (remote-desktop plan J3 / J6) ------------------
    //
    // The quality-of-experience metrics — the freeze count, the
    // end-to-end latency percentiles, the sharpness proxy and the
    // input-to-photon latency — are what a remote-desktop session is
    // actually judged on.  They are computed by the `rd_qoe` module and
    // reached through the `plugins::IQoeCollector` seam, so the engine
    // never includes a concrete module's header (Layout Invariant 4 /
    // ADR-025).
    //
    // The collector is **on by default**: a remote-desktop session is
    // judged on exactly these metrics (the freeze count, the latency
    // percentiles, the input-to-photon latency), and a host should not
    // have to name a plugin to learn them.  The default costs one
    // bounded reservoir (see `qoe_config` below), and a build without
    // the `rd_qoe` module simply does without it.

    /** The QoE-collector plugin id (plan J3 / J6).
     *
     *  The id names the *factory* the engine resolves through
     *  `core::PluginRegistry::get_qoe_collector(...)`.  The built-in
     *  implementation registers under `"rd-qoe"`, which is therefore
     *  the **default**: a session that says nothing gets the built-in
     *  collector.
     *
     *  **Empty means "no QoE collector"**: the metrics are not measured
     *  and `Stats::qoe` carries only the frame counters.  That is the
     *  explicit way to opt out — a session that measures the latency
     *  percentiles does not want to pay for the reservoir, and the
     *  name is the only place that says so.
     *
     *  A **named** id that does not resolve is a hard error at
     *  `open()` time — the engine does not silently fall back (a typo'd
     *  id would otherwise mask an integrator error).
     *
     *  The one exception is the default id itself: when the `rd_qoe`
     *  module is not in the build there is no factory to resolve, and
     *  that is *not* an error — the metrics are simply not measured.
     *  A host that named `"rd-qoe"` explicitly in a build without the
     *  module gets the same graceful degradation, because the id
     *  names a module that is optional by construction. */
    std::string qoe_collector_name = "rd-qoe";

    /** Whether the QoE collector is resolved at all (plan J3 / J6).
     *
     *  The switch is the **explicit** way to turn the metrics off.  It
     *  wins over the name: a host that sets it to false gets no
     *  collector, whatever `qoe_collector_name` says -- the metrics
     *  are not measured and `Stats::qoe` carries only the frame
     *  counters (the presented / dropped counts, which the engine
     *  keeps anyway).
     *
     *  It exists because the *name* is a poor switch for a program that
     *  builds its configuration from a profile file: emptying a string
     *  to mean "off" is easy to get wrong, while a boolean is not.
     *
     *  **On by default.**  A remote-desktop session is judged on
     *  exactly these metrics, and a host should not have to name a
     *  plugin to learn them. */
    bool qoe_collector_enabled = true;

    /** The collector's configuration (plan J3 / J6).
     *
     *  The reservoir sizes are the collector's **memory bound**: the
     *  latency percentiles are computed over the most recent N samples
     *  and the running maximum is kept separately, so a session that
     *  runs for hours cannot grow the process's memory.
     *
     *  Ignored when `qoe_collector_name` is empty. */
    plugins::QoeConfig qoe_config;

    /** The plugin id of the render clock — the video half of the
     *  A/V-sync correction (v1.3 Q6, remote-desktop plan R3).
     *
     *  The `video_sync` module registers its factory under this id.  It
     *  is the default value, so a session that says nothing about the
     *  A/V sync still gets the correction — the picture is held back or
     *  dropped to match the sound.
     *
     *  **Empty means "no render clock"**: every frame is presented
     *  unchanged, which is the pre-v1.3 behaviour.  That is the
     *  explicit way to opt out.
     *
     *  A **named** id that does not resolve is a hard error at
     *  `open()` time — the engine does not silently fall back.
     *
     *  The one exception is the default id itself: when the
     *  `video_sync` module is not in the build there is no factory to
     *  resolve, and that is *not* an error — the picture is presented
     *  unchanged.  The module is optional by construction. */
    std::string video_sync_controller_name = "render-clock";

    /** The transport the control channel rides (plan G1 / G2).
     *
     *  - `kDtlsAppData` — the media stack's DTLS application-data seam
     *    (plan G1).  The default: it needs no extra transport work and
     *    it is measurably lower-latency than the DataChannel path,
     *    because the payload does not go through a QUIC stream's
     *    framing and flow control.
     *  - `kRawUdp` — the control stack's raw-UDP datagram path (plan
     *    G2).  Used when the profile asked for a **separate control
     *    stack**: the control plane then has its own ICE-selected pair
     *    and therefore its own congestion-control domain, so a saturated
     *    video path cannot starve it.  The raw-UDP path is **not**
     *    encrypted by DTLS — it is a raw datagram path — so it is only
     *    used when the host explicitly asked for it.
     *  - `kDataChannel` — a DataChannel (plan G3's transport).  The
     *    browser-interoperable path; it needs the DTLS-SCTP association
     *    that plan G1b describes, so it is not the default and is
     *    currently honoured only when a host wires one up itself.
     *  - `kAuto` — let the engine pick: the raw-UDP control path when
     *    the session has one, the DTLS app-data seam otherwise.
     *
     *  A transport the session cannot provide is a hard error at
     *  `open()` time, not a silent downgrade: a host that asked for
     *  G2's separate domain must be told when it did not get one. */
    plugins::ControlChannelTransport control_channel_transport =
        plugins::ControlChannelTransport::kDtlsAppData;

    /** The per-message lifetime of the control plane's DataChannel, in
     *  milliseconds (v1.5, p3-webtransport-pr).  Consumed only when
     *  `control_channel_transport == kDataChannel`.
     *
     *  The control plane is the latency-critical one: an operator's
     *  mouse move that arrives 200 ms late is worse than one that never
     *  arrives, because it moves the cursor backwards.  A finite
     *  lifetime lets the old messages expire while the channel stays
     *  open, so the newest input event always gets through.
     *
     *  0 = unlimited (the reliable behaviour, which is the default).
     *  The lifetime is honoured only when the control DataChannel is
     *  created in a partial-reliability mode; see
     *  `control_channel_reliability`. */
    std::uint16_t control_channel_max_packet_lifetime_ms = 0;

    /** The reliability mode of the control plane's DataChannel
     *  (v1.5, p3-webtransport-pr).  Consumed only when
     *  `control_channel_transport == kDataChannel`.
     *
     *  Default `kReliableOrdered`: the control plane must not lose an
     *  operator's click.  `kPartialReliableTTL` is what makes
     *  `control_channel_max_packet_lifetime_ms` act. */
    plugins::DataChannelReliability control_channel_reliability =
        plugins::DataChannelReliability::kReliableOrdered;

    /** The largest control message the engine will send or accept, in
     *  bytes.  0 = the default (64 KiB).
     *
     *  A message over the limit is refused on the send side and rejected
     *  on the receive side — never truncated.  A truncated input event is
     *  a *wrong* input event, which is worse than a missing one. */
    std::size_t control_channel_max_message_bytes = 0;

    // ---- The dead-man watchdog (plan G6, embodied-AI P0) ----------------
    //
    // A robot that keeps executing the last command after the link dies is
    // the failure this watchdog exists to prevent.  When it is enabled and
    // the control channel is active, the engine trips once the peer's
    // liveness heartbeats (`send_control_heartbeat()`) stop arriving for
    // `deadman_timeout_ms`, reports the trip exactly once through
    // `set_on_deadman()`, and reports one recovery when the next
    // heartbeat arrives.
    //
    // Default OFF: a session without a control plane has nothing to
    // watch, and no existing host may change behaviour.

    /** Enable the dead-man watchdog. */
    bool deadman_enabled = false;

    /** The dead-man timeout in milliseconds.  0 = the default (1000 ms)
     *  when `deadman_enabled` is true. */
    std::uint32_t deadman_timeout_ms = 0;

    // ---- Transport config (forwarded to ITransport::open) ----

    /** ICE binding address. Empty = "0.0.0.0" (any IPv4). */
    std::string local_bind_address;

    /** STUN server, e.g. "stun.l.google.com" — empty = skip STUN gathering. */
    std::string stun_server_host;
    std::uint16_t stun_server_port = 3478;

    /** The connectivity profile: which traversal the engine reaches for.
     *
     *  A **profile** is a named set of connectivity defaults — STUN on or
     *  off, whether TURN/TLS is used when credentials are available,
     *  whether TCP is tried after UDP fails.  The point is that a host
     *  says *what kind of session* it wants ("a conference call", "a
     *  remote desktop session") rather than spelling out the traversal
     *  policy itself.
     *
     *  The default, `"auto"`, means **on** (plan D6-1):
     *
     *    - STUN is configured (RFC 8489) — unless this field's profile
     *      says otherwise or the host set `stun_server_host` itself;
     *    - TURN/TLS is used when credentials are available (RFC 6062);
     *    - TCP is tried after UDP fails (RFC 6544, RFC 8656 §12);
     *    - the reconnection policy (plan N3) stands by.
     *
     *  **The host's explicit settings always win.**  The profile fills
     *  in the keys the host left alone; it never overrides a key the
     *  host set.  A host that sets `stun_server_host` keeps its server,
     *  and a host that calls `add_turn_server()` keeps its TURN servers.
     *
     *  An unknown profile name is **not** an error: the engine falls
     *  back to `"auto"` and says so in the log.  A profile is a
     *  convenience, not a contract, and a typo should not stop a
     *  session from starting. */
    std::string connectivity_profile = "auto";

    /** Reconnection policy (v1.4 N3).
     *
     *  "auto" (default) — the engine manages reconnection: when ICE goes
     *  down it restarts ICE on its own, bounded by a grace window, an
     *  exponential backoff (1 / 2 / 4 / 8 s) and a sliding budget
     *  (5 restarts per 10 minutes), and tells the host through
     *  `set_on_ice_recovery` that a fresh offer should be sent.
     *
     *  "off" — the engine does nothing on an ICE drop; the host owns
     *  reconnection and calls `restart_ice()` itself.
     *
     *  An unknown name is treated as "off" (ADR-031 §2.2) — the opposite
     *  of `connectivity_profile`'s fallback, and deliberate: a mistyped
     *  key must not arm the engine to restart ICE at a moment the host did
     *  not expect. */
    std::string ice_recovery_policy = "auto";

    /** TURN credentials provider (v1.4 N7, ADR-032).
     *
     *  When set, the engine **pulls** a credential set from this callback
     *  at the two moments a TURN server is (re)configured: before
     *  candidate gathering (`open()`) and after every N3 reconnection
     *  restart — because the issued credentials carry a TTL and may have
     *  expired while the session was down.
     *
     *  The pull only happens when the host added **no static** TURN server
     *  with `add_turn_server()`: an explicit server list wins over the
     *  provider (the provider is not consulted).  A pull that yields
     *  nothing leaves the session running without TURN.
     *
     *  Empty = the engine does not pull credentials (today's static
     *  `add_turn_server()` path is unchanged).  `turn_credentials_ctx` is
     *  passed back to the callback verbatim. */
    TurnCredentialsProvider turn_credentials = nullptr;
    void* turn_credentials_ctx = nullptr;

    /** Local UDP port range for ICE. 0 = OS picks.
     *
     *  Leave both at 0 (the default) unless you have a specific reason
     *  not to.  The OS-assigned ephemeral port is the safest choice:
     *
     *   - Windows runners hand out *excluded* port ranges (Hyper-V / HNS
     *     reservations).  A bind inside one fails with WSAEACCES (errno
     *     10013), so a pinned range that worked yesterday can fail today
     *     with no change on your side.  The kernel's ephemeral
     *     allocation never picks an excluded port.
     *   - A pinned range is a cross-process collision risk: two sessions
     *     on the same host that pick the same range silently steal each
     *     other's STUN packets.
     *
     *  Two engines in one process do NOT need disjoint ranges: an
     *  ephemeral-port request gives each engine its own socket on its
     *  own port.  (Non-overlapping ranges are only required if you pin
     *  fixed ranges for both.) */
    std::uint16_t local_port_range_begin = 0;
    std::uint16_t local_port_range_end   = 0;

    // ---- Audio config ----

    /** PCM sample rate / channels. */
    std::uint32_t pcm_sample_rate_hz = 48000;
    std::uint8_t  pcm_channels = 1;

    /** Duration of one outbound audio RTP packet, in milliseconds.
     *
     *  One packet carries exactly one Opus frame of this duration
     *  (RFC 7587 code 0 framing), so the value must be one of the Opus
     *  frame sizes (RFC 6716 §4): 10, 20, 40 or 60 ms.  Default 20 ms
     *  — the value every browser uses.
     *
     *  The RTP timestamp advances by this duration per packet, whether or
     *  not the packet was actually emitted, so a dropped frame leaves a
     *  gap in the sequence number but never a gap in the media clock.
     */
    std::uint16_t audio_ptime_ms = 20;

    /** Explicit SSRC for the outbound audio stream.
     *
     *  0 (the default) means "choose one": the engine then draws a
     *  per-engine SSRC from a per-process seed, so two engines in one
     *  process never share an SSRC.  Set an explicit value to make the
     *  stream reproducible (tests, or a host that manages SSRCs itself).
     *
     *  The value the engine uses is the one it advertises in the SDP
     *  (`a=ssrc:`) and the one it stamps into every outbound RTP header
     *  — the two cannot drift apart.
     */
    std::uint32_t audio_ssrc = 0;

    // ---- Audio device config (remote-desktop plan D1) ----

    /** IAudioSource plugin id — the audio *capture* device seam.
     *
     *  Empty = the host feeds PCM itself via `send_audio()` — today's
     *  behavior, unchanged.  `"none"` = explicit opt-out (no device is
     *  opened, and the engine does not fail for device reasons).
     *  `"auto"` = the platform default audio backend, resolved at run
     *  time ("portaudio" when usable, else "synthetic").  Any other
     *  value names a specific registered backend id.
     *
     *  An `"auto"` backend whose `open()` fails is **not** an error:
     *  the engine warns and degrades to "no capture device" — a host
     *  with no microphone is a normal machine, not a misconfiguration.
     *  An explicit id that fails to open is a hard error, exactly like
     *  the video side's non-empty `video_capture_name`.
     *
     *  @see `plugins/audio_source.hpp`. */
    std::string audio_source_name;

    /** The capture request handed to the audio-source plugin.
     *
     *  Empty by default — the backend picks its default input device
     *  and format.  After `open()` succeeds, the plugin reports the
     *  *actually negotiated* configuration through `config()`; read it
     *  back rather than assuming the request was granted.
     *
     *  @see `plugins::AudioSourceConfig`. */
    plugins::AudioSourceConfig audio_source_config;

    /** IAudioSink plugin id — the audio *playback* device seam.
     *
     *  Empty = the host plays decoded PCM itself (from the
     *  `on_audio_frame()` callback) — today's behavior, unchanged.
     *  `"none"` = explicit opt-out.  `"auto"` = the platform default
     *  audio backend, resolved like `audio_source_name`.  Any other
     *  value names a specific registered backend id.
     *
     *  The same degradation rule applies: an `"auto"` backend that
     *  fails to open degrades to "no playback device" with a warn; an
     *  explicit id that fails to open is a hard error.
     *
     *  @see `plugins/audio_sink.hpp`. */
    std::string audio_sink_name;

    /** The playback request handed to the audio-sink plugin.
     *
     *  Empty by default — the backend picks its default output device
     *  and format.  Read back `config()` after `open()` for the
     *  actually-negotiated configuration.
     *
     *  @see `plugins::AudioSinkConfig`. */
    plugins::AudioSinkConfig audio_sink_config;

    // ---- JitterBuffer config ----

    /** JitterBuffer fixed delay (ms). */
    int jb_initial_delay_ms = 40;
    int jb_min_delay_ms     = 10;
    int jb_max_delay_ms     = 200;

    // ---- Video plugin selection (R3-Batch: lookup by string ID) ----
    //
    // The engine DOES thread the video send and receive paths into the
    // RTP/DTLS/SRTP pipeline:
    //   send:    send_video() -> video_codec_ (encode) -> video_sender_
    //             (FU-A packetize) -> RTP header -> SRTP protect ->
    //             scheduler_ -> ICE.
    //   receive: ICE recv -> handle_rtp (PT demux) -> video_receiver_->push_rtp()
    //             (FU-A depacketize + jitter buffer) -> video_codec_ (decode)
    //             -> video_sink_ (render).
    //
    // What is deliberately NOT auto-wired is the video SOURCE: the source
    // runs its own cadence thread and IVideoCodec / IVideoSender are not
    // thread-safe, so the engine starts/stops the source (start_video() /
    // stop_video()) but the host is responsible for pulling frames and
    // pushing them through send_video().  See the "Video plugin accessors"
    // section further down for the full contract.
    //
    // Defaults match the IDs registered by `video_source::register_default_plugins()`,
    // `video_sink::register_default_plugins()`, and
    // `video_pipeline::register_default_plugins()`. Override here to
    // select alternate implementations (HW plugins register under
    // different ids; see `plugins::hw::*`).

    /** IVideoSource plugin id (e.g. "memory", or HW plugin id). */
    std::string video_source_name = "memory";

    /** IVideoCapture plugin id (the *device* capture seam).
     *
     *  Empty = the engine does not instantiate a capture device — the
     *  normal case, where the host feeds frames itself (or drives
     *  `IVideoSource` directly).  When non-empty, the engine resolves
     *  the factory at `open()` time and the resolved instance is
     *  reachable through the `video_capture()` accessor.
     *
     *  The literal `"auto"` is a *third* meaning added by the default
     *  device policy (v1-device-policy D3): resolve through the
     *  platform's default policy instead of naming one specific id.
     *  Which default is chosen follows D3-1 — `video_content_hint ==
     *  kText` selects the screen-capture backend, every other hint
     *  selects the camera backend.  A policy backend that this build
     *  does not register is **not** an error: the engine warns and
     *  degrades to "no capture device", unlike an unknown *explicit* id,
     *  which fires `kVideoCapturePluginMissing`.
     *
     *  The `IVideoCapture` seam is deliberately *separate* from
     *  `IVideoSource`: capture is a *device* (enumeration, format
     *  negotiation, region selection, dirty-rect metadata), while the
     *  source is a *frame stream*.  The engine's capture pump turns a
     *  capture frame into a source frame inline, so there is no
     *  intermediary adapter object between the device and the encoder.
     *
     *  @see `plugins/video_capture.hpp`. */
    std::string video_capture_name;

    /** The capture request handed to the capture-device plugin.
     *
     *  Empty by default (the device picks its own defaults: the primary
     *  display, its best format).  When the host fills it in, the
     *  engine checks the request against the device's advertised
     *  `CaptureCapabilities` **at `open()` time** and reports
     *  `kVideoCaptureUnsupported` when the combination is impossible —
     *  so a bad request is a clear diagnostic instead of a session that
     *  never produces a frame.
     *
     *  The frozen semantics of every field are documented in
     *  `plugins::CaptureConfig` and `plugins::CaptureCapabilities`. */
    plugins::CaptureConfig video_capture_config;

    /** Drive the encoder from the capture device automatically
     *  (remote-desktop plan A10 — the engine's internal pump).
     *
     *  When true (the default) *and* a capture device was resolved, the
     *  engine pops frames from the device's bounded queue **on the tick
     *  thread** and feeds them to the video encoder.  The host then
     *  never has to call `send_video()` for the capture device's frames:
     *  a capture plug-in plus an encoder produce an outbound RTP stream
     *  on their own.
     *
     *  The pump keeps the engine's single-threaded-orchestrator contract
     *  (RD-6): the capture *device* owns its own thread and fills the
     *  queue; the *engine* only ever touches the codec from `tick()`.
     *  That is why the codec is never called from a capture callback.
     *
     *  Set it to false to keep the explicit manual path: the host pulls
     *  the frames itself (through `video_capture()`) and pushes them
     *  through `send_video()`.  `send_video()` stays available either
     *  way — the pump is an *additional* source, not a replacement.
     *
     *  The flag only matters when `video_capture_name` is non-empty:
     *  with no capture device there is nothing to pump. */
    bool video_capture_pump = true;

    /** IVideoSink plugin id (v1-video-render-engine D2).
     *
     *  The value table (D2-4):
     *    `""`        today's behaviour, verbatim: equivalent to
     *                `"headless"` (count frames, drop pixels).
     *    `"auto"`    the platform renderer, resolved through the
     *                registry (Windows `d3d11` / macOS `metal` /
     *                Linux `egl`).  "auto" is a *recommendation*, not a
     *                requirement: when the platform backend cannot run
     *                (not registered, `open()` fails, no platform
     *                backend on this build) the engine degrades to
     *                `"headless"`, warns, and reports the reason in
     *                `Stats::video_sink_backend_reason` — `open()`
     *                never fails for "auto".
     *    `"none"`    explicit opt-out: no sink instance is created and
     *                the engine renders nothing (`video_sink()` returns
     *                null; `set_on_video_frame` still fires).
     *    `"headless"`  explicit "count frames but drop pixels".
     *    `"<id>"`    an explicit backend id (e.g. `"pinned"`, or any
     *                registered renderer).  Explicit ids are promises:
     *                an unknown id or an `open()` failure fails the
     *                session (`kVideoSinkPluginMissing` /
     *                `kVideoSinkOpenFailed`). */
    std::string video_sink_name   = "auto";

    /** Let the renderer put the decoded picture on the screen.
     *
     *  A presentation sink needs an output surface.  When the host
     *  supplies none, the renderer *can* build one itself (a Win32
     *  window, an `NSWindow`, a Wayland surface) — but that window is
     *  visible, and a window the caller never asked for is a surprise.
     *
     *  False (the default) means: no host window and no renderer-built
     *  one, so the sink runs offscreen — the presentation clock still
     *  ticks and the frames are still counted, but nothing appears on
     *  the desktop.  This is what a unit test, a benchmark, and a
     *  headless CI leg want.
     *
     *  True means: the renderer creates its own output window and the
     *  picture reaches the screen.  A viewer application sets this.
     *
     *  The flag is ignored when the host supplies its own window: the
     *  host's window always wins. */
    bool video_sink_viewport = false;

    /** IVideoBitrateController plugin id (remote-desktop plan D1).
     *
     *  The video rate controller owns the resolution / frame-rate /
     *  bitrate ladder.  The engine resolves it through the registry's
     *  video-bitrate-controller slot and pushes its level into the
     *  encoder's parameter set (plan D4).
     *
     *  Empty means "no controller": the encoder keeps the bitrate it
     *  was configured with, which is the pre-D4 behaviour. */
    std::string video_bitrate_controller_name;

    /** The ladder mode (remote-desktop plan D2 / D4).
     *
     *  `kQuality` holds the resolution and gives up bitrate first;
     *  `kSmoothness` holds the frame rate and gives up resolution
     *  first.  A remote-desktop profile selects the mode through
     *  configuration. */
    plugins::VideoLadderMode video_ladder_mode = plugins::VideoLadderMode::kQuality;

    /** The resolution floor for the screen-content legibility
     *  (remote-desktop plan D2), in pixels.  720 = "720p", 1080 =
     *  "1080p".  0 means "no floor".
     *
     *  The floor is *not* hard-coded: a hardware-encoding machine
     *  resolves a 1080p floor, a software-only one a 720p floor, and
     *  the profile states which. */
    std::uint32_t video_resolution_floor_height = 0;

    /** The bitrate the ladder starts from (the top rung), in bits per
     *  second. */
    std::uint32_t video_start_bitrate_bps = 0;

    /** IVideoReceiver plugin id (e.g. "reference"). */
    std::string video_receiver_name = "reference";

    /** IVideoSender plugin id (e.g. "reference"). */
    std::string video_sender_name   = "reference";

    /** Defaults forwarded to plugins::VideoReceiverConfig when the engine
     *  instantiates the video receiver plugin. */
    struct NIMRTC_API_STABLE VideoReceiverTuning {
        std::uint32_t ssrc                = 0xDEADBEEF;
        std::uint8_t  payload_type        = 102;
        std::uint32_t max_inflight_frames = 8;
        std::uint32_t max_jitter_buffer_ms = 200;
        std::uint32_t initial_jitter_buffer_ms = 40;
        bool          emit_nacks          = true;
        bool          expect_fu_a         = true;
        /** Enable the adaptive playout delay of the video jitter buffer
         *  (the target delay then follows the interarrival jitter
         *  estimate instead of being fixed).
         *
         *  On by default: a wireless link's jitter is the normal case for
         *  an embodied deployment, so the buffer tracks it unless the host
         *  explicitly asks for a fixed window. */
        bool          adaptive_playout    = true;
        /** Hand the decoder a **bare** NAL unit instead of an Annex-B one.
         *
         *  The frame contract is Annex-B and every decoder NimRTC ships
         *  parses it, so the receiver synthesises the start code that
         *  RFC 6184 §5.1 leaves off the wire.  Turning this **on** hands
         *  the decoder the concatenation of bare NAL units instead, which
         *  the decoder has to re-frame itself.
         *
         *  It exists for a host whose decoder consumes the raw NAL units;
         *  an ordinary host leaves it off.  Default off. */
        bool          h264_bare_nalus     = false;
    } video_receiver_tuning;

    // ---- The receive-side feedback bound (v1.3 plan Q4 / video plan T2) --
    //
    // The receiver's feedback to the peer is *bounded* by default: the
    // NACK list is capped, the key-frame request is rate-limited, and a
    // pending report that has gone stale is dropped rather than sent.
    //
    // The defaults are the ones the v1.3 plan's acceptance test pins
    // (a 30 s synthetic-loss run must not produce a key-frame storm),
    // so a host normally leaves them alone.  They are configurable
    // because a host that *knows* its peer is on a fast, reliable link
    // may want a tighter key-frame rate, and a host that is debugging
    // the receive path may want to see the unthrottled demand.
    //
    // Setting `min_pli_interval_us` to 0 disables the key-frame rate
    // limit; setting `max_nack_seqs` to a negative value makes the
    // NACK list unbounded.

    /** The minimum interval between two key-frame requests we send, in
     *  microseconds.  Default = 250000 (4 Hz).  0 disables the limit. */
    std::int64_t video_feedback_min_pli_interval_us = 250'000;

    /** The maximum number of NACK sequence numbers one feedback report
     *  may carry.  Default = 64.  A negative value means "unbounded". */
    std::int64_t video_feedback_max_nack_seqs = 64;

    /** The maximum age of a pending feedback report, in microseconds.
     *  Default = 1000000 (1 s).  0 means "never expire". */
    std::int64_t video_feedback_max_report_age_us = 1'000'000;

    /** Defaults forwarded to plugins::VideoSenderConfig when the engine
     *  instantiates the video sender plugin. */
    struct NIMRTC_API_STABLE VideoSenderTuning {
        std::uint32_t ssrc         = 0xCAFEBABE;
        std::uint8_t  payload_type = 102;
        std::uint16_t mtu          = 1200;
        std::uint16_t initial_seq  = 0;

        // ---- The RFC 4588 retransmission stream (v1.3 plan Q3) ----------
        //
        // A retransmission travels on its own payload type, with its own
        // SSRC, and its own sequence-number space (RFC 4588 §4).  The
        // three values below describe that stream; 0 means "the engine
        // picks one that does not collide with the media stream".

        /** The retransmission payload type.  0 = the engine picks a free
         *  one (the first dynamic payload type above the media one). */
        std::uint8_t  rtx_payload_type = 0;

        /** The retransmission SSRC.  0 = the engine derives one from the
         *  media SSRC (RFC 4588 §5.2 wants it *distinct*). */
        std::uint32_t rtx_ssrc = 0;

        /** How long (in milliseconds) the sender keeps a packet
         *  available for retransmission — the `rtx-time` SDP parameter
         *  (RFC 4588 §8.1).  0 = do not advertise the parameter. */
        std::uint32_t rtx_time_ms = 0;
    } video_sender_tuning;

    // ---- Video geometry ---------------------------------------------------
    //
    // These three fields used to be hard-coded to 640×480@30 inside the
    // engine, which made any other resolution impossible to select and
    // silently mis-sized the decode buffers on the receive side (a
    // non-640×480 stream decoded into a buffer that did not match its
    // actual geometry).
    //
    // The values are forwarded to the video source plugin, to the video
    // codec plugin (`VideoCodecConfig::width` / `height` / `fps`), and
    // used to size the decode buffers.  The defaults preserve the
    // previous behaviour exactly.

    /** Capture / encode width in pixels. Default = 640. */
    std::uint32_t video_width  = 640;

    /** Capture / encode height in pixels. Default = 480. */
    std::uint32_t video_height = 480;

    /** Capture / encode frame rate in frames per second. Default = 30. */
    std::uint32_t video_fps    = 30;

    /** Encoder target bitrate in bits per second.
     *
     *  This is the bitrate the host asks the encoder to start from.  It
     *  is used twice: as the B1 capability check at `open()` (so a codec
     *  that cannot meet the requested rate is rejected up front) and as
     *  the initial `plugins::VideoCodecConfig::bitrate_bps`.
     *
     *  Default = 0, which keeps the legacy 1 Mbps probe and is fully
     *  backward-compatible.  See ADR-083. */
    std::uint32_t video_bitrate_bps = 0;

    /** Enable the GPU zero-copy video send path (Phase 3 / C3).
     *
     *  Default = **off**, which preserves the existing behaviour exactly:
     *  `send_video()` stages the source frame into a CPU `I420` buffer and
     *  hands that to the codec.
     *
     *  When this is **on** and the source frame carries a live GPU handle
     *  in the *flat* fields (`VideoSourceFrame::gpu_backend` /
     *  `gpu_handle` / `gpu_pitch_bytes`, i.e.
     *  `VideoSourceFrame::has_gpu_handle()`), the engine skips the CPU
     *  staging entirely and hands the handle to the codec through
     *  `IVideoCodec::encode_zero_copy()`.  The staging copy (a full-frame
     *  memcpy plus, for NV12 sources, a de-interleave) is then gone from
     *  the hot path.
     *
     *  The flag is a *permission*, not a guarantee: the zero-copy path is
     *  only taken when **both** hold:
     *
     *    1. this flag is true, and
     *    2. the source frame carries a GPU handle, and
     *    3. the codec reports `supports_zero_copy_encode()`.
     *
     *  Otherwise the engine falls back to the CPU staging path.  This
     *  means turning the flag on is always safe — a software codec, or a
     *  CPU source, simply keeps the old path.
     *
     *  @note This flag does **not** gate the *capture seam's* zero-copy
     *        contract (`plugins::VideoSourceFrame::capture_surface_contract`,
     *        remote-desktop plan B10).  A capture device that negotiated a
     *        zero-copy surface is telling the engine that the picture lives
     *        in GPU memory and that there is no CPU copy to fall back to, so
     *        the engine hands the surface to the encoder either way.
     *
     *  @see `plugins::VideoSourceFrame::gpu_handle`
     *  @see `plugins::VideoSourceFrame::capture_surface_contract`
     *  @see `plugins::IVideoCodec::encode_zero_copy` */
    bool video_zero_copy = false;

    /** The content hint for the outbound video stream (remote-desktop
     *  plan B7 / RD-3).
     *
     *  A screen capture and a camera want different coding: screen
     *  content is flat and text-heavy (the bitrate belongs on sharp
     *  edges), camera content is continuous motion (the bitrate belongs
     *  on the motion vectors).  The hint tells the encoder which kind
     *  of picture it is looking at.
     *
     *  The default is `kUnspecified` — "the engine has no opinion" —
     *  which is the right value for a camera stream and preserves the
     *  existing behaviour exactly.
     *
     *  The hint is also what the SDP's `a=content-hint` attribute is
     *  derived from, so the peer knows what to expect before the first
     *  frame arrives.
     *
     *  @see `plugins::ContentHint` */
    plugins::ContentHint video_content_hint = plugins::ContentHint::kUnspecified;

    /** The region of higher fidelity (remote-desktop plan C4).
     *
     *  The rectangle is in **capture pixels** — the same coordinates the
     *  capture device produces.  The engine rescales it whenever the
     *  rate controller's ladder (plan D2) changes the encoder's
     *  resolution, so the ROI survives a ladder step; the encoder only
     *  ever sees the rectangle in output pixels.
     *
     *  `std::nullopt` means "no ROI" — the whole frame is coded at one
     *  quality, which is the correct value for camera content.
     *
     *  ADR-022 is explicit that the ROI is *not* the capture region:
     *  the capture region says *what* to capture, the ROI says *where to
     *  spend the bits*. */
    std::optional<plugins::VideoRegion> video_roi;

    // ---- The screen content type (ADR-022 Decision 5 / plan B9) ---------
    //
    // The content type is carried **explicitly** and is never inferred
    // from the capture device's kind: a document camera is camera-shaped
    // but screen-like, and a screen playing video is screen-shaped but
    // motion-like.  The host decides.
    //
    // It matters for the incremental-encode mechanism (plan B9), which
    // only engages for screen content — a camera stream has no
    // unchanged area worth skipping, so skipping it would corrupt the
    // picture.
    //
    // The default is `kUnspecified` — the camera defaults, which are
    // the behaviour that is correct for a camera and merely *safe* for
    // a screen.
    plugins::VideoContentType video_content_type =
        plugins::VideoContentType::kUnspecified;

    /** Enable the dirty-rect incremental encode (remote-desktop plan B9).
     *
     *  The mechanism is opt-in: it engages only when the host enabled it
     *  *and* the content type is screen content *and* the codec can
     *  express a region.  When the codec cannot, the sender falls back
     *  to a full key frame and the fallback is counted (the fallback is
     *  reported, not hidden).
     *
     *  The default is false: the mechanism changes the wire format
     *  (region-refresh messages), so a peer that does not understand
     *  them must not receive them by accident. */
    bool video_incremental_encode = false;

    // ---- The key-frame storm limiter (remote-desktop plan B14) -----------
    //
    // The limiter bounds the IDR rate a peer can provoke.  It is *on*
    // by default, because the failure it prevents (a PLI every 100 ms
    // saturating the link) is worse than the cost it imposes (a
    // key frame is at most 250 ms late).
    //
    // A request that carries the codec's parameter sets (a resolution
    // change) bypasses the limiter: deferring it breaks the decode.
    plugins::VideoKeyframeLimiterConfig video_keyframe_limiter{};

    // ---- BWE plugin selection (ADR-001: resolved via PluginRegistry) --------
    //
    // BWE controls outbound pacing and adapts to network congestion.
    // Default = "aimd" (AIMD BWE, P1 default).  Empty string = no BWE
    // (passthrough, used by the "transport" profile).
    //
    // The engine resolves the factory at open() via
    // `core::PluginRegistry::instance().get_bwe(bwe_name)`.

    /** IBwe plugin id. Default = "aimd". */
    std::string bwe_name = "aimd";

    /** Initial BWE parameters handed to `IBweFactory::create()`. */
    plugins::BweConfig bwe_config;

    // ---- Net feedback plugin selection (v1.2.0 M1, F2) --------------------
    //
    // The receiver-side network-feedback collector sits *between* the
    // wire and the bandwidth estimator: the engine demultiplexes the
    // inbound RTCP compound datagram and routes the receiver-side
    // network signals (Receiver Report, REMB, transport-cc) to the
    // collector, the collector aggregates them into one snapshot, and
    // the engine hands that snapshot to `IBwe::on_feedback()`.
    //
    // Without this plugin the estimator is never fed, so the bandwidth
    // target stays pinned at `bwe_config.initial_bitrate_bps` forever
    // and every rate-control feature built on top of it is decorative.
    //
    // The engine resolves the factory at open() via
    // `core::PluginRegistry::instance().get_net_feedback(name)`.
    // Default = "nimrtc_net_feedback" (the built-in collector).
    // Empty string = no collector (the pre-v1.2.0 behaviour: the
    // estimator is never fed).
    std::string net_feedback_name = "nimrtc_net_feedback";

    // ---- Signal-selection policy (v1.2.0 M2, F5 / ADR-018 Decision 2) ---
    //
    // Which receiver-side signal drives the bandwidth estimate:
    //
    //   "auto"                (default) transport-cc when the peer
    //                         negotiated it and its feedback is fresh,
    //                         loss/RTT otherwise;
    //   "loss_rtt"            always the loss/RTT path (REMB stays an
    //                         upper-bound hint);
    //   "require_transport_cc" transport-cc must drive; the engine
    //                         reports the path as unavailable instead
    //                         of falling back silently.
    //
    // An unknown value is treated as "auto" — the policy must never be
    // the reason a session fails.
    std::string net_feedback_signal = "auto";

    // How long transport-cc feedback may stay silent before the policy
    // treats it as stale and falls back to the loss/RTT path, in
    // milliseconds.  Must be comfortably larger than the peer's
    // feedback interval (Chrome: 50-100 ms).
    std::uint32_t net_feedback_transport_cc_timeout_ms = 3000;

    // ---- RTCP Extended Report consumer (v1.2.0, session plan X1) -------
    //
    // The engine demultiplexes every inbound RTCP compound datagram
    // and routes the XR sub-packets (payload type 207) to this
    // consumer, which decodes the RFC 3611 report blocks (the Receiver
    // Reference Time, the DLRR and the Statistics Summary reports) so
    // the host can read the peer's QoE / network statistics.
    //
    // The engine resolves the factory at open() via
    // `core::PluginRegistry::instance().get_xr_report(name)`.
    // Default = "nimrtc_xr" (the built-in consumer).
    // Empty string = no consumer (the pre-v1.2.0 behaviour: the XR
    // sub-packet is recognised and dropped).
    std::string xr_report_name = "nimrtc_xr";

    // ---- Scheduler plugin selection (ADR-001: resolved via PluginRegistry) ----
    //
    // The scheduler prioritises outbound packets (audio / video / control).
    // Default = "strict_priority" (5-queue strict priority, P1 default).
    // Empty `scheduler_name` (and scheduler_config.enabled == false) = no
    // scheduler (direct ICE send, used by the "transport" profile).
    //
    // The engine resolves the factory at open() via
    // `core::PluginRegistry::instance().get_scheduler(scheduler_name)`.
    // When `scheduler_config.enabled == false`, no scheduler is created and
    // `send_audio()` sends directly through ICE.

    /** IScheduler plugin id. Default = "strict_priority". */
    std::string scheduler_name = "strict_priority";

    /** Scheduler parameters handed to `ISchedulerFactory::create()`. */
    plugins::SchedulerConfig scheduler_config;

    // ---- Video codec selection (ADR-001: resolved via PluginRegistry) ----
    //
    // The engine resolves the video codec factory at open() (via init_video_plugins()).
    // This field is used when the video pipeline is active; it does NOT gate
    // whether the video pipeline is created — that is controlled by whether
    // `video_sender_name` / `video_receiver_name` resolve to non-null factories.
    //
    // Default = "h264" (H.264 stub decoder/encoder).  Empty string = no video codec.

    /** IVideoCodec plugin id. Default = "h264". */
    std::string video_codec_name = "h264";

    /**
     * @brief Which class of codec backend to use (remote-desktop plan B2).
     *
     * One of:
     *
     *   - `"auto"`     — hardware first, software as the fallback
     *     (the default; this is what "hardware-first" means).
     *   - `"hardware"` — hardware backends only.  When none is
     *     available the engine **fails to open** with a clear error
     *     rather than silently falling back to software.
     *   - `"software"` — software backends only.  The explicit
     *     override, for a host that must not touch the GPU.
     *
     * The empty string means `"auto"`.
     *
     * Whichever backend is selected, the engine reports it in
     * `Stats::video_codec_backend` and
     * `Stats::video_codec_hardware_accelerated`, so a host can always
     * see what it actually got.
     */
    std::string video_codec_backend = "auto";

    /**
     * @brief The declared per-stream bandwidth shares (plan D5).
     *
     *  The session's bandwidth estimate is divided between the video
     *  streams by *weight*.  The rule itself lives in exactly one place
     *  (`src/engine/src/bandwidth_allocation.hpp`) and is the very same
     *  rule the audio path uses — one rule, not two.
     *
     *  The key is the stream's stable id ("default", "screen", "camera",
     *  ...) — the same id `add_video_stream()` takes — and the value is
     *  the stream's relative weight.  A weight of 0 means "this stream
     *  takes nothing from the pool"; the default weight is 1 (an even
     *  split).
     *
     *  The map is **declarative, not constructive**: a declaration for a
     *  stream the session never creates is inert, not an error.  A
     *  declaration for the *default* stream is honoured at `open()`; a
     *  declaration for an extra stream is honoured when that stream is
     *  created.
     *
     *  The runtime override (`set_video_stream_weight()`) always wins
     *  over the declaration: the declaration is the *default* the session
     *  starts from, not a lock.
     */
    std::map<std::string, std::uint32_t> video_stream_weights;

    // ---- Video encoding list (R3 — the layering model) -------------------
    //
    // A stream carries an **encoding list** (`VideoStream` gains
    // `std::vector<VideoEncoding>`), and each encoding has its own SSRC,
    // payload type, resolution and target share.  The single-encoding
    // path *is* the list of length one — the primary encoding — so an
    // unconfigured session behaves byte-for-byte as before.
    //
    // The list is **declarative, not constructive**: an entry for a
    // stream the session never creates is inert, not an error.  The
    // entries below describe *additional* encodings beyond the primary
    // one; they are applied when the named stream is created
    // (`add_video_stream()`).  The `"default"` stream keeps its legacy
    // single-encoding path and cannot take extra encodings.

    /** One entry: "add one encoding to a stream".
     *
     *  The stream must exist by the time `add_video_stream()` creates
     *  it; `encoding_id` is the encoding's stable id (an extra encoding
     *  of a stream is never addressed by SSRC); `rid` is the RFC 8853
     *  restricted-id and is *stored only* — R3 does not write the SDP
     *  simulcast or restricted-id attributes (that is R4); `width` /
     *  `height` are the encoding's resolution; `target_share` is the
     *  encoding's relative share of the stream's bandwidth allocation
     *  (0 = does not participate; R5 applies it); `encoding_resolution_floor`
     *  is the lowest picture height the encoding's share keeps it above
     *  (0 = no floor; R5's collapse rule guarantees at least one
     *  encoding of a stream stays above its floor). */
    struct NIMRTC_API_STABLE VideoEncodingConfig {
        std::string stream_id;
        std::string encoding_id;
        std::string rid;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::uint32_t target_share = 0;
        std::uint32_t encoding_resolution_floor = 0;
    };

    /** The extra encodings of the session's streams (default: none).
     *
     *  Empty = today's behaviour: every stream is a single-encoding
     *  stream, and `VideoStreamStats::encodings` stays empty. */
    std::vector<VideoEncodingConfig> video_encodings;

    /** Whether a multi-encoding stream's share is split among its
     *  encodings by the second-level rule (R5 — the ladder split).
     *
     *  Default `false` = today's behaviour: each encoding keeps the
     *  parameters the rate controller's level dictates, and the
     *  per-encoding `allocated_bps` / `ladder_level` statistics stay at
     *  their defaults.  When `true`, a stream's share is divided among
     *  its encodings by the very same rule the session split uses
     *  (`allocate_bandwidth`, one level down), the encoding's own share
     *  caps its encoder's bitrate, and the statistics report what each
     *  encoding was allocated and which rung that affords. */
    bool encoding_split_enabled = false;

    // ---- Video colour description (remote-desktop plan C5) ---------------
    //
    // Screen content is normally full-range BT.709; camera content is
    // normally limited-range BT.601.  Getting this wrong produces a
    // washed-out or crushed picture that looks like "the codec is
    // broken", so both the encoder and the renderer are told.
    plugins::ColorRange video_color_range = plugins::ColorRange::kUnspecified;
    plugins::ColorMatrix video_color_matrix = plugins::ColorMatrix::kUnspecified;

    // ---- DataChannel selection (ADR-001: resolved via PluginRegistry) ----
    //
    // The engine resolves the data-channel factory at open() (via init_modules_once()).
    // Channels are NOT auto-created — the caller invokes create_data_channel(label)
    // to allocate one after open() succeeds.  This matches the WebRTC JS API
    // (peer.createDataChannel()) and lets callers attach distinct on_message /
    // on_state callbacks per channel.
    //
    // Default = "web_transport" (since v0.15.0; WebTransport/QUIC path).
    // `"sctp"` was retired in v1.2.0: it was a loopback *test* backend
    // (in-process socket, no SCTP-over-DTLS wiring),
    // so it could never reach a remote peer — passing it now fails the
    // engine's `open()` with `kEngineInternal`.
    // Empty disables DataChannel entirely:
    //   - create_offer() does NOT emit m=application
    //   - process_remote_sdp() silently drops any m=application from the peer
    //   - create_data_channel() returns nullptr
    //
    // See `src/plugins/include/nimrtc/plugins/datachannel.hpp` for the
    // IDataChannel / IDataChannelFactory contract.

    /** IDataChannel plugin id. Default = "" (unset).
     *
     *  This is the **low-level** factory-slot selector: the engine resolves
     *  `core::PluginRegistry::get_datachannel(datachannel_name)` at
     *  `init_modules_once()` time and uses the result for
     *  `create_data_channel()`.
     *
     *  v1.2.0: the default changed from `"sctp"` to `""` because the SCTP
     *  backend was retired from the public selectors (see
     *  `datachannel_backend` below and
     *  `docs/plan/datachannel-capability-plan.md` WP-A / DEC-4 = A1).
     *  `"sctp"` is now rejected: the SCTP factory opens an in-process
     *  loopback socket and the engine never wires SCTP-over-DTLS,
     *  so it cannot reach a peer.
     *
     *  Setting this to `""` disables DataChannel entirely **in the legacy
     *  path** (this is the v0.x contract).  In the default
     *  `"web_transport"` family this field is ignored — clear
     *  `datachannel_backend` instead to disable the data plane.
     *
     *  Most callers should prefer `datachannel_backend` (below); `datachannel_name`
     *  is retained for power users that want to inject a custom factory
     *  into the engine (e.g. an in-tree `MockDataChannelFactory` for tests).
     *  When `datachannel_backend` is empty, `datachannel_name` is the
     *  effective selector; otherwise `datachannel_backend` wins.
     */
    std::string datachannel_name = "";

    /** DataChannel backend family selector (v0.14.0-rc.1, DC-1 v1.0.0
     *  headline gate).  The engine resolves this at `init_modules_once()`
     *  time and picks the matching `IDataChannelFactory` + (when needed)
     *  `IWebTransportSessionFactory` from `core::PluginRegistry`.
     *
     *  Valid values:
     *    - `"web_transport"` (default since v0.15.0) — WebTransport / QUIC
     *      path (v1.0.0 production). Uses the `"web_transport"` DataChannel
     *      factory + the `web_transport_name` (default `"msquic"`)
     *      WebTransport session factory. `datachannel_name` is ignored
     *      in this mode.
     *    - `"sctp"` — **retired** (v1.2.0, `docs/plan/datachannel-capability-plan.md`
     *      WP-A / DEC-4 = A1).  The SCTP backend was a loopback *test*
     *      backend: its factory opens an in-process socket and the engine
     *      never wires SCTP-over-DTLS, so
     *      it could never reach a remote peer.  Passing `"sctp"` now
     *      surfaces `kEngineInternal` via `on_error_` at `open()` time
     *      instead of silently resolving to a data plane that cannot work.
     *    - `""`               — DataChannel disabled (same as
     *      `datachannel_name = ""`); falls back to `datachannel_name` if
     *      non-empty (backward compatibility for v0.x callers that set
     *      `datachannel_name` without `datachannel_backend`).
     *
     *  Unknown values — and the retired `"sctp"` — surface as
     *  `kEngineInternal` via `on_error_` at `open()` time; the engine
     *  does **not** silently fall back to another backend (typo'd backend
     *  ids would mask integrator errors).
     *
     *  Added in v0.14.0-rc.1 per `docs/plan/v1.0-plan.md` §2.1.1 PR-3
     *  (DC-1-LAND dependency) and the v0.14.0-beta.1 release notes
     *  "What is NOT in v0.14.0-beta.1" deferred-list entry for
     *  `EngineConfig::datachannel_backend`.
     *
     *  v0.15.0: default flipped from `"sctp"` to `"web_transport"`
     *  (WebTransport / QUIC product route). */
    std::string datachannel_backend = "web_transport";

    /** Data-channel framing mode (v1.2.0, DataChannel capability plan
     *  WP-B / WP-C).
     *
     *  - `plugins::DataChannelFraming::kRaw` (default) — the payload
     *    goes to the transport verbatim.  A QUIC stream is a byte
     *    stream, so two sends may surface as one message and one send
     *    may surface as several; and a byte stream carries no channel
     *    identity, so several channels on one connection cannot be
     *    told apart.  This is the mode Chrome's
     *    `RTCDataChannel`-over-WebTransport speaks.
     *  - `plugins::DataChannelFraming::kFramed` — every payload is
     *    wrapped in a length-prefixed frame that also carries the
     *    channel label.  The frame restores the message boundary (one
     *    `send()` == one inbound message) and it carries the channel
     *    identity, which is what makes several channels on one
     *    connection isolable.
     *
     *  Both ends must agree: a framed peer cannot read a raw stream and
     *  vice versa.  The setting applies to every channel the engine
     *  creates. */
    plugins::DataChannelFraming datachannel_framing =
        plugins::DataChannelFraming::kRaw;

    /** Scheduling priority of the channels the engine creates
     *  (v1.2.0, WP-E1).  Lower value = higher priority.  The value
     *  reaches the backend and orders the data plane's own outbound
     *  queue (a control channel is not stuck behind a bulk transfer
     *  channel on the same QUIC connection).  It does NOT arbitrate
     *  against the media plane — the data channel rides its own
     *  connection.  Default = 128 (the historical hard-coded value). */
    std::uint8_t datachannel_priority = 128;

    /** Maximum retransmission attempts of the partial-reliability
     *  count mode (v1.2.0, WP-D4).  The value reaches the backend and
     *  bounds the application-level retransmission protocol: a message
     *  that is not acknowledged within the budget is dropped, and the
     *  channel stays open.
     *
     *  0 = unlimited (the documented meaning in
     *  `plugins::DataChannelConfig`).  The setting applies to every
     *  channel the engine creates. */
    std::uint16_t datachannel_max_retransmits = 0;

    /** Packet lifetime of the partial-reliability TTL mode (v1.2.0,
     *  WP-D4), in milliseconds.  The value reaches the backend and
     *  bounds the lifetime of *one message*: a message that did not
     *  leave the sender within the lifetime is dropped, and the
     *  channel stays open.
     *
     *  0 = unlimited.  The setting applies to every channel the
     *  engine creates. */
    std::uint16_t datachannel_max_packet_lifetime_ms = 0;

    /** IWebTransportSession factory id (v0.14.0-rc.1, DC-1 v1.0.0
     *  headline gate).  Consumed only when `datachannel_backend ==
     *  "web_transport"`; the engine resolves
     *  `core::PluginRegistry::get_web_transport(web_transport_name)` at
     *  `init_modules_once()` time (readiness verification only — the
     *  actual session creation PR follows in v0.14.0-rc.1 PR after this
     *  one and wires the session through the DTLS/ICE pipeline).
     *
     *  Default = `"msquic"` (the v0.14.0-beta.1 msquic-backed factory;
     *  matches `list_web_transports()` at the beta.1 cut).
     *
     *  Empty string = disable WebTransport resolution (the engine logs a
     *  warning and `datachannel_backend = "web_transport"` then fails at
     *  `open()` with a clear error). */
    std::string web_transport_name = "msquic";

    /** WebTransport peer host (client mode, Case E).  Consumed only when
     *  `datachannel_backend == "web_transport"`; the engine copies it into
     *  `WebTransportConfig::peer_hostname` when creating the client-side
     *  `IWebTransportSession`.  Empty = in-process loopback (unit tests). */
    std::string web_transport_peer_host;

    /** WebTransport peer QUIC port (client mode, Case E).  Default = 443
     *  (standard WebTransport port; demo-wtserver uses 9443). */
    std::uint16_t web_transport_peer_port = 443;

    /** SCTP port advertised in `m=application` SDP lines (RFC 8831 §6.1).
     *  Default = 5000 (matches Chrome / WebRTC interop).
     *
     *  v1.2.0: the SCTP backend was retired from the public backend
     *  selector (WP-A / DEC-4 = A1), so this field is now only reached by
     *  the legacy power-user factory path (a custom `datachannel_name`
     *  factory).  It no longer configures any supported data plane. */
    std::uint16_t sctp_port = 5000;

    // ---- Cross-end timeline (ADR-017) -------------------------------------
    //
    // When enabled, the engine turns the timeline seam on:
    //
    //   1. SDP: the offer advertises `a=extmap:<id>` for the WebRTC
    //      abs-send-time extension (RFC 5285 §6 negotiation), and the
    //      answer echoes it.  The extension id actually used on the wire
    //      is the one the *peer* advertised for its own sending
    //      direction.
    //   2. Outbound RTP packets carry the abs-send-time element, which
    //      encodes the sender's wall-clock send instant (24 bits at
    //      65536 Hz, 256 s wrap).
    //   3. Outbound RTCP Sender Reports are sent every `sr_period_ms`,
    //      giving the peer the (NTP wall-clock ↔ RTP media clock) anchor
    //      it needs to reconstruct our capture instants.
    //   4. Inbound RTCP Sender Reports + inbound abs-send-time elements
    //      are fed to `nimrtc::rtp::SenderReportTracker`, which
    //      reconstructs the *peer's* capture instant for every inbound
    //      frame.  The result is exposed through `last_capture_ts_us()` /
    //      `capture_ts_us_for_ssrc()`.
    //
    // While this flag is false the engine MUST NOT emit abs-send-time
    // and MUST NOT schedule Sender Reports (ADR-017 §"Decision 5").
    //
    // Host applications that drive the engine from an `assembly::Profile`
    // copy `Profile::timeline_enabled` into this field.
    bool timeline_enabled = false;

    /** Sender Report cadence in milliseconds.  Default = 1000 ms
     *  (matches `nimrtc::rtp::kSrPeriodMs` and the WebRTC default).
     *  0 disables the periodic Sender Report while keeping the
     *  abs-send-time extension active. */
    std::uint32_t sr_period_ms = 1000;

    // ---- Transport strategy (v0.12.0 Slice 7.6 PR3) -------------------------
    //
    // Named use-case strategy (one of the 5 from
    // `docs/plan/transport-strategies.md` §2):
    //   - "browser-call"              (default — equivalent to empty)
    //   - "teleop-ultra-low-latency"
    //   - "agent-gateway"
    //   - "sfu-relay"
    //   - "cross-network-peer"
    //   - "shell"                     (SENTINEL — see below)
    //
    // Empty string (the default) means "use the engine compile-time
    // default", which is currently `browser-call`. The engine validates
    // the value at open() time via
    // `nimrtc::transport::strategy_by_name()` — an unknown name fails
    // the open() with a clear `std::invalid_argument` rethrown as a
    // non-zero engine error code. The strategy + Selector combination
    // is then recorded on the engine as a `TransportSession`
    // (accessible via `transport_strategy_session()` for diagnostics
    // and integration tests).
    //
    // The `cfg.transport_name` field above (default "ice") selects the
    // transport implementation (ICE, etc.); this new field selects the
    // USE-CASE shape (which media_stack + control_stack pair to compose).
    // The two are orthogonal: a "webrtc-classic"-shaped media stack can
    // be governed by any of the 5 strategies, depending on whether the
    // control side needs raw-udp-arq, etc.
    //
    // Sentinel "shell": a well-known reserved name that opts out of
    // the real ICE / DTLS / SRTP media pipeline entirely. The engine
    // resolves this to the Slice 8 shell stack factory
    // (id="default"; `CapabilitySelectorStack`), whose component
    // accessors return references to null-instance singletons whose
    // methods are no-ops or return `kErrNotReady`. Specifically:
    //   - `ice_t_->open()` returns `kOk` (NullIceTransport::open())
    //     and never attempts to bind UDP sockets;
    //   - DTLS/SRTP are inactive by design (no real session);
    //   - `cfg.local_port_range_begin/end` are never consulted.
    //
    // Use cases:
    //   - In-process unit tests that exercise engine wiring
    //     (`create_data_channel`, `create_offer`, plugin dispatch)
    //     without a network. On Windows GitHub Actions runners, the
    //     real `ice_t_->open()` of `webrtc-classic` fails with
    //     WSAEACCES (errno 10013) on `[52000, 52100]` because of
    //     restricted Winsock access in the sandbox, which breaks any
    //     test that needs to fully bring up an engine. The "shell"
    //     sentinel bypasses that bind entirely.
    //   - SDK / demo binaries that intentionally disable transport
    //     (render-only / source-only demos that exercise the encoder
    //     and codec paths but never connect to a peer).
    //
    // The sentinel is documented as a stable public API; downstream
    // tests and integration shims can rely on it as the canonical way
    // to construct a network-free engine instance.
    std::string transport_strategy_name = "";

    // ---- Audio pipeline plugin selection (v1.2.0, audio pipeline WP-7) ---
    //
    // The receive side of the audio path is a *plugin* (spec B-15 /
    // B-16): the engine owns no jitter buffer and no decoder, it only
    // drives `plugins::IAudioReceiver`.  The two ids below select the
    // plugins, and they are resolved through the registry's typed slots
    // (`core::PluginRegistry::get_audio_decoder()` /
    // `get_audio_receiver()`).
    //
    // There is deliberately **no fallback**: a missing decoder or a
    // missing receiver is a hard error (`kAudioDecoderMissing` /
    // `kAudioReceiverMissing`) that fires `on_error` exactly once and
    // disables the audio track.  A "built-in minimal receiver" would
    // decode nothing and hand the bit-stream over as if it were audio
    // (defect F-2).

    /** Audio-decoder plugin id (the registry's audio-decoder slot).
     *  Default = "opus" — the id the Opus module registers its decoder
     *  under (`nimrtc::opus::register_default_plugins()`).
     *
     *  An empty string disables the audio track explicitly (no error is
     *  reported: the host asked for it). */
    std::string audio_decoder_name = "opus";

    /** Audio receive-pipeline plugin id (the registry's audio-receiver
     *  slot).  Default = "nimrtc_audio_rx" — the id the audio_rx module
     *  registers its pipeline under.
     *
     *  An empty string disables the audio track explicitly (no error is
     *  reported: the host asked for it). */
    std::string audio_receiver_name = "nimrtc_audio_rx";

    /** Drive the encoder from the capture device automatically (v1.4 D1).
     *
     *  When true (the default) *and* a capture device was resolved, the
     *  engine pops frames from the device's bounded queue **on the tick
     *  thread** and feeds them to `send_audio()` — so the 3A, the
     *  encoder, the RTP packetiser and the send gate are all reused
     *  exactly as they are for a host-driven capture.
     *
     *  Set it to false to keep the explicit manual path: the host pulls
     *  the frames itself and pushes them through `send_audio()`.
     *  `send_audio()` stays available either way — the pump is an
     *  *additional* source, not a replacement. */
    bool audio_source_pump = true;

    /** Play the decoded audio through the sink automatically (v1.4 D1).
     *
     *  When true (the default) *and* a playback device was resolved, the
     *  engine writes the decoded PCM to the device and reports the
     *  device's played-out sample count to the 3A's render reference
     *  (the alignment F3/F4 built, now wired by the engine rather than
     *  by the host).
     *
     *  Set it to false to keep the explicit manual path: the host
     *  receives the frames through `set_on_audio_frame()` and plays
     *  them itself. */
    bool audio_sink_pump = true;

    // ---- Audio pipeline behaviour (v1.2.0, audio pipeline WP-10) -------
    //
    // The five fields below are appended at the **end** of the struct, so
    // an existing host that aggregate-initialises `EngineConfig` keeps
    // compiling (spec E-6).

    /** Enable Opus in-band FEC on the receive path.
     *
     *  Must match what the SDP signals: the offer carries
     *  `useinbandfec=1` when this is true, so a host that turns it off
     *  must not accept a peer that relies on it.  The decoder plugin
     *  receives the flag through `AudioReceiverConfig::enable_fec_recovery`
     *  (spec B-8).  Default true. */
    bool audio_use_inband_fec = true;

    /** Enable Opus DTX (discontinuous transmission).
     *
     *  Only honoured when the peer signals `usedtx=1` in its `a=fmtp:`
     *  line — a DTX stream from a peer that did not negotiate it is not
     *  something the engine may invent.  Default false. */
    bool audio_use_dtx = false;

    /** Target jitter-buffer depth for the inbound audio stream, in ms.
     *
     *  This is the *audio* target; the video path keeps its own tuning
     *  (`video_receiver_tuning`).  It is handed to the receive pipeline
     *  as `AudioReceiverConfig::target_delay_ms`.  Default 40. */
    int audio_jitter_target_delay_ms = 40;

    /** Maximum number of consecutive concealed frames the receive
     *  pipeline may emit before it gives up on the stream.
     *
     *  Handed to the pipeline as `AudioReceiverConfig::max_concealed_frames`
     *  (spec B-7).  Default 10. */
    int audio_max_concealed_frames = 10;

    /** Downmix the decoded inbound stream to `pcm_channels`.
     *
     *  When false, the pipeline keeps the decoder's own channel count
     *  and the host receives a stereo stream on a mono configuration
     *  (spec B-9).  Default true. */
    bool audio_downmix_to_pcm_channels = true;

    /** In-band redundancy the audio encoder embeds, in percent (0..100).
     *
     *  The value is the "negotiated redundancy" of spec B-8: it is
     *  handed to the encoder (`OPUS_SET_PACKET_LOSS_PERC`) so that every
     *  frame carries a low-bitrate copy of the previous one, and to the
     *  decoder, which uses it as its own redundancy hint.  A receiver
     *  that lost a frame reconstructs it from the redundancy the *next*
     *  packet carries.
     *
     *  0 disables the redundancy (the encoder then carries no copy at
     *  all and the FEC recovery path cannot work).  Default 5 %, the
     *  value the specification names. */
    int audio_redundancy_percent = 5;

    // ---- Adaptive audio bitrate (BWE-linked) --------------------------

    /** Target bitrate of the outbound audio encoder, in bits per second.
     *
     *  0 (the default) means "codec default": 32 kbps for a mono
     *  configuration (`pcm_channels == 1`) and 64 kbps for a stereo one.
     *  The value is also the *ceiling* of the adaptive bitrate — the
     *  encoder never runs above it. */
    int audio_bitrate_bps = 0;

    /** Floor of the adaptive audio bitrate, in bits per second.
     *
     *  The engine never lowers the encoder below this value, so a
     *  bandwidth collapse cannot starve the audio stream entirely.
     *  Default 8 kbps (Opus stays intelligible down to ~6 kbps). */
    int audio_min_bitrate_bps = 8000;

    /** Enable the BWE-linked audio bitrate adaptation.
     *
     *  When true (the default) the engine lowers / raises the audio
     *  encoder's bitrate from the bandwidth estimate, so a session on a
     *  very narrow link degrades the audio instead of losing it.  Set
     *  it to false to pin the encoder at `audio_bitrate_bps`.
     *
     *  The adaptation runs from `tick()` and reconfigures the codec
     *  plugin, so `tick()` and `send_audio()` have to be called from the
     *  same thread — the same rule the rest of the engine already
     *  follows. */
    bool audio_bitrate_adaptive = true;

    /** Share of the bandwidth estimate the audio encoder may use.
     *
     *  The audio budget is `estimate.target_bitrate_bps * share`, so
     *  the video stream keeps the rest.  Default 0.1 (10 %). */
    double audio_bwe_share = 0.1;

    /** Minimum interval between two bitrate adaptation steps, in ms.
     *
     *  The adaptation runs from `tick()`, so the effective granularity
     *  is this value.  Default 1000 ms. */
    int audio_bitrate_update_interval_ms = 1000;

    // ---- Session model selection (v1.2.0, session capability plan N1/T1) --
    //
    // The engine drives renegotiation (add / remove a track, change a
    // direction) through a *pluggable* session model.  The model is
    // resolved at `open()` time through the registry's session slot:
    //
    //     core::PluginRegistry::instance().get_session(session_name)
    //
    // The built-in implementation lives in `src/modules/session/` and
    // registers under the id "session"; a host that wants a different
    // mid-allocation or BUNDLE policy implements `plugins::ISession`
    // and registers it under its own id.
    //
    // An empty string disables the session model entirely: the engine
    // then keeps the pre-v1.2.0 behaviour (a fixed two-m-line offer with
    // no track API).  The field is appended at the **end** of the struct
    // so an existing host that aggregate-initialises `EngineConfig`
    // keeps compiling.
    std::string session_name = "session";

    // ---- DTMF (v1.2.0, session capability plan D1-D4) ------------------
    //
    // RFC 4733 carries DTMF digits as in-band `telephone-event`
    // payloads on the audio m-line.  Decision OD-B of the plan: DTMF is
    // **off by default** -- a host has to ask for it explicitly, so the
    // default offer carries no telephone-event declaration and the
    // pre-existing drop path for an unknown audio payload type stays
    // untouched.
    //
    // With `dtmf_enabled == true` the engine
    //
    //   - declares `a=rtpmap:<pt> telephone-event/8000` and
    //     `a=fmtp:<pt> 0-16` on the audio m-line (RFC 4733 §2.3.2),
    //   - decodes a received telephone-event payload into key events and
    //     reports them through `set_on_dtmf()`,
    //   - encodes the events a host passes to `send_dtmf()`.
    bool dtmf_enabled = false;

    /** The dynamic payload type used for telephone-event.
     *
     *  RFC 4733 §2.3.2 negotiates it in the SDP.  The default is 126,
     *  the value Chrome uses. */
    std::uint8_t dtmf_payload_type = 126;

    /** IDtmfCodec plugin name.  Default = "dtmf" (the built-in
     *  RFC 4733 codec in `src/modules/dtmf/`).  An empty string
     *  disables the DTMF path even when `dtmf_enabled` is true. */
    std::string dtmf_codec_name = "dtmf";

    // ---- RTCP XR / TMMBR (v1.2.0, session capability plan X2-X5) ------
    //
    /** Send RFC 3611 Extended Reports.
     *
     *  The reports carry the blocks NimRTC implements (RFC 3611 §4.4 /
     *  §4.5 / §4.6): the **Receiver Reference Time** report (BT = 4),
     *  the **DLRR** report (BT = 5) and the **Statistics Summary**
     *  report (BT = 6).  The SDP carries the matching `a=rtcp-xr:`
     *  attribute (RFC 3611 §5.1).
     *
     *  Default = false: an XR report is a QoE / network-statistics
     *  report, and a host that does not consume those metrics should
     *  not pay for the packets. */
    bool rtcp_xr_enabled = false;

    /** Send TMMBR feedback (RFC 5104 §4.2.1).
     *
     *  A TMMBR tells the peer "you may not send me more than this".
     *  The engine reports the bit rate its own bandwidth estimator is
     *  currently *using*, so the peer and the engine agree on the
     *  number: a TMMBR that reports a limit the sender does not obey
     *  is worse than no TMMBR at all.
     *
     *  Default = false: the feature is opt-in, because a TMMBR changes
     *  how the peer sends, and a host that never asked for that should
     *  not get it. */
    bool tmmbr_enabled = false;

    /** Do not send TMMBR feedback (RFC 5104).
     *
     *  The `disable_tmmbr` knob of `plugins::SdpCodecConfig` used to be
     *  a dead field: nothing in the engine read it.  This field is the
     *  engine-side switch -- when it is set, the engine sends no
     *  TMMBR, and the SDP carries no `a=rtcp-fb` entry for it either.
     *
     *  It overrides `tmmbr_enabled`: a host that sets both gets no
     *  TMMBR.
     *
     *  Default = false (TMMBR is governed by `tmmbr_enabled`). */
    bool disable_tmmbr = false;

    // ---- Media pacing (v1.2.0 M3, video plan P2) ----------------------
    //
    // When true (the default) the engine drives the scheduler's
    // **per-class token buckets** from the bandwidth estimate: the
    // session's estimate is split between the streams (the audio takes
    // its reserved share first, the video takes what is left), and each
    // class is paced at its own share.  A saturated video stream can
    // therefore no longer eat the audio's budget, and the outbound
    // traffic leaves the machine at a *rate* instead of in bursts.
    //
    // The control plane (RTCP feedback, NACK retransmissions) is never
    // paced: delaying feedback costs more than the bytes it occupies.
    //
    // Set it to false to restore the pre-v1.2.0 behaviour, where the
    // scheduler only had the aggregate session budget.
    bool media_pacing_enabled = true;

    // ---- Transport p99 budget override (architecture remediation plan
    //      §4.2 / D2 — `assembly` disposition) ---------------------------
    //
    // Per-instance media-plane p99 budget, in milliseconds.  When set it
    // OVERRIDES the strategy's default budget (e.g. "agent-gateway"
    // defaults to 100 ms; setting this to 60 asks for 60 ms).
    //
    // This field exists because the Profile v1.1 `transport` block
    // carries `transport.media.max_p99_ms`, and the transport-side
    // mirror (`nimrtc::ProfileTransportInput::media_max_p99_ms`)
    // already knows how to apply it — but nothing carried it from the
    // Profile into the engine.  The per-instance value was therefore
    // parsed, serialised, round-tripped through the JSON, and then
    // silently dropped: the worst kind of "it works" (the knob existed
    // but did nothing).
    //
    // The wiring now is:
    //   Profile.transport.media.max_p99_ms
    //     → assembly::to_transport_input(profile).media_max_p99_ms
    //     → this field
    //     → transport::requirements_from_profile_input()
    //     → TransportRequirements::max_p99_ms
    //
    // `std::nullopt` (the default) means "use the strategy's default
    // budget" — i.e. behave exactly as before this field existed.
    //
    // The budget is still only *recorded*, not enforced: the Selector
    // hands it to `transport::validate_p99_budget()`, which is
    // record-only unless the host opts into enforcement (see
    // `docs/plan/transport-strategies.md` §6 #4).
    //
    // @see `EngineConfig::transport_strategy_name`.
    std::optional<int> transport_media_max_p99_ms;

    // ---- RFC 2198 RED redundancy (v1.4 R1 — redundancy slice) -------------
    //
    // The redundancy is **off by default**: with an empty codec name (and
    // thus a zero payload type) the engine treats every inbound payload
    // type as ordinary media and the RTP / SDP paths stay byte-identical
    // to today.  When enabled, inbound packets on `redundancy_payload_type`
    // are unwrapped by the codec resolved through
    // `plugins::resolve_redundancy_codec(redundancy_codec_name)` and the
    // restored primary block is forwarded into the media path; a packet
    // whose RED framing is corrupt is dropped whole — it costs exactly one
    // packet (see `redundancy_drops()`).
    //
    // The codec is resolved per packet from the registry (Q1-a); there is
    // no owned engine-side codec state.
    //
    // @see `docs/plan/v1.4x-loss-layers-plan.md` §2 R1.
    //
    // The keys themselves (`redundancy_codec_name`,
    // `redundancy_payload_type`) live in **`RedundancyConfigKeys`**
    // (`nimrtc/engine/redundancy_config.hpp`) since v1.4x V5 — this
    // struct inherits from it, so `cfg.redundancy_codec_name = ...` is
    // unchanged for callers.  Only the *declaration* moved; that is what
    // lets a slice touch redundancy's configuration without naming
    // `engine.hpp` in its write set.
    //
    // @see `RedundancyConfigKeys`
    // @see `docs/plan/v1.4x-loss-layers-plan.md` §2 V5

    // ---- FEC protection (v1.4 R2 — FEC slice) ------------------------------
    //
    // FEC protects a group of outbound video packets with a separate
    // repair packet, recovered by the peer from the FEC stream.  It is
    // **off by default**: with an empty scheme name the engine protects
    // nothing.  It activates when `fec_scheme_name` names a scheme, or —
    // when `connectivity_profile` is one of `fec_enabled_profiles` — with
    // the seam's default scheme (the values the fec module registers are
    // named by that module; the engine refers to a scheme only through
    // the seam's constants, never by spelling the name itself).
    //
    // The sender's budget is a fixed overhead percentage of the protected
    // media: the total repair bytes stay within `fec_overhead_percent` of
    // the protected media bytes, and a repair is only taken while the
    // media alone has not saturated the scheduler's video pacing rate —
    // when the link is tight the sender prefers *not sending* the repair
    // over exceeding the budget.  Both bounds are enforced in
    // `detail::FecState`.
    //
    // The FEC payload type is derived deterministically from the session
    // (no config key, no SDP attribute — NimRTC↔NimRTC only), so there is
    // no `fec_payload_type` knob.
    //
    // The keys themselves (`fec_scheme_name`, `fec_overhead_percent`,
    // `fec_enabled_profiles`) live in **`FecConfigKeys`**
    // (`nimrtc/engine/fec_config.hpp`) since v1.4x V5 — this struct
    // inherits from it, so `cfg.fec_scheme_name = ...` is unchanged for
    // callers.  Only the *declaration* moved; that is what lets a slice
    // touch FEC's configuration without naming `engine.hpp` in its write
    // set.
    //
    // @see `FecConfigKeys`
    // @see `docs/plan/v1.4x-loss-layers-plan.md` §2 V5

    // ---- Simulcast negotiation (v1.4 R4 — simulcast slice) ---------------
    //
    // The three knobs that switch the RFC 8853 simulcast machinery on.
    // All off by default, so a host that never touches them sees exactly
    // the single-encoding behaviour it saw before.
    //
    // When `simulcast_enabled` is on, the configured extra encodings
    // with a non-empty `rid` form the simulcast ladder.  The receiver's
    // BWE estimate drives which layer is decoded; the unselected layers
    // are still sent, at a reduced rate, so the receiver can switch
    // without waiting for a renegotiation.
    //
    // The keys themselves (`simulcast_enabled`, `simulcast_max_layer`,
    // `simulcast_hysteresis_bps`) live in **`SimulcastConfigKeys`**
    // (`nimrtc/engine/simulcast_config.hpp`) since v1.4x V5 — this
    // struct inherits from it, so `cfg.simulcast_enabled = true` is
    // unchanged for callers.  Only the *declaration* moved; that is what
    // lets a slice touch simulcast's configuration without naming
    // `engine.hpp` in its write set.
    //
    // @see `SimulcastConfigKeys`
    // @see `docs/plan/v1.4x-loss-layers-plan.md` §2 V5

    // ---- SVC (v1.4 R6 receive / v1.4x S2 send negotiation) ---------------
    //
    // The receive-side counterpart of the R4 selection: when a VP9
    // spatial-layer stream (SS structure, RFC 9628 dependency
    // descriptor) is received, decode only up to the requested layer —
    // ancestors must decode (data dependency), higher layers must not
    // (pure waste) — switch up/down without a reset, and report the
    // actual decoded layer in the stats.
    //
    // The send side (slice s2-svc-negotiation): `svc_send_layers` names
    // the number of spatial layers the VP9 sender declares.  0/off
    // keeps today's single-layer send; set ≥ 2 and the engine forwards
    // the count to the encoder's SVC send-control surface.  The
    // negotiation is a downward gate only — an answer that does not
    // carry the SVC metadata back still negotiates single-layer, never
    // erroring and never half-opening.
    //
    // All off by default, so a host that never touches them sees exactly
    // the today's behaviour: every spatial layer is decoded, and the
    // sender emits a single layer.
    //
    // The keys themselves (`svc_receive_enabled`, `svc_max_layer`,
    // `svc_send_layers`) live in **`SvcConfigKeys`**
    // (`nimrtc/engine/svc_config.hpp`) since v1.4x V5 — this struct
    // inherits from it, so `cfg.svc_receive_enabled = true` is
    // unchanged for callers.  Only the *declaration* moved; that is
    // what lets a slice touch SVC's configuration without naming
    // `engine.hpp` in its write set.
    //
    // @see `SvcConfigKeys`
    // @see `docs/plan/v1.4x-loss-layers-plan.md` §2 V5
    // @see `specs/slices/s2-svc-negotiation.md`
};
// ---------------------------------------------------------------------------
// Public callbacks
// ---------------------------------------------------------------------------

using NIMRTC_API_STABLE AudioFrameCallback = std::function<void(const float* pcm, size_t num_samples)>;

/** Called for every inbound video frame, before decoding.
 *
 *  @param nal   The frame's Annex-B bitstream: `00 00 00 01 | nalu`
 *               `00 00 00 01 | nalu` ...  (one start code per NAL unit).
 *               For the non-Annex-B codecs (VP8 / VP9 / AV1) this is the
 *               codec's own payload framing.
 *  @param len   Length of @p nal in bytes.
 *  @param keyframe  True if the frame is a key frame.
 *
 *  The RTP wire format carries *bare* NAL units (RFC 6184 §5.1); the
 *  receiver reconstructs the Annex-B start codes before handing the frame
 *  over, so the buffer can be fed to a decoder as-is. */
using NIMRTC_API_STABLE VideoFrameCallback = std::function<void(const uint8_t* nal, size_t len, bool keyframe)>;
using NIMRTC_API_STABLE EngineErrorCallback = std::function<void(uint32_t err, std::string_view msg)>;
using NIMRTC_API_STABLE EngineStateCallback = std::function<void(const char* state)>;

/** Called for every DTMF event the engine decodes.
 *
 *  v1.2.0 (session capability plan D1): the callback fires once per
 *  *completed* RFC 4733 event -- that is, when the end-of-event packet
 *  arrives, with the accumulated duration of the whole key press.  The
 *  intermediate packets of the repetition sequence (RFC 4733 §2.5) do
 *  not fire it, so a host that counts events does not have to
 *  de-duplicate. */
using NIMRTC_API_STABLE DtmfEventCallback =
    std::function<void(const nimrtc::plugins::DtmfEvent& event)>;

// ---------------------------------------------------------------------------
// Audio frame details (v1.2.0, audio pipeline WP-10, spec E-1)
// ---------------------------------------------------------------------------

/** Everything the host needs to know about one delivered audio frame.
 *
 *  This is the *detailed* counterpart of the legacy
 *  `AudioFrameCallback`: the legacy callback carries the PCM and
 *  nothing else, this one carries the PCM together with the metadata a
 *  host needs to place the frame on a timeline (spec E-1). */
struct NIMRTC_API_STABLE AudioFrameInfo {
    /** Interleaved PCM, float, [-1.0, 1.0].
     *  Length = num_samples_per_channel * channels.
     *  Valid only for the duration of the callback. */
    const float*  pcm                 = nullptr;

    /** Samples per channel in `pcm`. */
    std::size_t   num_samples_per_channel = 0;

    /** Sample rate of `pcm` — the decoder's native rate (48000 for Opus).
     *  The host resamples if its device rate differs. */
    std::uint32_t sample_rate_hz      = 48000;

    /** Channel count of `pcm` — after downmix to the configured output
     *  channel count. */
    std::uint8_t  channels            = 1;

    /** RTP timestamp of the first sample in this frame. */
    std::uint32_t rtp_timestamp       = 0;

    /** Engine-thread instant at which the frame was handed to the host.
     *  On the engine's monotonic origin (same epoch as `tick()`'s `now_us`),
     *  NOT the Unix wall clock. */
    std::int64_t  playout_time_us     = 0;

    /** Peer's capture instant of this frame, in Unix microseconds.
     *  0 when the cross-end timeline seam has not yet reconstructed it
     *  (no usable Sender Report / abs-send-time yet — ADR-017).
     *  This is the audio side of the A/V-sync contract (C-4): the host
     *  compares it against the video frame's `capture_ts_us`. */
    std::int64_t  capture_time_us     = 0;

    /** True when this frame is concealment (PLC) audio. */
    bool          concealed           = false;

    /** True when this frame was reconstructed from in-band FEC. */
    bool          fec_recovered       = false;
};

/** The negotiated format of the inbound audio stream.
 *  Filled in by `remote_audio_format()` once the remote SDP has been
 *  processed. */
struct NIMRTC_API_STABLE AudioFormat {
    /** Decoder output rate — the codec's native rate (48000 for Opus). */
    std::uint32_t sample_rate_hz      = 48000;

    /** Channel count after the engine's downmix — what the host receives. */
    std::uint8_t  channels            = 1;

    /** The negotiated payload type (RFC 7587 Opus = 111). */
    std::uint8_t  payload_type        = 111;

    /** Negotiated frame duration in ms (10 / 20 / 40 / 60). */
    std::uint16_t frame_duration_ms   = 20;
};

using NIMRTC_API_STABLE AudioFrameInfoCallback =
    std::function<void(const AudioFrameInfo& info)>;

// ---------------------------------------------------------------------------
// Per-stream video statistics (remote-desktop plan H4)
// ---------------------------------------------------------------------------

/**
 * @brief One encoding's entry in a stream's statistics snapshot (R3 —
 *        the layering model).
 *
 * A stream carries an encoding list, and each encoding reports its own
 * identity and its own counts.  `VideoStreamStats::encodings` holds one
 * entry per encoding; it is **empty for a single-encoding stream** —
 * empty = today's behaviour — so the list only appears when a stream
 * actually carries more than one encoding.
 *
 * The stream-level counts are the **sum** over the encodings, so a host
 * can read either the aggregate or the per-encoding detail.
 */
struct NIMRTC_API_STABLE VideoEncodingStats {
    /** The encoding's stable id ("default", "low", "high", ...). */
    std::string encoding_id;

    /** The RFC 8853 restricted-id ("" when none was configured). */
    std::string rid;

    /** The encoding's own RTP SSRC (R3-1). */
    std::uint32_t ssrc = 0;

    /** The encoding's own RTP payload type. */
    std::uint8_t payload_type = 0;

    /** The encoding's resolution. */
    std::uint32_t width = 0;
    std::uint32_t height = 0;

    /** The encoding's current outbound bitrate, in bits per second. */
    std::uint32_t bitrate_bps = 0;

    /** The frames the host pushed through this encoding. */
    std::uint64_t frames_sent = 0;

    /** The frames this encoding's encoder produced. */
    std::uint64_t frames_encoded = 0;

    /** The RTP packets this encoding emitted. */
    std::uint64_t packets_sent = 0;

    /** The RTP bytes this encoding emitted (header + payload). */
    std::uint64_t bytes_sent = 0;

    /** The keyframes this encoding emitted. */
    std::uint64_t keyframes_sent = 0;

    /** Whether this encoding is the receiver's currently selected layer
     *  (R4 — simulcast).
     *
     *  False for every encoding when simulcast is off, and for the
     *  primary encoding (rid "") of a simulcast stream. */
    bool is_active = false;

    /** The rate this encoding is being sent at, as a percentage of the
     *  full rate (R4 — simulcast).
     *
     *  100 for the selected layer and for every non-simulcast encoding;
     *  a lower value for a layer the peer did not request (the reduced
     *  send rate of the spec's §发送端). */
    std::uint32_t send_rate_percent = 100;

    /** The share of the stream's bandwidth allocation this encoding was
     *  given by the second-level split (R5), in bits per second.
     *
     *  0 when the split is off (`encoding_split_enabled == false` —
     *  today's behaviour), or when this encoding does not participate (a
     *  zero `target_share` takes nothing). */
    std::uint32_t allocated_bps = 0;

    /** The rung of the ladder this encoding's share affords (R5):
     *  0 = the top rung, larger = further down.  Filled by the same
     *  split that fills `allocated_bps`. */
    std::uint32_t ladder_level = 0;
};

/**
 * @brief One video stream's entry in the statistics snapshot.
 *
 * The plan's H4 row asks that "the stats snapshot returns a **list** of
 * per-stream entries, each with its own bitrate / ladder level /
 * keyframe rate / backend id", and the acceptance criterion is "one
 * stats call returns one entry per active stream".
 *
 * The flat `Stats::video_*` fields still exist and describe the
 * **default** stream, so the single-stream call sites and their tests
 * keep working unchanged (the plan's R-3 row: the change is additive
 * and revertible).
 *
 * @see Stats::video_streams
 */
struct NIMRTC_API_STABLE VideoStreamStats {
    /** The stable stream id ("default", "screen", "camera", ...). */
    std::string stream_id;

    /** The RTP SSRC of the stream's (primary) encoding. */
    std::uint32_t ssrc = 0;

    /** The RTP payload type of the stream's encoding. */
    std::uint8_t payload_type = 0;

    /** The SDP mid of the m-line that carries the stream.
     *
     *  Empty when the stream has not been signalled yet. */
    std::string mid;

    /** The plugin id of the stream's codec ("h264", "av1", ...). */
    std::string codec_name;

    /** The identifier of the backend the stream's codec runs on
     *  ("nvenc", "openh264", "stub_h264", ...). */
    std::string backend_id;

    /** The stream's current outbound bitrate, in bits per second. */
    std::uint32_t bitrate_bps = 0;

    /** The rung of the resolution ladder the stream's rate controller
     *  currently sits on (0 = the best rung). */
    std::uint32_t ladder_level = 0;

    /** The stream's share of the session bandwidth budget, in bits per
     *  second (remote-desktop plan D5 / H4).
     *
     *  The number the split rule gave this stream — the same number the
     *  stream's own rate controller is handed, and the same number the
     *  pacer uses for the video class.  0 means "not computed yet" (no
     *  bandwidth estimate, or pacing disabled). */
    std::uint32_t bandwidth_share_bps = 0;

    /** The stream's weight in the bandwidth split (plan D5).
     *
     *  The relative claim the stream has on the elastic pool.  The
     *  default is 1 (an even split). */
    std::uint32_t bandwidth_weight = 1;

    /** The stream's keyframe rate, in keyframes per second. */
    std::uint32_t keyframe_rate_hz = 0;

    /** The frames the host pushed through this stream. */
    std::uint64_t frames_sent = 0;

    /** The frames this stream received (assembled by its receiver). */
    std::uint64_t frames_received = 0;

    /** The frames this stream's encoder produced. */
    std::uint64_t frames_encoded = 0;

    /** The RTP packets this stream emitted. */
    std::uint64_t packets_sent = 0;

    /** The RTP bytes this stream emitted (header + payload). */
    std::uint64_t bytes_sent = 0;

    /** The keyframes this stream emitted. */
    std::uint64_t keyframes_sent = 0;

    /** The rid of the layer this stream is receiving (R4 — simulcast).
     *
     *  Empty ("" = the single-encoding path) for every stream that is
     *  not the simulcast stream, and when simulcast is off. */
    std::string active_rid;

    /** The encoding id of the layer this stream is receiving, matching
     *  `active_rid`.  Empty when `active_rid` is. */
    std::string active_encoding_id;

    /** The spatial layer this stream actually decodes (R6 — SVC
     *  receive), named like `active_rid`: "sp0", "sp1", ...
     *
     *  Empty ("" = no SVC receive) for every stream that does not run
     *  the VP9 SVC receive path, and when `svc_receive_enabled` is off. */
    std::string decoded_layer;

    /** The decoded frames per spatial layer (R6 — SVC receive).
     *
     *  Index i counts the frames decoded at spatial layer i, so the
     *  vector has one entry per spatial layer observed on the wire once
     *  a frame with a layer-info octet was seen (0 .. highest SID).
     *  Empty when SVC receive is off. */
    std::vector<std::uint64_t> decoded_frames_per_spatial_layer;

    /** The per-encoding statistics of this stream (R3 — the layering
     *  model).
     *
     *  Empty for a single-encoding stream (empty = today's behaviour).
     *  When the stream carries more than one encoding, one entry per
     *  encoding is present, and the stream-level counts above are the
     *  sum over them. */
    std::vector<VideoEncodingStats> encodings;
};

/**
 * @brief The receive-side counterpart of `VideoStreamStats`: one entry
 *        per inbound RTP source (plan Track S / S2).
 *
 * ## Why this exists
 *
 * `VideoStreamStats` describes what *we* send.  It has no inbound
 * counterpart: the engine's flat `Stats` carries a single set of
 * `video_frames_received` / `video_bytes_received` counters that
 * describe *every* inbound stream mixed together.  That is fine for a
 * session with one peer stream and useless for anything else:
 *
 *   * a peer that sends **simulcast** (RFC 5956 — several encodings of
 *     the same picture on different SSRCs) puts three different
 *     qualities into one counter, so the host cannot tell which
 *     encoding it is actually receiving;
 *   * a session that receives from more than one source (an SFU, a
 *     peer that sends video and audio on separate SSRCs) has the same
 *     problem;
 *   * a host that wants "how many packets arrived on SSRC X" — the
 *     question a loss investigation actually asks — has no way to ask
 *     it.
 *
 * libwebrtc answers this with an `inbound-rtp` entry per SSRC.  This
 * is the same shape, reduced to what the engine actually knows.
 *
 * ## What one entry means
 *
 * An entry is keyed by the **SSRC** of the inbound source, because the
 * SSRC is the only thing on the wire that identifies a source: the
 * payload type says how to *decode* a packet, not who sent it, and the
 * peer may reuse a payload type for several sources.
 *
 * The entry accumulates over the life of the source.  A source that
 * restarts (a new SSRC) gets a new entry; a source that disappears
 * keeps its entry, so a host reading the list after the peer stopped
 * still sees the totals it produced.
 *
 * @see Stats::inbound_rtp_streams
 */
struct NIMRTC_API_STABLE InboundRtpStats {
    /** The RTP SSRC of the inbound source. */
    std::uint32_t ssrc = 0;

    /** The RTP payload type the source's packets arrived with.
     *
     *  The payload type is *observed*, not negotiated: it is whatever
     *  the peer actually put on the wire.  A peer that changes its
     *  payload type mid-stream (RFC 3264 §5.1 allows a PT change
     *  after a re-INVITE) shows up here as a changed value. */
    std::uint8_t payload_type = 0;

    /** What the source carries: "video", "audio" or "unknown".
     *
     *  The engine routes inbound RTP by payload type (the negotiated
     *  routing table), so it knows which plane a source belongs to.
     *  A source that arrived before the routing table was active is
     *  "unknown". */
    std::string kind;

    /** The RTP packets received from this source. */
    std::uint64_t packets_received = 0;

    /** The RTP bytes received from this source (header + payload). */
    std::uint64_t bytes_received = 0;

    /** The packets the receiver identified as *missing* for this
     *  source (the gaps in the sequence space).
     *
     *  This is the loss figure a host actually wants: the number of
     *  packets the peer sent that never arrived.  It is counted by
     *  the receive pipeline, which is the only party that sees the
     *  sequence space. */
    std::uint64_t packets_lost = 0;

    /** The NACK entries this engine emitted for this source (the
     *  retransmission requests it sent the peer). */
    std::uint64_t nacks_sent = 0;

    /** The frames assembled from this source's packets (the decoded
     *  access units). */
    std::uint64_t frames_received = 0;

    /** The frames that arrived but could not be assembled (a
     *  truncated access unit, an incomplete FU-A chain). */
    std::uint64_t frames_incomplete = 0;

    /** The interarrival jitter of this source, in milliseconds.
     *
     *  The value the receiver's jitter buffer reports for this
     *  source. */
    std::uint32_t jitter_ms = 0;

    /** The current playout delay of this source, in milliseconds. */
    std::uint32_t playout_delay_ms = 0;

    /** The RTP Stream Identifier this source's packets carry.
     *
     *  RFC 8852 §3.3 defines the element; RFC 8853 §5.5 makes it the
     *  *only* thing that binds a simulcast packet to a layer.  An SSRC
     *  alone says "a source"; the rid says "which layer of the peer's
     *  ladder".
     *
     *  Empty when the peer never advertised the extension, or when the
     *  source's packets carry no such element. */
    std::string rid;
};

// ---------------------------------------------------------------------------
// Per-stream audio statistics (v1.2 plan Track S / S4)
// ---------------------------------------------------------------------------

/**
 * @brief One audio stream's entry in the statistics snapshot.
 *
 * The audio plane's counterpart of `VideoStreamStats`.  The v1.2 plan's
 * **S4** row asks for "a per-audio-stream entry and an aggregation
 * surface", because the audio side had no counterpart to
 * `VideoStreamStats`: every audio number was a flat `audio_*` counter
 * with no stream identity attached to it.
 *
 * ## What this entry describes
 *
 * One **audio track** — the session's audio m-line — in *both*
 * directions: what the engine sent on it, and what it received on it.
 *
 * It is deliberately **not** a second per-SSRC inbound table: Track S's
 * **S2** row already published `Stats::inbound_rtp_streams`, which
 * carries every inbound source — audio included — keyed by SSRC.  A
 * per-SSRC audio list here would publish the same packets twice, and a
 * host that summed both lists would count every packet twice.  What
 * this entry adds is the part S2 cannot know: the **outbound** half of
 * the track, and the *pipeline's* figures for the source the receive
 * side is actually working on.
 *
 * ## Why the audio side needs this
 *
 * The video plane is **multi-stream** (the screen, the camera, a
 * thumbnail — remote-desktop plan H1), so a flat video counter is
 * ambiguous the moment a second stream exists.  The audio plane is
 * **single-stream today**, and that is exactly why the flat counters
 * are still unambiguous — but only *by accident of the current
 * topology*.  The moment a second audio source appears (a second
 * microphone, a mixed programme bus), the flat counters become
 * unattributable, and every caller that wants "how is the microphone
 * doing" has to guess.
 *
 * The entry therefore names the track it describes, so the shape
 * survives the topology change instead of having to be redrawn then.
 * That is also why the published field is a **list**: today it holds
 * one entry, and it grows rather than being reshaped.
 *
 * ## What the counters mean
 *
 * The **send** side is the engine's own: it counts the frames it
 * encoded, the RTP packets it emitted and the bytes it put on the
 * wire.  The **receive** side is split the way the audio pipeline
 * splits it (spec B-13): the engine counts what it handed to the host
 * (frames, samples, concealed frames, FEC recoveries), and the
 * *receive pipeline* counts what happened on the wire (packets lost,
 * decode errors, jitter, playout delay) — it is the only party that
 * sees the source's sequence space.
 *
 * The flat `Stats::audio_*` fields still exist and describe the same
 * track, so the existing call sites and their tests keep working
 * unchanged.  The list is **additive**.
 *
 * @see Stats::audio_streams
 * @see Stats::inbound_rtp_streams — the per-SSRC inbound breakdown (S2)
 */
struct NIMRTC_API_STABLE AudioStreamStats {
    /** The stable stream id ("default" for the engine's own track). */
    std::string stream_id;

    /** The RTP SSRC of the stream's outbound encoding. */
    std::uint32_t ssrc = 0;

    /** The RTP SSRC of the *inbound* source the engine is receiving.
     *
     *  0 when nothing has arrived yet.  It is a different number from
     *  `ssrc` because the peer picks its own SSRC — the two are the
     *  two ends of the same track. */
    std::uint32_t inbound_ssrc = 0;

    /** The RTP payload type of the stream's encoding.

     *  The *negotiated* one when a negotiation has happened, the
     *  configured one otherwise. */
    std::uint8_t payload_type = 0;

    /** The encoding name ("opus", "PCMU", "PCMA", ...). */
    std::string codec_name;

    /** The RTP clock of the stream, in Hz (48000 for Opus). */
    std::uint32_t clock_rate_hz = 0;

    /** The channel count of the stream. */
    std::uint8_t channels = 0;

    /** The negotiated frame duration, in milliseconds (10 / 20 / 40 / 60). */
    std::uint16_t frame_duration_ms = 0;

    /** The stream's current outbound bitrate, in bits per second. */
    std::uint32_t bitrate_bps = 0;

    /** The bitrate the encoder currently runs at, in bits per second.

     *  It equals the configured ceiling until the BWE-linked adaptation
     *  lowers it (or raises it back towards that ceiling). */
    std::uint32_t encoder_bitrate_bps = 0;

    // ---- The send side ------------------------------------------------

    /** The RTP packets this stream emitted. */
    std::uint64_t packets_sent = 0;

    /** The RTP bytes this stream emitted (header + payload). */
    std::uint64_t bytes_sent = 0;

    /** The frames that could not be encoded.

     *  An encode failure is never silent: it is counted here and
     *  reported through the engine's error callback, so a host that
     *  feeds PCM at the wrong rate sees an error instead of silence. */
    std::uint64_t encode_errors = 0;

    /** The PCM samples the host handed to the engine. */
    std::uint64_t samples_in = 0;

    // ---- The receive side ----------------------------------------------

    /** The RTP packets received from this stream. */
    std::uint64_t packets_received = 0;

    /** The RTP bytes received from this stream (header + payload). */
    std::uint64_t bytes_received = 0;

    /** The decoded frames the engine handed to the host. */
    std::uint64_t frames_received = 0;

    /** The PCM samples the engine handed to the host. */
    std::uint64_t samples_received = 0;

    /** The frames that were produced by packet-loss concealment. */
    std::uint64_t frames_concealed = 0;

    /** The frames that were reconstructed from in-band FEC. */
    std::uint64_t frames_fec_recovered = 0;

    /** The packets inferred lost on this stream's sequence space. */
    std::uint64_t packets_lost = 0;

    /** The decode failures on this stream. */
    std::uint64_t decode_errors = 0;

    /** The packets the jitter buffer dropped to stay inside its memory
     *  bound (v1.3 plan Q2 / video plan R4).
     *
     *  A non-zero value says "the receiver could not keep up with the
     *  sender" — it is the *report* of the bound firing, not an error
     *  count.  It is the buffer's own counter, republished unchanged. */
    std::uint64_t packets_dropped = 0;

    /** The stream's current interarrival jitter, in milliseconds. */
    std::uint32_t jitter_ms = 0;

    /** The stream's current playout delay, in milliseconds. */
    std::uint32_t playout_delay_ms = 0;
};

// ---------------------------------------------------------------------------
// The transport plane (v1.2 plan Track S / S5)
// ---------------------------------------------------------------------------

/**
 * @brief One end of the ICE candidate pair the session is using.
 *
 * The engine's transport plane is ICE (RFC 8445) -> DTLS (RFC 6347) ->
 * SRTP (RFC 3711), and the *first* of those is the one that decides
 * **where the packets actually go**.  A session that "is not working"
 * is almost never broken in DTLS or SRTP: it is a path problem -- the
 * candidate pair was never nominated, or it was nominated through a
 * relay the host did not expect.
 *
 * This struct says which path that is.  It is the seam's
 * `plugins::IceCandidate`, projected into the engine's public surface
 * so a host does not have to reach past `get_ice_transport()` and
 * interpret the plugin vocabulary itself.
 *
 * @see TransportStats::selected_pair
 */
struct NIMRTC_API_STABLE IceCandidateInfo {
    /** The candidate's IP literal (no brackets, even for IPv6). */
    std::string address;

    /** The candidate's port. */
    std::uint16_t port = 0;

    /** The candidate's transport protocol, lower-cased: "udp" / "tcp".
     *
     *  ICE-over-TCP (RFC 6544) is not implemented yet (plan C2), so this
     *  is "udp" for every pair a v1.2.0 engine can select. */
    std::string protocol;

    /** The candidate's type, lower-cased: "host", "srflx", "prflx" or
     *  "relay" (RFC 8445 5.1.2.1).
     *
     *  "relay" is the one a host usually wants to see: it says the
     *  traffic is going through a TURN server, which explains a latency
     *  the host would otherwise attribute to the network. */
    std::string type;
};

/**
 * @brief The ICE candidate pair the session is using.
 *
 * A *pair* is one path: our end and the peer's end, connected to each
 * other by the connectivity checks (RFC 8445 5.1.2).  Both ends are
 * published because a diagnosis usually needs both -- "where does my
 * traffic leave from, and where does it arrive?" -- and because the two
 * ends can differ in *kind*: a local host candidate reaching a remote
 * relay candidate is the shape of a TURN-relayed path.
 *
 * @see TransportStats::selected_pair
 */
struct NIMRTC_API_STABLE IceCandidatePairInfo {
    /** Our end of the pair. */
    IceCandidateInfo local;

    /** The peer's end of the pair. */
    IceCandidateInfo remote;
};

/**
 * @brief The transport-plane statistics (v1.2 plan Track S / S5).
 *
 * The v1.2 plan's **S5** row says the engine's statistics surface had
 * "**ICE has no statistics at all**: no candidate-pair entries, no RTT,
 * no `selected_local()` / `selected_remote()`", and that this is also
 * the precondition the connectivity track's **C4** row depends on
 * ("Surface `selected_local()` / `selected_remote()`, candidate pairs,
 * and failure reasons through the Track S registry").
 *
 * This struct is that surface.  It carries the three planes of the
 * session's transport:
 *
 *   - **ICE** -- the agent's state, the candidate pair it nominated, and
 *     the round-trip time the feedback path measured.
 *   - **DTLS** -- the handshake's state and the role the negotiation
 *     resolved (RFC 5763 5).
 *   - **SRTP** -- how much was protected, how much was unprotected, and
 *     how many packets failed to authenticate.
 *
 * ## Why one struct and not three
 *
 * The three planes are one *path*, and a diagnosis that reads them
 * separately has to reassemble the path by hand.  The typical question
 * a host asks is "is this session encrypted, and is it going where I
 * think it is?" -- and the answer needs all three: the ICE state says
 * whether there is a path, the DTLS state says whether the path is
 * protected, and the SRTP counters say whether the protection is
 * actually working.
 *
 * ## What is *not* here
 *
 * **No new probes.**  The RTT is the one the engine already measures
 * from the peer's Receiver Reports (the LSR / DLSR pair against our own
 * Sender Report, RFC 3550 6.4.1) -- the same figure the bandwidth
 * estimator consumes.  The statistics surface republishes it; it does
 * not measure it a second time.
 *
 * **No per-candidate-pair list.**  libjuice nominates exactly one pair
 * and does not expose the others it tried, so a list of candidate pairs
 * would be a list of one -- and, worse, would suggest the engine can
 * enumerate paths it cannot actually see.  What the engine publishes is
 * the pair that is *in use*, plus the counters that say whether it is
 * working.
 *
 * @see Stats::transport
 */
struct NIMRTC_API_STABLE TransportStats {
    // ---- ICE (RFC 8445) ----------------------------------------------------
    /** The ICE agent's state, lower-cased: "disconnected", "gathering",
     *  "connecting", "connected", "completed" or "failed".
     *
     *  Empty before the engine has a transport.  This is the same
     *  vocabulary as `NimRTCEngine::ice_state_string()`. */
    std::string ice_state;

    /** The ICE restarts performed so far (RFC 8445 9.1.1.1).
     *
     *  0 means the session never restarted. */
    std::uint32_t ice_restart_count = 0;

    /** The candidate pair the agent nominated, if it has nominated one.
     *
     *  Empty until the connectivity checks settle on a path, which is
     *  *after* the agent reaches Connected.  A session that stays empty
     *  here while `ice_state` says "connected" is a session whose
     *  checks passed but whose nomination has not landed yet -- the two
     *  facts are distinct and a host diagnosing a slow connect needs
     *  both. */
    std::optional<IceCandidatePairInfo> selected_pair;

    /** True when the selected pair goes through a TURN relay.
     *
     *  This is the *derived* form of `selected_pair`'s candidate types,
     *  published separately because it is the one bit a host actually
     *  branches on: a relayed path has a different latency profile and
     *  a different failure mode than a direct one. */
    bool relayed = false;

    /** The round-trip time, in milliseconds, as measured by the peer's
     *  Receiver Reports.
     *
     *  **Instantaneous, not cumulative** -- it is the latest measurement,
     *  not a running total.  It is 0 until the peer has sent a
     *  Receiver Report that carries a usable LSR / DLSR pair; the
     *  engine does not synthesise a value it has not measured. */
    std::uint32_t rtt_ms = 0;

    /** True once a Receiver Report with a usable RTT has been received.
     *
     *  This is what distinguishes "the RTT is 0 because the path is
     *  fast" from "the RTT is 0 because nothing was ever measured" --
     *  a distinction a host cannot make from the number alone. */
    bool has_rtt = false;

    // ---- The gathering action (RFC 8445 5.1.1) ----------------------------

    /** The candidate *gathering* action's state: "new", "gathering" or
     *  "complete".
     *
     *  This is **not** `ice_state`.  `ice_state` is the agent's state
     *  machine (RFC 8445 §6) — it says whether the *session* has a path.
     *  This says whether the *collection* of candidates has finished —
     *  the action of RFC 8445 §5.1.1.  The two are independent, and a
     *  host that conflates them gets the wrong answer to "why is there
     *  no server-reflexive candidate yet":
     *
     *    - `ice_state == "connected"` with `ice_gathering_state ==
     *      "gathering"` is a **normal** state — a server-reflexive
     *      candidate may arrive after the path is already up
     *      (RFC 8445 §5.1.1.5);
     *    - `ice_state == "gathering"` with `ice_gathering_state ==
     *      "complete"` means the collection finished but the checks have
     *      not nominated anything yet.
     *
     *  "new" means the collection has not started. */
    std::string ice_gathering_state;

    /** The number of **host** candidates gathered (RFC 8445 §5.1.1.1).
     *
     *  Host candidates are the local interfaces; they are always
     *  gathered and need no server. */
    std::uint32_t ice_host_candidates = 0;

    /** The number of **server-reflexive** candidates gathered
     *  (RFC 8445 §5.1.1.2).
     *
     *  Zero when no STUN server was reachable — which is the answer to
     *  "the peer cannot see my address" on a network behind a NAT. */
    std::uint32_t ice_srflx_candidates = 0;

    /** The number of **relayed** candidates gathered (RFC 8445 §5.1.1.3).
     *
     *  Zero when no TURN allocation succeeded — which is the answer to
     *  "the peer cannot reach me at all". */
    std::uint32_t ice_relay_candidates = 0;

    /** Why this session failed to connect, if it did.
     *
     *  A **closed vocabulary** (six values, and no others):
     *
     *    - `"none"` -- nothing has failed;
     *    - `"no-candidates"` -- gathering finished and produced no
     *      candidates at all;
     *    - `"no-pair"` -- there are candidates, but no pair was ever
     *      nominated (RFC 8445 §5.1.2) — the session is **waiting** for
     *      one;
     *    - `"checks-failed"` -- the connectivity checks failed and the
     *      agent gave up (RFC 8445 §7.2.1);
     *    - `"credentials-rejected"` -- the TURN server refused the
     *      credentials;
     *    - `"transport-unsupported"` -- the TURN transport this build
     *      cannot speak.
     *
     *  The value is chosen by a **fixed priority order**, first match
     *  wins: `transport-unsupported` → `credentials-rejected` →
     *  `no-candidates` → `checks-failed` → `no-pair` → `none`.
     *
     *  **Why a closed vocabulary and not a free-form string.**  The
     *  point of this field is that a host can *act* on the answer: a
     *  refused credential means refresh the credential, a failed check
     *  means try another path, an unsupported transport means fix the
     *  configuration.  A free-form string would give the host a sentence
     *  to log and nothing to branch on.
     *
     *  **Why the priority order.**  The earlier entries are more
     *  specific and more actionable: a session whose TURN transport this
     *  build cannot speak would also report "no candidates", but the
     *  first is the true cause and the second is a symptom.
     *
     *  **Why `checks-failed` sits above `no-pair`.**  A session whose
     *  agent gave up has candidates *and* no nominated pair, so both
     *  facts are present.  But "no pair" reads as "still waiting for
     *  one", and a session that already gave up is not waiting — so
     *  "no-pair" is the waiting answer and the least severe of the
     *  five. */
    std::string ice_failure_reason;

    /** The TURN transport this session uses: "udp", "tcp" or "tls".
     *
     *  Empty when the session configures no TURN server.
     *
     *  This is the field that catches a **silent downgrade**: a session
     *  configured for TURN over TLS that ends up on plain UDP is a
     *  different (and much weaker) session, and "the transport was not
     *  the one you asked for" is a fact a host has no other way to
     *  learn (RFC 6062 §3.2, RFC 8656 §12). */
    std::string turn_transport_used;

    // ---- DTLS (RFC 6347) ---------------------------------------------------

    /** The DTLS session's state, lower-cased: "closed", "initial",
     *  "hello-verify", "hello-sent", "hello-received",
     *  "certificate-received", "key-exchange", "change-cipher-spec",
     *  "finished", "connected" or "failed".
     *
     *  Empty before the engine has a DTLS session. */
    std::string dtls_state;

    /** The DTLS role the negotiation resolved: "client" or "server".
     *
     *  Per RFC 5763 5 the offerer is normally the server, but the
     *  negotiation is driven by the peer's `a=setup` attribute, so
     *  neither end can assume its role.  Empty before the negotiation
     *  has run. */
    std::string dtls_role;

    /** The local certificate's fingerprint, in the colon-separated UPPER
     *  hex form of RFC 8122 ("AA:BB:...").
     *
     *  Empty before the DTLS session has a certificate. */
    std::string dtls_fingerprint;

    // ---- SRTP (RFC 3711) ---------------------------------------------------

    /** True once the DTLS-derived keying material has been installed and
     *  the outbound path is encrypted.
     *
     *  This is the *authority* on "is this session encrypted": every
     *  send path checks it before encrypting. */
    bool srtp_installed = false;

    /** The RTP packets the SRTP layer protected (encrypted). */
    std::uint64_t srtp_rtp_packets_protected = 0;

    /** The RTP packets the SRTP layer unprotected (decrypted). */
    std::uint64_t srtp_rtp_packets_unprotected = 0;

    /** The RTCP packets the SRTP layer protected (SRTCP). */
    std::uint64_t srtp_rtcp_packets_protected = 0;

    /** The RTCP packets the SRTP layer unprotected. */
    std::uint64_t srtp_rtcp_packets_unprotected = 0;

    /** The packets the SRTP layer refused: an authentication-tag
     *  mismatch, a replay, or a malformed packet.
     *
     *  A non-zero count means the peer sent something the engine could
     *  not authenticate -- a wrong key, a replayed packet, or a
     *  corrupted one.  It is the single most security-relevant number
     *  on this surface. */
    std::uint64_t srtp_auth_failures = 0;

    /** The packets the engine had to send but could not encrypt (no
     *  usable key).
     *
     *  This is the same figure the flat `Stats::srtp_drops` carries;
     *  it is repeated here so a host that reads only the transport
     *  entry has the complete picture of the SRTP plane. */
    std::uint64_t srtp_drops = 0;

    // ---- ICE recovery (v1.4 N3, ADR-031) ---------------------------------
    //
    // The three ICE-recovery fields live on the **flat `Stats`** (not on
    // this nested transport entry): ADR-031 §3.2 and the slice spec §6(b)
    // both name them `Stats::ice_recovery_state` /
    // `Stats::ice_recovery_restarts` / `Stats::ice_recovery_terminal_reason`.
    // A host that reads only `stats().ice_recovery_state` must not have to
    // know that the reconnection policy sits behind `stats().transport`.
    // (The ICE *transport* facts — gathering state, failure reason — do
    // live here, because they describe the transport plane.)
};

// ---------------------------------------------------------------------------
// The render / presentation plane (remote-desktop plan E5 / E6 / E7 / E9)
// ---------------------------------------------------------------------------

/**
 * @brief How the decoded picture is fitted into the viewer's window.
 *
 * Remote-desktop plan E7 ("full-screen / scale-to-fit"): the viewer
 * scales the decoded picture to its window **honouring the aspect
 * ratio**, so a 16:9 desktop shown in a 4:3 window is letterboxed
 * rather than stretched.
 *
 * The three modes:
 *
 *   - `kLetterbox` — fit the whole picture *inside* the window, keeping
 *     the aspect ratio.  The result is smaller than the window in one
 *     dimension and centred in the other; the uncovered area is black.
 *   - `kCrop` — fill the whole window, keeping the aspect ratio.  The
 *     overflow on one axis is cropped away.
 *   - `kStretch` — fill the whole window, ignoring the aspect ratio.  The
 *     picture is distorted; the mode exists because some hosts want it,
 *     not because it is correct.
 */
enum class NIMRTC_API_STABLE VideoAspectPolicy : std::uint8_t {
    /** Fit inside the window, preserving the aspect ratio. */
    kLetterbox = 0,
    /** Fill the window, preserving the aspect ratio (overflow cropped). */
    kCrop      = 1,
    /** Fill the window, ignoring the aspect ratio (the picture is
     *  distorted). */
    kStretch   = 2,
};

/**
 * @brief What the operator was looking at (remote-desktop plan E9).
 *
 * The engine records, per **displayed** frame, the capture timestamp and
 * the `ref_frame` id it resolves to.  That is what lets a host answer
 * "the user clicked on what they were looking at": the click names a
 * `ref_frame` id, the engine resolves the id to the capture instant of
 * the frame that was on the screen, and the host can act on *that*
 * picture rather than on "whatever is on the screen now".
 *
 * The product promise: **the click happened on the frame the operator was
 * looking at** — not on a frame that was captured later and happens to
 * be on the screen by the time the click is processed.
 *
 * The timestamps are on the ADR-017 cross-end timeline (the peer's clock,
 * reconstructed from the Sender Report / abs-send-time seam), so the
 * value is comparable with the sender's own capture instants and with
 * the engine's `ref_frame_to_capture_ts()` mapping.
 *
 * @see docs/adr/ADR-017-cross-end-timeline.md
 */
struct NIMRTC_API_STABLE DisplayedFrameInfo {
    /** The frame's capture timestamp, in microseconds on the ADR-017
     *  timeline (the peer's clock).  0 when the pipeline did not carry
     *  one. */
    std::int64_t  capture_ts_us  = 0;

    /** The `ref_frame` id the capture timestamp resolves to.
     *
     *  0 when the id is unknown — see `has_ref_frame`. */
    std::uint64_t ref_frame_id   = 0;

    /** The frame's per-SSRC sequence number. */
    std::uint32_t frame_seq      = 0;

    /** The local monotonic instant at which the frame was handed to the
     *  sink, in microseconds. */
    std::int64_t  rendered_at_us = 0;

    /** True when `ref_frame_id` resolves to a known frame. */
    bool          has_ref_frame  = false;
};

/**
 * @brief The frame binding an outgoing control command should carry
 *        (v1.5, `p3-cmd-frame-api`).
 *
 * Returned by `Engine::current_command_frame()`.  It is the operator's
 * view resolved to the frame timeline: the last displayed frame's
 * `ref_frame` id, the capture instant that id maps to, and how old that
 * instant already was when the binding was made.
 *
 * The encoding of these values into a control event belongs to the host
 * (the `ref_frame` field is part of the `rd_input` event format, and the
 * engine may not include that module's header).  The *resolution* is the
 * engine's, so every host names the same frame for the same click.
 *
 * @see Engine::current_command_frame
 * @see Engine::send_control_command
 */
struct NIMRTC_API_STABLE CommandFrameBinding {
    /** The `ref_frame` id the command refers to.  0 when
     *  `has_ref_frame` is false. */
    std::uint64_t ref_frame_id = 0;

    /** The capture instant of that frame, in microseconds on the
     *  ADR-017 cross-end timeline.  0 when unknown. */
    std::int64_t capture_ts_us = 0;

    /** How old the capture instant was at binding time, in
     *  microseconds (`now - capture_ts_us`).  0 when unknown. */
    std::int64_t age_us = 0;

    /** True when `ref_frame_id` resolves to a known frame.  False is a
     *  legal state, not an error: the command then carries no frame
     *  reference and is paired with the next displayed frame for the
     *  latency measurement. */
    bool has_ref_frame = false;
};

/**
 * @brief Command -> display latency, measured by the engine
 *        (v1.5, `p3-cmd-frame-api`).
 *
 * The question it answers: after the operator acted on frame *N*, how
 * long until a frame that reflects the action was on the screen?
 *
 * Pairing is a heuristic, and it is stated rather than hidden: an
 * outgoing command bound to `ref_frame` id *X* is paired with the first
 * displayed frame whose id *Y* satisfies *Y > X* (the operator acted on
 * what they saw, so the frame that reflects it is later in the same id
 * space).  An unbound command is paired with the next displayed frame.
 * A command that is never paired is dropped after the pending bound is
 * reached, so the measurement cannot grow without limit.
 *
 * The samples are kept in a bounded reservoir (1024): the p99 is over that
 * retained window, while the mean and max are over every sample ever
 * recorded.  Commands still pending when the session closes are dropped
 * with the session, not counted.
 *
 * ## How this differs from `input_to_photon` (`tools/rd_lan.py`)
 *
 * They are not the same number, and neither is a substitute for the other:
 *
 *   - `input_to_photon` (the QoE collector's metric, printed by the demo
 *     script as p50 / p95) goes from an **input event** to the frame that
 *     is displayed in response -- it includes the round trip and the
 *     remote side's reaction, and it needs a real display path.
 *   - `command_frame_skew` goes from a **command the engine accepted** to
 *     the frame that reflects it, on the engine's own clock.  It is
 *     measurable headless, and it is p99 because the question it answers
 *     ("is the link still usable right now") is about the tail.
 *
 * They share the pairing heuristic (see `engine_command_latency.hpp`), so
 * a session can compare them without wondering whether the two disagree
 * about which frame reflects which command.
 *
 * @see Engine::send_control_command
 * @see Engine::Stats::command_frame_skew
 */
struct NIMRTC_API_STABLE CommandFrameSkewStats {
    /** The number of commands that were paired with a displayed frame. */
    std::uint64_t paired_count = 0;

    /** The number of commands that were forgotten unpaired because the
     *  pending bound (256) was reached. */
    std::uint64_t dropped_count = 0;

    /** The number of commands currently waiting for their frame. */
    std::uint64_t pending_count = 0;

    /** The mean of every sample ever recorded, in microseconds. */
    std::int64_t mean_us = 0;

    /** The largest sample ever recorded, in microseconds. */
    std::int64_t max_us = 0;

    /** The 99th percentile of the retained (1024) samples, in
     *  microseconds (nearest rank). */
    std::int64_t p99_us = 0;
};


/**
 * @brief One echoed cursor movement (remote-desktop plan E6).
 *
 * The engine's input-echo seam is expressed with **plain engine types**
 * on purpose: the event vocabulary belongs to the `rd_input` module, and
 * the engine may not include a concrete module header (Layout
 * Invariant 4 / ADR-025).  So the seam carries the three things a
 * cursor echo needs — a position and a timestamp — and the G-track
 * wiring turns *that* into the module's own event encoding.
 */
struct NIMRTC_API_STABLE InputEchoEvent {
    /** The cursor's horizontal position, in the host's own coordinate
     *  space (pixels). */
    double x = 0.0;

    /** The cursor's vertical position, in the host's own coordinate space
     *  (pixels). */
    double y = 0.0;

    /** The instant the movement happened, in microseconds on the
     *  engine's monotonic clock.  It is what the age budget is measured
     *  against. */
    std::int64_t timestamp_us = 0;
};

/** The callback that receives an accepted echo. */
using NIMRTC_API_STABLE InputEchoCallback =
    std::function<void(const InputEchoEvent& event)>;

/**
 * @brief The render clock's counters (remote-desktop plan E5).
 *
 * These are the numbers that make the render clock *observable*: a
 * session in which the picture and the sound drift apart shows up here
 * as a rising `frames_dropped_sync` / `frames_delayed` count, and the
 * `last_skew_ms` says in which direction they drifted.
 */
struct NIMRTC_API_STABLE VideoSyncStats {
    /** The frames the render clock presented unchanged (the skew was
     *  inside the tolerance band). */
    std::uint64_t frames_presented = 0;

    /** The frames the render clock dropped (the video was *ahead* of the
     *  audio, so showing them would have put the picture before the
     *  sound it belongs to). */
    std::uint64_t frames_dropped_sync = 0;

    /** The frames the render clock held back (the video was *behind* the
     *  audio). */
    std::uint64_t frames_delayed = 0;

    /** The summed hold time, in microseconds. */
    std::int64_t total_delay_us = 0;

    /** The most recent skew the render clock saw, in milliseconds.
     *  Positive means the video was behind the audio; negative means it
     *  was ahead. */
    double last_skew_ms = 0.0;
};

// ---------------------------------------------------------------------------
// The data-channel plane (plan Track S / S6)
// ---------------------------------------------------------------------------

/**
 * @brief One data channel's statistics (plan Track S / S6).
 *
 * The data-channel plane had **no** statistics at all before this
 * entry: `ControlChannelStats` describes the engine's *own* control
 * channel (the remote-desktop control plane), not the user-facing
 * channels a host opens with `create_data_channel()`.  A host that
 * opened a "telemetry" channel and a "cmd" channel could not tell
 * whether either was actually moving data — the classic "is the
 * feature working?" question that a statistics surface exists to
 * answer.
 *
 * The shape is the same as the video (`VideoStreamStats`) and audio
 * (`AudioStreamStats`) entries: **one entry per channel**, each with
 * its own identity and its own counters.
 *
 * ## Where the numbers come from
 *
 * The **inbound** half is the engine's own account: the engine
 * installs the channel's callbacks, so it sees every inbound message
 * and can count it.  The **outbound** half is the *backend's* account
 * (`plugins::IDataChannel::stats()`): only the backend knows how many
 * messages it handed to the transport, how many a
 * partial-reliability policy dropped, and how many it had to
 * retransmit.  A backend that does not implement the seam reports
 * zeroes there.
 *
 * @see Stats::data_channels
 */
struct NIMRTC_API_STABLE DataChannelStats {
    /** The engine-assigned channel id (1-based, monotonically
     *  increasing per engine).  Unique within one engine. */
    std::uint32_t channel_id = 0;

    /** The channel's label (the identity the host gave it when it
     *  called `create_data_channel()`). */
    std::string label;

    /** The reliability mode the channel was created with, as the
     *  canonical name ("reliable-ordered", "unreliable",
     *  "partial-reliable-ttl", "partial-reliable-count").
     *
     *  A host that wants to know *why* a message was dropped reads
     *  this: the two partial modes are the only ones that drop. */
    std::string reliability;

    /** The messages the channel sent (the backend's own count). */
    std::uint64_t messages_sent = 0;

    /** The bytes the channel sent (the backend's own count). */
    std::uint64_t bytes_sent = 0;

    /** The messages the channel received (the engine's count of the
     *  inbound callbacks). */
    std::uint64_t messages_received = 0;

    /** The bytes the channel received. */
    std::uint64_t bytes_received = 0;

    /** The messages a partial-reliability policy dropped (the
     *  backend's own count). */
    std::uint64_t messages_dropped = 0;

    /** The subset of `messages_dropped` the message lifetime (TTL)
     *  caused (v1.5, p3-webtransport-pr) — the messages that were too
     *  old to be worth sending.  Always `<= messages_dropped`.
     *
     *  NIMRTC_API_UNSTABLE: the field is additive and new; a backend
     *  that does not distinguish the two drop causes reports 0 here
     *  while `messages_dropped` still reports the total. */
    std::uint64_t messages_expired = 0;

    /** The messages the backend retransmitted. */
    std::uint64_t messages_retransmitted = 0;

    /** The messages still waiting in the outbound queue (a gauge). */
    std::uint64_t messages_pending = 0;

    /** The channel's last reported state ("connecting", "open",
     *  "closing", "closed", "error").  Empty when the backend never
     *  reported one. */
    std::string state;
};

// ---------------------------------------------------------------------------
// The remote-desktop pipeline breakdown (v1.2 plan Track S / S7)
// ---------------------------------------------------------------------------

/**
 * @brief The capture stage's half of the remote-desktop breakdown.
 *
 * One stage, one plane: how often the device produced a frame, how
 * long the device handoff took, and how many frames the device
 * delivered.
 *
 * @see RemoteDesktopStats
 */
struct NIMRTC_API_STABLE RemoteDesktopCaptureStats {
    /** The frame rate the capture device delivered, in frames per
     *  second (0 when not measurable yet).
     *
     *  Measured on the **device's own capture timestamps**, over the
     *  device's *sequence span* (`last_seq - first_seq` over
     *  `last_ts - first_ts`), so a device that stamps frames with its
     *  own clock still yields the rate *it* ran at — and a device whose
     *  queue overflowed (the pump fell behind and the device dropped
     *  frames) is still counted, because a delivery is identified by
     *  its **sequence number**, not by its timestamp.
     *
     *  0 means "not measurable yet" (fewer than two frames, or a span
     *  that moved backwards), not "zero frames per second". */
    double fps = 0.0;

    /** The mean cost of the capture device handoff, in milliseconds. */
    double ms = 0.0;

    /** The frames the capture device delivered.
     *
     *  A delivery is identified by its **sequence number**, not its
     *  timestamp: a bounded device queue drops the oldest frame when
     *  the pump falls behind, and such a frame's successor may carry a
     *  timestamp that is not greater than the last one the pump saw.
     *  Those frames are still deliveries and are counted; only a
     *  repeated sequence number (the same frame handed over twice) is
     *  not. */
    std::uint64_t frames = 0;
};

/**
 * @brief The encode stage's half of the remote-desktop breakdown.
 *
 * The codec's `encode()` call is the stage a remote-desktop session is
 * most often judged on: it is where a "the video is choppy" complaint
 * usually comes from.
 *
 * @see RemoteDesktopStats
 */
struct NIMRTC_API_STABLE RemoteDesktopEncodeStats {
    /** The rate the encoder ran at, in frames per second — the stage's
     *  *throughput*, over the stage's whole life (0 when the encoder
     *  never ran).
     *
     *  This is the number a "can this machine encode 1080p60?"
     *  question is really asking. */
    double fps = 0.0;

    /** The mean cost of the codec's encode call, in milliseconds. */
    double ms = 0.0;

    /** The p95 cost of the codec's encode call, in milliseconds — the
     *  number a stutter shows up in.  A good mean with a terrible p95
     *  is a session that hiccups. */
    double p95_ms = 0.0;

    /** The frames the encoder processed. */
    std::uint64_t frames = 0;
};

/**
 * @brief The decode stage's half of the remote-desktop breakdown.
 *
 * The receive side's counterpart of the encode plane: what the
 * *peer's* decoder cost, which is the half a viewer's session is
 * judged on.
 *
 * @see RemoteDesktopStats
 */
struct NIMRTC_API_STABLE RemoteDesktopDecodeStats {
    /** The rate the decoder ran at, in frames per second (0 when the
     *  decoder never ran). */
    double fps = 0.0;

    /** The mean cost of the codec's decode call, in milliseconds. */
    double ms = 0.0;

    /** The p95 cost of the codec's decode call, in milliseconds. */
    double p95_ms = 0.0;

    /** The frames the decoder processed. */
    std::uint64_t frames = 0;
};

/**
 * @brief Where the remote-desktop pipeline's time went.
 *
 * The QoE block (`plugins::QoeSnapshot`) measures what the operator
 * *felt* — freezes, latency, sharpness.  This block answers the
 * operator's follow-up question: **why**.  It is the pipeline broken
 * into its stages, each reported in the unit a human reasons about:
 *
 *   - **capture** — how often the device produced a frame, and how long
 *     the device handoff took;
 *   - **encode** — how long the codec's encode call took, and how many
 *     frames it processed;
 *   - **decode** — the receive side's counterpart.
 *
 * ## Why the stages are nested
 *
 * A screen-share session has three stages that matter, and each one
 * fails in its own way: the **capture** is not grabbing the desktop
 * fast enough, the **encoder** cannot keep up with the capture cadence,
 * or the **decoder** on the peer cannot keep up with what we send.  A
 * host that has to know which *prefix* carries which half cannot
 * compare the halves — and comparing them is the whole point ("the
 * capture ran at 30 fps and the encoder only at 24" is the diagnosis).
 *
 * So the shape follows the pipeline: `capture`, `encode`, `decode`,
 * each with its own rate, cost and count.  The two cross-stage
 * counters (`frames_dropped_before_encode` /
 * `frames_decoded_without_local_encode`) stay at the top level,
 * because they are about the *gap between two stages* and belong to
 * neither.
 *
 * ## Where the numbers come from
 *
 * Everything here is **derived** from the per-stage instrumentation
 * (`Stats::video_stage_capture` / `video_stage_encode` /
 * `video_stage_decode`) and from the capture timestamp the pipeline
 * already carries.  Nothing is timed a second time, so this block can
 * never disagree with the stage timings it summarises — and adding it
 * cost no work on the frame path.
 *
 * ## The frame rates
 *
 * `capture.fps` is the rate the *device* delivered frames, measured
 * over the device's own capture timestamps and its sequence span.  It
 * uses the device's own clock, not the engine's wall clock, so a
 * device that stamps with its own clock still yields the rate *it* ran
 * at.  `encode.fps` and `decode.fps` are the rates the respective
 * stage *ran at*, measured over the engine's monotonic clock across
 * the stage's whole life — they describe the stage's throughput.
 *
 * All three are 0 until there are at least two samples and a positive
 * interval; 0 means "not measurable yet", not "zero frames per second".
 *
 * @see Stats::remote_desktop
 * @see Stats::video_stage_capture / video_stage_encode / video_stage_decode
 */
struct NIMRTC_API_STABLE RemoteDesktopStats {
    /** The capture stage: the device's rate, its handoff cost and its
     *  frame count. */
    RemoteDesktopCaptureStats capture{};

    /** The encode stage: the codec's rate, its mean and p95 cost and
     *  its frame count. */
    RemoteDesktopEncodeStats encode{};

    /** The decode stage: the receive side's counterpart. */
    RemoteDesktopDecodeStats decode{};

    /** The frames captured but never handed to the encoder
     *  (`max(0, capture.frames - encode.frames)`).
     *
     *  This is the **gap between two stages**, so it lives at the top
     *  level rather than inside either of them. */
    std::uint64_t frames_dropped_before_encode = 0;

    /** The frames decoded (receive side) that were never encoded
     *  locally — this is informational only and is **not** an error
     *  counter: a receive-only session has an empty encode stage and a
     *  busy decode stage.  Kept out of the drop accounting on purpose. */
    std::uint64_t frames_decoded_without_local_encode = 0;
};
// ---------------------------------------------------------------------------
// NimRTCEngine
// ---------------------------------------------------------------------------

/** Main entry point for the NimRTC stack.
 *
 * ## Per-symbol stability annotations (v0.14.x PER-SYMBOL-CLASSIFY)
 *
 * The file-level header comment carries the full per-method list.
 * In brief:
 *   - Lifecycle (`open()` / `pre_open()` / `close()` / `tick()`) — STABLE.
 *   - Core payload (`send_audio()` / `create_offer()` /
 *     `process_remote_sdp()` / `create_data_channel()`) — STABLE.
 *   - Video (`start_video()` / `stop_video()` / `send_video()`) — UNSTABLE.
 *   - Accessors (`set_on_*()` / ICE diagnostics / plugin handles) — STABLE.
 *
 * The macro expands to nothing in default builds; it becomes load-bearing
 * when `NIMRTC_ENABLE_API_STABILITY_ANNOTATIONS=1` is set, at which point
 * `NIMRTC_API_UNSTABLE` emits the cross-compiler `[[deprecated]]` attribute.
 * Per ADR-015 §Decision 3: v0.x → v1.0.0 may mark DEPRECATED
 * but does not REMOVE any symbol. */

// The read-only device-policy value type, defined at the end of this
// namespace (v1-device-policy D3).  Forward-declared here because the
// class's static `default_device_policy()` returns it.
struct NIMRTC_API_STABLE DevicePolicyInfo;

class NIMRTC_API_STABLE NimRTCEngine {
public:
    // STABLE: the four fundamental engine lifecycle entry points; every
    // caller invokes at least one of them.
    /** Construct from a config. The caller may destroy / mutate `config`
     *  after this returns. */
    explicit NIMRTC_API_STABLE NimRTCEngine(EngineConfig config);
    NIMRTC_API_STABLE ~NimRTCEngine();

    NIMRTC_API_STABLE NimRTCEngine(const NimRTCEngine&)            = delete;
    NIMRTC_API_STABLE NimRTCEngine& operator=(const NimRTCEngine&) = delete;

    /** The current platform's default device policy (read-only).
     *
     *  A host that wants to know what `video_capture_name = "auto"`
     *  would resolve to reads this.  The four strings name the default
     *  screen-capture backend, camera backend and the (reserved, empty
     *  until D1) audio capture / playback backends for the current
     *  platform.  See `DevicePolicyInfo` at the end of this header.
     *
     *  @note v1-device-policy D3.  Always available; never throws. */
    static NIMRTC_API_STABLE DevicePolicyInfo default_device_policy() noexcept;

    // Lifecycle -----------------------------------------------------------
    //
    // `open()` / `pre_open()` / `close()` / `tick()` are the four
    // fundamental engine lifecycle entry points.  Marked STABLE.

    /** Bring the engine up: build the ICE / DTLS / SRTP pipeline and
     *  start ICE candidate gathering.  Idempotent only in the
     *  kConstructed -> kOpen transition; subsequent calls return
     *  immediately with kOk (or the prior open() error code). */
    NIMRTC_API_STABLE uint32_t open() noexcept;

    /** Tear the engine down: close all plugins, drop ICE sockets, drain
     *  pending DTLS / SRTP records.  Safe to call multiple times. */
    NIMRTC_API_STABLE void     close() noexcept;

    /** Start one call (v1.4 D7).
     *
     *  Wraps the "configure → open" sequence in one call.  Equivalent to
     *  assigning `config` and calling `open()`; `open()` itself is
     *  unchanged for existing hosts. */
    NIMRTC_API_STABLE int start(const EngineConfig& config) noexcept;

    /** End one call (v1.4 D7).
     *
     *  Closes in the **defined order**: the transport (ICE) first, then the
     *  codecs and plugins, then the `TransportSession` (which itself tears
     *  down ICE → DTLS → RTP → SCTP in that order).  The audio codecs are
     *  closed after ICE — while the transport is still up the audio
     *  pipeline must not die first, or in-flight frames would have nowhere
     *  to go. */
    NIMRTC_API_STABLE void     stop() noexcept;

    /** Hang up (v1.4 D7).
     *
     *  The difference from `stop()`: `hangup()` **carries a reason** and
     *  **notifies the peer first** (the reason is sent out), then closes in
     *  the same defined order.
     *
     *  @param reason The hangup reason (a string the peer sees).
     *  @return true when the hangup was performed. */
    NIMRTC_API_STABLE bool     hangup(std::string_view reason) noexcept;

    /** True iff the engine is in the kOpen state.  Cheap inline check;
     *  **usable from any thread** -- this is the one member that is
     *  genuinely thread-safe: it reads an atomic flag, not the engine's
     *  session state.
     *
     *  Note that "thread-safe" here is a statement about *this call*, not
     *  a licence to drive the engine from another thread: the media plane
     *  (`send_audio()`, `send_video()`, `start_video()`, …) is still
     *  single-threaded, and the flag is only a cheap guard against
     *  calling into a closed engine. */
    NIMRTC_API_STABLE bool     is_open() const noexcept { return state_.load(std::memory_order_acquire) == State::kOpen; }

    /** Optional early setup: creates the ICE transport (and all other modules)
     *  WITHOUT starting ICE candidate gathering.  Callers can then call
     *  set_remote_ice() to inject the peer's ICE credentials before open().
     *  This allows the loopback test to ensure the answerer knows the offerer's
     *  ICE ufrag/pwd BEFORE gather_candidates() starts, so libjuice sets the
     *  answerer to CONTROLLED instead of CONTROLLING (avoids ICE role conflict).
     *
     *  After pre_open(), call open() normally — gather_candidates() will fire.
     *  Can be called at most once. Returns same error codes as open(). */
    NIMRTC_API_STABLE uint32_t pre_open() noexcept;

    // Callbacks -----------------------------------------------------------
    //
    // `set_on_*()` install std::function callbacks the engine invokes during
    // tick().  Marked STABLE — the setter signature has been stable since
    // v0.10.0 and is consumed by every demo / test.

    /** Install the audio-frame callback.  Fires on the engine thread at
     *  the configured PCM rate.  Pass an empty std::function to clear. */
    NIMRTC_API_STABLE void set_on_audio_frame(AudioFrameCallback cb) noexcept { on_audio_frame_ = std::move(cb); }

    /** Install the detailed audio-frame callback.
     *
     *  Fires on the engine thread, after decoding, after downmix, and
     *  after the 3A render stage.  When it is set, it fires *after* the
     *  legacy callback; both receive the same buffer (spec E-2).
     *
     *  The legacy callback stays the recommended surface for a host that
     *  only needs PCM — this one exists for the host that has to place
     *  the frame on a timeline (A/V sync, capture-time bookkeeping).
     *  Pass an empty std::function to clear. */
    NIMRTC_API_STABLE void set_on_audio_frame_info(AudioFrameInfoCallback cb) noexcept {
        on_audio_frame_info_ = std::move(cb);
    }

    /** Install the video-frame callback.  Fires on the engine thread
     *  when the video pipeline assembles a complete frame (Annex-B
     *  framed NAL units, before decode).
     *  Pass an empty std::function to clear. */
    NIMRTC_API_STABLE void set_on_video_frame(VideoFrameCallback cb) noexcept { on_video_frame_ = std::move(cb); }

    /** Install the error callback.  Fires on the engine thread on
     *  non-fatal errors (DTLS retry exhausted, ICE consent loss, etc).
     *  Pass an empty std::function to clear. */
    NIMRTC_API_STABLE void set_on_error(EngineErrorCallback cb) noexcept     { on_error_       = std::move(cb); }

    /** Install the state-change callback.  Fires on the engine thread
     *  when the ICE / DTLS / connection state transitions.  The string
     *  argument is one of the canonical ICE state names ("new",
     *  "checking", "connected", "completed", "disconnected", "failed",
     *  "closed").  Pass an empty std::function to clear. */
    NIMRTC_API_STABLE void set_on_state_change(EngineStateCallback cb) noexcept { on_state_change_ = std::move(cb); }

    // ---- Call-state surface (v1.4 D7) -------------------------------------
    //
    // The confluence point for "how is this call doing": one callback that
    // spans the whole stack — connecting → connected → reconnecting →
    // failed / closed — carrying the N3 (reconnection), N4 (failure) and
    // N8 (path-change) details.  `set_on_control_message` lives next to it
    // because the two callbacks read as one surface (spec §五) — its
    // signature and semantics are unchanged.

    /** The call's state (v1.4 D7).
     *
     *  This is the **whole-stack** state, not just ICE's — a host asks
     *  "can this call be used", not "what is the ICE layer doing right
     *  now".
     *
     *  Migration order: `connecting` → `connected` → (`reconnecting` ↔
     *  `connected`)* → `failed` / `closed`. */
    enum class NIMRTC_API_STABLE CallState : std::uint8_t {
        kConnecting = 0,   ///< establishing (gathering / connecting)
        kConnected = 1,    ///< up
        kReconnecting = 2, ///< down, the engine is recovering per the N3 policy
        kFailed = 3,       ///< failed (has a failure_reason)
        kClosed = 4,       ///< over (stop() / hangup() / destructor)
    };

    /** The failure's kind (v1.4 D7, plan §5 D7-1).
     *
     *  The **enum** is for `switch`ing, the **string** is for logs — the
     *  two say the same thing: the enum is stable, the string is readable. */
    enum class NIMRTC_API_STABLE CallFailure : std::uint8_t {
        kNone = 0,
        kIceFailed = 1,           ///< ICE layer failed (checks-failed / no-pair)
        kDtlsFailed = 2,          ///< DTLS handshake failed
        kTurnRefused = 3,         ///< TURN server refused (transport-unsupported)
        kCredentialsRejected = 4, ///< credentials rejected (credentials-rejected)
        kMediaFailed = 5,         ///< media layer failed (codec / render / capture)
    };

    /** One call-state migration report (v1.4 D7). */
    struct NIMRTC_API_STABLE CallStateReport {
        /** The new state. */
        CallState state = CallState::kConnecting;

        /** The failure's kind (`state == kFailed`; otherwise kNone). */
        CallFailure failure = CallFailure::kNone;

        /** The failure's **string** (the N4 vocabulary):
         *  "transport-unsupported" / "credentials-rejected" /
         *  "no-candidates" / "no-pair" / "checks-failed" / "none". */
        std::string failure_reason;

        /** The path-change detail (N8's shape): old pair / new pair /
         *  reason.  Empty when no path change happened. */
        std::optional<IceCandidatePairInfo> old_pair;
        std::optional<IceCandidatePairInfo> new_pair;
        std::string path_change_reason;

        /** The reconnection detail (N3's shape): restarts used / budget
         *  left / terminal.  0 / 0 / false when no reconnection happened. */
        std::uint32_t restart_count = 0;
        std::uint32_t remaining_budget = 0;
        bool terminal = false;
    };

    using NIMRTC_API_STABLE EngineCallStateCallback =
        std::function<void(const CallStateReport&)>;

    /** Install the call-state callback (v1.4 D7).
     *
     *  Fires on the engine (tick) thread on a state **migration** — the
     *  same state is never reported twice, so this is not a per-frame
     *  event.  Pass an empty std::function to clear. */
    NIMRTC_API_STABLE void set_on_call_state(EngineCallStateCallback cb) noexcept;

    /** Install the callback that receives inbound control messages.
     *
     *  The callback fires on the engine's thread with one **whole**
     *  message.  The bytes are valid only for the duration of the call.
     *
     *  Placed next to `set_on_call_state` because the two callbacks read as
     *  one surface (v1.4 D7, spec §五) — this declaration's signature and
     *  semantics are unchanged. */
    NIMRTC_API_STABLE void set_on_control_message(
        std::function<void(std::span<const std::uint8_t>)> cb) noexcept;

    // ---- DataChannel callbacks (forwarded to every channel create_data_channel() returns) -
    //
    // Set once at engine construction / pre_open() time.  Every channel
    // created via create_data_channel() after this point receives these
    // callbacks through `IDataChannel::set_on_message` /
    // `IDataChannel::set_on_state` before its open() call.  The callbacks
    // are stored as `plugins::DataMessageCallback` /
    // `plugins::DataChannelStateCallback` (declared in
    // `src/plugins/include/nimrtc/plugins/datachannel.hpp`).
    //
    // No-op when the engine has `cfg.datachannel_name.empty()` — the
    // callbacks are still stored so callers don't have to gate by config.
    // (v1.2.0: `datachannel_name` defaults to `""`; in the default
    // `"web_transport"` backend family the field is ignored altogether
    // and the callbacks are still installed on the created channels.)
    NIMRTC_API_STABLE void set_on_data_message(plugins::DataMessageCallback cb) noexcept {
        on_data_message_ = std::move(cb);
    }
    NIMRTC_API_STABLE void set_on_data_state(plugins::DataChannelStateCallback cb) noexcept {
        on_data_state_ = std::move(cb);
    }

    /**
     * @brief Install the identity-carrying data-message callback
     *        (v1.2.0, WP-C1).
     *
     * The additive counterpart of `set_on_data_message()`: the callback
     * receives the same payloads, plus the identity of the channel the
     * message arrived on (`plugins::DataChannelMessage::label` and
     * `::channel_id`).
     *
     * A host that opens two channels can therefore tell which one a
     * message belongs to — the plain callback cannot express that.
     * The callback is installed on every channel the engine creates;
     * `channel_id` is assigned by the engine (monotonically increasing
     * per engine, starting at 1) and `label` is the channel's label.
     */
    NIMRTC_API_STABLE void set_on_data_message_ex(
        plugins::DataChannelMessageCallback cb) noexcept {
        on_data_message_ex_ = std::move(cb);
    }

    // ---- DataChannel creation --------------------------------------------
    //
    // Creates a new data channel by calling
    // `IDataChannelFactory::create()` on the factory resolved via
    // `core::PluginRegistry::instance().get_datachannel(datachannel_name)`.
    //
    // Returns nullptr when:
    //   - The data plane is disabled (the resolved factory id is empty —
    //     `datachannel_backend == ""`, see `init_datachannel_registry()`)
    //   - The engine is not open()ed yet
    //   - The factory id is not registered (the engine is open but the
    //     caller hasn't called `core::register_all_default_plugins()` or
    //     registered the requested backend themselves).
    //   - The factory's create() returned null (catastrophic OOM / impl bug).
    //
    // On success, the returned channel is open()ed with a default config
    // (label = @p label, reliability = kReliableOrdered, priority = 128,
    // ordered = true).  The engine installs `on_data_message_` /
    // `on_data_state_` on the channel before its open() call so the
    // callback set up via set_on_data_message() / set_on_data_state()
    // takes effect immediately.
    //
    // Note (v0.11.x follow-up): the returned channel is NOT yet wired
    // to the DTLS transport — see the comment in init_modules_once()
    // and create_data_channel().  Physical SCTP-over-DTLS plumbing is
    // deferred to the v0.11.x engine-integration follow-up PR.  v0.11.0
    // satisfies DC-1 Gate #1 via the §7 fallback (in-process
    // `test_datachannel_engine` 5/5 PASS).
    //
    // Must be called after open() succeeds — pre_open() / open() build
    // the ICE / DTLS / SRTP pipeline the channel will eventually sit on.
    // Calling before open() returns nullptr because the registry slot
    // isn't probed until init_modules_once() runs.
    //
    // STABLE: the factory-resolve + callback-install contract has been
    // stable since v0.11.0; the WebTransport / msquic backend that
    // lands in v0.14.x is a backend swap (no API change at this
    // signature).
    NIMRTC_API_STABLE
    [[nodiscard]]
    std::unique_ptr<plugins::IDataChannel>
    create_data_channel(std::string_view label) noexcept;

    /** Create a data channel with explicit reliability.
     *
     *  v0.15.0 (WebTransport product route): exposes the reliability
     *  selector that the label-only overload pins to kReliableOrdered.
     *  `kUnreliable` routes to the WebTransport datagram plane
     *  (`send_datagram`); `kReliableOrdered` routes to a bidirectional
     *  QUIC stream.  SCTP backend keeps its existing mapping.
     *
     *  The label-only overload delegates here with kReliableOrdered. */
    NIMRTC_API_STABLE
    [[nodiscard]]
    std::unique_ptr<plugins::IDataChannel>
    create_data_channel(std::string_view label,
                        plugins::DataChannelReliability reliability) noexcept;

    /** Create a data channel with an explicit per-message lifetime.
     *
     *  v1.5 (p3-webtransport-pr): the TTL was only reachable through the
     *  engine-wide `EngineConfig::datachannel_max_packet_lifetime_ms`, so
     *  a host could not give a "cmd" channel a 50 ms lifetime while its
     *  "telemetry" channel kept the engine default.  This overload adds
     *  the per-channel selector; it is additive, the two-argument
     *  overload keeps its exact signature and delegates here with the
     *  engine-wide value.
     *
     *  `max_packet_lifetime_ms` is **honoured only in the
     *  kPartialReliableTTL mode**.  In `kReliableOrdered` (and in the
     *  other modes) it is ignored: a reliable channel is not allowed to
     *  drop a message, so a lifetime has nothing to act on.  Passing 0
     *  keeps the engine-wide `EngineConfig::datachannel_max_packet_lifetime_ms`
     *  value (0 = unlimited).
     *
     *  The expiry is observable in `Stats::data_channels` as
     *  `messages_expired` (the subset of `messages_dropped` the TTL
     *  caused).
     *
     *  @param label                   The channel's identity.
     *  @param reliability             The reliability mode.
     *  @param max_packet_lifetime_ms  Per-message lifetime in
     *                                 milliseconds; 0 = the engine-wide
     *                                 setting; ignored unless the mode
     *                                 is `kPartialReliableTTL`. */
    NIMRTC_API_UNSTABLE
    [[nodiscard]]
    std::unique_ptr<plugins::IDataChannel>
    create_data_channel(std::string_view label,
                        plugins::DataChannelReliability reliability,
                        std::uint16_t max_packet_lifetime_ms) noexcept;

    // SDP — RFC 8829 compliant -----------------------------------------
    //
    // `create_offer()` / `process_remote_sdp()` are the two engine
    // entry points every P2P / interop demo exercises.  Marked STABLE;
    // the SDP serialisation is documented in `docs/plan/sdp-grammar.md`
    // and consumed by Chrome / libjuice / libwebrtc peers.
    NIMRTC_API_STABLE std::string create_offer() noexcept;
    NIMRTC_API_STABLE std::optional<std::string> process_remote_sdp(std::string_view remote_sdp) noexcept;

    // ---- Session / tracks / transceivers (v1.2.0, session capability plan)
    //
    // N1 / N2 / N3 / N4 / N5 and T1 / T2 / T3 / T4 of
    // `docs/plan/session-capability-plan.md`.
    //
    // ## The model
    //
    // The engine keeps a *session* — a set of tracks and a set of
    // transceivers (one transceiver per SDP m-line).  The session model
    // itself is a plugin (`plugins::ISession`), resolved through
    // `EngineConfig::session_name`; the built-in one registers under
    // the id "session".
    //
    // The host mutates the session through the calls below and then
    // asks for a new offer.  `needs_negotiation()` tells the host
    // whether the session changed since the last offer / answer, so a
    // signalling loop does not have to track the changes itself.
    //
    // ## Direction mapping (N4)
    //
    // The m-line's direction attribute is the direction of the
    // transceiver that owns the m-line:
    //
    //   | transceiver / track state            | m-line attribute |
    //   |--------------------------------------|------------------|
    //   | send + receive                       | `a=sendrecv`     |
    //   | send only                            | `a=sendonly`     |
    //   | receive only                         | `a=recvonly`     |
    //   | nothing attached                     | `a=inactive`     |
    //
    // ## Removed tracks and stopped transceivers (OD-A / N5 / T4)
    //
    // A removed track does **not** make its m-line disappear: the m-line
    // stays in the offer / answer with the direction `inactive`, and its
    // mid is never recycled.  The same holds for a stopped transceiver.
    // Keeping the mid stable is what stops the peer from mistaking a
    // removed m-line for a newly negotiated one.
    //
    // @note The media pipeline carries **one** audio stream and **one**
    //       video stream.  A transceiver the host adds beyond those is
    //       advertised in the SDP (so the negotiation is complete and
    //       the peer sees the m-line), but it does not open a second
    //       media pipeline.

    /** Add a track to the session.
     *
     *  The track is bound to a transceiver of the same kind — an
     *  existing one with a free send slot, or a new transceiver, in
     *  which case the offer grows by one m-line.
     *
     *  @return false when the id is already taken or the session model
     *          is disabled. */
    NIMRTC_API_STABLE bool add_track(std::string_view id,
                                     plugins::MediaKind kind,
                                     plugins::Direction dir) noexcept;

    /** Remove a track.
     *
     *  The track leaves the transceiver's slot; the m-line stays and
     *  turns `inactive` (OD-A).  The mid is not recycled.
     *
     *  @return false when no track with that id existed. */
    NIMRTC_API_STABLE bool remove_track(std::string_view id) noexcept;

    /** Change a track's direction.
     *
     *  The m-line that carries the track follows: `kSendOnly` becomes
     *  `a=sendonly`, `kRecvOnly` becomes `a=recvonly`, `kInactive`
     *  becomes `a=inactive`.
     *
     *  @return false when no track with that id existed. */
    NIMRTC_API_STABLE bool set_track_direction(std::string_view id,
                                               plugins::Direction dir) noexcept;

    /** Snapshot of every track in the session. */
    NIMRTC_API_STABLE std::vector<plugins::TrackInfo> tracks() const noexcept;

    /** Create a transceiver — one new m-line.
     *
     *  @return The allocated mid, or an empty string on failure.  The
     *          mid is unique and never reused. */
    NIMRTC_API_STABLE std::string add_transceiver(plugins::MediaKind kind,
                                                  plugins::Direction dir) noexcept;

    /** Change a transceiver's direction (the m-line's direction
     *  attribute). */
    NIMRTC_API_STABLE bool set_transceiver_direction(std::string_view mid,
                                                     plugins::Direction dir) noexcept;

    /** Stop a transceiver.
     *
     *  The m-line stays in the SDP with the direction `inactive` and the
     *  mid is not recycled (OD-A / T4).
     *
     *  @return false when no transceiver with that mid existed. */
    NIMRTC_API_STABLE bool stop_transceiver(std::string_view mid) noexcept;

    /** Restart a stopped transceiver (its previous direction is
     *  restored). */
    NIMRTC_API_STABLE bool restart_transceiver(std::string_view mid) noexcept;

    /** Snapshot of every transceiver in the session. */
    NIMRTC_API_STABLE std::vector<plugins::TransceiverInfo> transceivers() const noexcept;

    /** True when the session changed since the last offer / answer.
     *
     *  A host that drives renegotiation polls this (or watches the
     *  return value of the mutating calls) to decide whether it has to
     *  produce and send a new offer.  The flag is cleared by
     *  `create_offer()` and by `process_remote_sdp()`. */
    NIMRTC_API_STABLE bool needs_negotiation() const noexcept;

    // ---- DTMF (v1.2.0, session capability plan D1 / D2) ----------------
    //
    // RFC 4733 in-band DTMF over the audio m-line.  Both calls need
    // `EngineConfig::dtmf_enabled == true`; without it the engine
    // behaves exactly as it did before DTMF existed (no telephone-event
    // declaration in the SDP, a received telephone-event payload counts
    // as an unknown payload type).
    //
    // @see `docs/plan/session-capability-plan.md` §2 (Track D) and the
    //      decision OD-B.

    /** Install the callback that receives decoded DTMF events.
     *
     *  The callback fires once per completed event (RFC 4733 §2.5 end
     *  packet), with the accumulated duration of the key press. */
    NIMRTC_API_STABLE void set_on_dtmf(DtmfEventCallback cb) noexcept;

    /** Send a DTMF event.
     *
     *  The engine encodes the event into RFC 4733 telephone-event
     *  payloads and sends them on the audio m-line, following the
     *  repetition and end-of-event timing of RFC 4733 §2.5.
     *
     *  @param event_code   The RFC 4733 event code (0..16).
     *  @param duration_ms  How long the key was held, in milliseconds.
     *  @return false when DTMF is disabled, when the event code is out
     *          of range, or when the engine is not open. */
    NIMRTC_API_STABLE bool send_dtmf(std::uint8_t event_code,
                                     std::uint16_t duration_ms) noexcept;

    /** The negotiated telephone-event payload type (RFC 4733 §2.3.2).
     *
     *  Zero when no telephone-event payload type was negotiated -- which
     *  is the case when DTMF is disabled, when the peer offered no
     *  telephone-event payload type, or when the peer's answer dropped
     *  the one the offer carried.  A host that wants to know whether a
     *  key press can actually reach the peer asks here: `send_dtmf()`
     *  fails in exactly that state.
     *
     *  The number is the *peer's* number: RFC 3264 §6.1 binds both ends
     *  of the session to the payload type the negotiated description
     *  names, and the answerer must use the offerer's number. */
    NIMRTC_API_STABLE std::uint8_t negotiated_dtmf_payload_type() const noexcept;

    // ---- Audio I/O --------------------------------------------------------
    //
    // Opus encode + RTP packetise + SRTP encrypt + transport.send.
    // STABLE: the audio I/O surface is the load-bearing P2 contract.
    NIMRTC_API_STABLE uint32_t send_audio(const float* pcm_samples, size_t num_samples) noexcept;

    // ---- Video I/O --------------------------------------------------------
    //
    // Outbound: drive the full video pipeline:
    //   send_video(frame) → video_codec_ (encode H.264)
    //   → video_sender_ (FU-A packetize) → RTP header → SRTP
    //   → scheduler_ (priority queue, tick drains to ICE).
    // The engine tick() must be called frequently (≥30 Hz) to drain the
    // scheduler and send packets.  start_video() / stop_video() control the
    // video SOURCE's cadence — but the source is NOT auto-wired into the
    // encoder (IVideoCodec / IVideoSender are not thread-safe), so the host
    // pulls frames from video_source() and pushes them via send_video().
    //
    // Inbound: ICE recv → on_transport_recv → handle_rtp (PT demux)
    //   → video_receiver_ (FU-A depacketize) → video_codec_ (decode)
    //   → video_sink_ (render).  The on_video_frame_ callback fires on
    //   the Annex-B NAL level (before decode) for users who want to do
    //   their own rendering.
    //
    // Both paths require `open()` to have been called first.
    //
    // UNSTABLE: the video API is still P1.1 / R3 scope; the surface
    // may shift in a v0.15.x follow-up before v1.0.0 final.  Per
    // ADR-015 §Decision 2, marking UNSTABLE gives the engine room to
    // refactor the FU-A depacketise path / packetiser FU-A helpers /
    // NACK path in `video_payload/` without bumping the MAJOR version.

    /** Start the video capture source (produces frames at the configured fps).
     *  Idempotent if already running.  Returns kOk on success.
     *
     *  Note: the source's frames are NOT auto-encoded or sent — the host
     *  must pull them (via `video_source()`) and push them through
     *  `send_video()`.  See the "Video I/O" note above. */
    NIMRTC_API_UNSTABLE plugins::Status start_video() noexcept;

    /** Stop the video capture source. Idempotent if already stopped. */
    NIMRTC_API_UNSTABLE void stop_video() noexcept;

    /** Manually push one raw frame through the video pipeline.
     *  Bypasses the video_source capture cadence; useful for feeding
     *  camera frames directly (caller owns the cadence loop).
     *  The frame is encoded, packetized, and enqueued to the scheduler
     *  exactly like the auto-capture path.
     *  @param frame  Raw frame (must remain valid for the call).
     *
     *  UNSTABLE: part of the video API surface (see start_video()). */
    NIMRTC_API_UNSTABLE
    plugins::Status send_video(const plugins::VideoSourceFrame& frame) noexcept;

    // ---- Multi-stream video (remote-desktop plan H1 / H2) ----------------
    //
    // The engine's single-video-slot model became a **stream set** keyed
    // by a stable stream id.  The API below is **additive**: the
    // single-stream call sites above keep working unchanged, and a host
    // that moves to the multi-stream API does not change behaviour — the
    // legacy path *is* the stream with the id `"default"`.
    //
    // Each stream owns its own encoder, sender, receiver, decoder and
    // sink, resolved through the registry by id, so two streams can use
    // different codecs in the same session (plan H2).
    //
    // The default stream id is the string `"default"`.

    /** The id of the session's default (single) video stream.
     *
     *  The legacy `send_video(frame)` path pushes frames into this
     *  stream, and the flat `Stats::video_*` fields describe it. */
    NIMRTC_API_STABLE static constexpr std::string_view kDefaultVideoStreamId =
        "default";

    /**
     * @brief Push one raw frame through the pipeline of a named stream.
     *
     *  The multi-stream counterpart of `send_video(frame)`: the frame is
     *  encoded by *that stream's* codec and packetized by *that stream's*
     *  sender, so the frame leaves the engine with the stream's own SSRC
     *  and payload type.
     *
     *  @param stream_id  The stream's stable id.  `"default"` is the
     *                    legacy single-stream path.
     *  @param frame      Raw frame (must remain valid for the call).
     *  @return `kOk` when the frame was encoded and pushed; `kErrNotReady`
     *          when the engine is closed or the stream has no codec;
     *          `kErrInvalidParam` when the stream id is unknown.
     */
    NIMRTC_API_STABLE
    plugins::Status send_video(std::string_view stream_id,
                                const plugins::VideoSourceFrame& frame) noexcept;

    /**
     * @brief Push one raw frame through a specific encoding of a stream.
     *
     *  R3 (the layering model): a stream carries an **encoding list**,
     *  and each encoding is an independent encoder instance with its own
     *  SSRC (R3-1).  The host provides each layer's frames directly —
     *  R5 does the capture-side splitting — and this is how it addresses
     *  a layer.  The frame is encoded by *that encoding's* encoder and
     *  packetized by *that encoding's* sender, so it leaves the engine
     *  with the encoding's own SSRC and payload type.
     *
     *  The **primary** encoding of a stream always has the id
     *  `"default"`; `send_video(stream_id, frame)` is exactly
     *  `send_video_encoding(stream_id, "default", frame)`, so a
     *  single-encoding stream is byte-for-byte unchanged.  For the
     *  `"default"` stream this method accepts only the primary id.
     *
     *  @param stream_id   The stream's stable id.  `"default"` is the
     *                     legacy single-stream path.
     *  @param encoding_id The encoding's stable id.
     *  @param frame       Raw frame (must remain valid for the call).
     *  @return `kOk` when the frame was encoded and pushed;
     *          `kErrNotReady` when the engine is closed or the encoding
     *          has no codec; `kErrInvalidParam` when the stream id or
     *          the encoding id is unknown.
     */
    NIMRTC_API_UNSTABLE
    plugins::Status send_video_encoding(std::string_view stream_id,
                                        std::string_view encoding_id,
                                        const plugins::VideoSourceFrame& frame) noexcept;

    /**
     * @brief Create a new video stream.
     *
     *  The stream gets its own codec, sender, receiver and sink, each
     *  resolved through the registry by the corresponding name.  The
     *  stream's SSRC and payload type are allocated so that it is
     *  independent of every other stream.
     *
     *  @param stream_id  The stream's stable id.  Must not be empty and
     *                    must not already exist.
     *  @param codec_name The plugin id of the stream's codec.  Empty
     *                    means "the session's configured codec"
     *                    (`EngineConfig::video_codec_name`).
     *  @return true when the stream was created.
     */
    NIMRTC_API_STABLE
    bool add_video_stream(std::string_view stream_id,
                          std::string_view codec_name = {}) noexcept;

    /**
     * @brief Destroy a video stream.
     *
     *  The stream's plugins are closed and released, and the stream
     *  disappears from the statistics snapshot.  The default stream
     *  cannot be removed: it *is* the legacy single-stream path.
     *
     *  @param stream_id  The stream's stable id.
     *  @return true when a stream was removed.
     */
    NIMRTC_API_STABLE
    bool remove_video_stream(std::string_view stream_id) noexcept;

    /**
     * @brief The ids of the active video streams.
     *
     *  The default stream comes first, followed by the extra streams in
     *  creation order.
     */
    NIMRTC_API_STABLE
    std::vector<std::string> video_stream_ids() const noexcept;

    /**
     * @brief Set a video stream's weight in the bandwidth split.
     *
     * Remote-desktop plan D5: the session's bandwidth estimate is
     * divided between the video streams by *weight*, and the rule lives
     * in one place (`src/engine/src/bandwidth_allocation.hpp`) and is
     * shared with the audio path — one rule, not two.
     *
     * A weight of 0 means "this stream takes nothing from the pool" (it
     * is neither starved nor does it dilute the other streams' shares).
     * The default weight is 1, so an unconfigured session splits the
     * pool evenly.
     *
     * The screen stream of a remote-desktop session is the one that
     * deserves the larger share: the picture the operator reads must
     * survive the link, and the thumbnail does not.
     *
     * @param stream_id  The stream's stable id.
     * @param weight     The stream's relative weight.  0 = no share.
     * @return true when the weight was applied.  False when the id names
     *         no active stream, or when the weight is 0 for the
     *         *default* stream (which must always keep a share — it is
     *         the session's primary video path).
     */
    NIMRTC_API_STABLE
    bool set_video_stream_weight(std::string_view stream_id,
                                 std::uint32_t weight) noexcept;

    /**
     * @brief A video stream's weight in the bandwidth split.
     *
     * @param stream_id  The stream's stable id.
     * @return The stream's weight, or 0 when the id names no active
     *         stream (a weight of 0 also means "no share", so the two
     *         cases are indistinguishable here — use
     *         `video_stream_ids()` to test for existence).
     */
    NIMRTC_API_STABLE
    std::uint32_t video_stream_weight(std::string_view stream_id) const noexcept;

    /**
     * @brief A video stream's share of the session bandwidth budget.
     *
     * Remote-desktop plan D5 / H4: the number the stream's own rate
     * controller is handed, and the number the per-stream statistics
     * report.  It is the *same* number the pacer uses — the split rule
     * is applied once and the result is written back to each stream.
     *
     * @param stream_id  The stream's stable id.
     * @return The stream's share in bits per second.  0 when the id
     *         names no active stream, or when the split has not been
     *         computed yet (no bandwidth estimate, or pacing disabled).
     */
    NIMRTC_API_STABLE
    std::uint32_t video_stream_share_bps(std::string_view stream_id) const noexcept;

    /**
     * @brief Replace a stream's codec.
     *
     *  The stream's codec plugin is recreated with the given plugin id
     *  (an empty id means "the session's configured codec").  The
     *  stream's encoder and decoder are therefore replaced too.
     *
     *  @param stream_id   The stream's stable id.
     *  @param codec_name  The plugin id of the new codec.
     *  @return `kOk` on success; `kErrInvalidParam` when the stream is
     *          unknown or the codec is not registered; `kErrNotReady`
     *          when the engine is closed.
     */
    NIMRTC_API_STABLE
    plugins::Status set_video_codec(std::string_view stream_id,
                                    std::string_view codec_name) noexcept;

    /**
     * @brief Replace a stream's frame source.
     *
     *  The stream's source plugin is replaced by one created from the
     *  given plugin id.  The default stream's source is the engine's
     *  own member, so this affects it too.
     *
     *  @param stream_id   The stream's stable id.
     *  @param source_name The plugin id of the new source.
     *  @return `kOk` on success; `kErrInvalidParam` when the stream is
     *          unknown or the source is not registered; `kErrNotReady`
     *          when the engine is closed.
     */
    NIMRTC_API_STABLE
    plugins::Status set_video_source(std::string_view stream_id,
                                     std::string_view source_name) noexcept;

    /**
     * @brief Replace a stream's decoded-frame sink.
     *
     *  The stream's sink plugin is replaced by one created from the
     *  given plugin id.  The default stream's sink is the engine's own
     *  member, so this affects it too.
     *
     *  @param stream_id  The stream's stable id.
     *  @param sink_name  The plugin id of the new sink.
     *  @return `kOk` on success; `kErrInvalidParam` when the stream is
     *          unknown or the sink is not registered; `kErrNotReady`
     *          when the engine is closed.
     */
    NIMRTC_API_STABLE
    plugins::Status set_video_sink(std::string_view stream_id,
                                   std::string_view sink_name) noexcept;

    /**
     * @brief Set the highest VP9 spatial layer the receive side decodes
     *        for a stream (R6 — SVC receive).
     *
     *  When SVC receive is enabled, the receiver decodes only the frames
     *  whose spatial layer is at or below this number — plus the lower
     *  layers they depend on (the dependency closure).  Raising or
     *  lowering the request takes effect on the next inbound frame and
     *  never resets the decoder (no keyframe request).  The actual layer
     *  is reported in `VideoStreamStats::decoded_layer`.
     *
     *  Calling this also arms the receive gate when `svc_receive_enabled`
     *  is on; it is the runtime knob the switch tests drive.
     *
     *  @param stream_id  The stream's stable id ("default" for the
     *                    default stream).
     *  @param max_layer  The highest spatial layer to decode; 0 = base
     *                    only.
     *  @return `kOk` on success; `kErrInvalidParam` when the stream is
     *          unknown; `kErrNotReady` when the engine is closed.
     */
    NIMRTC_API_STABLE
    plugins::Status set_video_receive_max_layer(std::string_view stream_id,
                                                std::uint32_t max_layer) noexcept;

    // ---- Ref-frame timeline map (v1.1 T1/T2; the contract is v1.5) ------
    //
    // Local frame-id <-> capture-timestamp registry. Unlike the ADR-017
    // cross-end timeline (peer's clock reconstructed from Sender Reports),
    // this map tracks OUR OWN frames: send_video() records
    // (frame_seq -> capture_ts_us) automatically, and the inbound
    // receiver callback records the peer's (frame_seq -> capture_ts_us)
    // the same way. Hosts driving AI-agent / teleop loops use it to
    // answer "which capture instant does control message X refer to?"
    // without touching the SR tracker.
    //
    // ## The contract (v1.5, p3-cmd-frame-api)
    //
    // The map used to be marked UNSTABLE with "capacity + eviction policy
    // may be tuned".  It is a documented surface now, because a host that
    // binds commands to frames depends on its exact semantics:
    //
    //   - **Identity.** `ref_frame id == plugins::VideoSourceFrame::frame_seq`
    //     (per-SSRC, strictly increasing). Reusing frame_seq avoids any
    //     ABI break on the STABLE VideoSourceFrame struct.
    //   - **Capacity.** At most `1024` ids are retained.  The bound is what
    //     keeps a long session's memory constant; it is not a tuning knob.
    //   - **Eviction.** When the 1025th *new* id is recorded, the **oldest
    //     recorded** id is evicted first (insertion order, FIFO).  There is
    //     no LRU and no timestamp ordering: an id that is looked up does
    //     not become younger.
    //   - **Idempotence.** Re-recording an id refreshes its timestamp
    //     (last-writer-wins) and does **not** change its position in the
    //     eviction order.
    //   - **Misses.** `ref_frame_to_capture_ts()` and
    //     `data_message_frame_age_us()` return `std::nullopt` for an
    //     unknown or evicted id; `capture_ts_to_ref_frame()` returns
    //     `std::nullopt` for a timestamp no retained id carries.  A miss is
    //     never an error and never throws.
    //   - **Ambiguous timestamps.** When several ids share a capture
    //     timestamp, `capture_ts_to_ref_frame()` returns the **smallest**
    //     id (the pre-v1.1 `std::map` behaviour, kept on purpose).
    //
    // Example (T2 command-frame association):
    // @code
    //   // Sender: tag outgoing control messages with the frame_seq you
    //   // just sent via send_video().
    //   engine.send_video(frame);  // frame.frame_seq = 42
    //   dc->send(control_bytes_for_frame_42);
    //   // Receiver/host side: resolve the capture instant + age.
    //   if (auto ts = engine.ref_frame_to_capture_ts(42)) {
    //       auto age = engine.data_message_frame_age_us(42);
    //   }
    // @endcode

    /** Record (or refresh) one ref_frame mapping. Idempotent. */
    NIMRTC_API_STABLE
    void record_video_ref_frame(std::uint64_t ref_frame_id,
                                std::int64_t capture_ts_us) noexcept;

    /** Capture timestamp for a known ref_frame id, or nullopt. */
    NIMRTC_API_STABLE
    std::optional<std::int64_t> ref_frame_to_capture_ts(
        std::uint64_t ref_frame_id) const noexcept;

    /** Ref_frame id for a known capture timestamp, or nullopt. */
    NIMRTC_API_STABLE
    std::optional<std::uint64_t> capture_ts_to_ref_frame(
        std::int64_t capture_ts_us) const noexcept;

    /** Age (now_us - capture_ts) for a known ref_frame id, or nullopt. */
    NIMRTC_API_STABLE
    std::optional<std::int64_t> data_message_frame_age_us(
        std::uint64_t ref_frame_id) const noexcept;

    // ---- The engine-side command binding (v1.5, p3-cmd-frame-api) --------
    //
    // Before this, binding a command to a frame was the host's job: it had
    // to build a `rd_input::RefFrameBinder` over `last_displayed_ref_frame_id()`
    // itself.  That is not just boilerplate -- it is the reason "which frame
    // does this command name" differed between hosts, which is the one thing
    // a tele-operation product must be able to explain.
    //
    // So the resolution moves into the engine.  What stays the host's is the
    // *encoding*: the `ref_frame` field belongs to the `rd_input` event
    // format, and the engine may not include that module's header
    // (Layout Invariant 4 / ADR-025).  The host therefore asks the engine for
    // the binding, encodes it into its event, and hands the event back:
    //
    // @code
    //   const auto binding = engine.current_command_frame();
    //   // ... encode the event, stamping `binding.ref_frame_id` ...
    //   engine.send_control_command(encoded);
    // @endcode
    //
    // The manual binder path keeps working unchanged -- this is additive.

    /**
     * @brief The binding an outgoing command should carry right now.
     *
     * It is the frame the operator was last shown (`last_displayed_frame()`
     * resolved to its `ref_frame` id), with the capture instant the
     * timeline recorded for it and how old that instant already is.
     *
     * `has_ref_frame == false` means nothing usable has been displayed yet
     * (or the id fell out of the registry).  That is **not an error**: an
     * event with no frame reference is legal on the wire, and the command
     * is then paired with the next displayed frame.
     *
     * The fields are filled exactly as follows:
     *   - `ref_frame_id`  -- the id, or 0 when `has_ref_frame` is false;
     *   - `capture_ts_us` -- `ref_frame_to_capture_ts(ref_frame_id)`, or 0;
     *   - `age_us`        -- `data_message_frame_age_us(ref_frame_id)`, or 0.
     */
    NIMRTC_API_STABLE CommandFrameBinding
        current_command_frame() const noexcept;

    /**
     * @brief Send one control command through the engine's command entry.
     *
     * This is `send_control_message()` plus the frame binding: the engine
     * resolves the current binding (the same value
     * `current_command_frame()` returns) and starts the command ->
     * display latency measurement from it (see `Stats::command_frame_skew`).
     *
     * The latency is "command sent -> a frame that reflects it displayed",
     * where "reflects" means the first displayed frame whose `ref_frame` id
     * is **strictly greater** than the command's -- the operator acted on
     * the frame they saw, so the frame that reflects the action is a later
     * one in the same id space.  An unbound command is paired with the next
     * displayed frame.
     *
     * @param payload  The message bytes.  Must not be empty and must not
     *                 exceed the configured maximum.
     * @return The same status `send_control_message()` returns.  The
     *         command is only measured when it was accepted.
     */
    NIMRTC_API_STABLE plugins::Status send_control_command(
        std::span<const std::uint8_t> payload) noexcept;

    // --- DTLS/SRTP internal pipeline -----------------------------------
    //
    // These two methods drive the DTLS and SRTP handshake steps inside
    // the engine tick.  Marked STABLE so the tick() contract is frozen:
    // callers (tests / demo harness / msquic handoff) can rely on being
    // able to drain DTLS records or install SRTP keys without these
    // signatures changing.

    /** Drive DTLS state machine: feed pending outbound DTLS records back
     *  through ICE.  Returns number of records sent. */
    NIMRTC_API_STABLE int drain_dtls() noexcept;

    /** Once DTLS connected, pull SRTP keying material and install on the
     *  SrtpContext.  Idempotent. */
    NIMRTC_API_STABLE void maybe_install_srtp_keys() noexcept;

    // --- Inspection helpers (for tests / debugging) ---

    /** True iff SRTP keys have been installed (post-DTLS-Connected).
     *  Out-of-line to keep the public header free of <nimrtc/srtp/srtp.hpp>. */
    NIMRTC_API_STABLE bool srtp_installed() const noexcept;

    /** Current DTLS state, or Closed if DTLS not initialised.
     *  Out-of-line so the public header doesn't need <nimrtc/dtls/dtls.hpp>. */
    NIMRTC_API_STABLE dtls::DtlsState dtls_state() const noexcept;

    /** True iff DTLS has reached Connected state. */
    NIMRTC_API_STABLE bool dtls_connected() const noexcept;

    /** True iff the ICE agent has selected at least one candidate pair
     *  (Connected or Completed).  Used to gate outbound DTLS sends.
     *  Implementation now goes through the plugin seam
     *  (`plugins::IICETransport::state()`), not a dynamic_cast to the
     *  concrete module class. */
    NIMRTC_API_STABLE bool is_ice_connected() const noexcept;

    /** Last error code from open()/pre_open() — useful for diagnostics
     *  when the bool result is non-OK but we want to know which subsystem
     *  failed (e.g. 0x1FFF = ICE, 0x2000 = DTLS, 0x1A00 = audio3a).
     *  Out-of-line because last_open_rc_ lives in Impl. */
    NIMRTC_API_STABLE uint32_t last_open_rc() const noexcept;

    // --- ICE configuration (pre-open) -----------------------------------
    //
    // These configure the ICE transport before candidate gathering begins.
    // Marked STABLE so the loopback test and signaling proxy use-cases
    // (set_remote_ice / add_turn_server) have a stable contract.

    /** Set the remote ICE description (ice-ufrag / ice-pwd / candidates) BEFORE
     *  open() is called.  This is required for the loopback test: the answerer
     *  (controlled) must know the offerer's ICE credentials before its ICE
     *  transport opens, so libjuice sets the agent to CONTROLLED instead of
     *  CONTROLLING (avoiding the ICE role conflict).  The ice_block should be
     *  the raw SDP media section containing a=ice-ufrag, a=ice-pwd, and
     *  optionally a=candidate lines.  Can also be called after open() (applied
     *  immediately). */
    NIMRTC_API_STABLE bool set_remote_ice(std::string_view ice_block) noexcept;

    /** Add a TURN server for relay candidate gathering.
     *
     *  Must be called BEFORE open() — after pre_open() creates the ICE transport
     *  but before open() triggers candidate gathering.  The engine forwards the
     *  call to `ice_t_->add_turn_server()`.
     *
     *  Thread-safety: not thread-safe; call from the same thread that will
     *  call open().
     *
     *  @return  0 on success; non-zero if the ICE transport is not yet created
     *            (call pre_open() first).
     */
    NIMRTC_API_STABLE int add_turn_server(std::string_view host, std::uint16_t port,
                        std::string_view username,
                        std::string_view password) noexcept;

    /** Add a TURN server with an explicit transport.
     *
     *  The overload above reaches the server over plain TURN/UDP.  This one
     *  lets the host pick TURN over TCP (RFC 8656 § 12), which is what
     *  traverses an enterprise firewall that only lets TCP through: the
     *  *control connection* to the TURN server is a TCP stream, while the
     *  relayed transport address allocated by the server stays a UDP
     *  transport towards the peer.
     *
     *  Same precondition as the UDP overload: call before open().
     *
     *  @note TURN over TLS (RFC 6062) is accepted and reported, but the
     *        underlying vendor build does not negotiate it yet; it falls
     *        back to plain TCP.
     *
     *  @return  0 on success; non-zero if the ICE transport is not yet
     *           created (call pre_open() first).
     */
    NIMRTC_API_STABLE int add_turn_server(std::string_view host, std::uint16_t port,
                        std::string_view username,
                        std::string_view password,
                        plugins::TurnTransport transport) noexcept;

    // --- ICE restart (RFC 8445 §9.1.1.1) ---------------------------------
    //
    // A restart re-runs the whole ICE session with a fresh credential pair
    // and re-gathers the candidates, which is what makes the session
    // survive a network change (WiFi -> 4G, VPN up/down, DHCP renewal).

    /** Perform an ICE restart (RFC 8445 §9.1.1.1).
     *
     *  The local ICE credentials are regenerated and the candidates are
     *  gathered again.  The peer can only observe the restart through the
     *  new credentials, so the host has to publish a fresh offer
     *  afterwards — `create_offer()` picks the new credentials up
     *  automatically:
     *
     *      engine.restart_ice();
     *      send_to_peer(engine.create_offer());
     *
     *  @return true if the restart was performed; false if no ICE transport
     *          exists yet (call pre_open() first) or if the restart failed.
     *
     *  Thread-safety: not thread-safe; call from the same thread that
     *  drives the signaling. */
    NIMRTC_API_STABLE bool restart_ice() noexcept;

    /** Number of ICE restarts performed on this engine's transport. */
    NIMRTC_API_STABLE std::uint32_t ice_restart_count() const noexcept;

    /** Install the callback fired when the *peer* restarts ICE.
     *
     *  The peer published new ICE credentials, so the engine regenerated its
     *  own (RFC 8445 §9.1.1.1 requires both sides to change).  The host has
     *  to answer with the new credentials — that is what this callback is
     *  for: call `process_remote_sdp()`-equivalent answer generation and
     *  send it to the peer.
     *
     *  Pass a null callback to clear. */
    NIMRTC_API_STABLE void set_on_ice_restart(plugins::OnIceRestart cb) noexcept;

    /** The result of a local ICE restart (v1.4 N3).
     *
     *  `old_pair` / `new_pair` are the N8 addition — the existing fields'
     *  semantics do not change.
     *
     *  `reason` says why the restart happened: "local-address-changed"
     *  (an ICE drop), "ice-failed" (the agent failed explicitly) or
     *  "manual" (`restart_ice()` was called). */
    struct NIMRTC_API_STABLE IceRecoveryReport {
        /** Why the restart happened: "local-address-changed" /
         *  "ice-failed" / "manual". */
        std::string reason;
        /** Restarts spent in the current sliding window (this one
         *  included). */
        std::uint32_t restart_count = 0;
        /** Budget slots left in the window (0 = the budget is spent). */
        std::uint32_t remaining_budget = 0;
        /** Terminal: the budget is exhausted, reconnection has stopped. */
        bool terminal = false;
        /** Terminal reason (empty when not terminal): "budget-exhausted" /
         *  "restart-failed" / "manual-blocked". */
        std::string terminal_reason;

        // ---- Path-change pair context (v1.4 N8) ---------------------------
        // The N8 addition: the report now carries *which* path the session
        // was on before the restart and *which* one it is on after it, so a
        // host does not have to diff `Stats::transport.selected_pair`
        // strings to learn "from where to where".

        /** The pair in use **before** the switch.  Empty = no pair was
         *  selected yet (the first connection). */
        std::optional<IceCandidatePairInfo> old_pair;

        /** The pair in use **after** the switch.  Empty = the new pair has
         *  not been selected yet (the restart is still gathering). */
        std::optional<IceCandidatePairInfo> new_pair;
    };

    /** The peer-restart path context (v1.4 N8). */
    struct NIMRTC_API_STABLE PeerRestartReport {
        /** The pair in use before the peer restart (empty = none was
         *  selected yet). */
        std::optional<IceCandidatePairInfo> old_pair;
        /** The pair in use after the peer restart (empty = not selected
         *  yet). */
        std::optional<IceCandidatePairInfo> new_pair;
        /** "peer-restart" (the only value this slice emits; the closed
         *  vocabulary leaves room for more). */
        std::string reason;
    };

    /** Fired after a local ICE restart (v1.4 N3).
     *
     *  The host's action is the *opposite* of `set_on_ice_restart`'s: a
     *  peer restart needs an answer, a local restart needs a fresh offer —
     *  the engine restarted ICE and regenerated its credentials, so the
     *  host must send the peer a new offer that carries them.
     *
     *  Runs on the tick thread, the same thread rule as
     *  `set_on_state_change`.  Pass a null callback to clear. */
    using NIMRTC_API_STABLE EngineIceRecoveryCallback =
        std::function<void(const IceRecoveryReport&)>;

    /** Install the callback fired after a local ICE restart (v1.4 N3).
     *
     *  `restart_ice()` fires it too (reason "manual"), and the terminal
     *  state is reported through it as well. */
    NIMRTC_API_STABLE void set_on_ice_recovery(EngineIceRecoveryCallback cb) noexcept;

    /** The peer-restart callback type (v1.4 N8). */
    using NIMRTC_API_STABLE EnginePeerRestartCallback =
        std::function<void(const PeerRestartReport&)>;

    /** Install the callback fired when the *peer* restarts ICE (v1.4 N8).
     *
     *  `set_on_ice_restart()` keeps its original meaning (the peer's SDP
     *  changed — the host must answer with new credentials); this callback
     *  fires alongside it and additionally carries the path context: the
     *  pair the session was on before the peer's restart and the pair it is
     *  on after it.  A peer restart changes the *credentials*, not the local
     *  path, so the two are typically the same pair — empty `new_pair`
     *  means "not selected yet".
     *
     *  Runs on the same thread rule as `set_on_ice_restart`.  Pass a null
     *  callback to clear. */
    NIMRTC_API_STABLE void set_on_peer_restart(EnginePeerRestartCallback cb) noexcept;

    /** Reset the reconnection budget (v1.4 N3).
     *
     *  After the terminal state the engine no longer restarts ICE on its
     *  own.  A host that wants to give it another chance (the user clicked
     *  "retry") calls this explicitly.
     *
     *  The budget window (10 minutes) is NOT cleared by it — the window is
     *  sliding, and only the "restarts used" count and the terminal flag
     *  are reset (ADR-031 §2.3). */
    NIMRTC_API_STABLE void reset_ice_recovery_budget() noexcept;

    /** Inbound raw bytes — alternative entry point for test injection.
     *
     *  UNSTABLE: this is a test seam, not a general-purpose API.
     *  It bypasses the normal ICE transport recv() path and directly
     *  injects into the SRTP pipeline for loopback / harness testing. */
    NIMRTC_API_UNSTABLE uint32_t feed_srtp_inbound(const std::uint8_t* srtp_packet, std::size_t len) noexcept;

    /** Inbound *plaintext* RTP / RTCP bytes — test seam for the cross-end
     *  timeline (ADR-017).
     *
     *  Feeds `pkt` through the exact RTCP-demux → RTP-parse →
     *  `handle_rtcp()` / `handle_rtp()` tail that `on_transport_recv()`
     *  uses once the DTLS and SRTP layers have been peeled off. There is
     *  deliberately no separate implementation here: a test must exercise
     *  the production dispatch, not a parallel copy of it that can drift.
     *
     *  This is the only way to drive `handle_rtcp()` / `observe_timeline()`
     *  from a test. `feed_srtp_inbound()` cannot: it needs a completed DTLS
     *  handshake to derive the SRTP keys, and a shell-strategy engine has
     *  no peer to complete one against.
     *
     *  UNSTABLE: this is a test seam, not a general-purpose API. Feeding it
     *  cleartext on a real connection bypasses DTLS confidentiality. */
    NIMRTC_API_UNSTABLE void feed_media_inbound(const std::uint8_t* pkt, std::size_t len) noexcept;

    /** Drain packets from the ICE socket and dispatch them.  Returns the
     *  number of packets dispatched (RTP / DTLS / STUN). */
    NIMRTC_API_STABLE int tick() noexcept;

    // --- ICE state and credential inspection -----------------------------
    //
    // These expose ICE / DTLS diagnostics used by tests, demos, and the
    // signaling proxy.  Marked STABLE so the diagnostic surface is frozen.

    /** ICE state as a human-readable string. */
    NIMRTC_API_STABLE const char* ice_state_string() const noexcept;

    /** Local ICE ufrag (user fragment).  Embed in SDP. */
    NIMRTC_API_STABLE std::string local_ufrag()    const noexcept;
    /** Local ICE password.  Embed in SDP. */
    NIMRTC_API_STABLE std::string local_password() const noexcept;

    /** Local DTLS fingerprint advertised in our SDP, as a base64-encoded
     *  SHA-256 SPKI hash (the format Chrome's
     *  --ignore-certificate-errors-spki-list expects).  Returns an empty
     *  string if the DTLS session is not yet open or self-signed certs
     *  are disabled.  Computed lazily from the underlying DtlsSession. */
    NIMRTC_API_STABLE std::string local_dtls_fingerprint_sha256_base64() const noexcept;

    // --- Transport accessors (diagnostic / integration testing) ---------
    //
    // These expose the live transport instances to callers that need direct
    // access (signaling proxy, ICE candidate forwarding, test harness).
    // Marked STABLE so the non-owning handle identity is frozen.

    /** Underlying ITransport (ICE by default).  Useful for tests and demos that
     *  need direct access to the transport — e.g. for ICE candidate forwarding
     *  in the WebSocket signaling proxy.  Returns nullptr if not yet open().
     *
     *  The pointer is non-owning: the engine retains the only owner
     *  (the `media_stack` inside `Impl::session`). Callers must not
     *  delete it. */
    NIMRTC_API_STABLE plugins::ITransport* get_transport() noexcept { return ice_t_; }
    NIMRTC_API_STABLE const plugins::ITransport* get_transport() const noexcept { return ice_t_; }

    /** ICE-aware view of the transport.  Returns nullptr if no
     *  IICETransport plugin has been resolved (which only happens if the
     *  transport plugin chosen by `cfg.transport_name` does not implement
     *  the ICE-aware interface — the engine only treats ICE transports as
     *  ICE transports).
     *
     *  Non-owning; same lifetime as the engine. */
    NIMRTC_API_STABLE plugins::IICETransport* get_ice_transport() noexcept { return ice_t_; }
    NIMRTC_API_STABLE const plugins::IICETransport* get_ice_transport() const noexcept {
        return ice_t_;
    }

    /** Read-only view of the engine's config.  Useful for tools that need
     *  to know the PCM rate / channels (e.g. demo-p2p's audio generator)
     *  without making those fields public. */
    NIMRTC_API_STABLE const EngineConfig& config() const noexcept { return config_; }

    // ---- Cross-end timeline diagnostics (ADR-017) --------------------------
    //
    // These expose what the timeline seam reconstructed from the peer's
    // RTCP Sender Reports (+ abs-send-time refinement).  They are read-only
    // and safe to call from any thread after the engine is open.

    /** True when the cross-end timeline seam is enabled for this engine
     *  (mirrors `EngineConfig::timeline_enabled`). */
    NIMRTC_API_STABLE bool timeline_enabled() const noexcept {
        return config_.timeline_enabled;
    }

    /** The RTP header-extension id used for *outbound* abs-send-time
     *  elements.  0 means the extension was never negotiated (the peer
     *  never advertised it), in which case no abs-send-time is emitted. */
    NIMRTC_API_STABLE std::uint16_t abs_send_time_ext_id() const noexcept;

    /** The RTP header-extension id the peer advertised for its own
     *  abs-send-time elements — the id inbound packets are parsed with.
     *  0 = the peer never advertised the extension. */
    NIMRTC_API_STABLE std::uint16_t remote_abs_send_time_ext_id() const noexcept;

    /** Sender-wall-clock capture instant (microseconds since the Unix
     *  epoch) of the most recently received inbound frame, reconstructed
     *  from the peer's Sender Report.
     *
     *  Empty until the first usable Sender Report has been ingested.
     *  The value lives on the *peer's* wall clock, so it is directly
     *  comparable with a locally computed Unix timestamp (and with the
     *  peer's own timeline) — `last_one_way_delay_us()` is that
     *  comparison already made. */
    NIMRTC_API_STABLE std::optional<std::int64_t> last_capture_ts_us() const noexcept;

    /** Same as `last_capture_ts_us()` but for a specific inbound SSRC
     *  (audio and video streams have their own SSRCs). */
    NIMRTC_API_STABLE std::optional<std::int64_t>
        capture_ts_us_for_ssrc(std::uint32_t ssrc) const noexcept;

    /** One-way delay (microseconds) of the most recently received inbound
     *  frame: the local arrival instant **minus** the peer's capture
     *  instant, both on the Unix timeline, i.e. how long the packet took
     *  to get here.
     *
     *  Positive in the normal case, zero at the theoretical floor, and
     *  negative only when the two ends' clocks disagree — which is itself
     *  worth surfacing rather than clamping.
     *
     *  Empty until the first Sender Report has been ingested. */
    NIMRTC_API_STABLE std::optional<std::int64_t> last_one_way_delay_us() const noexcept;

    /** Inter-clock skew (microseconds) of the most recently received
     *  inbound frame — the *change*, since the peer's last Sender Report,
     *  of the offset between our clock and the peer's.
     *
     *  This is the quantity RFC 3550 §8.1 calls inter-clock skew: a
     *  *rate* difference between the two ends' clocks, which is what
     *  makes a long session's capture timestamps drift.  A peer whose
     *  wall clock runs fast shows up as a negative value.
     *
     *  The constant phase difference between the two clocks cancels out;
     *  what remains is the accumulated rate difference over the
     *  Sender-Report → packet interval, plus the difference in transit
     *  delay between the two packets.  A single sample is therefore
     *  noisy at the millisecond level — the *trend* over many packets is
     *  the clock skew.
     *
     *  Empty until the first Sender Report has been ingested.  Requires
     *  the engine's monotonic origin, which is established at `open()`,
     *  so the value is available as soon as a reconstruction exists. */
    NIMRTC_API_STABLE std::optional<std::int64_t>
        last_sender_recv_skew_us() const noexcept;

    /** Same as `last_sender_recv_skew_us()` but for a specific inbound
     *  SSRC (each stream carries its own clock pair). */
    NIMRTC_API_STABLE std::optional<std::int64_t>
        sender_recv_skew_us_for_ssrc(std::uint32_t ssrc) const noexcept;

    // ---- Transport strategy accessors (v0.12.0 Slice 7.6 PR3) -----------
    //
    // These expose the resolved (validated + Selector-applied) state of
    // `cfg.transport_strategy_name`.  Both are diagnostic / integration
    // testing surface; the engine does NOT use them to drive the actual
    // ICE / DTLS / SRTP pipeline (that continues to go through the
    // `cfg.transport_name` plugin id and the existing ICE transport).
    //
    // The PR3 step deliberately **records** the (media_factory_id,
    // control_factory_id) choice without changing the engine's media
    // stack instantiation path.  Slice 7.x 2nd-half work
    // (v0.13+; see `docs/plan/transport-selection.md` §6.5) will
    // promote these factory ids to drive the engine's `media_stack` /
    // `control_stack` selection, at which point the same accessor
    // pair will return the live factory ids actually in use.
    //
    // Returns empty strings before open() succeeds (the strategy is
    // resolved inside `init_modules_once()`).

    /** Strategy name that the engine resolved from `cfg.transport_strategy_name`
     *  (empty string when open() was never called or failed). */
    NIMRTC_API_STABLE std::string_view transport_strategy_name() const noexcept;

    /** Resolved (media_factory_id, control_factory_id) pair from the
     *  CapabilitySelector.  `control_factory_id` is empty when the
     *  strategy does not enable a side-stack (e.g. `browser-call`).
     *  Both fields are empty before open() succeeds. */
    struct NIMRTC_API_STABLE TransportSessionView {
        std::string_view media_factory_id;
        std::string_view control_factory_id;
    };
    NIMRTC_API_STABLE TransportSessionView transport_strategy_session() const noexcept;

    /** The media-plane p99 budget (ms) the engine resolved for the
     *  selected strategy, after applying the per-instance override in
     *  `cfg.transport_media_max_p99_ms`.
     *
     *  Empty before open() succeeds, and empty when the strategy has no
     *  budget at all (no strategy currently does, but the field is
     *  `std::optional` on the requirements side).
     *
     *  The budget is **recorded, not enforced** — see
     *  `docs/plan/transport-strategies.md` §6 #4 and
     *  `nimrtc/transport/strategy_validator.hpp` for the opt-in
     *  enforcement path.
     *
     *  @see `EngineConfig::transport_media_max_p99_ms`. */
    NIMRTC_API_STABLE std::optional<int>
        transport_media_max_p99_ms() const noexcept;

    // ---- Video plugin accessors (R3-Batch) ----
    //
    // The engine resolves all 4 video plugins from core::PluginRegistry
    // at open() time, using the *_name fields in EngineConfig. The plugins
    // themselves live for the engine's lifetime (or until replaced via
    // set_video_sink / set_video_source).
    //
    // The engine DOES thread the send and receive video paths into the
    // RTP/DTLS/SRTP pipeline:
    //   send:    send_video() → video_codec_ (encode) → video_sender_
    //             (FU-A packetize) → RTP header → SRTP protect →
    //             scheduler_ → ICE.
    //   receive: ICE recv → handle_rtp (PT demux) → video_receiver_->push_rtp()
    //             (FU-A depacketize + jitter buffer) → video_codec_ (decode)
    //             → video_sink_ (render).
    // The set_frame_callback() on the receiver fires on the raw NAL level
    // (before decode).
    //
    // The video SOURCE is deliberately NOT auto-wired into the encode path:
    // IVideoCodec / IVideoSender are not thread-safe, and the source's
    // cadence thread would race with any concurrent caller.  The engine
    // therefore starts/stops the source (start_video() / stop_video()) but
    // the host is responsible for pulling frames and pushing them through
    // send_video().  A host that wants the source to drive the encoder must
    // wire video_source()->set_callback() itself and serialise the calls.
    //
    // Returns nullptr if the configured plugin id was not found at open().
    //
    // UNSTABLE: these are plugin-seam handles (ADR-001 §"Plugin seam");
    // the underlying plugin ABI is still evolving as video_pipeline/
    // video_payload/ move toward v1.0.0.

    NIMRTC_API_UNSTABLE plugins::IVideoSource*   video_source()   noexcept { return video_source_.get(); }
    NIMRTC_API_UNSTABLE plugins::IVideoSink*     video_sink()     noexcept { return video_sink_.get(); }
    NIMRTC_API_UNSTABLE plugins::IVideoReceiver* video_receiver() noexcept { return video_receiver_.get(); }
    NIMRTC_API_UNSTABLE plugins::IVideoSender*   video_sender()   noexcept { return video_sender_.get(); }
    NIMRTC_API_UNSTABLE const plugins::IVideoSource*   video_source()   const noexcept { return video_source_.get(); }
    NIMRTC_API_UNSTABLE const plugins::IVideoSink*     video_sink()     const noexcept { return video_sink_.get(); }
    NIMRTC_API_UNSTABLE const plugins::IVideoReceiver* video_receiver() const noexcept { return video_receiver_.get(); }
    NIMRTC_API_UNSTABLE const plugins::IVideoSender*   video_sender()   const noexcept { return video_sender_.get(); }

    /** The capture-*device* plugin (remote-desktop plan A1).
     *
     *  Returns nullptr when `EngineConfig::video_capture_name` was empty
     *  (the normal case: the host feeds frames itself, or drives
     *  `IVideoSource` directly).  Otherwise it is the device the engine
     *  resolved and opened at `open()` time.
     *
     *  The capture seam is deliberately *separate* from the source seam:
     *  a capture device enumerates devices, negotiates a format and
     *  reports per-frame dirty-rect metadata, while a source is a plain
     *  frame stream.  Turning a capture device into a source is an
     *  adapter's job, not the engine's — so the engine hands out the
     *  device and lets the host decide what to do with it.
     *
     *  UNSTABLE: this is a plugin-seam handle; the capture ABI is still
     *  evolving as the platform backends land (remote-desktop plan
     *  M1-c). */
    NIMRTC_API_UNSTABLE plugins::IVideoCapture*     video_capture()     noexcept { return video_capture_.get(); }
    NIMRTC_API_UNSTABLE const plugins::IVideoCapture* video_capture() const noexcept { return video_capture_.get(); }

    /** The audio *capture* device plugin (remote-desktop plan D1).
     *
     *  Returns nullptr when `EngineConfig::audio_source_name` was empty
     *  (the host feeds PCM itself), `"none"` (explicit opt-out), or an
     *  "auto" backend degraded at open time.  Otherwise it is the device
     *  the engine resolved and opened at `open()` time.
     *
     *  UNSTABLE: plugin-seam handle; the audio-device ABI is still
     *  evolving as the backend surface lands (remote-desktop plan M1-c). */
    NIMRTC_API_UNSTABLE plugins::IAudioSource* audio_source() noexcept;
    NIMRTC_API_UNSTABLE const plugins::IAudioSource* audio_source() const noexcept;

    /** The audio *playback* device plugin (remote-desktop plan D1).
     *
     *  Returns nullptr when `EngineConfig::audio_sink_name` was empty
     *  (the host plays decoded PCM itself), `"none"` (explicit opt-out),
     *  or an "auto" backend degraded at open time.  Otherwise it is the
     *  device the engine resolved and opened at `open()` time.
     *
     *  UNSTABLE: plugin-seam handle; the audio-device ABI is still
     *  evolving as the backend surface lands (remote-desktop plan M1-c). */
    NIMRTC_API_UNSTABLE plugins::IAudioSink* audio_sink() noexcept;
    NIMRTC_API_UNSTABLE const plugins::IAudioSink* audio_sink() const noexcept;

    /** Replace the video sink at runtime (e.g. swap "headless" for an SDL
     *  renderer). Closes the previous sink and transfers ownership of @p sink.
     *  Safe to call before or after open(); if called before open(), the
     *  sink configured via video_sink_name is replaced and the new one is
     *  used instead. Pass nullptr to detach (next render() calls are no-ops). */
    NIMRTC_API_STABLE void set_video_sink(std::unique_ptr<plugins::IVideoSink> sink) noexcept;

    /** Replace the video source at runtime. Same semantics as set_video_sink. */
    NIMRTC_API_STABLE void set_video_source(std::unique_ptr<plugins::IVideoSource> source) noexcept;

    /** The capture devices the resolved audio source can see.
     *
     *  An empty list is a legitimate answer (a CI machine with no
     *  sound card, or no capture device configured at all) — it is not
     *  an error.
     *
     *  The enumeration is the *instance* method on the device the
     *  engine holds, so the engine needs no concrete module header to
     *  answer it (Layout Invariant 4). */
    NIMRTC_API_STABLE std::vector<plugins::AudioDevice>
    audio_capture_devices() const noexcept;

    /** The playback devices the resolved audio sink can see.
     *
     *  An empty list is a legitimate answer (see
     *  `audio_capture_devices()`). */
    NIMRTC_API_STABLE std::vector<plugins::AudioDevice>
    audio_playback_devices() const noexcept;

    // ---- The render / presentation plane (remote-desktop plan E5-E9) ------
    //
    // Four features live here, and they are one concern: **what the
    // viewer sees, and how it is driven**.
    //
    //   - **E5** — the render clock: the observed A/V skew (the ADR-017
    //     timeline) becomes an explicit align / drop / delay decision.
    //   - **E6** — the input echo: the operator's own cursor movement
    //     echoed back to the viewer, switchable and bounded.
    //   - **E7** — the scale-to-fit presentation: the target size and the
    //     aspect policy, resolved into the sink's configuration.
    //   - **E9** — the frame-accurate "what the operator saw": the
    //     capture timestamp and the `ref_frame` id of the last frame
    //     the engine handed to the sink.

    /**
     * @brief Configure the render clock's tolerance band (plan E5).
     *
     * The band is the whole policy: a skew whose magnitude is at or
     * below it means the picture and the sound already agree, so the
     * frame is presented unchanged.  Beyond it the frame is held back
     * (the picture is *ahead* of the sound) or dropped (the picture is
     * *behind* it).
     *
     * @param tolerance_ms  The band, in milliseconds.  0 = every frame
     *                     is synchronised exactly, which in practice
     *                     means "always correct".
     * @param max_delay_ms The cap on a single hold, in milliseconds.
     *                     The hold is **always** bounded: a frame held
     *                     longer than this is not "aligned" any more,
     *                     it is simply late.  0 = use the default cap
     *                     (200 ms).
     */
    NIMRTC_API_STABLE void set_video_sync_tolerance(
        std::int32_t tolerance_ms,
        std::int32_t max_delay_ms = 0) noexcept;

    /**
     * @brief Turn the video half of the A/V-sync correction on or off.
     *
     * The video correction is **on by default** (v1.3 Q6, decision Q6-1):
     * the audio half is switchable, and the video half matching it keeps
     * the two symmetric — a caller that turned the audio correction off
     * should not get a video correction it cannot also turn off.
     *
     * Turning it off does not reset the counters, so a host can turn it
     * off and still read how much the correction had done.
     */
    NIMRTC_API_STABLE void set_video_sync_enabled(bool enabled) noexcept;

    /** Whether the video half of the A/V-sync correction is on. */
    NIMRTC_API_STABLE bool video_sync_enabled() const noexcept;

    /** The render clock's own entry point (plan E5).
     *
     * The engine's receive path calls this once per inbound frame,
     * before the frame is decoded: a frame that has to be dropped is
     * dropped without paying for the decode, and a frame that has to
     * be held is held before the decode so the hold does not add to
     * the decode's latency.
     *
     * @param peer_capture_us  The frame's capture instant **on the
     *                         peer's timeline** (Unix microseconds), as
     *                         reconstructed by the ADR-017 seam.  It
     *                         must be the *same* timeline the audio
     *                         reference lives on, or the difference
     *                         between the two is an artefact of two
     *                         unrelated clocks rather than a skew.
     *                         0 when the seam has not reconstructed it
     *                         yet -- the frame is then presented
     *                         unchanged.
     * @param delay_us       Set to the hold time the clock asked for,
     *                        in microseconds.  Zero for a present.
     * @return false when the clock said to **drop** the frame (the
     *          video was behind the audio); true otherwise. */
    NIMRTC_API_UNSTABLE
    bool apply_render_sync(std::int64_t peer_capture_us,
                           std::int64_t* delay_us) noexcept;

    /** Set the audio side of the A/V comparison (plan E5).
     *
     * The engine normally learns this from the audio delivery path,
     * where the ADR-017 reconstruction produced the peer's capture
     * instant for the frame that is now at the speaker.  A host that
     * drives the engine by hand -- or a test that wants a *known*
     * reference -- can set it directly.
     *
     * The value is the **peer's capture instant, in Unix microseconds**:
     * the same timeline `apply_render_sync()`'s picture operand lives
     * on.  0 clears the reference, and the render path then presents
     * every frame unchanged (there is nothing to align against).
     */
    NIMRTC_API_UNSTABLE
    void set_video_sync_audio_reference_us(std::int64_t peer_capture_us) noexcept;

    /**
     * @brief The render clock's counters (plan E5).
     *
     * The counters describe the *video half* of the A/V-sync contract.
     * They are cumulative since the last `open()`.
     */
    NIMRTC_API_STABLE VideoSyncStats video_sync_stats() const noexcept;

    /**
     * @brief The frame the operator was looking at (plan E9).
     *
     * The engine records, per displayed frame, the capture timestamp and
     * the `ref_frame` id it resolves to.  A host that receives a click
     * naming a `ref_frame` id can therefore answer "the user clicked on
     * what they were looking at" — the frame was on the screen at the
     * moment of the click, and this is its identity.
     *
     * Empty when nothing has been displayed yet.
     *
     * @see DisplayedFrameInfo
     * @see displayed_frame_for_ref_frame()
     */
    NIMRTC_API_STABLE
    std::optional<DisplayedFrameInfo> last_displayed_frame() const noexcept;

    /**
     * @brief The displayed frame for a given `ref_frame` id (plan E9).
     *
     * The **reverse** lookup the product needs: given the id the
     * operator's click named, return the frame that was displayed at
     * that moment — its capture timestamp and its own frame id.
     *
     * The engine keeps a bounded history of the displayed frames, so a
     * click that names a frame which is a little behind the current one
     * still resolves.  Empty when the id is unknown or has fallen out
     * of the history.
     *
     * @see last_displayed_frame()
     */
    NIMRTC_API_STABLE
    std::optional<DisplayedFrameInfo>
    displayed_frame_for_ref_frame(std::uint64_t ref_frame_id) const noexcept;

    /**
     * @brief Switch the input echo on or off (plan E6).
     *
     * The operator's own cursor movement is echoed back to the viewer.
     * It is **off by default**: the echo is a *product* decision, not a
     * codec feature, and a session that does not want it must not pay
     * for it.
     *
     * Switching it on does not by itself put anything on the wire —
     * see `set_input_echo_callback()` for what is wired and what is
     * not.
     */
    NIMRTC_API_STABLE void set_input_echo_enabled(bool enabled) noexcept;

    /** Whether the input echo is enabled. */
    NIMRTC_API_STABLE bool input_echo_enabled() const noexcept;

    /**
     * @brief The input echo's bounds (plan E6).
     *
     * @param max_age_us  The maximum age an echoed event may have, in
     *                    microseconds.  An event older than this is
     *                    *stale* — the viewer has already moved on, and
     *                    echoing it would drag the viewer's cursor back
     *                    to where it was.  0 = no age limit.
     * @param max_rate_hz  The maximum number of echoes per second.  0 =
     *                     no limit.  The limit exists because an
     *                     unbounded echo is an unbounded message rate,
     *                     which is exactly the wrong thing to do on a
     *                     congested link.
     */
    NIMRTC_API_STABLE void set_input_echo_limits(
        std::int64_t max_age_us,
        std::uint32_t max_rate_hz) noexcept;

    /**
     * @brief Install the callback that receives an accepted echo.
     *
     * ### What is wired, and what is not
     *
     * **Wired:** the *decision*.  The engine applies the switch, the age
     * budget and the rate limit, and hands the accepted event to this
     * callback.  The callback runs on the engine's thread.
     *
     * **Not wired:** the *transport*.  The G-track (plan G3) owns the
     * `rd_input` event encoding and the control-channel framing; the
     * engine deliberately does not encode the event (the event
     * vocabulary belongs to the `rd_input` module, and the engine may
     * not include a concrete module header — Layout Invariant 4).  So
     * the callback receives a **plain** `InputEchoEvent` — a position
     * and a timestamp — and whoever installed it decides how to put it
     * on the wire.
     */
    NIMRTC_API_STABLE void set_input_echo_callback(InputEchoCallback cb) noexcept;

    /**
     * @brief Feed one candidate cursor movement to the echo path (plan E6).
     *
     * The engine applies the switch, the age budget and the rate limit,
     * and hands the event to the callback installed with
     * `set_input_echo_callback()` when it is accepted.
     *
     * The caller passes "now" so the decision is deterministic (and
     * testable) — the engine does not read a clock for it.
     *
     * @return `true` when the event was echoed.
     */
    NIMRTC_API_STABLE bool submit_input_echo(
        const InputEchoEvent& event,
        std::int64_t now_us) noexcept;

    /**
     * @brief The input echo's counters (plan E6).
     */
    NIMRTC_API_STABLE struct InputEchoStats {
        /** The events that were echoed. */
        std::uint64_t echoed = 0;
        /** The candidates dropped because they were stale. */
        std::uint64_t suppressed_stale = 0;
        /** The candidates dropped because the rate limit was reached. */
        std::uint64_t suppressed_rate = 0;
    };
    NIMRTC_API_STABLE InputEchoStats input_echo_stats() const noexcept;

    /**
     * @brief Configure the presentation geometry (plan E7).
     *
     * The engine resolves the request into the sink's configuration:
     * `width` / `height` become the sink's target size and the policy
     * becomes the sink's `scale_mode`.  A sink therefore never has to
     * guess how the picture is fitted into the window.
     *
     * The call is effective for a sink created *after* it; a sink that
     * already exists keeps the configuration it was created with (the
     * sink seam has no reconfigure method — see `IVideoSink`).
     *
     * @param width   The target width in pixels.  0 = the frame's native
     *                width.
     * @param height  The target height in pixels.  0 = the frame's native
     *                height.
     * @param policy  How the picture is fitted into the target.
     */
    NIMRTC_API_STABLE void set_video_presentation(
        std::uint32_t width,
        std::uint32_t height,
        VideoAspectPolicy policy = VideoAspectPolicy::kLetterbox) noexcept;

    /** The current presentation policy. */
    NIMRTC_API_STABLE VideoAspectPolicy video_aspect_policy() const noexcept;

    // ---- The remote-desktop control channel (plan G1 / G2 / G6) -----------
    //
    // A NimRTC-native control channel for the remote-desktop product:
    // the keyboard / mouse / cursor-echo traffic that must not be
    // starved by the video stream.
    //
    // The channel has **two** possible transports, and the engine picks
    // the one the session is configured for:
    //
    //   - **G1 — the DTLS application-data seam.**  The default.  The
    //     DTLS session already exposes `send_app_data()` /
    //     `take_app_data()`, and the record layer keeps record
    //     boundaries intact, so the control channel costs no transport
    //     work at all.  It is also *lower latency* than the DataChannel
    //     path, because the payload does not go through a QUIC stream's
    //     framing and flow control.
    //   - **G2 — the control stack's raw-UDP path.**  Used when the
    //     profile asked for a **separate control stack** (the
    //     `teleop-ultra-low-latency` strategy shape): the control
    //     plane then has its own ICE-selected pair and therefore its
    //     own congestion-control domain, so a saturated video path
    //     cannot starve it.
    //
    // The payload is **opaque to the engine**: it frames the messages
    // and moves them, and the host decides what they mean.  A
    // remote-desktop host typically sends the `rd_input` event batch
    // (plan G3) — the engine does not depend on that module.
    //
    // ### The framing
    //
    // The channel frames every message itself: a magic byte, a format
    // version and a varint length, then the payload.  The DTLS
    // app-data seam preserves *record* boundaries but not *message*
    // boundaries, so the framing is what makes a message that was
    // split by the record layer arrive whole — and what keeps several
    // messages in one record apart.  The framing lives in the
    // control-channel implementation (the `rd_input` module), reached
    // through the `plugins::IControlChannel` seam; the engine does not
    // own a second copy of it.
    //
    // ### Threading
    //
    // `send_control_message()` may be called from any thread; the
    // inbound callback runs on the engine's thread (inside `tick()`'s
    // receive path), so it should enqueue rather than process.

    /**
     * @brief Send one control message.
     *
     * The message is queued and put on the wire by the next `tick()`.
     *
     * @param payload  The message bytes.  Must not be empty and must not
     *                 exceed the configured maximum (64 KiB by default).
     * @return `kOk` when the message was queued; `kErrInvalidParam`
     *         when it was empty or too long; `kErrNotReady` when the
     *         engine is closed; `kErrBufferTooSmall` when the outbound
     *         queue is full (the peer is not draining the control path).
     */
    NIMRTC_API_STABLE plugins::Status send_control_message(
        std::span<const std::uint8_t> payload) noexcept;

    /**
     * @brief Send one control message that carries an **input event**.
     *
     * This is `send_control_message()` plus one piece of information:
     * the *event id* the frame that reflects the event will carry.  The
     * engine uses it to measure the **input-to-photon latency** (plan
     * item J6) — the latency that actually matters for remote control:
     * from the operator's click to the frame that reflects it being
     * displayed.
     *
     * The measurement is end-to-end: it includes the control transport,
     * because the engine stamps the event when it goes **out** and the
     * frame is stamped when it reaches the **sink**.
     *
     * @param payload   The message bytes (the input event).
     * @param event_id  The event's identifier.  It must match the id
     *                  the reflecting frame will carry — the host
     *                  chooses it, and the same id space is used by
     *                  `record_video_ref_frame()`.
     * @return The same status `send_control_message()` returns.
     *
     * @note The event is only *measured* when a QoE collector is
     *       configured (`EngineConfig::qoe_collector_name`).  Without
     *       one the call is exactly `send_control_message()`.
     */
    NIMRTC_API_STABLE plugins::Status send_input_event(
        std::span<const std::uint8_t> payload,
        std::uint64_t event_id) noexcept;

    /**
     * @brief The control channel's counters.
     *
     * The counters are what make the control path *observable*: a
     * non-zero `messages_dropped` says the peer is not draining the
     * control path (the operator's clicks are being lost), and
     * `oversized_received` says a peer sent something the channel
     * refused.
     */
    NIMRTC_API_STABLE struct ControlChannelStats {
        /** The messages the engine sent. */
        std::uint64_t messages_sent = 0;
        /** The messages the engine received and delivered. */
        std::uint64_t messages_received = 0;
        /** The bytes the engine sent. */
        std::uint64_t bytes_sent = 0;
        /** The bytes the engine received. */
        std::uint64_t bytes_received = 0;
        /** The outbound messages the queue refused (the queue was full). */
        std::uint64_t messages_dropped = 0;
        /** The **inbound** messages the engine's own queue refused because
         *  it was at its ceiling.
         *
         *  This is the receive-side counterpart of `messages_dropped` and
         *  is counted separately: the two queues have different owners and
         *  different fixes (one is "the peer is not draining", the other is
         *  "the peer is flooding us").  A non-zero value means the host's
         *  control callback could not keep up with the peer and the oldest
         *  queued messages were evicted — the host is seeing a *subset* of
         *  what arrived, not everything. */
        std::uint64_t inbound_dropped = 0;
        /** The inbound messages that exceeded the length limit. */
        std::uint64_t oversized_received = 0;
        /** The inbound frames that could not be parsed. */
        std::uint64_t malformed_received = 0;
        /** The heartbeats the engine received. */
        std::uint64_t heartbeats_received = 0;
        /** The heartbeats the engine sent. */
        std::uint64_t heartbeats_sent = 0;
    };
    NIMRTC_API_STABLE ControlChannelStats control_channel_stats() const noexcept;

    /**
     * @brief The instant the last heartbeat arrived, in microseconds on
     *        the engine's monotonic clock.
     *
     * Empty when no heartbeat has arrived yet.  The dead-man watchdog
     * (plan G6) consumes this: when the heartbeat stops, the remote
     * side enters the configured safe state.
     */
    NIMRTC_API_STABLE std::optional<std::int64_t>
        last_control_heartbeat_us() const noexcept;

    /**
     * @brief Send one heartbeat on the control channel.
     *
     * The heartbeat is a one-byte message; the peer's watchdog counts
     * its arrival.  Sending it is a no-op when the channel is not
     * usable yet (the engine is closed, the queue is full).
     *
     * @return `kOk` when the heartbeat was queued.
     */
    NIMRTC_API_STABLE plugins::Status send_control_heartbeat() noexcept;

    // ---- The dead-man watchdog (plan G6, embodied-AI P0) -----------------

    /**
     * @brief One dead-man state transition.
     *
     * `tripped == true` means the peer's heartbeats stopped for longer
     * than the configured timeout: the device side must enter its safe
     * state (stop motion, release actuators, ...).  `tripped == false`
     * means the link came back (a heartbeat arrived after a trip).
     *
     * The report fires on a **transition only** — never twice for the
     * same state.
     */
    NIMRTC_API_STABLE struct DeadmanReport {
        /** True on the trip, false on the recovery. */
        bool tripped = false;
        /** The engine's monotonic clock at the transition, in microseconds. */
        std::int64_t at_us = 0;
        /** The timeout that was in force, in milliseconds. */
        std::uint32_t timeout_ms = 0;
    };

    using NIMRTC_API_STABLE DeadmanCallback =
        std::function<void(const DeadmanReport&)>;

    /** Install the dead-man callback.  Fires on the engine (tick) thread;
     *  it must not block.  Pass an empty `std::function` to clear. */
    NIMRTC_API_STABLE void set_on_deadman(DeadmanCallback cb) noexcept {
        on_deadman_ = std::move(cb);
    }

    /**
     * @brief The watchdog's counters.
     */
    NIMRTC_API_STABLE struct DeadmanStats {
        /** The number of trips (heartbeats lost → safe state). */
        std::uint64_t trips = 0;
        /** The number of recoveries (a heartbeat after a trip). */
        std::uint64_t recoveries = 0;
        /** The engine clock at the last transition, in microseconds
         *  (0 = no transition yet). */
        std::int64_t last_transition_us = 0;
    };

    /** The watchdog's counters. */
    NIMRTC_API_STABLE DeadmanStats deadman_stats() const noexcept;

    /** True when the watchdog has tripped and not yet recovered. */
    NIMRTC_API_STABLE bool deadman_tripped() const noexcept;

    /**
     * @brief The `ref_frame` id of the frame the operator was last shown
     *        (remote-desktop plan **G5**).
     *
     * This is the id an outgoing input event should carry: it names the
     * frame that was on the operator's screen when the input was
     * generated, which is what makes the promise *"the click happened on
     * the frame the operator was looking at"* checkable on the far side.
     *
     * The value is the id of the last **displayed** frame (plan E9), so
     * it resolves through `displayed_frame_for_ref_frame()` on the
     * receiving side.  It is empty when nothing has been displayed yet
     * — an input event with no frame reference is legal on the wire, so
     * this is not an error.
     *
     * A host binds its input events to frames with the input module's
     * `RefFrameBinder`, whose provider is a one-liner over this
     * accessor:
     *
     * @code
     * rd_input::RefFrameBinder binder{
     *     [&engine] { return engine.last_displayed_ref_frame_id(); }};
     * @endcode
     *
     * @see displayed_frame_for_ref_frame() — the reverse lookup.
     */
    NIMRTC_API_STABLE std::optional<std::uint64_t>
        last_displayed_ref_frame_id() const noexcept;

    /**
     * @brief The transport the control channel actually rides
     *        (remote-desktop plan **G1** / **G2**).
     *
     * The value is resolved once, when the channel is created, and
     * never changes afterwards — the channel's transport is a property
     * of the session, not of the moment.
     *
     *   - `kDtlsAppData` — the media stack's DTLS application-data seam
     *     (plan G1);
     *   - `kRawUdp` — the **control stack's** raw-UDP path, which has
     *     its own ICE-selected pair and therefore its own
     *     congestion-control domain (plan G2);
     *   - `kDataChannel` — a DataChannel (the plan's G3 transport; not
     *     wired by the engine);
     *   - `kAuto` — the host asked the engine to choose; the *resolved*
     *     value is reported instead.
     *
     * When the session has no usable control transport at all, the
     * value is `kAuto` only if the host asked for it; otherwise the
     * engine refuses to open, because a silent downgrade would make the
     * product promise false.
     */
    NIMRTC_API_STABLE plugins::ControlChannelTransport
        control_channel_transport() const noexcept;

    // ---- The render / presentation plane (remote-desktop plan E5-E9) ------
    //
    // The public surface of the receive / presentation plane lives
    // above, with the rest of the session-level configuration:
    //
    //   - `set_video_sync_tolerance()` / `video_sync_stats()` — E5;
    //   - `last_displayed_frame()` / `displayed_frame_for_ref_frame()`
    //     — E9;
    //   - `set_input_echo_enabled()` / `set_input_echo_limits()` /
    //     `set_input_echo_callback()` / `submit_input_echo()` /
    //     `input_echo_stats()` — E6;
    //   - `set_video_presentation()` / `video_aspect_policy()` — E7.
    //
    // The *state* behind them lives in the `detail::RenderState`
    // collaborator (see `src/engine/src/engine_render_state.hpp`).

    // ---- BWE / Scheduler accessors (ADR-001: resolved via PluginRegistry) ----
    //
    // These plugins are created at open() time via
    // `core::PluginRegistry::instance().get_bwe()` and `get_scheduler()`.
    // The engine injects them into `ice_t_` via `set_bwe()` / `set_scheduler()`.
    // Callers can use the accessors to drive the plugins manually
    // (e.g. inject custom BWE feedback, inspect scheduler stats).
    //
    // Returns nullptr if the configured plugin id was not found at open().
    //
    // UNSTABLE: the BWE / scheduler / video-codec plugin ABI is still
    // evolving; these handles expose the live plugin state.

    NIMRTC_API_UNSTABLE plugins::IBwe*        bwe()        noexcept { return bwe_.get(); }
    NIMRTC_API_UNSTABLE const plugins::IBwe*  bwe()  const noexcept { return bwe_.get(); }

    NIMRTC_API_UNSTABLE plugins::IScheduler*  scheduler()  noexcept { return scheduler_.get(); }
    NIMRTC_API_UNSTABLE const plugins::IScheduler* scheduler() const noexcept { return scheduler_.get(); }

    // ---- Net feedback collector accessor (v1.2.0 M1, F2) -------------
    /** The `INetFeedback` collector instance (or nullptr when the
     *  collector was not created).  Call after open().  A host that
     *  wants the raw aggregated signals can read `snapshot()` here. */
    NIMRTC_API_UNSTABLE plugins::INetFeedback* net_feedback() noexcept { return net_feedback_.get(); }
    NIMRTC_API_UNSTABLE const plugins::INetFeedback* net_feedback() const noexcept { return net_feedback_.get(); }

    // ---- XR report consumer accessor (v1.2.0, session plan X1) ---------
    /** The `IXrReport` consumer instance (or nullptr when the consumer
     *  was not created).  Call after open().  A host that wants the
     *  decoded RFC 3611 report blocks reads `snapshot()` here. */
    NIMRTC_API_UNSTABLE plugins::IXrReport* xr_report() noexcept { return xr_report_.get(); }
    NIMRTC_API_UNSTABLE const plugins::IXrReport* xr_report() const noexcept { return xr_report_.get(); }

    // ---- RTCP XR / TMMBR observability (v1.2.0, session plan X2–X5) --
    //
    // The four accessors below are the public face of the outbound XR
    // and TMMBR planes.  They are counters and a limit, not a
    // configuration surface: the host switches the features on and off
    // through `EngineConfig`, and reads back what happened through
    // these.

    /** The tightest bit-rate limit any peer's TMMBR has asked the
     *  engine to honour, in bits per second.
     *
     *  RFC 5104 §4.2.1.2: a TMMBR is a receiver's statement of the
     *  maximum rate it supports, and the sender must obey it.  The
     *  engine clamps its scheduler budget and its pacing rates to this
     *  value, so the number here *is* the effective egress ceiling.
     *
     *  0 = no limit received (the peer's estimate governs). */
    NIMRTC_API_UNSTABLE std::uint32_t peer_tmmbr_limit_bps() const noexcept;

    /** The bit rate the last outbound TMMBR reported, in bits per
     *  second.
     *
     *  This is the bandwidth estimate the engine was *using* when it
     *  built the message (X4: the TMMBR must reflect the live BWE
     *  target, not a stale number).  0 = no TMMBR was sent yet. */
    NIMRTC_API_UNSTABLE std::uint32_t last_tmmbr_bps() const noexcept;

    /** The number of outbound TMMBR / TMMBN messages the engine sent. */
    NIMRTC_API_UNSTABLE std::uint64_t tmmbr_sent_count() const noexcept;

    /** The number of inbound TMMBR messages the engine honoured. */
    NIMRTC_API_UNSTABLE std::uint64_t tmmbr_received_count() const noexcept;

    /** The number of outbound RFC 3611 extended reports the engine
     *  sent (one per report, whatever the block count). */
    NIMRTC_API_UNSTABLE std::uint64_t xr_reports_sent_count() const noexcept;

    /** The number of inbound RTP packets dropped because their RED
     *  framing was corrupt (v1.4 R1 — redundancy slice).
     *
     *  When redundancy is enabled, a packet on the RED payload type whose
     *  block framing does not parse is dropped whole — it costs exactly
     *  one packet, never leaking the intact primary out as a second media
     *  packet.  The counter counts those drops.  When redundancy is off
     *  it stays 0. */
    NIMRTC_API_UNSTABLE std::uint64_t redundancy_drops() const noexcept;

    /** The number of repair packets the sender emitted (v1.4 R2 — FEC
     *  slice).
     *
     *  Counts every repair packet `detail::FecState` produced and the
     *  engine put on the wire.  When FEC is off it stays 0. */
    NIMRTC_API_UNSTABLE std::uint64_t fec_sent() const noexcept;

    /** The number of media packets the receiver recovered from the FEC
     *  stream (v1.4 R2 — FEC slice).
     *
     *  Counts a media packet rebuilt from a repair packet and forwarded
     *  into the media path — recovery through FEC, not a retransmission
     *  (the two loss-repair planes are counted separately).  When FEC is
     *  off it stays 0. */
    NIMRTC_API_UNSTABLE std::uint64_t fec_recovered() const noexcept;

    /** The sender's current FEC overhead, in bits per second (v1.4 R2 —
     *  FEC slice).
     *
     *  The repair bytes actually on the wire over the pacer-clamp sliding
     *  window, expressed as a bitrate — the gauge of `fec_overhead_percent`'s
     *  budget.  When FEC is off, or no repair was taken in the window, it
     *  is 0. */
    NIMRTC_API_UNSTABLE std::uint64_t fec_overhead_bps() const noexcept;

    /** The derived FEC payload type (v1.4 R2 — FEC slice).
     *
     *  0 when FEC is off or before the session's dynamic payload types
     *  are known.  Otherwise the lowest free dynamic payload type in
     *  [96, 127] that the session's own types do not use — the video
     *  type, the RTX retransmission type, the audio type, the DTMF type
     *  and **the RED payload type**.
     *
     *  There is **no config key** for it and no SDP attribute
     *  (NimRTC↔NimRTC only): both ends derive it identically from the
     *  same session types, which is why it must be derived rather than
     *  negotiated.
     *
     *  It is exposed because it is **observable behaviour**: a host
     *  that multiplexes its own payload types needs to know which one
     *  the engine claimed, and the FEC / RED collision (the FEC demux
     *  runs first, so a RED packet on a colliding type would be
     *  swallowed as a repair packet) is only checkable from the
     *  derived value. */
    NIMRTC_API_UNSTABLE std::uint8_t fec_payload_type() const noexcept;

    // The deprecated compatibility shim, named from inside the library.
    // `plugins::IVideoCodec` is the deprecated shim of the split codec seam
    // (remote-desktop plan B1 / ADR-015 Decision 3).  The engine itself
    // drives the *split* halves (`IVideoEncoder` / `IVideoDecoder`); this
    // accessor hands out a **borrowed view** over the two, so a host that
    // still speaks the combined vocabulary keeps working for one MINOR
    // cycle.  The suppression is scoped to these two accessors; the
    // deprecation itself is untouched, so a host that names the shim
    // still gets the warning.
    NIMRTC_SUPPRESS_DEPRECATION_BEGIN
    NIMRTC_API_UNSTABLE plugins::IVideoCodec* video_codec() noexcept {
        return video_codec_view_ ? video_codec_view_.get() : nullptr;
    }
    NIMRTC_API_UNSTABLE const plugins::IVideoCodec* video_codec() const noexcept {
        return video_codec_view_ ? video_codec_view_.get() : nullptr;
    }
    NIMRTC_SUPPRESS_DEPRECATION_END


    /** The video rate controller (remote-desktop plan D1).
     *
     *  Returns nullptr when `EngineConfig::video_bitrate_controller_name`
     *  was empty (the normal case: no ladder, the encoder keeps the
     *  bitrate it was configured with).
     *
     *  The accessor exists so a host can *drive* the controller — for
     *  example to feed it a bandwidth estimate from its own transport,
     *  or to override the level through `set_level()`.  The engine
     *  reads the controller's level on every frame and pushes it into
     *  the encoder's parameter set (plan D4). */
    NIMRTC_API_STABLE plugins::IVideoBitrateController*
    video_bitrate_controller() noexcept {
        return video_bitrate_controller_.get();
    }
    NIMRTC_API_STABLE const plugins::IVideoBitrateController*
    video_bitrate_controller() const noexcept {
        return video_bitrate_controller_.get();
    }

    // (The capture-*device* accessor `video_capture()` is declared with
    // the other video plugin accessors above — remote-desktop plan A1.
    // When `EngineConfig::video_capture_auto_pump` is true the engine
    // drives the device itself, on its tick thread: it pops a frame,
    // encodes it and puts it on the wire.  A host that wants to drive
    // the device by hand sets the flag to false — and must then not
    // call `send_video()` from another thread, because the encoder and
    // the sender are not thread-safe.)

    // ---- Audio3A plugin accessor (for PCM tap setup in demos/tests) ----
    /** Returns the IAudio3A plugin instance (or nullptr if not created).
     *  Call after open().  Used by demos to set up pre/post process taps. */
    NIMRTC_API_STABLE plugins::IAudio3A* audio3a() noexcept { return audio3a_plugin_.get(); }
    NIMRTC_API_STABLE const plugins::IAudio3A* audio3a() const noexcept { return audio3a_plugin_.get(); }

    // Engine stats for debugging
    struct NIMRTC_API_STABLE Stats {
        // ---- The reading's identity (plan Track S / S1, additive) --------
        //
        // The two fields below say *when* the rest of this struct was
        // measured.  Without them a host can read the counters but
        // cannot turn them into a rate: it does not know how far
        // apart two readings were.
        //
        // `snapshot_time_us` is on the **engine's monotonic clock**
        // (the same origin `tick()`'s `now_us` uses), so it is
        // directly comparable with the engine's other timing surfaces
        // — the audio playout timestamps, the render clock's instants
        // — and it never jumps the way a wall clock does.
        //
        // `snapshot_seq` increases by one per reading.  It orders two
        // readings even when their timestamps are identical (a coarse
        // clock, or two readings inside the same microsecond), which
        // is what makes "the interval between these two readings" a
        // well-defined thing.
        //
        // Both are zero on a default-constructed struct, so a host
        // that never called `stats()` can tell "no reading" from
        // "a reading of zero".
        /** The reading's timestamp, in microseconds on the engine's
         *  monotonic clock (the `tick()` timebase). */
        std::int64_t snapshot_time_us = 0;
        /** The reading's sequence number; increases by one per reading. */
        std::uint64_t snapshot_seq = 0;

        /** The legacy SRTP drop counter: every SRTP auth-tag mismatch
         *  since open().  The v1.2 transport block (`Stats::transport`)
         *  carries the same figure alongside the rest of the SRTP plane;
         *  this one stays because hosts read it. */
        int srtp_drops = 0;
        // ---- Video counters (v1.1 V1, additive) -------------------------
        // All cumulative since open().  Wired to the already-existing
        // video pipeline hooks; no new threads, no new I/O.
        std::uint64_t video_frames_sent        = 0;  // send_video() frames
        std::uint64_t video_packets_sent       = 0;  // RTP packets emitted
        std::uint64_t video_bytes_sent         = 0;  // RTP bytes (hdr+payload)
        std::uint64_t video_frames_received    = 0;  // receiver frames
        std::uint64_t video_nack_seqs_queued   = 0;  // NACK seqs queued (out)
        std::uint64_t video_keyframes_q        = 0;  // keyframe reqs queued
        std::uint64_t video_feedback_applied   = 0;  // inbound RTCP actions
        std::uint64_t video_keyframes_applied  = 0;  // inbound keyframe reqs
        // ---- The RFC 4588 retransmission stream (v1.3 plan Q3) -----------
        /** Retransmission packets we put on the wire (RFC 4588). */
        std::uint64_t video_rtx_packets_sent     = 0;
        /** Retransmission packets we received and unwrapped (RFC 4588). */
        std::uint64_t video_rtx_packets_received = 0;
        // ---- RTCP feedback, by type (plan Track S / S4, additive) --------
        //
        // `video_feedback_applied` above counts every feedback action as
        // one number, so a host that watches it climb cannot tell *what
        // the peer is asking for*.  These counters can: a peer that sends
        // PLIs and no NACKs has a different problem from one that sends
        // NACKs and no PLIs, and the two call for different fixes.
        //
        // The two directions are separate because they describe opposite
        // things:
        //
        //   * `video_feedback_rx_*` — feedback the **peer sent us**, about
        //     *our outbound* stream.  A PLI here means "I could not
        //     decode what you sent": our *transmit* loss.
        //   * `video_feedback_tx_*` — feedback **we sent the peer**, about
        //     *its inbound* stream.  A NACK here means "your packets are
        //     arriving damaged": the receive path's loss.
        //
        // All cumulative since `open()`.
        //
        // The `_tx_` set is deliberately shorter than the `_rx_` set:
        // the engine's outbound video feedback can only ever carry a
        // NACK (the receiver's loss report) or a PLI (the receiver's
        // key-frame request).  It never emits a FIR — the wire format
        // has no room for it in the report the receiver hands back —
        // and it never emits a REMB, because a REMB is a *receiver's*
        // bandwidth estimate and we are the sender here.  Publishing
        // counters that can never move would be dead public surface,
        // so the `_tx_` side carries exactly what the engine sends.
        /** PLI (picture-loss indication) the peer sent us. */
        std::uint64_t video_feedback_rx_pli  = 0;
        /** FIR (full intra request) the peer sent us. */
        std::uint64_t video_feedback_rx_fir  = 0;
        /** NACK (retransmission request) the peer sent us. */
        std::uint64_t video_feedback_rx_nack = 0;
        /** REMB (receiver bandwidth estimate) the peer sent us. */
        std::uint64_t video_feedback_rx_remb = 0;
        /** transport-cc (RFC 8888) reports the peer sent us. */
        std::uint64_t video_feedback_rx_transport_cc = 0;
        /** PLI we sent the peer. */
        std::uint64_t video_feedback_tx_pli  = 0;
        /** NACK we sent the peer. */
        std::uint64_t video_feedback_tx_nack = 0;
        // ---- The receive-side feedback bound (v1.3 plan Q4 / video plan T2)
        //
        // The receiver's feedback used to be *merged* into one pending
        // report without a bound, so a lossy peer could make it grow
        // without limit — and the two reasons the receiver asks for a key
        // frame (the network dropped a picture / the decoder cannot
        // decode what it is being sent) were indistinguishable.  These
        // counters make the bound and the two doors observable.
        //
        // All cumulative since `open()`.
        //
        //   * `..._pli_requests` — the **demand**: every key-frame request
        //     the receiver raised, whichever door raised it.
        //   * `..._pli_allowed` — what the rate limit let through, and
        //     therefore what went on the wire (the same thing
        //     `video_feedback_tx_pli` counts, kept under a name that
        //     says what it means next to the others).
        //   * `..._pli_suppressed` — what the rate limit dropped.
        //
        // The two doors are counted separately, because they call for
        // completely different fixes:
        //
        //   * `..._pli_from_loss` — the jitter buffer saw a frame it
        //     could not assemble (the *network* dropped a picture);
        //   * `..._pli_from_decode_failure` — the decoder refused a
        //     frame that assembled perfectly (the *bitstream* is
        //     undecodable — a missing parameter set, say).
        //
        // The last two bound the other two directions of the feedback:
        //
        //   * `..._nack_seqs_dropped` — the NACK sequence numbers the
        //     per-report cap discarded (the list would otherwise grow
        //     with the loss);
        //   * `..._reports_expired` — the pending reports dropped for
        //     being too old to be worth a round trip.
        /** Key-frame requests the receiver raised (the demand). */
        std::uint64_t video_feedback_pli_requests = 0;
        /** Key-frame requests the rate limit let through. */
        std::uint64_t video_feedback_pli_allowed = 0;
        /** Key-frame requests the rate limit dropped. */
        std::uint64_t video_feedback_pli_suppressed = 0;
        /** Key-frame requests raised by the loss door (a frame the
         *  jitter buffer could not assemble). */
        std::uint64_t video_feedback_pli_from_loss = 0;
        /** Key-frame requests raised by the decode-failure door (the
         *  decoder refused a frame that assembled perfectly). */
        std::uint64_t video_feedback_pli_from_decode_failure = 0;
        /** NACK sequence numbers the per-report cap discarded. */
        std::uint64_t video_feedback_nack_seqs_dropped = 0;
        /** Pending feedback reports dropped for being too old to send. */
        std::uint64_t video_feedback_reports_expired = 0;
        // ---- The key-frame storm limiter (remote-desktop plan B14) ------
        // The counters make the limiter observable: a host that sees
        // `video_keyframes_deferred` climbing knows the peer is asking
        // faster than the policy allows, and the rate is bounded.
        std::uint64_t video_keyframes_limiter_requests  = 0;  // offered
        std::uint64_t video_keyframes_granted           = 0;  // granted
        std::uint64_t video_keyframes_deferred          = 0;  // held back
        std::uint64_t video_keyframes_rejected          = 0;  // budget spent
        std::uint64_t video_keyframes_forced            = 0;  // bypassed
        // ---- The incremental (dirty-rect) encode (plan B9) --------------
        // The counters make the mechanism observable: a static desktop
        // shows up as `video_incremental_unchanged` climbing, and a
        // codec that cannot express a region shows up as
        // `video_incremental_fallbacks` climbing (the fallback is
        // reported, not hidden).
        std::uint64_t video_incremental_frames_seen      = 0;
        std::uint64_t video_incremental_unchanged        = 0;
        std::uint64_t video_incremental_encoded          = 0;
        std::uint64_t video_incremental_full             = 0;
        std::uint64_t video_incremental_fallbacks        = 0;
        std::uint64_t video_incremental_skipped          = 0;
        std::uint64_t video_region_refreshes_sent        = 0;
        // ---- Video zero-copy counters (Phase 3 / C3) ---------------------
        // `video_zero_copy_frames` counts the frames that took the GPU
        // path (the native handle went to the codec, no CPU staging);
        // `video_zero_copy_fallbacks` counts the frames that carried a
        // GPU handle but fell back to the CPU path (the codec does not
        // support the zero-copy entry point, or it failed).
        /** Frames that took the GPU path (no CPU staging). */
        std::uint64_t video_zero_copy_frames    = 0;

        /** Frames that carried a GPU handle but fell back to the CPU. */
        std::uint64_t video_zero_copy_fallbacks = 0;
        // ---- Video receive-side delivery path (remote-desktop plan E1) ---
        //
        // Which route a decoded frame took from the decoder to the sink.
        // `video_rx_gpu_frames` counts the frames that reached the sink
        // as a native GPU surface (no host copy); `video_rx_cpu_frames`
        // counts the frames that were staged to host memory first.
        //
        // The two make the decision observable: a host that expects the
        // GPU path can see whether it is actually being taken, and a
        // session that renders nothing shows up as zero on both.
        std::uint64_t video_rx_gpu_frames = 0;
        std::uint64_t video_rx_cpu_frames = 0;

        // A frame that carried a GPU surface the encoder could not
        // consume at all, and that had no CPU pixels to fall back to.
        // The frame was dropped -- this counter makes that visible.
        std::uint64_t video_zero_copy_rejected  = 0;

        // ---- Video capture counters (remote-desktop plan A11, additive) ---
        //
        // The capture device owns the detailed bookkeeping (the seam's
        // `CaptureStats`), and the engine republishes the numbers that
        // matter to a host watching a live session here.  All cumulative
        // since open(); all zero when no capture device is configured.
        std::uint64_t video_capture_frames      = 0;  // frames pulled from the device
        std::uint64_t video_capture_frames_pumped = 0;  // frames handed to the encoder
        std::uint64_t video_capture_dropped     = 0;  // queue-overflow drops
        std::uint64_t video_capture_device_errors = 0;  // device-lost / read errors
        std::uint64_t video_capture_restarts    = 0;  // times the device was reopened
        std::uint64_t video_capture_format_changes = 0;  // negotiated format changed
        std::uint64_t video_capture_bytes_copied = 0;  // CPU<->GPU bytes (0 = zero-copy)
        // v1-device-policy D4: device-list changes (each "removed" or
        // "added" event counts once, cumulative since open()).
        std::uint64_t video_capture_device_changes = 0;
        // ---- Codec telemetry (remote-desktop plan B15, additive) ---------
        //
        // The numbers that make a live session *explainable*: which
        // encoder is actually running, whether it is hardware or
        // software, whether the frames took the zero-copy path, and
        // what it actually produced.
        //
        // They are republished from the codec's own `VideoCodecStats`
        // snapshot, so the engine does not keep a second copy of the
        // bookkeeping that could drift.
        std::string video_codec_backend_id;          // e.g. "nvenc", "h264"
        bool        video_codec_hardware   = false;  // a hardware encoder
        bool        video_codec_zero_copy  = false;  // the last frame skipped the CPU
        std::uint32_t video_codec_bitrate_bps = 0;   // the bitrate it was asked for
        std::uint32_t video_codec_actual_bps = 0;    // the bitrate it produced
        std::uint32_t video_codec_encode_latency_us = 0;  // average encode latency
        std::uint64_t video_codec_frames_encoded = 0;
        std::uint64_t video_codec_bytes_encoded  = 0;
        std::uint64_t video_codec_encode_errors  = 0;
        std::uint64_t video_codec_zero_copy_frames = 0;  // frames that skipped the CPU
        std::uint64_t video_codec_staged_frames   = 0;  // frames staged through the CPU

        // ---- Video quality statistics (Phase 4.2 / D2, additive) ---------
        //
        // The counters above say "how much media moved".  The ones below
        // say "how good it was" — they are produced by the
        // `nimrtc::video_stats` module, which the engine drives from the
        // receive pipeline (frame received → decoded → rendered), the
        // jitter buffer (drops) and the feedback path (NACK / PLI).
        //
        // A host that wants Chrome's `inbound-rtp` quality figures reads
        // them here; without this wiring the module's full implementation
        // would be unreachable (see the D2 disposition in
        // `docs/plan/architecture-remediation-plan.md` §4.2).
        //
        // All values are cumulative since open().
        /** Number of freezes detected (a gap > `freeze_threshold_ms`
         *  between two rendered frames). */
        std::uint64_t video_freeze_count       = 0;
        /** Total frozen time in milliseconds (sum of the freeze gaps). */
        std::uint64_t video_freeze_total_ms    = 0;
        /** Duration of the most recent freeze in milliseconds. */
        std::uint64_t video_last_freeze_ms      = 0;
        /** Running mean of the inter-keyframe distance, in milliseconds
         *  (EMA).  Zero when fewer than two keyframes were seen. */
        double        video_keyframe_interval_avg_ms = 0.0;
        /** Sum of the per-frame QP samples (0 = best quality).
         *
         *  These are the *outbound* samples — the QP the encoder chose
         *  for the frames we sent.  The average QP is
         *  `video_qp_sum / video_qp_count`. */
        std::uint64_t video_qp_sum              = 0;
        /** Number of per-frame QP samples (i.e. frames with a known QP).
         *
         *  Zero means the codec does not report a QP — not that the
         *  quality was perfect. */
        std::uint64_t video_qp_count            = 0;
        /** Frames dropped at the jitter buffer (never assembled). */
        std::uint64_t video_frames_dropped_jb   = 0;
        /** Frames dropped by the decoder (corrupt / undecodable). */
        std::uint64_t video_frames_dropped_decoder = 0;
        /** Frames dropped because a reference frame was lost.  This is a
         *  subset of `video_frames_dropped_decoder`. */
        std::uint64_t video_frames_dropped_dependency = 0;
        /** The current inbound video bitrate, in bits per second (EMA over
         *  a one-second window). */
        std::uint32_t video_current_bitrate_bps = 0;
        /** The session-average inbound video bitrate, in bits per second. */
        std::uint32_t video_avg_bitrate_bps    = 0;
        /** Bytes of encoded video received since open(). */
        std::uint64_t video_bytes_received      = 0;
        /** Frames successfully decoded by the codec. */
        std::uint64_t video_frames_decoded      = 0;
        /** Frames handed to the video sink (rendered). */
        std::uint64_t video_frames_rendered     = 0;
        // ---- Outbound quality statistics (additive) --------------------
        //
        // The QP is the *encoder's* own quality signal: it says how much
        // detail the encoder had to throw away to hit the bitrate.  It
        // describes what WE sent, so it lives apart from the inbound
        // counters above (Chrome's `outbound-rtp` split).
        //
        // `video_qp_sum` / `video_qp_count` are the outbound values; the
        // average QP is `qp_sum / qp_count` (0 when no sample was taken,
        // i.e. when the codec does not report a QP).
        std::uint64_t video_tx_frames_encoded   = 0;
        std::uint64_t video_tx_bytes_encoded    = 0;
        /** Dependency losses the *peer* reported about our stream.
         *
         *  A PLI / FIR the peer sends is the peer saying "a reference
         *  frame of yours never arrived, so I cannot decode what
         *  follows".  This is our *transmit* side losing a reference
         *  frame — the counterpart of the inbound
         *  `video_frames_dropped_dependency`.
         *
         *  It is counted here rather than as an inbound drop because the
         *  two describe opposite directions: the inbound counter says
         *  "we could not decode what the peer sent", this one says "the
         *  peer could not decode what we sent". */
        std::uint64_t video_tx_frames_dropped_dependency = 0;
        // ---- Audio counters (WP-5, additive) -------------------------
        // Cumulative since open().  `audio_encode_errors` is the
        // "never silently dropped" counter: every PCM block that could
        // not be encoded is counted here and reported through
        // on_error, so a host that feeds the engine at the wrong rate
        // sees an error instead of hearing silence.
        std::uint64_t audio_frames_sent      = 0;  // RTP packets emitted
        std::uint64_t audio_bytes_sent       = 0;  // RTP bytes (hdr+payload)
        std::uint64_t audio_encode_errors    = 0;  // frames that failed to encode
        std::uint64_t audio_samples_in       = 0;  // PCM samples handed to send_audio()
        std::uint64_t audio_samples_pending  = 0;  // samples still in the accumulator
        // ---- Audio receive counters (WP-8, spec B-13, additive) -------
        // All cumulative since open().  The send-side counters above
        // count what the engine put on the wire; these count what came
        // *in* and what the host was handed.  The values come from the
        // receive pipeline's own statistics (the pipeline owns the
        // detailed bookkeeping) plus the engine's inbound sequence
        // tracking, so a host sees the same numbers Chrome reports in
        // `inbound-rtp`.
        std::uint64_t audio_packets_sent        = 0;  // RTP packets emitted
        std::uint64_t audio_frames_received     = 0;  // decoded frames delivered
        std::uint64_t audio_samples_received    = 0;  // samples per channel delivered
        std::uint64_t audio_concealed_frames    = 0;  // PLC frames delivered
        std::uint64_t audio_fec_recovered_frames= 0;  // frames rebuilt from in-band FEC
        std::uint64_t audio_packets_lost        = 0;  // inbound packets inferred lost
        std::uint64_t audio_decode_errors       = 0;  // decoder errors
        // The packets the receive jitter buffer dropped to stay inside its
        // memory bound (v1.3 plan Q2 / video plan R4).  A non-zero value
        // says "the receiver could not keep up with the sender"; it is not
        // an error count.  It is the buffer's own counter, republished
        // unchanged.
        std::uint64_t audio_packets_dropped     = 0;  // packets the jitter buffer dropped to stay bounded
        std::uint32_t audio_jitter_ms           = 0;  // current interarrival jitter
        std::uint32_t audio_playout_delay_ms    = 0;  // current playout delay
        // ---- Adaptive audio bitrate (additive) -----------------------
        // The bitrate the outbound audio encoder currently runs at.
        // It equals `Config::audio_bitrate_bps` until the BWE-linked
        // adaptation lowers it (or raises it back towards that ceiling).
        std::uint32_t audio_encoder_bitrate_bps  = 0;
        // ---- Audio device counters (v1.4 D1, additive) -----------------
        //
        // The capture / playback devices' own counters, republished the
        // same way the video capture device's are: the device owns the
        // detailed bookkeeping and the engine republishes the numbers a
        // host watching a live session needs.
        //
        // All cumulative since open(); all zero when no device is
        // configured.
        std::uint64_t audio_capture_frames         = 0;  // frames pulled from the device
        std::uint64_t audio_capture_frames_sent    = 0;  // frames handed to the encoder
        std::uint64_t audio_capture_dropped        = 0;  // queue-overflow drops
        std::uint64_t audio_capture_device_errors  = 0;  // device-lost / read errors
        std::uint64_t audio_capture_restarts       = 0;  // times the device was reopened
        std::uint64_t audio_playback_frames_written= 0;  // frames handed to the sink
        std::uint64_t audio_playback_frames_dropped= 0;  // sink-queue overflow drops
        std::uint64_t audio_playback_samples_played= 0;  // samples the device consumed
        // ---- Transport gate (Q5 finding, additive) ----------------------
        /**
         * How many times the engine has stopped sending because the
         * transport died.
         *
         * The Q5 soak found the failure mode this counts: the ICE
         * consent freshness expired, libjuice moved the agent to
         * `failed`, and the engine kept offering media at full rate
         * anyway — 26 627 refused sends in the remaining 21 minutes of
         * a 24 h run.
         *
         * The value is a count of **outages**, not of packets: one
         * outage that lasts an hour is one, and a link that flaps is
         * several.  The engine reports each one once, rather than once
         * per packet.
         */
        std::uint32_t ice_send_blocked_events  = 0;
        // ---- Network feedback / BWE loop (v1.2.0 M1, additive) ---------
        // The counters that make the feedback loop observable: how many
        // inbound RTCP blocks were routed to the collector, how many
        // aggregated samples were handed to the bandwidth estimator, and
        // what the estimator currently says.  A host (or a test) that
        // sees `bwe_feedback_samples` stuck at zero knows the loop is
        // not closed.
        std::uint64_t net_feedback_blocks    = 0;  // RTCP blocks routed to the collector
        std::uint64_t bwe_feedback_samples  = 0;  // samples handed to IBwe::on_feedback()
        std::uint32_t bandwidth_estimate_bps = 0; // current BWE target, in bit/s
        // ---- DTMF counters (v1.2.0 session plan D1–D4, additive) ------
        // The telephone-event plane has its own counters because a
        // telephone-event payload is *not* audio: it never reaches the
        // audio pipeline, so the audio counters above say nothing about
        // it.  `dtmf_payload_type` is the negotiated payload type (RFC
        // 4733 §2.3.2); zero means the peer never negotiated one, which
        // is also the state in which a received telephone-event payload
        // counts as an unknown audio payload type (decision D4).
        std::uint64_t dtmf_packets_sent      = 0;  // outbound event packets
        std::uint64_t dtmf_packets_received  = 0;  // inbound event packets decoded
        std::uint64_t dtmf_packets_malformed = 0;  // inbound packets that failed to decode
        std::uint64_t dtmf_events_delivered  = 0;  // completed events reported to the host
        std::uint8_t  dtmf_payload_type      = 0;  // the negotiated telephone-event PT
        // ---- RTCP XR counters (v1.2.0 session plan X1, additive) --------
        // The number of inbound RTCP XR sub-packets (payload type 207)
        // that were routed to the XR consumer.  A peer that sends
        // extended reports and a counter stuck at zero means the routing
        // is not wired.
        std::uint64_t xr_report_blocks      = 0;  // XR blocks routed to the consumer

        // ---- Capture statistics (remote-desktop plan A11) ----------------
        //
        // The capture device's own counters, surfaced verbatim.  They
        // answer "what did the device do": how many frames it produced,
        // how many its bounded queue had to drop, how many of them
        // reached the encoder as a native GPU surface (and therefore
        // never crossed the PCI bus into host memory).
        //
        // `video_capture_device_bytes_copied` is the one a host reads first: on a
        // working hardware path it stays at zero.
        std::uint64_t video_capture_device_frames_captured = 0;
        std::uint64_t video_capture_device_frames_dropped  = 0;
        std::uint64_t video_capture_device_error_count   = 0;
        std::uint64_t video_capture_device_restarts = 0;
        std::uint64_t video_capture_device_format_changes  = 0;
        std::uint64_t video_capture_device_bytes_copied    = 0;
        std::uint64_t video_capture_device_frames_zero_copy = 0;
        std::uint64_t video_capture_device_frames_cpu_staged = 0;

        // ---- The capture → engine pump (remote-desktop plan A10) --------
        //
        // The pump's own counters.  `video_capture_pumped_frames` moving
        // is the proof that the automatic path works: a capture plug-in
        // plus an encoder produce an outbound RTP stream with no
        // `send_video()` call from the host.
        std::uint64_t video_capture_pumped_frames   = 0;
        std::uint64_t video_capture_pump_errors     = 0;
        std::uint64_t video_capture_pumped_metadata = 0;

        // ---- Audio device stats (remote-desktop plan D1) ------------------
        //
        // The two audio devices the engine opened, and the audio capture
        // pump's counters.  The device ids are the *negotiated* values
        // (the plugin reports what it actually opened after `open()`,
        // which may differ from the host's request), and the backend is
        // the factory id the engine resolved.  Empty strings mean no
        // device is in use ("none" / "" config, or an "auto" backend
        // that degraded at open time).
        /** The id of the capture device the engine negotiated ("" = none).
         *  The plugin reports what it actually opened after `open()`, so
         *  this may differ from the host's request. */
        std::string audio_source_device_id;
        /** The id of the capture backend the engine resolved ("" = none). */
        std::string audio_source_backend;
        /** The id of the playback device the engine negotiated ("" = none).
         *  The plugin reports what it actually opened after `open()`, so
         *  this may differ from the host's request. */
        std::string audio_sink_device_id;
        /** The id of the playback backend the engine resolved ("" = none). */
        std::string audio_sink_backend;
        // The pump's own counters — the analog of
        // `video_capture_pumped_frames` / `video_capture_pump_errors`.
        // `audio_device_pumped_frames` moving is the proof that the
        // automatic path works: a capture source plus the outbound audio
        // path produce an RTP stream with no `send_audio()` call from
        // the host.
        std::uint64_t audio_device_pumped_frames = 0;
        std::uint64_t audio_device_pump_errors   = 0;

        // ---- The zero-copy hand-off (remote-desktop plan B10) ------------
        //
        // The counters that prove the capture → encoder hand-off ran
        // *without* a CPU staging step.
        //
        //   - `video_capture_gpu_frames` counts the frames the tick
        //     thread encoded **straight from the captured surface** — no
        //     host copy, no colour conversion.
        //   - `video_capture_gpu_errors` counts the frames the GPU path
        //     could not hand to the encoder (the codec refused the
        //     surface, or the codec cannot consume surfaces at all).
        //   - `video_capture_gpu_wired` says whether the zero-copy seam
        //     was wired at all — a host that asked for zero-copy and
        //     sees this false knows the *capture* side never offered a
        //     surface.
        //
        // The acceptance criterion of B10 is `video_capture_gpu_frames`
        // moving **while** `video_capture_device_bytes_copied` stays at
        // zero: the picture went from the compositor to the encoder
        // without entering host memory.
        std::uint64_t video_capture_gpu_frames  = 0;
        std::uint64_t video_capture_gpu_errors  = 0;
        bool          video_capture_gpu_wired   = false;

        // ---- Format normalisation (remote-desktop plan C3) --------------
        //
        // The capture path may deliver BGRA / NV12 / I420; the encoder
        // path wants one canonical format.  The engine does the
        // conversion (once, on the platform side) and reports what it
        // did, so a host can see whether the conversion is costing
        // anything.
        //
        // `video_format_conversions` counts the frames that needed a
        // *colour-space* conversion (BGRA → I420, NV12 → I420).  A frame
        // that was already in the canonical format does not count — it
        // was a plain copy, not a conversion.  On the zero-copy path
        // this counter stays at zero, because no conversion happens.
        std::uint64_t video_format_conversions = 0;
        /** The frames that were copied without a colour conversion. */
        std::uint64_t video_format_copies = 0;
        /** The frames that reached the encoder as a native GPU surface
         *  (so no format work happened at all). */
        std::uint64_t video_format_zero_copy = 0;
        /** The canonical format the encoder is fed (e.g. "i420"). */
        std::string video_format_canonical = "unknown";
        /** The format the capture device most recently delivered
         *  (e.g. "bgra").  A host compares it with the canonical format
         *  to see whether a conversion is happening. */
        std::string video_format_source = "unknown";

        // ---- Codec telemetry (remote-desktop plan B15) ------------------
        //
        // The codec is the only party that knows which backend it runs
        // on, whether that backend is a hardware accelerator, and how
        // long the encodes take.  The engine reports those answers
        // verbatim rather than re-deriving them.
        /** The codec backend's id ("nvenc", "openh264", "stub_h264", ...).
         *  "unknown" when the codec does not name its backend. */
        std::string video_codec_backend = "unknown";
        /** True iff the codec runs on a hardware accelerator. */
        bool        video_codec_hardware_accelerated = false;
        /**
         * @brief The backend class the host asked for (plan B2).
         *
         * "auto" / "hardware" / "software" — the value of
         * `EngineConfig::video_codec_backend`.
         *
         * Read this together with `video_codec_backend`: a host that
         * asked for "hardware" and got "openh264_h264" has a problem
         * the engine would otherwise hide, and this field makes the
         * mismatch visible without parsing a log.
         */
        std::string video_codec_backend_preference = "auto";
        /** Frames the codec encoded through the GPU zero-copy path. */
        std::uint64_t video_codec_frames_zero_copy = 0;
        /** Frames the codec encoded through the CPU staging path. */
        std::uint64_t video_codec_frames_staged = 0;
        /** Keyframes (IDR) the codec produced. */
        std::uint64_t video_codec_keyframes = 0;
        /** Bytes the codec copied CPU↔GPU (0 on a pure hardware path). */
        std::uint64_t video_codec_bytes_copied = 0;
        /** The mean encode latency, in microseconds. */
        std::uint64_t video_codec_encode_latency_avg_us = 0;
        /** The largest single encode duration, in microseconds. */
        std::uint64_t video_codec_encode_latency_max_us = 0;
        /** The current outbound video bitrate, in bits per second.
         *  Derived from the encoded byte count over the last second. */
        std::uint32_t video_tx_bitrate_bps = 0;

        // ---- Sink statistics (remote-desktop plan A11 / E8) -------------
        //
        // The sink's own counters.  `video_sink_frames_dropped_present`
        // is the back-pressure number: the presenter had to drop frames
        // because it could not keep up with the incoming cadence.
        std::uint64_t video_sink_frames_rendered        = 0;
        std::uint64_t video_sink_frames_dropped         = 0;
        std::uint64_t video_sink_frames_dropped_present = 0;
        std::uint64_t video_sink_frames_presented        = 0;
        std::uint64_t video_sink_render_errors          = 0;
        std::uint32_t video_sink_present_fps             = 0;

        // ---- The negotiated sink backend (v1-video-render-engine D2) ----
        //
        // "auto" resolves to a platform renderer or degrades to
        // headless; these two fields make the degradation observable
        // (D2-1: "never a silent drop").
        //
        // `video_sink_backend` is the id of the sink that is actually
        // installed ("d3d11" / "metal" / "egl" / "headless" / ...);
        // empty = no sink ("none").  `video_sink_backend_reason` is
        // non-empty only when the host's request was degraded:
        // "no-platform-backend" (no default on this build),
        // "backend-not-registered" (the platform backend is not in the
        // registry), "backend-open-failed" (the backend's open() failed),
        // "no-display" (the backend found no usable display).
        std::string video_sink_backend;
        std::string video_sink_backend_reason;

        // ---- The render clock (remote-desktop plan E5) ---------------------
        //
        // The *video half* of the A/V-sync contract: what the render
        // clock decided about each decoded frame, and the skew it based
        // the decision on.  A rising `frames_dropped_sync` means the
        // picture was arriving ahead of the sound; a rising
        // `frames_delayed` means it was arriving behind.
        VideoSyncStats video_sync{};

        // ---- The per-stream video entries (remote-desktop plan H4) --------
        //
        // One entry per **active** video stream — the default stream
        // included — each with its own bitrate, ladder level, keyframe
        // rate, backend id and frame counts (plan H4's acceptance
        // criterion: "one stats call returns one entry per active
        // stream").
        //
        // The flat `video_*` fields above describe the **default** stream,
        // so the single-stream call sites and their tests keep working
        // unchanged.
        std::vector<VideoStreamStats> video_streams;

        // ---- The per-source inbound entries (plan Track S / S2) ------------
        //
        // One entry per **inbound RTP source** (an SSRC the peer sends
        // on), each with its own packet / byte / frame counts and its
        // own loss figure.
        //
        // The flat `video_frames_received` / `audio_frames_received`
        // counters above describe *every* inbound stream mixed
        // together, which is fine for a single peer stream and useless
        // for simulcast (RFC 5956) or a multi-source session: the host
        // cannot tell which encoding it is actually receiving.  The
        // list is the receive-side counterpart of `video_streams`.
        //
        // The entries are keyed by SSRC.  An entry appears the first
        // time a packet from that source arrives, and it keeps
        // accumulating for the rest of the session — so a host that
        // reads the list after the peer went away still sees the
        // totals that source produced.
        std::vector<InboundRtpStats> inbound_rtp_streams;

        // ---- The per-stream audio entries (v1.2 plan Track S / S4) -------
        //
        // One entry per **active** audio stream, each with its own
        // identity (SSRC, payload type, codec) and its own send / receive
        // counters.  The flat `audio_*` fields above describe the same
        // (single) stream, so the existing call sites and their tests
        // keep working unchanged — the list is **additive**.
        //
        // The audio plane is single-stream today, so the list normally
        // holds exactly one entry ("default").  It is a list rather than
        // a single struct so that the *shape* survives the arrival of a
        // second audio source: the alternative is to redraw the whole
        // surface then, and every caller with it.
        std::vector<AudioStreamStats> audio_streams;

        // ---- The transport plane (v1.2 plan Track S / S5) ------------------
        //
        // The ICE / DTLS / SRTP path the session runs over: the agent's
        // state, the candidate pair it nominated, the round-trip time the
        // feedback path measured, and the SRTP counters that say whether
        // the protection is working.
        //
        // This entry is **additive**: the flat `srtp_drops` field above
        // keeps its meaning and its value, and the new entry carries the
        // same figure in `transport.srtp_drops` so a host that reads only
        // the transport entry has the complete picture.
        //
        // @see TransportStats

        /** The ICE / DTLS / SRTP path the session runs over. */
        TransportStats transport;

        // ---- The per-channel data-channel entries (v1.2 plan Track S / S6)
        //
        // One entry per **data channel the host opened** with
        // `create_data_channel()`, each with its own identity (the
        // engine-assigned id and the label) and its own counters.
        //
        // The list is empty when the host never opened a channel, so a
        // host that does not use the data plane sees no change in its
        // telemetry.  It is a list rather than a single struct so that
        // the *shape* survives the arrival of a second channel — the
        // alternative is to redraw the whole surface then, and every
        // caller with it.
        std::vector<DataChannelStats> data_channels;

        // ---- The per-stage CPU-time instrumentation (plan J1) ------------
        //
        // The plan's exit measurement is written in terms of time, so the
        // engine measures each stage of the pipeline and reports it here.
        // A host (or a benchmark) reads the means to check the frame
        // budget, and the p95s to see the *worst* frames — a session can
        // have a good mean and a terrible p95, and only the p95 tells
        // you the session stutters.
        //
        // All the durations are in **microseconds**.  A stage that never
        // ran reports a sample count of zero and a mean of zero — which
        // is the *correct* reading, not a missing value: on the zero-copy
        // path the conversion stage does not exist, and the budget wants
        // to see that.
        struct NIMRTC_API_STABLE StageTiming {
            /** The number of samples collected for this stage. */
            std::uint64_t samples = 0;
            /** The mean duration, in microseconds. */
            std::uint64_t mean_us = 0;
            /** The 95th percentile of the recent samples, in microseconds. */
            std::uint64_t p95_us = 0;
            /** The largest single sample, in microseconds. */
            std::uint64_t max_us = 0;
            /** The total time spent in this stage, in microseconds. */
            std::uint64_t total_us = 0;

            // ---- The nanosecond view -------------------------------------
            //
            // The microsecond fields above are the budget-facing ones
            // (the plan's section B.6 is written in microseconds).  But a
            // stage that costs less than a microsecond rounds to *zero*
            // microseconds, and "0 us" reads as "this stage is free" when
            // the truth is "this stage is sub-microsecond".  A host that
            // wants to know whether the capture stage costs anything at
            // all reads the nanosecond fields, which do not lose the
            // sub-microsecond stages.
            //
            // Both views are the same measurement at two resolutions;
            // the nanosecond one is exact, the microsecond one is
            // rounded.
            /** The mean duration, in nanoseconds. */
            std::uint64_t mean_ns = 0;
            /** The largest single sample, in nanoseconds. */
            std::uint64_t max_ns = 0;
            /** The total time spent in this stage, in nanoseconds. */
            std::uint64_t total_ns = 0;
        };

        /** The time spent popping the frame from the capture device. */
        StageTiming video_stage_capture{};
        /** The time spent converting the picture (colour / format / scale). */
        StageTiming video_stage_convert{};
        /** The time spent inside the codec's encode call. */
        StageTiming video_stage_encode{};
        /** The time spent packetizing (RTP header, STAP-A / FU-A, SRTP). */
        StageTiming video_stage_packetize{};
        /** The time spent inside the codec's decode call. */
        StageTiming video_stage_decode{};
        /** The time spent in the sink's render call. */
        StageTiming video_stage_render{};

        /**
         * @brief The summed cost of the outbound path, in microseconds.
         *
         * This is the number §B.6's budget is written against: the
         * capture → convert → encode → packetize chain.  It is the sum
         * of the four stage means above, so a host can compare it with
         * the budget directly:
         *
         * ```
         * const auto s = engine.stats();
         * const auto frame_cost_us =
         *     s.video_stage_capture.mean_us + s.video_stage_convert.mean_us +
         *     s.video_stage_encode.mean_us  + s.video_stage_packetize.mean_us;
         * ```
         *
         * The p95 variant (`video_stage_total_p95_us`) sums the p95s
         * instead — an upper bound on the *typical* worst frame, which is
         * the number to compare with the frame interval (33 333 µs at
         * 30 fps).
         */
        std::uint64_t video_stage_total_us = 0;
        /** The summed p95 of the four outbound stages, in microseconds. */
        std::uint64_t video_stage_total_p95_us = 0;

        /**
         * @brief The quality-of-experience metrics (plan J3 / J6).
         *
         * The freeze count, the end-to-end latency percentiles, the
         * viewer's frame rate, the sharpness proxy and the
         * input-to-photon latency.
         *
         * The metrics are measured whenever a QoE collector is
         * resolved -- which, by default, is the built-in `"rd-qoe"` (see
         * `EngineConfig::qoe_collector_name`).  A host that turns the
         * metrics off says so with `EngineConfig::qoe_collector_enabled`
         * (or with an empty name).  Without a collector this
         * snapshot carries the **frame counters** -- the presented and
         * dropped frame counts, which the engine keeps anyway -- and
         * zeroes for the metrics, which is the honest answer to "what was
         * the latency percentile?" when it was not measured.
         */
        plugins::QoeSnapshot qoe{};

        /**
         * @brief The remote-desktop pipeline breakdown (v1.2 plan **S7**).
         *
         * The QoE block above answers "how did the session *feel*"; this
         * block answers "**where did the time go**".  It is a
         * remote-desktop-shaped view of the per-stage instrumentation
         * (`video_stage_*`): the capture / encode / decode means in
         * milliseconds, the frame rates they imply, and the count of
         * frames that were captured but never encoded (the gap between
         * two stages is a frame that was dropped in between).
         *
         * The shape follows the pipeline: `capture`, `encode` and
         * `decode`, each with its own rate, cost and count — so a host
         * compares the halves ("the capture ran at 30 fps and the
         * encoder only at 24") instead of guessing which prefix carries
         * which half.
         *
         * Every value here is **derived** from a measurement that
         * already exists — nothing is timed a second time.  The
         * definitions are in `RemoteDesktopStats` above.
         */
        RemoteDesktopStats remote_desktop{};

        /**
         * @brief Command -> display latency (v1.5, `p3-cmd-frame-api`).
         *
         * Filled by the command entry (`send_control_command()`) and the
         * display path (`note_displayed_frame()`).  A host that never uses
         * the command entry sees zeroes -- the measurement costs nothing
         * when it is not driven.
         *
         * @see CommandFrameSkewStats
         */
        CommandFrameSkewStats command_frame_skew{};

        // ---- ICE recovery (v1.4 N3, ADR-031) -----------------------------
        //
        // These three fields answer "what is the reconnection policy
        // doing right now" **from the stats alone** — a session that
        // never recovers says why without the host having to subscribe
        // to a callback (ADR-031 §3.2).
        //
        // They live on the **flat `Stats`**, not on the nested
        // `Stats::transport`: the reconnection policy is a *policy* fact,
        // not a transport-plane measurement, and the spec (§6(b)) names
        // them `Stats::ice_recovery_state` / `Stats::ice_recovery_restarts`
        // / `Stats::ice_recovery_terminal_reason`.

        /** The reconnection-policy state (v1.4 N3): "idle" / "grace" /
         *  "backoff" / "terminal" / "disabled".
         *
         *  "disabled" means `ice_recovery_policy` is not "auto" — the
         *  engine is not managing reconnection.  "terminal" means the
         *  budget is spent and no more automatic restarts happen. */
        std::string ice_recovery_state;

        /** Restarts spent in the current sliding window (v1.4 N3). */
        std::uint32_t ice_recovery_restarts = 0;

        /** Terminal reason (v1.4 N3) — empty when not terminal:
         *  "budget-exhausted" / "restart-failed" / "manual-blocked". */
        std::string ice_recovery_terminal_reason;

        // ---- TURN credentials (v1.4 N7, ADR-032) ---------------------------
        //
        // Lives on the flat `Stats` next to the reconnection-policy fields
        // for the same reason they do: it answers "what is the credentials
        // seam doing right now" **from the stats alone**.  The value is ""
        // when no provider is configured — the host uses the static
        // `add_turn_server()` path and there is nothing to report.

        /** The turn-credentials state (v1.4 N7): "" / "idle" / "ok" /
         *  "unavailable" / "rejected".
         *
         *  "" — no provider configured (the static `add_turn_server()`
         *  path is in use).
         *
         *  "idle" — a provider is configured but no credentials were
         *  pulled yet.
         *
         *  "ok" / "unavailable" — the last pull produced / failed to
         *  produce a credential set (a failed pull never configures TURN;
         *  the session keeps going direct).
         *
         *  "rejected" — the transport reported a 401/403 on the applied
         *  credentials.  Sticky for the engine's lifetime. */
        std::string turn_credentials_state;

        // ---- Last path change (v1.4 N8) -----------------------------------
        //
        // Lives on the flat `Stats` next to the reconnection-policy fields
        // for the same reason they do: it answers "did the path change
        // since I last looked" **from the stats alone**, without the host
        // having subscribed to a callback.  Like `ice_recovery_*` and
        // `turn_credentials_state`, it is a *policy* fact (a path change
        // happened once), not a transport-plane measurement.

        /** Reason of the last path change (v1.4 N8).  Empty = no path
         *  change has happened yet.  Same closed vocabulary as
         *  `IceRecoveryReport::reason`: "local-address-changed" /
         *  "peer-restart" / "relay-fallback" / "manual" / "ice-failed". */
        std::string last_path_change_reason;

        /** The pair the session is on after the last path change (v1.4 N8).
         *  Empty = no path change yet, or the new pair was not selected at
         *  the time. */
        std::optional<IceCandidatePairInfo> last_path_change_new_pair;
    };
    /** Out-of-line: depends on concrete SRTP/DTLS state stored in Impl.
     *
     *  UNSTABLE: the Stats struct fields may change before v1.0.0. */
    NIMRTC_API_UNSTABLE Stats stats() const noexcept;

    /** The session's TURN/TLS peer-verification fact (v1-turn-tls-trust,
     *  ADR-037).
     *
     *  Makes "did this call verify the relay's identity" a queryable
     *  fact rather than something only readable in the source.  Values:
     *
     *    - `""` — no TURN/TLS credential set is in effect (the applied
     *      credentials' transport is not `Tls`, or none were applied).
     *    - `"verified"` — `turn_tls_verify_peer == true` and the trust
     *      anchor is loadable (a `turn_tls_ca_file` passed the engine's
     *      anchor check, or none was set).  The engine **will** verify
     *      the relay's certificate; a certificate that fails is
     *      rejected.
     *    - `"unverified"` — `turn_tls_verify_peer == false`: the host
     *      explicitly chose not to verify the relay's certificate.
     *    - `"failed"` — `turn_tls_verify_peer == true` but the
     *      `turn_tls_ca_file` is missing or not a valid PEM trust
     *      anchor: verification is configured but cannot pass, and the
     *      engine fired `on_error_` naming the file when the credentials
     *      were applied.
     *
     *  The fact reflects the trust policy of the credentials most
     *  recently applied through the credentials-provider seam — it does
     *  not observe the wire itself.  Empty when the host configured a
     *  static `add_turn_server()` list (that path carries no trust
     *  policy). */
    NIMRTC_API_STABLE std::string turn_tls_peer_verification() const noexcept;

    /**
     * @brief A named, timestamped reading of the session's statistics.
     *
     * This is the **registry** view of the same numbers `stats()`
     * returns (plan Track S / S1, design plan DS-1).  Where `stats()`
     * is a flat struct of named fields, the snapshot is a list of
     * entries, each with:
     *
     *   * a **name** (the same name as the flat field);
     *   * a **group** ("" for the engine-global scope; a future
     *     per-object surface uses a group such as "inbound-rtp");
     *   * a **value**;
     *   * a **semantics** — `kCumulative` for a counter that only
     *     grows, `kGauge` for an instantaneous value (a bitrate, a
     *     jitter, a queue depth).
     *
     * The semantics are the point: they tell a host whether the
     * difference between two readings is meaningful.  Subtracting two
     * `kGauge` readings produces a number that looks like a rate and
     * is not one.
     *
     * The snapshot also carries the reading's **timestamp**
     * (`time_us()`, the engine's monotonic clock — the `tick()`
     * timebase) and its **sequence number** (`seq()`, +1 per
     * reading).  The sequence number orders two readings even when
     * their timestamps are identical, which is what makes "the
     * interval between these two readings" well-defined.
     *
     * The snapshot owns its data: it stays valid after the engine is
     * destroyed, so a host may keep it as a baseline.
     *
     * @see stats_delta_since() — the interval between two readings.
     */
    NIMRTC_API_UNSTABLE core::StatSnapshot stats_snapshot() const noexcept;

    /**
     * @brief The increment over the interval since @p previous.
     *
     * The "interval semantics" the statistics surface needs: a host
     * keeps the previous reading and asks for the increment, instead
     * of keeping its own copy of every counter.
     *
     * For a `kCumulative` entry the delta is `to - from` — exactly
     * what happened between the two readings.  For a `kGauge` entry
     * there is no increment; `StatsDelta::gauge_value()` returns the
     * value at the end of the interval instead, and
     * `StatsDelta::counter_delta()` refuses to answer.
     *
     * The delta also carries the interval's **duration**
     * (`duration_us()`), so a host can turn an increment into a rate
     * without keeping its own clock:
     *
     * @code
     * const auto prev = engine.stats_snapshot();
     * // ... a second passes ...
     * const auto d = engine.stats_delta_since(prev);
     * std::int64_t frames = 0;
     * if (d.counter_delta("", "video_frames_sent", frames) && d.duration_us() > 0) {
     *     const double fps = static_cast<double>(frames) * 1e6 /
     *                         static_cast<double>(d.duration_us());
     * }
     * @endcode
     *
     * @param previous  The earlier reading.  A default-constructed
     *                  snapshot means "no baseline": the returned
     *                  delta is then invalid (`valid()` is false).
     */
    NIMRTC_API_UNSTABLE core::StatsDelta stats_delta_since(
        const core::StatSnapshot& previous) const noexcept;

    /** The negotiated remote audio format, once the remote SDP has been
     *  processed.
     *
     *  Returns false when no audio track is negotiated yet (or when the
     *  peer's audio m-line was rejected), in which case `out` is left
     *  untouched (spec E-4). */
    NIMRTC_API_STABLE bool remote_audio_format(AudioFormat* out) const noexcept;

private:
    // ---- Engine state ----
    // Plugin instances live as std::unique_ptr<plugins::I*Interface> in the
    // header because their headers (under nimrtc/plugins/) ARE plugin-seam
    // headers — no concrete module dependency is leaked here.
    //
    // All concrete-module state (JitterBuffer, Audio3A fallback, DTLS, SRTP,
    // Opus, parsed SDP) lives inside the opaque `Impl` defined in engine.cpp.
    // That keeps `nimrtc/engine/engine.hpp` free of concrete module headers
    // (Layout Invariant 4).

    struct Impl;
    Impl* impl_ = nullptr;   // pimpl — see src/engine.cpp

    EngineConfig                                config_;

    // ---- Plugin instances (created via PluginRegistry in open()) ----
    //
    // `ice_t_` is a NON-OWNING handle to the ICE-aware transport plugin
    // living inside the media `ITransportStack` (Slice 7.6 PR3 / v0.12.0
    // refactor). The actual ownership moved into `Impl::session`
    // (a `TransportSession` with `media_stack` and `control_stack`),
    // which is constructed by `make_transport_instance()` in
    // `init_modules_once()` and torn down in `~NimRTCEngine()`.
    //
    // Why a raw pointer (not unique_ptr)?
    //   - The session owns the ITransportStack; the stack owns ICE /
    //     DTLS / RTP / SCTP. Two unique_ptrs (one on `ice_t_`, one
    //     inside the stack) would double-free on destruction.
    //   - The session is destroyed in `delete impl_` (which runs in
    //     `~NimRTCEngine` BEFORE the engine's own members are
    //     destroyed). After that point, `ice_t_` becomes dangling but
    //     no code dereferences it (close() is the last user and
    //     runs before `delete impl_`).
    //   - Storing the raw pointer is therefore safe AND keeps the
    //     call sites (`ice_t_->send(bv, {})`, `ice_t_->recv()`,
    //     `ice_t_->local_ufrag()`) unchanged.
    //
    // For pre-v0.12.0 readers: the previous `unique_ptr<IICETransport>`
    // was the engine's pre-PR3 storage. The refactor moves ownership
    // into the session but preserves the call-site contract.
    plugins::IICETransport*                     ice_t_ = nullptr;
    std::unique_ptr<plugins::IAudio3A>          audio3a_plugin_;
    std::unique_ptr<plugins::ICodec>            codec_plugin_;

    // ---- The TURN configuration this session asked for ----
    //
    // The engine's own record of the TURN transport it configured, kept
    // so `TransportStats::turn_transport_used` can report it.  The
    // engine, not the seam, is the authority here: the engine knows
    // what it asked for, and "the transport was not the one you asked
    // for" (the silent downgrade N4 is about) is a fact about the
    // engine's configuration.
    //
    // `turn_configured_` is false until the first `add_turn_server()`
    // call.  The *transport* is remembered rather than a boolean, so
    // that whether the seam can speak it can be asked at the moment the
    // stats are read — "can this build speak TURN over TLS" is a
    // property of the build, not a snapshot of one moment.
    bool                    turn_configured_ = false;
    plugins::TurnTransport  turn_transport_ = plugins::TurnTransport::Udp;
    std::string             turn_transport_name_;

    // ---- Audio receive pipeline (v1.2.0, audio pipeline WP-7) ----
    //
    // The engine drives the receive side of the audio path through this
    // one seam (spec B-11 / B-16): the concrete pipeline lives in
    // `src/modules/audio_rx/` and is reached through the registry's
    // audio-receiver slot, so the engine includes no concrete module
    // header (constraint L4).
    //
    // `nullptr` means "no audio receive pipeline" — either the host
    // disabled the audio track (`audio_receiver_name == ""`) or the
    // plugin could not be resolved (a hard error that was already
    // reported through `on_error_`).
    std::unique_ptr<plugins::IAudioReceiver>     audio_receiver_;

    // ---- Audio device layer (v1.4, remote-desktop plan D1) ----------------
    //
    // The engine drives the audio *device* half through the
    // `plugins::IAudioSource` / `plugins::IAudioSink` seams: it resolves
    // the factories through the registry's audio-source / audio-sink
    // slots and pumps / sinks the device's PCM on its tick thread, so a
    // host that configures `audio_source_name` / `audio_sink_name` never
    // has to feed or drain PCM by hand.
    //
    // `nullptr` means "no device": either the host did not ask for one
    // (empty name), opted out (`"none"`), or an "auto" backend degraded
    // at open time.

    // ---- Video plugins (resolved from core::PluginRegistry) ----
    std::unique_ptr<plugins::IVideoSource>      video_source_;
    std::unique_ptr<plugins::IVideoSink>        video_sink_;
    std::unique_ptr<plugins::IVideoReceiver>    video_receiver_;
    std::unique_ptr<plugins::IVideoSender>      video_sender_;

    // v1-video-render-engine D2: the sink backend that was actually
    // negotiated, and the degradation reason.  They live here (not in a
    // video-state collaborator) because they are plain strings the
    // engine's public `Stats` mirrors — see the Stats fields of the same
    // names.
    std::string video_sink_backend_;
    std::string video_sink_backend_reason_;

    // v1-video-render-engine D2: the "auto" ladder.  `resolve_auto_sink()`
    // resolves "auto" to the platform renderer through the private render
    // policy; `degrade_sink()` installs the fallback and records why.
    // Both are member helpers because they touch the sink slot, the
    // config, the error callback and the negotiated-backend strings.
    void resolve_auto_sink() noexcept;
    void degrade_sink(std::string_view fallback_id,
                      std::string_view reason) noexcept;
    // Remote-desktop plan A1 / A10: the capture-*device* plugin.  Present
    // only when `EngineConfig::video_capture_name` names a registered
    // factory; null otherwise (the normal case — the host feeds frames
    // itself).
    //
    // The device is a *device*, not a frame source: it enumerates,
    // negotiates a format and fills a bounded queue.  The engine pumps
    // that queue on its tick thread (see `pump_video_capture()`), so
    // the host never has to pull frames by hand.
    //
    // The engine speaks only the `plugins::IVideoCapture` seam here,
    // so it includes no concrete capture-module header (Layout
    // Invariant 4).
    std::unique_ptr<plugins::IVideoCapture>     video_capture_;
    // Remote-desktop plan D1: the video rate controller.  Present only
    // when `EngineConfig::video_bitrate_controller_name` names a
    // registered factory; null otherwise (the normal case — the encoder
    // keeps the bitrate it was configured with).
    std::unique_ptr<plugins::IVideoBitrateController> video_bitrate_controller_;

    // ---- BWE / Scheduler plugins (ADR-001: resolved via PluginRegistry) ----
    // Created in init_bwe_scheduler() (called from pre_open/open).
    // Injected into ice_t_ via set_bwe() / set_scheduler().
    std::unique_ptr<plugins::IBwe>        bwe_;
    std::unique_ptr<plugins::IScheduler>  scheduler_;

    // ---- Net feedback collector (v1.2.0 M1, F2) -------------------------
    //
    // Created in init_bwe_scheduler() (called from pre_open/open) from
    // the registry's net-feedback slot.  It owns the aggregation of the
    // receiver-side network signals; the engine owns the routing and
    // the hand-off to the estimator.
    std::unique_ptr<plugins::INetFeedback> net_feedback_;

    // ---- XR report consumer (v1.2.0, session plan X1) ------------------
    //
    // Created in init_bwe_scheduler() (called from pre_open/open) from
    // the registry's XR slot.  It owns the decoding of the peer's
    // RFC 3611 extended reports; the engine owns the routing of the
    // inbound RTCP XR sub-packets into it.
    std::unique_ptr<plugins::IXrReport> xr_report_;

    // ---- Adaptive audio bitrate (BWE-linked) ---------------------------
    //
    // The engine lowers the audio encoder's bitrate when the bandwidth
    // estimate collapses, and raises it back towards the configured
    // ceiling once the link recovers.  These three fields carry the
    // state of that controller:
    //
    //   - `audio_bitrate_current_bps_` — the bitrate the encoder runs
    //     at right now (the value handed to the codec plugin).
    //   - `audio_bitrate_ceiling_bps_` — the configured ceiling; the
    //     adaptation never goes above it.
    //   - `audio_bitrate_last_step_` — when the last adaptation step
    //     ran, so the controller rate-limits itself.
    int audio_bitrate_current_bps_ = 0;
    int audio_bitrate_ceiling_bps_ = 0;
    std::chrono::steady_clock::time_point audio_bitrate_last_step_{};

    // ---- Video codec plugins (ADR-001: resolved via PluginRegistry) ----
    //
    // The codec seam is **split** (remote-desktop plan B1): the engine
    // holds an *encoder* and a *decoder*, not one combined object.  The
    // shape matches the hardware reality — NVENC and NVDEC are
    // different devices — and it lets an asymmetric deployment (a
    // camera gateway that never decodes, a viewer that never encodes)
    // instantiate only the half it needs.
    //
    // `IVideoCodec` remains as the deprecated combined shim (ADR-015
    // Decision 3), but the engine itself does not use it for any work:
    // the two halves are resolved from the *split* registry slots
    // (`IVideoEncoderFactory` / `IVideoDecoderFactory`).
    //
    // The halves are held by `shared_ptr` rather than `unique_ptr` for
    // one reason: the **combined fallback**.  A host that registered
    // only the deprecated combined factory (which the seam still
    // promises to support) has no split slot to resolve, so the engine
    // creates *one* combined instance and presents it as both halves.
    // `IVideoCodec` derives from both `IVideoEncoder` and
    // `IVideoDecoder`, so the two `shared_ptr`s can share one control
    // block over one instance — the instance is destroyed exactly once,
    // and the split semantics (two independent handles) are preserved.
    std::shared_ptr<plugins::IVideoEncoder> video_encoder_;
    std::shared_ptr<plugins::IVideoDecoder> video_decoder_;

    // The borrowed combined view handed to `video_codec()`.  It is a
    // *view*, not an owner: the two halves above own the state, and the
    // view only forwards.  It exists purely so the deprecated
    // `video_codec()` accessor keeps working for a host that still
    // speaks the combined vocabulary.
    std::unique_ptr<plugins::VideoCodecView> video_codec_view_;

    // ---- Public callbacks (no concrete deps) ----
    AudioFrameCallback  on_audio_frame_;
    AudioFrameInfoCallback on_audio_frame_info_;
    VideoFrameCallback  on_video_frame_;
    EngineErrorCallback on_error_;
    EngineStateCallback on_state_change_;

    /** Fired on a call-state migration (v1.4 D7).  Set by
     *  `set_on_call_state()`; called on the tick thread by the engine's
     *  call-state poll and the N3 / DTLS / media / close trigger points. */
    EngineCallStateCallback on_call_state_;

    /** Fired when the peer restarts ICE (RFC 8445 §9.1.1.1).
     *  Installed on the ICE transport when the transport is created; the
     *  transport calls it when the peer's description carries new ICE
     *  credentials.  The host has to answer with the new credentials. */
    plugins::OnIceRestart on_ice_restart_;

    /** Fired after a *local* ICE restart (v1.4 N3, ADR-031).  Set by
     *  `set_on_ice_recovery()`; called on the tick thread by the
     *  ICE-recovery poll and by `restart_ice()`. */
    EngineIceRecoveryCallback on_ice_recovery_;

    /** Fired when the *peer* restarts ICE (v1.4 N8).  Set by
     *  `set_on_peer_restart()`; invoked alongside `on_ice_restart_` from
     *  the transport's peer-restart callback, with the path context. */
    EnginePeerRestartCallback on_peer_restart_;

    // ---- DTMF (v1.2.0, session capability plan D1 / D2) ----------------
    //
    // The RFC 4733 codec is resolved from the registry's DTMF slot when
    // `config_.dtmf_enabled` is true; it is null when DTMF is off, when
    // the module is not built, or when the resolution failed.
    std::unique_ptr<plugins::IDtmfCodec> dtmf_codec_;

    /** The callback that receives decoded DTMF events. */
    DtmfEventCallback on_dtmf_;

    /** The telephone-event payload type the *peer* negotiated (RFC 4733
     *  §2.3.2).  Zero when the peer did not negotiate one -- which is
     *  the case when DTMF is off, and the case in which a
     *  telephone-event payload must still count as an unknown audio
     *  payload type (decision D4). */
    std::uint8_t negotiated_dtmf_pt_ = 0;

    /** The negotiated `a=fmtp:` event-code list of the telephone-event
     *  payload type (RFC 4733 §2.3.2) — the codes both ends support.
     *  Empty when no telephone-event payload type was negotiated. */
    std::string negotiated_dtmf_fmtp_;

    // ---- DataChannel callbacks ---------------------------------------------
    //
    // Stored on the engine so create_data_channel() can install them on
    // every new channel.  Empty std::function is fine — IDataChannel
    // treats an unset callback as a no-op (the plugin interface
    // explicitly allows `cb = nullptr` because it's a `std::function`).
    plugins::DataMessageCallback    on_data_message_;
    plugins::DataChannelStateCallback on_data_state_;
    // The identity-carrying data-message callback (v1.2.0, WP-C1).
    plugins::DataChannelMessageCallback on_data_message_ex_;
    // The next channel id the engine hands out (WP-C1): monotonically
    // increasing per engine, starting at 1.
    std::uint32_t next_data_channel_id_ = 1;

    // ---- The remote-desktop control channel (plan G1 / G2 / G6) -----------
    //
    // The channel lives in `Impl` (it is engine state, not public
    // surface), but the *callback* the host installs is a public
    // surface, so it is stored here.
    std::function<void(std::span<const std::uint8_t>)> on_control_message_;

    /** The dead-man callback (plan G6).  Public surface, stored here. */
    DeadmanCallback on_deadman_;

    // ---- The input echo (remote-desktop plan E6) -------------------------
    //
    // The *decision* lives in `detail::InputEchoController` (engine
    // state); the *callback* is a public surface, so it is stored here.
    //
    // The engine does not encode the echoed event: the event vocabulary
    // belongs to the `rd_input` module, and the engine may not include
    // a concrete module header (Layout Invariant 4 / ADR-025).  So the
    // callback receives a plain `InputEchoEvent`.
    InputEchoCallback on_input_echo_;

    // ---- DataChannel factory dispatch (v0.14.0-rc.1, DC-1 v1.0.0 headline) -
    //
    // Resolved at `init_modules_once()` time by dispatching on
    // `config_.datachannel_backend` ("web_transport" / "" + legacy
    // `datachannel_name` fallback; the "sctp" family was retired in
    // v1.2.0 and is rejected); the result is the factory id the engine
    // hands to `core::PluginRegistry::get_datachannel(id)` in
    // `create_data_channel()`.  When empty, DataChannel is disabled
    // (mirrors `cfg.datachannel_backend.empty() && cfg.datachannel_name.empty()`).
    //
    // Lives on the engine (not in `Impl`) because `create_data_channel()` is
    // a public API method that needs to read it directly, and `Impl` is a
    // pimpl hidden behind `engine.cpp`.
    std::string                        resolved_dc_factory_id_;

    enum class State { kConstructed, kOpen, kClosed };

    // The engine's lifecycle state.
    //
    // It is **atomic** because `is_open()` is documented as usable from any
    // thread: the media plane's guards (`send_audio()`, `send_video()`,
    // `start_video()`, `create_data_channel()`) all read it, and a host
    // that runs those on a worker thread while the main thread closes the
    // engine must not read a torn / stale value.  The plain `State` this
    // replaced was a data race on every such read.
    //
    // The rest of the engine is **not** thread-safe -- only this flag and
    // the statistics counters are.  See the class-level note on
    // `NimRTCEngine`'s thread model.
    std::atomic<State> state_{State::kConstructed};

    // The count of inbound packets dropped because their RED framing was
    // corrupt (v1.4 R1 — redundancy slice).  Plain engine state: it lives
    // here (not in Impl) because `redundancy_drops()` is a public accessor
    // read from the engine thread.
    std::uint64_t redundancy_drops_ = 0;

    // The engine's FEC state (v1.4 R2 — FEC slice): the sender's budget
    // and the receiver's group buffer, allocated when the engine opens
    // (`init_bwe_scheduler`) and freed when it shuts down.  It lives here
    // (not in Impl) because the FEC accessors read it from the engine
    // thread, and the definition lives in `engine_fec_state.hpp` so this
    // header stays free of the fec module's headers (Layout Invariant 4).
    detail::FecState* fec_ = nullptr;

    // Out-of-line helpers whose definitions live in engine.cpp and pull in
    // the concrete module headers.  Public API keeps the header free of
    // those headers (Layout Invariant 4).
    void on_transport_recv(const plugins::BufferView& pkt) noexcept;
    /** The RTCP-demux → RTP-parse → dispatch tail shared by
     *  `on_transport_recv()` and the `feed_media_inbound()` test seam.
     *  `tried_srtp` only controls the "probably STUN" debug line. */
    void dispatch_media_inbound(plugins::BufferView view, bool tried_srtp) noexcept;
    /** The inbound RED demux (v1.4 R1 — redundancy slice): when
     *  redundancy is enabled and the packet carries the RED payload type,
     *  unwrap it through `plugins::IRedundancyCodec` and forward the
     *  restored primary block into the media path; a corrupt packet is
     *  dropped whole.  Otherwise this is exactly `handle_rtp()`. */
    void route_inbound_rtp(const rtp::PacketView& pv) noexcept;
    void handle_rtp(const rtp::PacketView& pv) noexcept;
    /** The FEC-aware scheduler drain (v1.4 R2 — FEC slice): when FEC is
     *  active and SRTP is off, the engine drains the scheduler itself —
     *  observing the outbound video packets it protects and sending the
     *  budget-allowed repair packets — instead of the plain manager
     *  drain (which has no observation hook).  The Q5 gate and the send
     *  replicate the manager's `drain_scheduler`. */
    void drain_scheduler_fec() noexcept;
    /** Stamp the repair RTP header (12 octets, by hand — the packet
     *  builder is a concentrated symbol) and send the repair packet.
     *  Takes the fields, not the seam value type, so the public header
     *  stays free of the redundancy seam's header (Layout Invariant 4).
     *
     *  @param fec_seq  The repair's RTP sequence number.  It belongs to
     *      the **media** stream's number space: the repair travels on
     *      the media SSRC, so it shares the media stream's SRTP session
     *      and therefore its packet-index space (RFC 3711 §3.1).  A
     *      number of its own would collide with the media packets' and
     *      be dropped by the peer as a replay. */
    void send_fec_repair(std::uint32_t ssrc, std::uint32_t timestamp,
                         std::uint16_t fec_seq,
                         core::ByteSpan payload) noexcept;
    /** Whether `connectivity_profile` is one of `fec_enabled_profiles`
     *  (v1.4 R2 — profile gating). */
    bool fec_profile_enabled() const noexcept;
    /** The audio receive pipeline hands a decoded frame over (v1.2.0,
     *  audio pipeline WP-7).  The engine applies 3A render to it and
     *  forwards it to the legacy PCM tap. */
    void on_audio_frame_decoded(const plugins::AudioOutputFrame& frame) noexcept;
    /** The peer's capture instant of an inbound audio frame, in Unix
     *  microseconds (v1.2.0, audio pipeline WP-9, spec B-17).
     *
     *  Returns 0 when the cross-end timeline seam has not reconstructed
     *  the instant yet — no usable Sender Report / abs-send-time for
     *  this SSRC.  The value is **never** faked from the local playout
     *  clock: that would silently mix two different clocks (spec O-9).
     *
     *  @param ssrc          The inbound audio source.
     *  @param rtp_timestamp The RTP timestamp of the frame. */
    std::int64_t audio_capture_time_us(std::uint32_t ssrc,
                                       std::uint32_t rtp_timestamp) const noexcept;
    /** The peer's capture instant of an inbound **video** frame, in Unix
     *  microseconds (remote-desktop plan E5).
     *
     *  The video half of the A/V comparison: the same ADR-017
     *  reconstruction the audio half uses, applied to the peer's video
     *  source.  Returns 0 when the instant is not reconstructible (no
     *  Sender Report for this SSRC, or the timeline seam is off) — the
     *  value is never faked (spec O-9).
     *
     *  @param ssrc          The inbound video source.
     *  @param rtp_timestamp The RTP timestamp of the frame. */
    std::int64_t video_capture_time_us(std::uint32_t ssrc,
                                       std::uint32_t rtp_timestamp) const noexcept;
    /** An inbound audio RTP packet arrived (v1.2.0, audio pipeline WP-8,
     *  spec B-12).
     *
     *  The RTCP receiver report needs the *sequence* bookkeeping — the
     *  extended highest sequence number and the cumulative packet loss
     *  (RFC 3550 §6.4.2) — and the receiver plugin does not track the
     *  sequence numbers, only the packet count.
     *
     *  @param arrival_us  The arrival instant on the engine's monotonic
     *                     clock; it feeds the interarrival-jitter
     *                     estimate (RFC 3550 §6.4.1). */
    void note_inbound_audio_packet(std::uint32_t ssrc,
                                   std::uint16_t seq,
                                   std::uint32_t rtp_timestamp,
                                   std::int64_t arrival_us) noexcept;
    /** An inbound RTP packet arrived, on any source (plan Track S / S2).
     *
     *  Counts the packet against the SSRC it arrived on, so the
     *  per-source inbound entries (`Stats::inbound_rtp_streams`) can
     *  tell one source from another — a peer that sends simulcast
     *  (RFC 5956) puts several encodings on several SSRCs, and the flat
     *  counters mix them together.
     *
     *  @param ssrc          The source the packet arrived on.
     *  @param payload_type  The payload type it carried.
     *  @param packet_bytes  The packet's total size on the wire (the
     *                       RTP header included).
     *  @param kind          What the source carries ("video" / "audio"). */
    void note_inbound_packet(std::uint32_t ssrc,
                              std::uint8_t payload_type,
                              std::size_t packet_bytes,
                              std::string_view kind) noexcept;
    /** Send the RTCP receiver report for the inbound audio stream
     *  (v1.2.0, audio pipeline WP-8, spec B-12).
     *
     *  Driven from `tick()`: a report goes out at least once per second
     *  while audio is inbound (RFC 3550 §6.4.2 recommends 5–10 s, but
     *  WebRTC sends far more often because the browser's `inbound-rtp`
     *  statistics depend on it). */
    void maybe_send_receiver_report() noexcept;
    /** Hand the decoded frame to the detailed callback (v1.2.0, audio
     *  pipeline WP-10, spec E-2).
     *
     *  Called by `on_audio_frame_decoded()` *after* the legacy PCM tap
     *  has fired, so a host that installed both callbacks sees the
     *  legacy one first. */
    void deliver_audio_frame_info(const plugins::AudioOutputFrame& frame) noexcept;
    void handle_rtcp(plugins::BufferView view) noexcept;
    /** Merge a receiver feedback report into the pending one.  The
     *  reports are put on the wire by `flush_video_feedback()` from
     *  `tick()` — the receiver raises them from inside the ICE receive
     *  path, and sending from there would re-enter the transport.
     *
     *  v1.3 Q4: the merge is *bounded* — the NACK list is capped, the
     *  key-frame request passes a global rate limit, and the pending
     *  report ages out.  The bound lives in the engine-private
     *  `detail::FeedbackGuard` collaborator, which this method is the
     *  only door into for the **loss** door (the jitter buffer could
     *  not assemble a frame). */
    void queue_video_feedback(const plugins::VideoFeedbackReport& report) noexcept;
    /** The same, for the **decode-failure** door.
     *
     *  The two doors mean different things and are counted separately:
     *  the loss door says "the network dropped a picture", the
     *  decode-failure door says "the decoder cannot decode what it is
     *  being sent".  The two call for completely different fixes, and
     *  before v1.3 Q4 they vanished into the same merged report. */
    void queue_video_feedback_from_decode_failure(
        const plugins::VideoFeedbackReport& report) noexcept;
    /** The shared body of the two doors above.
     *
     *  Private: the *source* is an engine-private type, so it cannot
     *  appear in the public header's signature. */
    void queue_video_feedback_impl(
        const plugins::VideoFeedbackReport& report,
        detail::FeedbackSource source) noexcept;
    /** Ask the peer for a new key frame because the decoder refused a
     *  picture.
     *
     *  A frame the decoder refuses means the picture's reference never
     *  arrived, or the decoder never saw the codec's parameter sets
     *  (SPS / PPS) and has no decoder context at all.  The jitter
     *  buffer cannot see this — the access unit assembled perfectly as
     *  far as the RTP layer is concerned — so the request is raised
     *  here, on the decode path.
     *
     *  The request is throttled (the failure repeats on every
     *  subsequent P-frame, so an unthrottled request would be a PLI
     *  storm) and goes out through the same door the jitter buffer's
     *  own loss report uses. */
    void request_keyframe_on_decode_failure() noexcept;
    /** Deliver the peer's key-frame request to the video rate
     *  controller(s) (v1.2 plan Track E / E6).
     *
     *  A PLI (RFC 4585 §6.3.1) or a FIR (RFC 5104 §4.3.1) means the peer
     *  cannot decode what we are sending.  The engine answers it by
     *  forcing an IDR; the *rate controller* answers it by stepping the
     *  resolution ladder down (video plan B7) — a smaller picture is
     *  cheaper to send and cheaper to decode.
     *
     *  This is the controller's third input, and the only one that
     *  arrives on the RTCP path rather than on the tick. */
    void notify_video_keyframe_requested() noexcept;
    /** Install the RTCP plane's outbound sink, its SRTCP protector, its
     *  clock and its downstream consumers (v1.4 plan A3).
     *
     *  The plane (`detail::RtcpProcessor`) reaches the world through
     *  narrow seams — it does not know about ICE, SRTP or the plugin
     *  registry.  This method is where the engine hands it those seams.
     *
     *  It is called after the plugins are resolved, so a missing
     *  net-feedback collector or XR consumer is simply an absent
     *  consumer rather than a fatal error. */
    void install_rtcp_plane() noexcept;
    /** Encode the pending receiver feedback as RTCP and put it on the wire
     *  (v1.1 Q3).  The bytes are produced by the receiver plugin — the
     *  engine only protects them (SRTCP) and sends them. */
    void flush_video_feedback() noexcept;
    void observe_timeline(const rtp::PacketView& pv) noexcept;
    /** Observe the RTP Stream Identifier element (RFC 8852 §3.3) on an
     *  inbound packet and record the SSRC → rid mapping.
     *
     *  RFC 8853 §5.5: the simulcast layers are related on the RTP level
     *  *only* through this element — the `a=rid` / `a=simulcast` lines
     *  name the layers, but the packet says which layer it belongs to.
     *
     *  The extension id is the one the peer advertised (RFC 5285 §6
     *  negotiates it per direction); 0 means it was never negotiated.
     *
     *  The observation is bounded: an SSRC whose rid is already known
     *  never walks the extension block again. */
    void observe_rtp_stream_id(const rtp::PacketView& pv) noexcept;
    void maybe_send_sender_report() noexcept;
    // ---- RTCP XR / TMMBR (v1.2.0, session capability plan X2–X5) ------
    //
    // The declarations use *primitive* types only (no `rtp::` structs):
    // `engine.hpp` must not include a concrete module header (Layout
    // Invariant 4).  The definitions live in `engine_rtcp_xr.cpp`, which
    // is the one engine TU that links the RFC 3611 / RFC 5104 parsers.
    /** Send the RFC 3611 extended report — the Receiver Reference Time
     *  block (BT = 4) plus, when the peer's own reference time report
     *  has been received, the DLRR block (BT = 5) that answers it.
     *
     *  Driven from `tick()`; the report rides the receiver-report
     *  cadence (RFC 3611 §5.2). */
    void maybe_send_extended_report() noexcept;
    /** Send the RFC 5104 TMMBR — the "you may not send me more than
     *  this" request, carrying the live bandwidth estimate.
     *
     *  Gated by `EngineConfig::tmmbr_enabled` and vetoed by
     *  `EngineConfig::disable_tmmbr`. */
    void maybe_send_tmmbr() noexcept;
    /** Send the RFC 5104 TMMBN — the answer to an inbound TMMBR.
     *
     *  Exactly one TMMBN is sent per batch of inbound TMMBRs
     *  (RFC 5104 §4.2.2.2), and it is sent even when the peer's
     *  tuple was *not* accepted into the bounding set — that is what
     *  lets a participant that missed the last TMMBN recover. */
    void flush_tmmbn() noexcept;
    // ---- Simulcast layer selection (r4-simulcast-negotiation) ----------
    //
    // The private half of the R4 contract: the engine's own offer/answer
    // path cannot write the restricted-id attributes yet, so the
    // negotiation state and the receive-side decision live here, and the
    // SDP module round-trips the attributes.
    /** Initialise the simulcast negotiation state from `video_encodings`
     *  and the stream the host added.  Runs lazily on the first send /
     *  tick that needs it; a no-op when `simulcast_enabled` is off. */
    void ensure_simulcast_negotiation() noexcept;
    /** Run the BWE-driven layer selection: the current selection's band
     *  crossed (with the hysteresis band) moves the selection one layer.
     *  A switch changes which SSRC is decoded — never the SDP. */
    void maybe_hint_simulcast_switch() noexcept;
    /** Handle an inbound TMMBR (RFC 5104 §4.2.1.2): clamp the outbound
     *  rate to the peer's limit and queue the TMMBN answer. */
    void on_tmmbr_received(std::uint32_t sender_ssrc,
                           std::uint32_t media_ssrc,
                           std::uint32_t bitrate_bps) noexcept;
    /** Parse an inbound TMMBR sub-packet and hand its entries to
     *  `on_tmmbr_received()`.  A malformed packet is counted and
     *  dropped — never an error on the read path. */
    void handle_inbound_tmmbr(core::ByteSpan packet) noexcept;
    /** Remember the peer's Receiver Reference Time report (RFC 3611
     *  §4.4) so the engine's next DLRR can answer it (§4.5). */
    void note_peer_reference_time(core::ByteSpan packet) noexcept;
    /** Put one RTCP packet on the wire.
     *
     *  RTCP leaves the engine as SRTCP (RFC 3711 §3.4) once SRTP is
     *  keyed — a *different* crypto context from SRTP, so
     *  `protect_rtp()` would produce a packet the peer's
     *  `unprotect_rtcp()` rejects.
     *
     *  @param ssrc  The SSRC the packet is sent under: the engine's own
     *               RTCP SSRC for the reports it makes (RFC 3550
     *               §6.1), the SSRC of the feedback sender for a
     *               feedback message (RFC 4585 §6.1).
     *  @param bytes The cleartext RTCP packet. */
    bool send_rtcp_packet(std::uint32_t ssrc,
                          const core::ByteBuffer& bytes) noexcept;
    /** The SSRC the engine's RTCP reports are sent under.
     *
     *  RFC 3550 §6.1: the reports identify their *originator*, which is
     *  the party making the statement — not the media SSRC of the
     *  stream the report is about.  The value is drawn once and then
     *  reused, so the receiver report, the extended report and the
     *  feedback messages all come from the same reporter. */
    std::uint32_t rtcp_reporter_ssrc() noexcept;
    void poll_ice_flap_for_rehandshake() noexcept;
    /** Drive the ICE-recovery machine (v1.4 N3, ADR-031) and execute
     *  automatic restarts.  Called from tick() after
     *  `poll_ice_flap_for_rehandshake()`; an independent state machine that
     *  shares only the `ice_connected_once` gate with the flap detector. */
    void poll_ice_recovery() noexcept;
    /** Execute one automatic ICE restart: book the budget, call
     *  `ice_t_->restart()` directly (not the public `restart_ice()`, which
     *  would recurse into the same bookkeeping), and report the outcome. */
    void execute_ice_recovery_restart(std::int64_t now_us) noexcept;
    /** The session's currently selected candidate pair, projected onto the
     *  public `IceCandidatePairInfo` shape (v1.4 N8).  Empty when no pair
     *  is selected yet — the same projection `Stats::transport.selected_pair`
     *  uses. */
    std::optional<IceCandidatePairInfo> current_pair() const noexcept;
    /** Fire the `set_on_ice_recovery` callback with a filled report. */
    void fire_ice_recovery_report(std::string_view reason, bool terminal,
                                  std::string_view terminal_reason) noexcept;
    /** The three-place terminal report (ADR-031 §2.4): `on_error_` +
     *  one warn log line fire once per terminal episode, then the
     *  `set_on_ice_recovery` callback. */
    void report_ice_recovery_terminal(std::string_view reason,
                                      std::string_view terminal_reason) noexcept;
    /** True while the N3 machine is mid-recovery (grace / backoff).
     *
     *  During an active recovery the call-state absorbs down observations
     *  and transient DTLS / media failures — the only outcomes while
     *  recovering are `kReconnecting` or `kConnected`; the definitive
     *  failure is the recovery's own terminal (v1.4 D7, ADR-035 §2). */
    bool ice_recovery_active() const noexcept;
    /** Drive the call-state machine from the ICE state (v1.4 D7).  Called
     *  from tick() after `poll_ice_recovery()`; the N3-recovering gate
     *  above decides which observations reach the machine. */
    void poll_call_state() noexcept;
    /** Enter `kFailed` through a `fail()` and fire the report. */
    void fail_call_state(CallFailure failure, std::string_view reason) noexcept;
    /** Fire the `set_on_call_state` callback with the N3 / N8 details
     *  attached (spec §三's sketch). */
    void fire_call_state(CallStateReport report) noexcept;
    /** The N4 failure reason for the current transport state
     *  (the same decision `Stats::transport.ice_failure_reason` projects). */
    std::string current_ice_failure_reason() const noexcept;
    /** Q5: close the media-send gate when the transport is dead.
     *
     *  Called from `tick()` before anything produces media.  When the ICE
     *  agent has given up — consent freshness expired (RFC 7675 §5.1) or
     *  the link dropped after having been up — the gate closes, so the
     *  media paths stop producing packets for a transport that cannot
     *  carry them, and the outage is reported **once** rather than once
     *  per packet.
     *
     *  The gate is narrower than "ICE is not connected" on purpose: the
     *  window between `open()` and the first successful connectivity
     *  check is a normal startup phase, and only a transport that *was*
     *  connected and then stopped counts as dead. */
    void update_ice_send_gate() noexcept;
    void init_bwe_scheduler() noexcept;
    void shutdown_bwe_scheduler() noexcept;
    /** Hand the aggregated network-feedback snapshot to the bandwidth
     *  estimator (v1.2.0 M1, F6).  Called from `tick()`; it feeds the
     *  estimator only when the collector has a *new* snapshot, so the
     *  estimator sees one sample per feedback report rather than one per
     *  engine tick. */
    void feed_bwe_from_net_feedback() noexcept;
    /** True when the host configured a transport-cc-capable collector and
     *  did not pin the signal policy to the loss/RTT path — i.e. when the
     *  offer should advertise `a=rtcp-fb:<pt> transport-cc`
     *  (ADR-018 Decision 6). */
    bool wants_transport_cc() const noexcept;
    /** BWE-linked audio bitrate adaptation — see
     *  `Config::audio_bitrate_adaptive`.  Called from `tick()`.
     *
     *  The peer's TMMBR limit (v1.2.0, session plan X5) is honoured
     *  here as well: it caps the encoder and overrides the local
     *  `Config::audio_min_bitrate_bps` floor, because the TMMBN that
     *  acknowledged the TMMBR is a promise the engine must keep. */
    void maybe_update_audio_bitrate() noexcept;
    /** Push a new bitrate into the running audio encoder (in-place
     *  reconfigure).  A codec plugin that refuses the rate leaves the
     *  engine's view of the current rate unchanged. */
    void apply_audio_bitrate(int target, int current,
                              std::uint32_t bwe_bps,
                              std::uint32_t peer_limit) noexcept;
    /** Drive the scheduler's per-class pacing buckets from the bandwidth
     *  estimate (v1.2.0 M3, video plan P2).  Called from `tick()`.
     *
     *  The estimate is split between the streams with the *same* rule the
     *  audio bitrate adaptation uses (`bandwidth_allocation.hpp`, F8):
     *  the audio is the reserved stream, the video is the elastic one.
     *  Each class is then paced at its own share, so a saturated video
     *  stream cannot starve the audio. */
    void update_pacing_rates() noexcept;
    /** The D5 split: divide the session budget between the reserved
     *  audio and the elastic video streams, and write each video
     *  stream's target back to its own state.
     *
     *  The rule lives in `bandwidth_allocation.hpp` — the very same rule
     *  the audio path uses (one rule, not two).  This function is called
     *  from *both* the pacing path and the rate-control path, so the
     *  share the pacer uses and the share a stream's rate controller is
     *  handed are one number by construction.
     *
     *  @param estimate  The session budget in bits per second. */
    void compute_video_stream_shares(std::uint32_t estimate) noexcept;
    /** Feed the video rate controllers their **measured** outbound rate
     *  (v1.2 plan Track E / E6).
     *
     *  `on_bandwidth_estimate()` says what the *link* can carry;
     *  `on_measured_bitrate()` says what the *encoder* is actually
     *  putting on the wire.  The controller compares the two and applies
     *  a multiplicative decrease when the encoder overruns the estimate
     *  — but only if something feeds it the measurement, and until this
     *  method existed **nothing did**: the engine had the byte counter
     *  and the controller had the seam, and the two were never joined.
     *  The saturation benchmark therefore measured a loop the product
     *  did not run.
     *
     *  The measurement is a one-second window (see
     *  `engine_rate_window.hpp`): a per-tick instantaneous rate would
     *  be dominated by single-frame spikes, and a spike that reads as
     *  "the encoder is overrunning the link" would trigger a
     *  multiplicative decrease on a link that is perfectly healthy.
     *
     *  Called from `tick()`; a no-op when no controller is configured. */
    void feed_video_measured_bitrate() noexcept;
    /** The configured audio encoder ceiling, in bits per second:
     *  `Config::audio_bitrate_bps` when set, otherwise the codec
     *  default for the channel count (32 kbps mono / 64 kbps stereo). */
    int resolve_audio_bitrate_ceiling() const noexcept;
    /** Resolve and open the video plugins.
     *
     *  @return `plugins::kOk` on success, or the error code of the first
     *          fatal failure.  A *fatal* failure is one where the engine
     *          cannot describe the negotiated codec family (the codec
     *          plugin violates the `IVideoCodec::kind()` contract) — in
     *          that case the video plugins are left down and the engine
     *          does not advertise a video m-line.  Everything else
     *          (a missing source, a failing sink) is non-fatal: the
     *          engine opens without that piece and reports it through
     *          `on_error_`. */
    uint32_t init_video_plugins() noexcept;
    void shutdown_video_plugins() noexcept;

    // ---- The multi-stream video plane (remote-desktop plan H1 / H2 / H4) --
    //
    // The helpers below implement the additive multi-stream API.  They
    // live in `engine_video_streams.cpp`; the per-stream state lives in
    // the `detail::VideoStreamSet` collaborator (`video_stream_set.hpp`),
    // so this header stays a thin declaration surface.
    //
    // The **default** stream keeps using the engine's own plugin members
    // (`video_codec_`, `video_sender_`, ...); the extra streams own their
    // own instances.  The set tracks every stream, so the iteration, the
    // statistics and the routing have a single view.

    /** Find a stream by id (nullptr when there is none).
     *
     *  The default stream is reported as the engine's own members, so
     *  the caller gets a *view* of the default stream rather than a
     *  `VideoStream`.  The helper therefore returns a `VideoStream` by
     *  value-ish through the out-parameter. */
    struct StreamView {
        std::string id;
        std::uint32_t ssrc = 0;
        std::uint8_t payload_type = 0;
        std::string mid;
        std::string codec_name;
        std::string backend_id;
        // The deprecated compatibility shim -- see the note on the
        // `video_codec()` accessors above.
        NIMRTC_SUPPRESS_DEPRECATION_BEGIN
        plugins::IVideoCodec* codec = nullptr;
        NIMRTC_SUPPRESS_DEPRECATION_END
        plugins::IVideoSender* sender = nullptr;
        plugins::IVideoReceiver* receiver = nullptr;
        plugins::IVideoSink* sink = nullptr;
        plugins::IVideoSource* source = nullptr;
        plugins::IVideoBitrateController* controller = nullptr;
    };

    /** Build the view of a stream (the default one or an extra one). */
    bool stream_view(std::string_view stream_id, StreamView& out) const noexcept;

    /** Wire one encoding's sender to the engine's RTP send path.
     *
     *  Every encoding owns its own packetizer, so every encoding needs
     *  its own packet callback: the RTP header carries *that encoding's*
     *  SSRC and payload type, and the SRTP session is the one for that
     *  SSRC.  The default stream's callback lives in `engine_media.cpp`
     *  (it carries the pre-H1 behaviour verbatim); this one is the same
     *  shape for the extra streams' encodings.
     *
     *  R3 (the layering model): the callback is parameterized by *which
     *  encoding* it serves — the single-encoding path wires
     *  `encodings[0]`, and R4's layer switch only has to change this
     *  parameter.
     *
     *  It is also called when a stream's codec is replaced (H2): the
     *  packetizer is codec-aware, so a family change means the sender
     *  has to be rebuilt and rewired. */
    void wire_stream_sender(detail::VideoStream* stream,
                            detail::VideoEncoding* encoding) noexcept;

    /** Wire the **default** stream's sender to the engine's RTP send path.
     *
     *  The default stream keeps the pre-H1 behaviour verbatim, so its
     *  packet callback lives in its own method (`engine_media.cpp`).
     *  It is re-called when the default stream's codec is replaced (H2):
     *  the packetizer is codec-aware, so a family change means the
     *  sender has to be rebuilt and rewired. */
    void wire_default_sender() noexcept;

    /** Build, protect and enqueue one outbound video RTP packet.
     *
     *  The shared half of every outbound video path: the default
     *  stream's packet callback and the RFC 4588 retransmission
     *  callback.  Both stamp an RTP header, protect it with SRTP and
     *  hand it to the scheduler, and both must do it *identically* —
     *  a retransmission that differs from the original in any way the
     *  peer does not expect is a retransmission the peer drops.
     *
     *  @param payload      The RTP payload.
     *  @param rtp_ts       The media-clock timestamp.
     *  @param seq          The sequence number.
     *  @param marker       The marker bit.
     *  @param payload_type The payload type to stamp.
     *  @param ssrc         The SSRC to stamp.
     *  @param prio         The scheduler priority.
     *  @param count_bytes  Whether the packet counts towards the
     *                      outbound video byte / packet counters.  A
     *                      retransmission is a *re-send* of a packet
     *                      that was already counted, so it must not
     *                      inflate the media bitrate. */
    void send_video_rtp_packet(plugins::BufferView payload,
                               std::uint32_t rtp_ts,
                               std::uint16_t seq,
                               bool marker,
                               std::uint8_t payload_type,
                               std::uint32_t ssrc,
                               plugins::Priority prio,
                               bool count_bytes) noexcept;

    /** The RFC 4588 retransmission stream's outbound path.
     *
     *  The sender plugin builds the OSN-framed payload and hands it
     *  here; this stamps the retransmission RTP header (the *media*
     *  SSRC's own SSRC, the retransmission stream's own sequence
     *  number, the original's timestamp and marker) and puts it on the
     *  wire.
     *
     *  RFC 4588 §4.1: the RTP header of a retransmission carries the
     *  original's **timestamp** and **marker bit**, and the
     *  retransmission stream's own **sequence number** — the original's
     *  sequence number is inside the OSN header, not in the RTP header.
     */
    void wire_rtx_sender() noexcept;

    /** Apply the negotiated retransmission stream to the video plugins.
     *
     *  Called after every description exchange, because RTX is a
     *  *negotiated* property: the sender may only take the RFC 4588
     *  path once the peer agreed to the retransmission stream, and the
     *  receiver may only unwrap packets once it knows which payload
     *  type carries them.
     *
     *  It is also what makes a renegotiation *shrink* the feature: a
     *  peer that stops offering RTX leaves `rtx_negotiated` false, and
     *  the sender falls back to re-sending the original packet. */
    void apply_negotiated_video_rtx() noexcept;

    /** Encode one frame and push it through one encoding's sender.
     *
     *  The `stream` is the owning stream (its aggregate counters and its
     *  mirrors are updated alongside the encoding's own counters), and
     *  `encoding` is the encoding the frame is encoded and packetized
     *  by.  The primary encoding is `&stream->encodings[0]`; a
     *  single-encoding stream therefore takes the *same* path a
     *  multi-encoding stream takes for its primary — there is no
     *  separate single-encoding branch. */
    plugins::Status encode_and_send_video_frame_for(
        const plugins::VideoSourceFrame& frame,
        detail::VideoStream* stream,
        detail::VideoEncoding* encoding) noexcept;

    /** Fill the per-stream statistics entries (plan H4). */
    void append_video_stream_stats(std::vector<VideoStreamStats>& out) const noexcept;

    /** Fill the per-source inbound entries (plan Track S / S2).
     *
     *  One entry per inbound SSRC the peer has sent on, with the
     *  packet / byte / frame counts and the loss figure for that
     *  source.  The list is the receive-side counterpart of
     *  `append_video_stream_stats()`. */
    void append_inbound_rtp_stats(std::vector<InboundRtpStats>& out) const noexcept;

    /** Fill the per-stream audio statistics entries (plan Track S / S4). */
    void append_audio_stream_stats(std::vector<AudioStreamStats>& out) const noexcept;

    /** Fill the transport-plane statistics entry (plan Track S / S5).
     *
     *  Projects the ICE agent's state and selected candidate pair, the
     *  DTLS session's state and role, the SRTP context's counters and
     *  the feedback path's round-trip time onto one `TransportStats`. */
    void append_transport_stats(TransportStats& out) const noexcept;

    /** Record the TURN transport this session configured.
     *
     *  Called from `add_turn_server()`; the **first** transport wins, so
     *  the reported value does not depend on the order in which several
     *  TURN servers were added. */
    void note_turn_transport(plugins::TurnTransport transport) noexcept;

    /** The SDP spelling of a TURN transport: "udp" / "tcp" / "tls". */
    static std::string_view turn_transport_name_of(
        plugins::TurnTransport transport) noexcept;

    /** Whether the seam cannot speak the TURN transport this session
     *  asked for.
     *
     *  Asked *here*, at the moment the stats are read: it is a property
     *  of the build and the seam, not a snapshot of one moment in the
     *  session's life.  A session that never configured a TURN server
     *  supports every transport by definition, so the answer is false. */
    bool turn_transport_unsupported() const noexcept;

    /** Fill the ICE-recovery policy fields of the **flat** `Stats`
     *  (v1.4 N3, ADR-031 §3.2).
     *
     *  The reconnection policy is a *policy* fact, not a transport-plane
     *  measurement, so its three fields live on the flat `Stats`:
     *  `ice_recovery_state` / `ice_recovery_restarts` /
     *  `ice_recovery_terminal_reason`.
     *
     *  When `ice_recovery_policy` is not "auto" the machine is not
     *  driven at all, so the surface says "disabled" rather than
     *  pretending to track an idle machine (spec §六 25). */
    void append_ice_recovery_stats(Stats& out) const noexcept;

    /** Fill the turn-credentials fields of the **flat** `Stats`
     *  (v1.4 N7, ADR-032).
     *
     *  Projects `Stats::turn_credentials_state` from the
     *  `TurnCredentialsState` collaborator, and folds the ICE module's
     *  rejection latch into it (a 401/403 the transport observed is what
     *  makes the value "rejected").  Called from
     *  `append_ice_recovery_stats()` — the flat-stats hook the media TU
     *  already invokes, so the value is published regardless of the
     *  reconnection-policy switch. */
    void append_turn_credentials_stats(Stats& out) const noexcept;

    /** Pull a credential set from the host's provider and apply it to the
     *  ICE transport (v1.4 N7, ADR-032).
     *
     *  The engine consults the provider at the two moments a TURN server
     *  is (re)configured: before candidate gathering (`open()`) and after
     *  an N3 reconnection restart.  No-op when no provider is configured
     *  or when the host added static TURN servers (`add_turn_server()`
     *  wins — the provider is not consulted).  A pull that yields nothing
     *  changes nothing: the session keeps going without TURN.  A pull that
     *  yields credentials which differ from the last-applied ones is
     *  applied through `add_turn_server_with_transport()`. */
    void refresh_turn_credentials() noexcept;
    /** Close and release every extra stream's plugins. */
    void shutdown_extra_video_streams() noexcept;

    /** The default stream's view (the engine's own plugin members). */
    StreamView default_stream_view() const noexcept;

    /** Decode one inbound frame into a GPU surface and hand it to the
     *  sink (remote-desktop plan E1 — the GPU delivery path).
     *
     *  The lifetime contract is the one `IVideoCodec::decode_zero_copy()`
     *  documents: the decoder acquires one reference on the output
     *  surface, so the engine takes *another* one before holding the
     *  surface across the `render()` call and releases it afterwards.
     *
     *  @param enc         The assembled encoded frame.
     *  @param capture_ts_us  The frame's capture timestamp (for the
     *                        sink's timeline metadata).
     *  @param present_at_us  The instant the picture must reach the
     *                        display — a *local monotonic* deadline
     *                        produced by the render clock's hold (v1.3
     *                        Q6).  0 = no deadline.
     *  @return kOk when the frame reached the sink; an error code when
     *          the GPU path could not deliver it (the caller then falls
     *          back to the CPU staging path). */
    plugins::Status render_decoded_gpu_frame(
        const plugins::EncodedVideoFrame& enc,
        std::int64_t capture_ts_us,
        std::int64_t present_at_us = 0) noexcept;

    // ---- The receive-side render state (remote-desktop plan E5 / E6 /
    // E7 / E9) ---------------------------------------------------

    /** Record one displayed frame (remote-desktop plan E9).
     *
     *  Called right after the frame reached the sink, so the record
     *  answers "what was on the screen when the operator clicked?".
     *
     *  @param capture_ts_us  The frame's capture timestamp.
     *  @param frame_seq      The frame's per-SSRC sequence number.
     */
    void note_displayed_frame(std::int64_t capture_ts_us,
                              std::uint32_t frame_seq) noexcept;

    /** Resolve the presentation configuration into a sink
     *  configuration (remote-desktop plan E7).
     *
     *  The target size and the aspect policy are applied only when the
     *  host configured a presentation; otherwise the sink keeps its
     *  defaults. */
    plugins::VideoSinkConfig resolve_sink_config() const noexcept;

    // ---- Capture → engine pump (remote-desktop plan A10) ------------------
    //
    // The pump is the *automatic* counterpart of `send_video()`: it pops
    // one frame from the capture device's bounded queue and runs it
    // through the very same encode → packetize → enqueue path.
    //
    // RD-6: the pump runs **on the tick thread**, so the codec is only
    // ever touched from one thread.  The capture device fills its queue
    // from its own thread; the engine only ever *polls* it.

    /** Pop one captured frame and feed it to the encoder.
     *
     *  Called from `tick()`.  A no-op when there is no capture device,
     *  when the pump is disabled (`EngineConfig::video_capture_pump`),
     *  or when the queue is empty (the common case — the device's
     *  cadence is slower than the tick).
     *
     *  @return true when a frame was taken from the device and handed
     *          to the encoder; false when there was nothing to do. */
    bool pump_video_capture() noexcept;

    // ---- Audio device → outbound pump (remote-desktop plan D1) ------------
    //
    // The audio counterpart of `pump_video_capture()`: it pops one frame
    // from the audio source device's bounded queue and runs it through
    // the very same outbound audio path the host drives with
    // `send_audio()` — without the host.  RD-6: the pump runs on the
    // tick thread, so the 3A / codec are only ever touched from one
    // thread.
    //
    // The pump itself is declared further down, next to the other audio
    // device entry points (`init_audio_devices()` and friends).

    /**
     * @brief Drain one GPU frame from the mailbox and encode it.
     *
     * The zero-copy counterpart of `pump_video_capture()` (remote-desktop
     * plan B10).  The capture device delivers its surfaces on its own
     * thread; this drains one of them on the **tick thread** and hands
     * it to the encoder — so the codec is still touched from exactly one
     * thread (RD-6), and the pixels never enter host memory.
     *
     * @return true when a frame was taken and handed to the encoder;
     *         false when the mailbox was empty or the encoder refused
     *         the surface.
     */
    bool pump_video_capture_gpu() noexcept;

    /**
     * @brief Attach the capture device's GPU callback to the mailbox.
     *
     * The zero-copy seam's second half (remote-desktop plan B10).  The
     * callback runs on the **capture device's own thread** and does
     * exactly one thing: hand the surface to the single-slot mailbox.
     * It never touches the codec, never blocks and never calls back into
     * the host — all of that happens later, on the tick thread, in
     * `pump_video_capture_gpu()` (RD-6).
     *
     * The callback is attached **only when the codec can consume a
     * surface**.  That is not a nicety: the plug-in contract says that
     * *with* a GPU callback attached the device delivers the surface
     * inside the callback and does not push the frame through the CPU
     * copy queue, so a codec that cannot take a surface would leave the
     * session with no picture at all.  Leaving the callback unattached
     * keeps the ordinary CPU path — the device stages to the host, the
     * pump takes the CPU route, and the picture still arrives.
     *
     * A no-op when there is no capture device, when the device cannot
     * deliver surfaces, or when the codec cannot consume one.
     */
    void wire_capture_gpu_callback() noexcept;

    /**
     * @brief Drive the capture-device reconnect backoff state machine
     *        (v1-device-policy D4).
     *
     * A device that is *lost* — a display that was unplugged, a camera
     * that was disconnected, a portal that was revoked — fails on the
     * producer side, so the queue simply stays empty and the pump looks
     * like a device that never delivers anything.  The device's own
     * error counter (or a device-list change detected by
     * `poll_capture_device_changes()`) is what tells the two apart.
     *
     * The retry is **bounded**: the device is reopened with an
     * exponential backoff (100 ms → 5 s ceiling, at most 20 attempts)
     * instead of being reopened once or retried every tick.  A transient
     * loss does not end the session; a device that cannot be recovered
     * within the bound is reported through the error callback
     * (`kVideoCaptureOpenFailed`) and the capture pump stops.
     *
     * A no-op when there is no capture device, when the device is in
     * `kIdle`, or when the backoff window has not elapsed.
     */
    void recover_capture_device() noexcept;

    /**
     * @brief Detect capture-device-list changes (v1-device-policy D4).
     *
     * Two routes, tried in order:
     *  - Route A: the device implements `plugins::ICaptureDeviceEventSource`
     *    (probed with `dynamic_cast`) — take the structured change events
     *    it reports since the last poll.
     *  - Route B: poll `IVideoCapture::enumerate_devices()` and diff the
     *    device-id set against the previous snapshot.
     *
     * Polling is throttled (500 ms) because enumeration is not cheap on
     * some backends (V4L2 ioctls, Media Foundation COM enumeration).
     * Each removed/added event increments the cumulative
     * `video_capture_device_changes` counter; a *removed* event also
     * sends the reconnect state machine to `kBackoff`.
     *
     * A no-op when there is no capture device or the poll interval has
     * not elapsed.
     */
    void poll_capture_device_changes() noexcept;

    /**
     * @brief Publish the capture device's own counters (plan A11).
     *
     * The device owns the detailed bookkeeping (`plugins::CaptureStats`);
     * the engine republishes the numbers a host watching a live session
     * needs — how many frames the device captured, how many it dropped,
     * how many bytes it copied — plus the *delta* of a mid-session
     * renegotiation.
     *
     * The counters are cumulative, so the pump keeps the baseline it has
     * already accounted for and publishes the difference.
     */
    void publish_capture_device_counters() noexcept;

    /**
     * @brief Discard the capture frames that predate the zero-copy seam.
     *
     * The capture device is opened before the codec exists — the codec
     * has to adopt the capture's D3D11 device, and that device only
     * exists once the capture device is open.  The frames the device
     * produced in that window therefore went through the CPU staging
     * path, because the GPU callback did not exist yet.
     *
     * They are stale (the mailbox delivers the current picture within
     * one capture interval) and they are the only frames that would be
     * encoded through the CPU path once the seam is live.
     *
     * It is safe: a capture device whose GPU staging fails falls back to
     * the CPU path and keeps filling its queue, so the picture does not
     * depend on the drained frames.
     */
    void drain_stale_cpu_frames() noexcept;

    /** Hand the capture device's dirty rectangles to the video sender
     *  (remote-desktop plan B9).
     *
     *  The rectangles are the *changed region* of the frame the pump is
     *  about to encode.  The sender's arbiter decides what to do with
     *  them: an incremental encode when the codec can express a region,
     *  a full key frame when it cannot (and the fallback is counted).
     *
     *  The call is a no-op when the mechanism is off, when there is no
     *  sender, or when the content type is not screen content.
     *
     *  @param captured The frame the device just handed over. */
    void offer_dirty_rects_to_sender(
        const plugins::CaptureFrame& captured) noexcept;

    /** Re-offer the held key-frame request (remote-desktop plan B14).
     *
     *  The key-frame storm limiter defers a request that arrives too
     *  soon after the last one, and it *holds* it rather than dropping
     *  it — so the picture still recovers even when the peer asked only
     *  once.
     *
     *  Called from `tick()`.  The limiter owns no clock; the engine
     *  does, which is why the retry lives here.
     *
     *  A no-op when nothing is held. */
    void retry_pending_keyframe() noexcept;

    /** Release the frames the video jitter buffer is holding.
     *
     *  With adaptive playout (the default) a complete frame waits in the
     *  jitter buffer until its playout deadline, and the deadline is
     *  reached by the passage of time rather than by another packet
     *  arriving.  The inbound path drains the buffer when it pushes, but
     *  a stream that stops sending would strand its last frames forever.
     *  Called from `tick()`, which is the engine's clock.
     *
     *  A no-op when there is no video receiver. */
    void drain_video_receiver() noexcept;

    /** Encode one staged frame and push it onto the wire.
     *
     *  The shared core of `send_video()` and of the capture pump: both
     *  paths stage their pixels, encode them, and hand the result to
     *  the sender.  Keeping one implementation means the manual path
     *  and the automatic path cannot drift apart.
     *
     *  @param frame  The (already staged) frame to encode.
     *  @return kOk when the frame was encoded and pushed. */
    plugins::Status encode_and_send_video_frame(
        const plugins::VideoSourceFrame& frame) noexcept;

    /**
     * @brief Packetize an already-encoded frame and push it to the sender.
     *
     * The tail of `encode_and_send_video_frame()`, split out so the
     * zero-copy pump (plan B10) can reuse it: the GPU path encodes on
     * its own (the codec writes into its own scratch) and then needs
     * exactly the same push.  Sharing the tail is what keeps the two
     * paths from drifting apart.
     *
     * @param encoded     The encoded bitstream.
     * @param rtp_timestamp The outbound RTP timestamp (90 kHz).
     * @param frame_seq   The capture frame sequence number (for the
     *                    ref-frame table).
     * @param capture_ts_us The capture timestamp (for the statistics).
     * @return kOk when the sender accepted the frame. */
    plugins::Status push_encoded_video_frame(
        const plugins::EncodedVideoFrame& encoded,
        std::uint32_t rtp_timestamp,
        std::uint32_t frame_seq = 0,
        std::int64_t capture_ts_us = 0) noexcept;

    /** Recompute the encoder's parameter set and push it to the codec
     *  (remote-desktop plan B12 / B13).
     *
     *  Called at the top of `encode_and_send_video_frame()`, before the
     *  frame is encoded.  It is a no-op in the steady state: the
     *  parameters are recomputed, compared with the ones in force, and
     *  only pushed when something actually changed.
     *
     *  A **geometry** change is special: it is a parameter-set change,
     *  so the encoder must restart and emit the new SPS / PPS (or VPS,
     *  or AV1 sequence header) with the next frame — the peer decodes
     *  it without a keyframe request.
     *
     *  @param frame  The frame about to be encoded (its geometry is the
     *                authority on what is being sent). */
    void apply_video_encoder_params(
        const plugins::VideoSourceFrame& frame) noexcept;

    // ---- Video capture pump (remote-desktop plan A10) --------------------
    //
    // `pump_video_capture()` pops one frame from the device's bounded
    // queue and encodes it.  It is called from `tick()` — the engine
    // thread — so the codec and the sender are only ever touched from
    // one thread.  Its zero-copy counterpart is
    // `pump_video_capture_gpu()`; both are declared above.

    // ---- Session model helpers (v1.2.0, session capability plan) --------
    //
    // `resolve_session_model()` resolves the pluggable session model
    // from the registry's session slot (`EngineConfig::session_name`).
    // `ensure_base_session_state()` creates the base transceivers and
    // the tracks that ride on them — it is idempotent and only ever
    // adds what is missing, so it can run from `create_offer()` and
    // again after `open()` resolved the video / datachannel plugins.
    bool resolve_session_model() noexcept;
    void ensure_base_session_state() noexcept;
    /** Recompute the direction of a transceiver from the tracks that
     *  ride on it (N4).  A transceiver with no attached track is
     *  `inactive` — that is how a removed track turns its m-line
     *  `inactive` (OD-A). */
    void sync_transceiver_direction(std::string_view mid) noexcept;
    /** Mirror the peer's m-lines into the session model (T2 / T3).
     *
     *  Called when the remote description is an *offer*: every media
     *  section the peer sent gets a transceiver with the same mid, so
     *  the two ends agree on the mid ↔ m-line mapping and a later
     *  renegotiation keeps the mids stable. */
    void mirror_remote_media(const sdp::SessionDescription& remote) noexcept;
    /** Bind a track to a transceiver: an existing transceiver of the
     *  same kind with a free send slot, or a fresh one.  Returns the
     *  mid of the transceiver the track was bound to (empty on
     *  failure). */
    std::string bind_track_to_transceiver(std::string_view track_id,
                                          plugins::MediaKind kind);

    // ---- init_modules_once() phase helpers (P0 refactor) -----------------
    //
    // `init_modules_once()` used to be a single ~460-line procedure that
    // mixed transport-strategy validation, TransportSession construction,
    // ICE pre-open configuration, BWE/Scheduler injection, Audio3A
    // plugin creation, DataChannel factory verification, Codec plugin
    // creation, SRTP context creation, DTLS handshake, and ICE
    // callback wiring.  The function grew organically as Slice 7.6 PR3
    // (v0.12.0) replaced the manual ICE+DTLS construction path with the
    // composition-root flow; reading it required 4 scroll-up cycles to
    // remember which phase you were in.
    //
    // The 5 phase helpers below give each step a single named entry
    // point so:
    //   - failures land in one place (a helper returns an engine error
    //     code; the orchestrator forwards it to `init_modules_once()`'s
    //     caller);
    //   - the orchestrator itself is a 6-line top-down read;
    //   - future per-phase instrumentation (timing logs, e2e hooks,
    //     per-strategy validators) can be added in one focused spot.
    //
    // Phase ordering is preserved bit-for-bit with the pre-refactor
    // function — the orchestrator's call sequence matches the
    // pre-refactor inline order exactly.  Behaviour is unchanged.
    //
    // @see init_modules_once() for the orchestration contract.

    /** Phase 1 — validate `cfg.transport_strategy_name` and apply the
     *  CapabilitySelector.  Stores the resolved strategy name + the
     *  Selector-derived (media_factory_id, control_factory_id) pair on
     *  `impl_`.  Returns `kEngineInvalidParam` (0x1001) for unknown
     *  strategy names, or `kEngineInternal` for defensive failures. */
    uint32_t init_transport_strategy() noexcept;

    /** Phase 2 — build the `TransportSession` from the Selector-resolved
     *  factory ids (media + optional control), apply ICE pre-open config
     *  (bind address / STUN / local port range), and extract the
     *  non-owning `ice_t_` / `impl_->dtls` handles.  Returns
     *  `kEngineInternal` when a required factory is missing, returns
     *  null, or when DTLS-required-but-missing contract fails. */
    uint32_t init_transport_session() noexcept;

    /** Phase 4 — create the Audio3A plugin (with `NullAudio3A` fallback)
     *  and the Codec plugin (with static Opus fallback when
     *  `NIMRTC_HAS_OPUS`).  Both go through `pal::make_plugin()` with
     *  their pre-refactor failure modes.  No return value — failures
     *  surface through `on_error_` and the `unique_ptr` slot is reset
     *  to `nullptr` so the fallback path runs. */
    void init_audio_modules() noexcept;

    /** Phase 5 — resolve the DataChannel factory id from
     *  `cfg.datachannel_backend` (+ the legacy `cfg.datachannel_name`
     *  fallback) and verify the factory resolves via
     *  `core::PluginRegistry`.
     *  No construction here — `create_data_channel()` is the
     *  on-demand API.  A missing factory only logs a warning and
     *  `create_data_channel()` will return `nullptr` on the caller
     *  side, so those paths return 0.
     *
     *  Returns `kEngineInternal` when `cfg.datachannel_backend` holds an
     *  unrecognised value — or the retired `"sctp"` value (v1.2.0, WP-A):
     *  the engine does not silently fall back to another backend (a typo'd
     *  backend id would otherwise mask an integrator error, and the SCTP
     *  backend is a test-only loopback socket that cannot reach a peer).
     *  The error is also routed through `on_error_` before the
     *  return, matching the other `init_*` failure paths. */
    uint32_t init_datachannel_registry() noexcept;

    // ---- Audio device plane (v1.4 D1, ADR-040) ----------------------
    //
    // The device half of the audio path.  These live in
    // `src/engine/src/engine_audio_pump.cpp`; they are declared here so
    // the lifecycle hooks (`open()` / `close()`) and the tick thread can
    // reach them.

    /** Resolve, open and start the capture + playback devices.
     *
     *  Both devices come from the registry's audio-source /
     *  audio-sink slots (`core::PluginRegistry`), keyed by
     *  `EngineConfig::audio_source_name` / `audio_sink_name`.
     *
     *  A device that cannot be opened is *not* fatal: the engine logs
     *  it, leaves the slot empty and keeps running, because a headless
     *  machine is a normal deployment.  The host can still feed PCM by
     *  hand or attach a device later.
     *
     *  Idempotent: calling it twice without an intervening
     *  `shutdown_audio_devices()` is a no-op. */
    uint32_t init_audio_devices() noexcept;

    /** Stop and release the capture + playback devices.
     *
     *  Safe to call when no device was ever opened. */
    void shutdown_audio_devices() noexcept;

    /** Pull one block of PCM from the capture device and feed it into
     *  the outbound audio path.
     *
     *  Called from the tick thread.  A no-op when no capture device is
     *  configured or when the device's negotiated format does not match
     *  the engine's PCM format (`pcm_sample_rate_hz` /
     *  `pcm_channels`) — a mismatch would silently corrupt the
     *  stream, so the pump refuses to run instead.
     *
     *  A device error is recovered once via `recover_audio_device()`;
     *  if that fails too the device is dropped and the capture pump
     *  stays off for the rest of the session. */
    void pump_audio_capture() noexcept;

    /** Republish the devices' own counters into the engine's `Stats`.
     *
     *  Called from the tick thread.  The device owns the detailed
     *  bookkeeping; the engine only republishes the numbers a host
     *  watching a live session needs. */
    void publish_audio_device_counters() noexcept;

    /** Try to bring a failed capture device back.
     *
     *  Closes the broken device, reopens it from the same id and
     *  restarts the capture pump.  Returns false when the device could
     *  not be reopened — the caller then stops the pump for good. */
    bool recover_audio_device() noexcept;

    /** Write the decoded PCM to the playback device.
     *
     *  Called from the receive path, right after the host's own
     *  callbacks.  A no-op when no playback device is configured, when
     *  the host disabled the device path
     *  (`EngineConfig::audio_sink_pump`), or when the device refuses
     *  the block.
     *
     *  The write is **additional** to the host callbacks, not a
     *  replacement: `set_on_audio_frame()` keeps firing. */
    void write_audio_to_sink(const float* pcm,
                             std::size_t samples_per_channel,
                             std::uint16_t channels) noexcept;

    /** Report the playback device's progress to the 3A's render
     *  reference.
     *
     *  The echo canceller needs to know where in the *played-out*
     *  signal the capture sits, so the reference has to follow the
     *  device's **cumulative played-sample count** — not "the samples
     *  were handed over".  The device's count is cumulative and the
     *  3A's `set_render_delivered()` accumulates, so the engine
     *  reports the **delta** since the last report.
     *
     *  A no-op when no playback device is configured: without a device
     *  the host's own callback path reports the reference, which is
     *  the pre-D1 behaviour. */
    void report_playback_progress_to_3a() noexcept;

    // ---- DTMF (v1.2.0, session capability plan D1–D4) ----------------
    //
    // The two private helpers of the DTMF plane.  They live in
    // `src/engine/src/engine_dtmf.cpp`; they are declared here so the
    // other engine TUs (the SDP builder and the inbound RTP demux)
    // can reach them.

    /** Resolve the RFC 4733 codec from the registry's DTMF slot.
     *
     *  A no-op when `config_.dtmf_enabled` is false (DTMF is off by
     *  default, decision OD-B) or when the plugin is not registered —
     *  a missing codec degrades the DTMF path, it does not fail the
     *  engine. */
    void resolve_dtmf_codec() noexcept;

    /** Handle one inbound telephone-event payload.
     *
     *  Decodes the payload, accumulates the event duration across the
     *  repeats RFC 4733 §2.5.1.2 describes, and reports the completed
     *  event through `on_dtmf_`.
     *
     *  @param ssrc     The SSRC of the stream the payload arrived on
     *                  (the accumulator is per-SSRC).
     *  @param payload  The four-byte telephone-event header. */
    void handle_dtmf_payload(std::uint32_t ssrc,
                             core::ByteSpan payload) noexcept;

    // ---- The remote-desktop control channel (plan G1 / G2) ----------------
    //
    // The engine-side plumbing around the seam-resolved
    // `plugins::IControlChannel`.  The channel itself lives in `Impl`;
    // these are the things the engine does with it.

    /**
     * @brief Resolve the control channel through the registry seam.
     *
     * Called once, from `init_modules_once()`.  A no-op when
     * `EngineConfig::control_channel_name` is empty (the default — no
     * control plane).
     *
     * An unknown factory id, or a transport the session cannot
     * provide, is a **hard error**: the engine does not silently
     * downgrade (a host that asked for G2's separate congestion-control
     * domain must be told when it did not get one).
     */
    uint32_t resolve_control_channel() noexcept;

    // ---- The QoE collector (plan J3 / J6) --------------------------------

    /**
     * @brief Resolve the QoE collector through the registry seam.
     *
     *  Called from `init_modules_once()`.  Resolution is **not** fatal
     *  when the collector is simply **not wanted**: an empty
     *  `EngineConfig::qoe_collector_name` is the explicit opt-out, the
     *  metrics are then not measured and `Stats::qoe` carries only the
     *  frame counters.
     *
     *  It is also not fatal when the **default** id (`"rd-qoe"`) names
     *  a module that is not in this build: the `rd_qoe` module is
     *  optional by construction, and "this build has no QoE module" is
     *  a property of the build, not a mistake by the host.  The engine
     *  degrades gracefully (with a warning) instead of failing
     *  `open()`.
     *
     *  A *named* id that does not resolve IS an error — the engine does
     *  not silently fall back, because a typo'd id would otherwise mask
     *  an integrator error.
     */
    uint32_t resolve_qoe_collector() noexcept;

    /**
     * @brief Resolve the render clock through the registry seam (v1.3 Q6).
     *
     * The correction *policy* lives in the `video_sync` module, and the
     * engine may not name a concrete module (Layout Invariant 4 /
     * ADR-025).  So the engine resolves a
     * `plugins::IVideoSyncController` through the registry's video-sync
     * slot, whose default id is the built-in `"render-clock"`.
     *
     * The module is **optional**: a build without it has no factory
     * under the default id, and that is *not* an error — the picture is
     * simply presented unchanged, which is exactly what the pre-v1.3
     * engine did.  The engine degrades gracefully (with a warning)
     * instead of failing `open()`.
     *
     * A *named* id that does not resolve IS an error — the engine does
     * not silently fall back, because a typo'd id would otherwise mask
     * an integrator error.
     */
    uint32_t resolve_video_sync_controller() noexcept;

    /**
     * @brief Report that a frame reached the viewer.
     *
     *  The engine's single choke point for "the picture is on the
     *  screen": it feeds the QoE collector's end-to-end latency
     *  (plan item J3) and its presented frame rate.
     *
     *  @param capture_ts_us  the frame's capture timestamp, on the local
     *                        timeline.
     *  @param frame_id       the frame's sequence number.
     *  @param source_fps     the source frame rate, or 0 when unknown.
     */
    void note_frame_presented(std::int64_t capture_ts_us,
                               std::uint64_t frame_id,
                               double source_fps) noexcept;

    /**
     * @brief Report that the pipeline dropped a frame.
     *
     *  Feeds the QoE collector's drop counter (plan item J3).
     */
    void note_frame_dropped(std::uint64_t count = 1) noexcept;

    /**
     * @brief Report that the picture stood still.
     *
     *  Feeds the QoE collector's freeze metric (plan item J6).  The
     *  *detection* is owned by the `video_stats` module — the engine
     *  only carries the finding to the collector, which is the only
     *  party that can see both.
     *
     *  @param duration_ms  how long the picture stood still, in
     *                      milliseconds.  Negative values are ignored.
     */
    void note_freeze(std::int64_t duration_ms) noexcept;

    /**
     * @brief Report the sharpness of a presented picture.
     *
     *  Feeds the QoE collector's sharpness proxy (plan item J3).  The
     *  *computation* is the collector's — the engine only carries the
     *  pixels to it, because the engine is the only party that holds
     *  the decoded luma plane.
     *
     *  @param luma    the luma plane's first pixel.
     *  @param stride  the row stride in bytes.
     *  @param width   the picture width.
     *  @param height  the picture height.
     *  @return the sharpness that was computed (0 when not measured).
     */
    double note_sharpness(const std::uint8_t* luma,
                          std::size_t stride,
                          std::size_t width,
                          std::size_t height) noexcept;

    /**
     * @brief Put the channel's queued messages on the wire.
     *
     *  Called from `tick()`.  The transport is chosen by the session's
     *  configuration:
     *
     *    - the **control stack's raw-UDP path** (plan G2) when the
     *      profile asked for a separate control stack;
     *    - the **DTLS application-data seam** (plan G1) otherwise.
     *
     *  A transport that cannot take the bytes yet leaves the message
     *  queued, so nothing is lost. */
    void flush_control_channel() noexcept;

    /**
     * @brief Hand one framed message to the transport.
     *
     *  The **sink** the control channel writes through: the DTLS
     *  app-data seam or the control stack's raw-UDP path.
     */
    plugins::Status send_control_bytes(core::ByteSpan bytes) noexcept;

    /** Create the control plane's DataChannel on first use (v1.5,
     *  p3-webtransport-pr).
     *
     *  Lazy because the control channel is resolved inside `open()`,
     *  before the engine is open, while `create_data_channel()` requires
     *  an open engine.  The channel is created with
     *  `EngineConfig::control_channel_reliability` and
     *  `EngineConfig::control_channel_max_packet_lifetime_ms`, so a
     *  partial-reliability mode gives the control plane a per-message
     *  lifetime: an old input event expires and the newest one gets the
     *  bandwidth, while the channel itself stays open.
     *
     *  @return true when the channel exists afterwards. */
    bool ensure_control_datachannel() noexcept;

    /** Feed the control-path bytes that were parked by the inbound
     *  callback into the channel's framing.
     *
     *  The DataChannel control transport delivers inbound bytes from
     *  inside the outbound `send()` (a synchronous loopback does), while
     *  the sender holds `channel_mutex`; feeding the framing there would
     *  take the same non-recursive lock twice.  So the callback parks the
     *  bytes and this method, called from the tick after the send
     *  returned, feeds them.
     *
     *  @return the number of parked buffers fed. */
    std::size_t drain_control_inbound_bytes() noexcept;

    /** Feed the bytes that arrived on the control path into the
     *  channel.
     *
     *  Called from the transport's receive path (or from `tick()` for
     *  the DTLS path, which is drained there). */
    void on_control_bytes(std::span<const std::uint8_t> bytes) noexcept;

    /** Deliver the control messages that have arrived to the host.
     *
     *  Called from `tick()`, on the engine's thread.  The messages are
     *  queued by the receive path (which may run on the ARQ thread)
     *  and delivered here, so the host's callback always runs on the
     *  engine's thread and never under a lock. */
    void drain_control_messages() noexcept;

    /** Judge the dead-man watchdog once (plan G6).
     *
     *  Called at the tail of `drain_control_messages()`, once per tick.
     *  It is a no-op unless `EngineConfig::deadman_enabled` is set and
     *  the control channel is active (no heartbeat path → no judgement,
     *  so no false trip).  The trip and the recovery each fire exactly
     *  once, through `set_on_deadman()`. */
    void poll_deadman() noexcept;

    /** The transport the control channel uses, or nullptr when there is
     *  none (the engine is closed, or the session has no usable
     *  control path).
     *
     *  The two shapes are different enough that the engine cannot
     *  abstract over them behind one interface: the raw-UDP path
     *  *sends to a peer endpoint*, while the DTLS path *encrypts into
     *  the session's outbound record queue*.  So the engine asks which
     *  one it has and branches. */
    enum class ControlTransport { kNone, kDtlsAppData, kRawControl, kDataChannel };

    [[nodiscard]] ControlTransport control_transport() const noexcept;

    /** Whether the DTLS backend can carry ApplicationData (ct=23).
     *
     *  The DTLS app-data seam (plan G1) needs a backend that can
     *  encrypt and decrypt application-data records.  Not every backend
     *  can: the ones that inherit the seam's default `send_app_data()`
     *  accept the bytes and drop them.
     *
     *  A host that asked for the app-data seam on such a backend gets
     *  an **explicit error at open() time**, not a control channel that
     *  accepts messages and silently loses them. */
    [[nodiscard]] bool dtls_can_carry_app_data() const noexcept;

    /** Emit the queued DTMF events (RFC 4733 §2.5).
     *
     *  The tick loop calls this; it emits the repeats of the event in
     *  progress and closes it with the end-of-event bit.  A no-op when
     *  nothing is queued. */
    void pump_dtmf_tx() noexcept;

    /** Build, protect and enqueue one telephone-event RTP packet.
     *
     *  @param code        The RFC 4733 event code.
     *  @param duration_ms  The duration the packet reports.
     *  @param end          True for the packet that closes the event.
     *  @param marker       True for the first packet of the event
     *                      (RFC 4733 §2.2.2).
     *  @return false when the packet could not be built or sent. */
    bool emit_dtmf_packet(std::uint8_t code, std::uint16_t duration_ms,
                          bool end, bool marker) noexcept;

    /** Phase 6 — create the SRTP context, open the DTLS session
     *  (skipping Rule 2 raw-UDP-ARQ strategies where `impl_->dtls`
     *  is null by design), and wire the ICE recv / error callbacks.
     *  Returns `kDtlsOpenFailed` when `dtls_->open()` reports a
     *  failure, or `kEngineInternal` when the media stack requires
     *  DTLS (webrtc-classic) but the user-supplied `cfg.dtls_name`
     *  did not resolve to a registered factory. */
    uint32_t init_dtls_handshake() noexcept;

    static void default_on_error(uint32_t err, std::string_view msg) noexcept;

    /** One-time module initialisation shared by pre_open() and the
     *  "modules not yet created" branch of open().
     *
     *  Builds the ICE transport + BWE + Scheduler + Audio3A + Codec +
     *  SRTP + DTLS, applies pre-open config through the plugin seam, and
     *  wires ICE recv callbacks.  Does NOT call ice_t_->open() — callers
     *  decide when to start ICE gathering (pre_open leaves it for a later
     *  open(); open() calls it immediately after).
     *
     *  @return 0 on success, or a non-zero plugins::Status-derived code on
     *          failure (0x1FFF = transport, 0x2000 = DTLS, 0x1A00 = audio3a,
     *          etc.).  On failure, partial state is rolled back enough to
     *          leave the engine re-callable. */
    uint32_t init_modules_once() noexcept;
};

/**
 * @brief The current platform's default device policy (read-only).
 *
 * A value type carrying the four default backend plugin ids the engine
 * would resolve for `EngineConfig::video_capture_name = "auto"`
 * (v1-device-policy D3).  A host that wants to print or reason about the
 * defaults reads this through `NimRTCEngine::default_device_policy()`.
 *
 * An empty string means "no default on this platform".  The audio fields
 * are **reserved**: the engine has no audio-device layer yet (D1), so
 * they are always empty until D1 lands.
 */
struct NIMRTC_API_STABLE DevicePolicyInfo {
    /** Default screen-capture backend plugin id. */
    std::string screen_capture_backend;
    /** Default camera backend plugin id. */
    std::string camera_capture_backend;
    /** Default audio-capture device plugin id (reserved, empty until D1). */
    std::string audio_capture_backend;
    /** Default audio-playback device plugin id (reserved, empty until D1). */
    std::string audio_playback_backend;
};

} // namespace nimrtc::engine

#endif // NIMRTC_ENGINE_ENGINE_HPP
