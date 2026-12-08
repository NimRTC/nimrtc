/**
 * @file src/engine/src/engine_video_state.hpp
 * @brief PRIVATE engine collaborator: the video plane's per-engine state.
 *
 * Architecture remediation plan §4.3 (D1 — engine split): this state used
 * to live as thirty-odd loose members inside `NimRTCEngine::Impl`, which
 * made the engine's internal header a catch-all and scattered one
 * feature's state across the file.
 *
 * This header is PRIVATE: it is not installed and no public header
 * includes it (Layout Invariant 4).
 *
 * ## What lives here
 *
 *   - the **send** state: the keyframe-pending flag, the outbound
 *     counters and the zero-copy counters;
 *   - the **receive** state: the negotiated codec / payload type, the
 *     payload-type routing table, the receive counters and the
 *     "the peer offered a codec we cannot decode" flags;
 *   - the **RTCP feedback** state: the remote video SSRC, our feedback
 *     SSRC and the queue of pending feedback reports;
 *   - the **quality statistics** bridge (the `nimrtc::video_stats` sink);
 *   - the **ref-frame timeline** table (the local ref-frame → capture
 *     timestamp registry);
 *   - the video half of the outbound Sender Report counters.
 *
 * ## Threading
 *
 * `negotiated_video_pt` is an atomic: the negotiation runs on the
 * signalling thread while the encoder callback that stamps the outbound
 * RTP header runs on another.  Everything else follows the engine's
 * serialisation contract.
 */
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>

#include <nimrtc/plugins/video_pipeline.hpp>

#include "audio_routing.hpp"
#include "bandwidth_allocation.hpp"
#include "engine_capture_cadence.hpp"
#include "engine_capture_reconnect.hpp"
#include "engine_feedback_guard.hpp"
#include "engine_gpu_mailbox.hpp"
#include "engine_rate_window.hpp"
#include "engine_ref_frame_table.hpp"
#include "engine_render_state.hpp"
#include "engine_stage_timing.hpp"
#include "video_codec_config.hpp"
#include "video_negotiation.hpp"
#include "video_render_path.hpp"
#include "video_simulcast_negotiation.hpp"
#include "video_stats_bridge.hpp"
#include "video_stream_set.hpp"

namespace nimrtc::engine::detail {

// ---------------------------------------------------------------------------
// The SVC receive gate (r6-svc-receive-vp9) — the inline half
// ---------------------------------------------------------------------------
//
// The engine must not depend on the vp9 module (ADR-025: the vp9 module
// is not on the L4 exception list), so the receive gate parses just the
// spatial layer id inline — the ~10 lines of wire layout the gate needs
// — while the vp9 module owns the authoritative full parse of the
// payload descriptor and the SS structure (`nimrtc/vp9/svc.hpp`).  The
// two agree on the layer-info octet: |TID(7-5)|U(4)|SID(3-1)|D(0)|,
// right after the optional picture-id octets (draft-ietf-payload-vp9
// §4.2).

/** The VP9 payload-descriptor first-octet bits the gate needs. */
inline constexpr std::uint8_t kSvcPictureIdPresent    = 0x80;  // I
inline constexpr std::uint8_t kSvcLayerIndicesPresent = 0x20;  // L

/** The spatial layer id of a VP9 payload, parsed inline.
 *
 *  Returns nullopt when the payload carries no layer-info octet (a
 *  single-layer frame — the gate treats it as the base layer) and on
 *  truncation.  The SID is bits 3-1 of the layer-info octet. */
inline std::optional<std::uint8_t> svc_spatial_layer_of(
    core::ByteSpan payload) noexcept {
    if (payload.empty()) return std::nullopt;
    const std::uint8_t first = payload[0];
    if ((first & kSvcLayerIndicesPresent) == 0) return std::nullopt;
    std::size_t off = 1;
    if ((first & kSvcPictureIdPresent) != 0) {
        if (off >= payload.size()) return std::nullopt;
        const std::uint8_t pid = payload[off++];
        if ((pid & 0x80) != 0) {          // M — a second picture-id octet
            if (off >= payload.size()) return std::nullopt;
            ++off;
        }
    }
    if (off >= payload.size()) return std::nullopt;
    return static_cast<std::uint8_t>((payload[off] >> 1) & 0x07);
}

/** Whether a frame of spatial layer `sid` is decoded when the requested
 *  maximum layer is `max_layer`.
 *
 *  VP9 SS inter-layer dependency is a chain (layer i depends on i-1), so
 *  the dependency closure of the request is {0..max_layer}: ancestors
 *  must decode, higher layers must not (pure waste). */
inline bool svc_decode_allows(std::uint32_t max_layer,
                              std::uint8_t sid) noexcept {
    return static_cast<std::uint32_t>(sid) <= max_layer;
}

/** The stats name of a spatial layer, matching the R4 `active_rid`
 *  shape: "sp0", "sp1", ... */
inline std::string svc_spatial_layer_name(std::uint8_t sid) noexcept {
    return "sp" + std::to_string(sid);
}

/** The receive-side VP9 SVC state (r6-svc-receive-vp9).
 *
 *  The requested maximum spatial layer and the per-layer decode
 *  accounting.  The gate itself is the receiver frame callback the
 *  engine re-wires when it is armed (`engine_video_streams.cpp`); this
 *  struct is the state the wrapper reads and writes. */
struct SvcReceiveState {
    /** The highest spatial layer currently requested (0 = base only). */
    std::uint32_t max_layer = 0;

    /** True once the receive gate is armed (the gating wrapper is
     *  installed on the receiver).  Arming again is idempotent. */
    bool armed = false;

    /** True once a frame carrying a layer-info octet was seen.  Gates
     *  the stats naming: no layer info, no SVC reporting. */
    bool saw_layer_info = false;

    /** Decoded frames per spatial layer (index = SID, 3 bits → 0..7). */
    std::array<std::uint64_t, 8> decoded_per_layer{};

    /** The highest spatial layer seen on the wire (0xFF = none yet).
     *  Sizes the per-layer stats vector to the stream's layer range. */
    std::uint8_t highest_sid_seen = 0xFF;

    /** Frames rejected because their spatial layer exceeded the request. */
    std::uint64_t frames_rejected = 0;

    /** The total decoded frames (the sum of `decoded_per_layer`). */
    std::uint64_t decoded_total() const noexcept {
        std::uint64_t n = 0;
        for (const std::uint64_t v : decoded_per_layer) n += v;
        return n;
    }
};

/** The video plane's per-engine state. */
struct VideoState {
    // ---- Video counters (v1.1 V1, cumulative since open()) ------------
    std::uint64_t video_frames_sent       = 0;
    std::uint64_t video_packets_sent      = 0;
    std::uint64_t video_bytes_sent        = 0;
    std::uint64_t video_frames_received   = 0;
    std::uint64_t video_nack_seqs_queued  = 0;
    std::uint64_t video_keyframes_q       = 0;
    std::uint64_t video_feedback_applied  = 0;
    std::uint64_t video_keyframes_applied = 0;

    // ---- RTCP feedback, broken down by type (plan Track S / S4) -------
    //
    // `video_feedback_applied` above is a single total, so a host that
    // sees it climb cannot tell *what the peer is asking for*.  The
    // counters below say it: a peer that sends PLIs and no NACKs has a
    // different problem from one that sends NACKs and no PLIs, and the
    // two call for different fixes.
    //
    // The two directions are kept apart because they describe opposite
    // things:
    //
    //   * `..._rx_*` — feedback the peer sent us, about *our* outbound
    //     stream.  A PLI here means "I could not decode what you sent".
    //     This is our *transmit* loss.
    //   * `..._tx_*` — feedback we sent the peer, about *its* inbound
    //     stream.  A NACK here means "your packets are arriving
    //     damaged".  This is the *receive* path's loss.
    //
    // The names follow the same convention as the rest of the surface:
    // `_rx_` is what arrived, `_tx_` is what went out.

    /** Key-frame requests (PLI) the peer sent us. */
    std::uint64_t video_feedback_rx_pli  = 0;
    /** Full intra requests (FIR) the peer sent us. */
    std::uint64_t video_feedback_rx_fir  = 0;
    /** NACKs (retransmission requests) the peer sent us. */
    std::uint64_t video_feedback_rx_nack = 0;
    /** REMB (bandwidth estimate) messages the peer sent us. */
    std::uint64_t video_feedback_rx_remb = 0;
    /** transport-cc (RFC 8888) reports the peer sent us. */
    std::uint64_t video_feedback_rx_transport_cc = 0;

    // The `_tx_` side is deliberately shorter: the engine's outbound
    // video feedback can only carry a NACK (the receiver's loss report)
    // or a PLI (the receiver's key-frame request).  It never emits a FIR
    // or a REMB, so counters for them would never move.
    /** Key-frame requests (PLI) we sent the peer. */
    std::uint64_t video_feedback_tx_pli  = 0;
    /** NACKs (retransmission requests) we sent the peer. */
    std::uint64_t video_feedback_tx_nack = 0;

    // ---- The receive-side feedback bound (v1.3 plan Q4 / video plan T2) --
    //
    // The receiver used to *merge* its feedback into one pending report
    // without a bound, so a lossy peer could make the feedback grow
    // without limit.  The bound itself — and every counter that makes it
    // observable — lives in the `feedback_guard` collaborator below;
    // the engine publishes the guard's counters through `Stats`.
    //
    // The two *doors* are counted separately, because they mean
    // different things: the loss door says "the network dropped a
    // picture", the decode-failure door says "the decoder cannot
    // decode what it is being sent".  The two call for completely
    // different fixes, and before Q4 they vanished into the same
    // merged report.

    // ---- Video zero-copy counters (Phase 3 / C3) ------------------------
    //
    // `video_zero_copy_frames` counts the frames that took the GPU path
    // (the engine handed the native handle to the codec instead of
    // staging CPU pixels).  `video_zero_copy_fallbacks` counts the frames
    // that carried a GPU handle but could NOT take the zero-copy path —
    // either the codec does not support it, or `encode_zero_copy()`
    // returned an error.  The two counters make the flag observable: a
    // host that turns `EngineConfig::video_zero_copy` on can see whether
    // the path is actually being taken.
    std::uint64_t video_zero_copy_frames    = 0;
    std::uint64_t video_zero_copy_fallbacks = 0;

    // ---- Video receive-side delivery path (remote-desktop plan E1) -------
    //
    // Which route a decoded frame takes from the decoder to the sink.
    // Decided ONCE, at `open()` time, from the decoder's
    // `supports_zero_copy_decode()` and the sink's
    // `supports_gpu_render()` / `supports_cpu_render()` — see
    // `src/engine/src/video_render_path.hpp` for the rule and for why
    // it lives in a pure, unit-tested function.
    //
    // `kGpuSurface` means the decoder hands back a native surface and
    // the sink presents it (no host copy).  `kCpuStaging` is the
    // universal fallback.  `kIncompatible` means neither path is
    // possible — the engine reports `kVideoSinkIncompatible` at
    // `open()` time and the receive pipeline renders nothing.
    detail::VideoRenderPath video_render_path = detail::VideoRenderPath::kCpuStaging;

    /** The decoder's zero-copy decode output pool, when the GPU path is
     *  in use.  The engine acquires a surface from it per frame and
     *  hands it to the sink.  Null when the GPU path is not in use. */
    std::shared_ptr<plugins::GpuBufferPool> video_decode_pool;

    /** The receive-side zero-copy counters.  `video_rx_gpu_frames` counts
     *  the frames that reached the sink as a GPU surface;
     *  `video_rx_cpu_frames` counts the frames that were staged to host
     *  memory first.  The two make the decision observable from the
     *  outside — a host that expects the GPU path can see whether it is
     *  actually being taken. */
    std::uint64_t video_rx_gpu_frames = 0;
    std::uint64_t video_rx_cpu_frames = 0;

    // ---- Video capture counters (remote-desktop plan A11) --------------
    //
    // The capture device owns the detailed bookkeeping (the seam's
    // `CaptureStats`); the engine republishes the numbers a host
    // watching a live session needs.  All cumulative since open().
    std::uint64_t video_capture_frames        = 0;  // frames captured by the device
    std::uint64_t video_capture_frames_pumped = 0;  // frames handed to the encoder
    std::uint64_t video_capture_dropped       = 0;  // queue-overflow drops
    std::uint64_t video_capture_device_errors = 0;  // device-lost / read errors
    std::uint64_t video_capture_restarts      = 0;  // times the device was reopened
    std::uint64_t video_capture_format_changes = 0; // negotiated format changed
    std::uint64_t video_capture_bytes_copied  = 0;  // CPU<->GPU bytes (0 = zero-copy)
    // v1-device-policy D4: device-list changes, cumulative since open().
    // Each "removed" or "added" event counts once.  Distinct from
    // `video_capture_restarts` — this counts the physical world changing;
    // `restarts` counts the engine reopening the device.
    std::uint64_t video_capture_device_changes = 0;

    // ---- Zero-copy rejection (remote-desktop plan B10) -----------------
    //
    // `video_zero_copy_frames` counts the frames that reached the encoder
    // as a native GPU surface (no CPU readback); `video_zero_copy_rejected`
    // counts the ones the selected encoder could not consume.  The two
    // together say whether the zero-copy path is actually working.
    std::uint64_t video_zero_copy_rejected = 0;

    // The number of frames that went through the CPU staging path (the
    // complement of `video_zero_copy_frames`).
    std::uint64_t video_staged_frames = 0;

    // ---- Codec telemetry counters (remote-desktop plan B15) ------------
    //
    // The codec's own `VideoCodecStats` carries the authoritative numbers;
    // this tracks the engine-side failures the codec cannot see (a frame
    // that never reached it).
    std::uint64_t video_codec_errors = 0;

    // ---- Video send pipeline state -------------------------------------
    // Tracks whether the next encoded frame is a keyframe (forced by
    // force_keyframe() or signalled by the codec).  Consumed by the sender's
    // packet callback to set kVideoKeyframe priority on the marker packet.
    std::atomic<bool> video_keyframe_pending_{false};

    // ---- RTCP feedback state (v1.1 Q3) --------------------------------
    //
    // The feedback loop has two halves:
    //
    //   outbound  receiver detects a loss -> the receiver plugin encodes a
    //             NACK / PLI -> the engine protects it (SRTCP) and sends it.
    //             The RTCP *sender* SSRC identifies us; the *media* SSRC is
    //             the peer's video stream the feedback is about.
    //
    //   inbound   the peer sends a NACK / PLI -> the engine hands the bytes
    //             to the sender plugin -> retransmission / forced IDR.
    //
    // `remote_video_ssrc_` is learned from the inbound RTP stream (the peer
    // picks its own SSRC; our config only carries the *expected* one), so
    // the NACK we send points at the right media source.
    std::uint32_t remote_video_ssrc_    = 0;
    /** Our own SSRC as the sender of the RTCP feedback (RFC 3550 §6.1). */
    std::uint32_t video_feedback_ssrc_  = 0;
    /** Feedback reports waiting to be put on the wire.  The receiver
     *  raises them from inside the ICE receive path, so the engine queues
     *  them and sends them from `tick()` — the same place the Sender
     *  Report is sent from.  Re-entering the transport's send() from
     *  inside its recv() would be a needless risk.
     *
     *  v1.3 Q4: the pending report is no longer held here.  It lives in
     *  the `feedback_guard` collaborator below, which owns the bound on
     *  what may go out (the NACK cap, the PLI rate limit and the report
     *  age) — this state only carries the *counters* that make the bound
     *  observable. */
    detail::FeedbackGuard feedback_guard;

    /** The last moment a *decoder-driven* key-frame request went out.
     *
     *  A frame the decoder refused (a P-frame whose reference never
     *  arrived, or a picture whose parameter sets the decoder never
     *  saw) is the receiver's signal that it needs a new IDR — but the
     *  failure repeats on *every* subsequent P-frame, so an
     *  unthrottled request would be a PLI storm.
     *
     *  v1.3 Q4: the *global* throttle now lives in the feedback guard
     *  (`feedback_guard`), which covers both doors.  This field stays
     *  as the decode-failure door's own throttle: it keeps the log
     *  quiet, because the failure repeats on every P-frame and an
     *  unthrottled path would log once per frame. */
    std::int64_t video_last_decode_keyframe_us = 0;

    // ---- Negotiated payload-type routing (B-4) -------------------------
    //
    // The payload types the peer declared on the video m-line of its
    // description, and which we therefore accept on the wire.
    std::map<std::uint8_t, AudioPayloadRoute> video_pt_routes;

    /** The negotiated video codec and payload type (C9 / C11) — see
     *  `src/engine/src/video_negotiation.hpp` for the shape and for what
     *  "negotiated" means.  The video side is the counterpart of
     *  `negotiated_audio_pt`, but it carries the codec identity
     *  and the fmtp as well, because the video fmtp is what the
     *  receiver needs in order to interpret the bitstream. */
    VideoNegotiationResult negotiated_video;

    /** The negotiated video payload type, mirrored into an atomic.
     *
     *  The negotiation runs on the signaling thread while the packet
     *  path (the encoder callback that stamps the outbound RTP header)
     *  runs on another, so the number the wire uses is published
     *  through an atomic rather than read from the struct.  0 means
     *  "nothing was negotiated" — the caller then falls back to its
     *  locally configured payload type. */
    std::atomic<std::uint8_t> negotiated_video_pt{0};

    // ---- The RFC 4588 retransmission stream (v1.3 plan Q3) ------------
    //
    // RTX is *negotiated*, so it is optional: a peer that offers no RTX
    // payload type keeps working exactly as before (the sender re-sends
    // the original packet; the receiver never unwraps anything).
    //
    // The fields below describe the retransmission stream:
    //
    //   * `rtx_payload_type` — the payload type the retransmissions
    //     travel on.  RFC 4588 §4.1 requires it to differ from the
    //     media one, and the `apt=` parameter names the media one.
    //   * `rtx_ssrc` — the retransmission stream's own SSRC.  RFC 4588
    //     §5.2 wants it distinct from the media SSRC, and the SDP
    //     declares the pair through `a=ssrc-group:FID`.
    //   * `rtx_negotiated` — whether the peer actually agreed to the
    //     retransmission stream.

    /** The negotiated retransmission payload type, or 0 when RTX was
     *  not negotiated.
     *
     *  One number serves **both** directions: RFC 8843 (Unified Plan)
     *  gives an m-section a single payload-type list, so the
     *  retransmission payload type is a property of the m-section, not
     *  of a direction.  The `apt=` parameter then says which payload
     *  type *within* the section the retransmission protects. */
    std::uint8_t  rtx_payload_type = 0;

    /** Our own retransmission SSRC, or 0 when RTX was not negotiated.
     *
     *  This is the SSRC *we* put on the wire; the peer's retransmission
     *  SSRC is a different number and is learned from the peer's
     *  `a=ssrc-group:FID` line. */
    std::uint32_t rtx_ssrc = 0;

    /** True once the peer agreed to the retransmission stream. */
    bool rtx_negotiated = false;

    /** The peer's retransmission SSRC — the one the peer retransmits
     *  *its* media on, learned from the peer's `a=ssrc-group:FID` line
     *  (RFC 5576 §4.2).  0 when the peer advertised no such line.
     *
     *  It is not needed to unwrap a retransmission (the OSN carries the
     *  original's sequence number), but it *is* needed to recognise the
     *  peer's retransmission packets: they arrive on this SSRC, and the
     *  inbound path routes them by payload type *and* by SSRC so that a
     *  peer that reuses a payload type across streams cannot smuggle a
     *  retransmission into the wrong one. */
    std::uint32_t remote_rtx_ssrc = 0;

    /** Retransmission packets we put on the wire. */
    std::uint64_t rtx_packets_sent = 0;

    /** Retransmission packets we received and unwrapped. */
    std::uint64_t rtx_packets_received = 0;

    /** The video codec family this session uses.
     *
     *  Resolved once when the video plugins are created (see
     *  `init_video_plugins()`), from the instantiated
     *  `IVideoCodec::kind()`.  The SDP layer reads it to name the
     *  `a=rtpmap:` encoding and to emit the matching `a=fmtp:` body;
     *  the negotiation layer reads it to decide whether the peer's
     *  offered encoding is one this session can decode.
     *
     *  `kUnknown` means "no video codec" — the session has no video
     *  m-line at all. */
    VideoCodecFamily video_codec_family = VideoCodecFamily::kUnknown;

    /** The effective RTP payload type of the video stream.
     *
     *  Resolved from the host's configured payload type and the codec
     *  family (see `detail::resolve_payload_type`).  This is the number
     *  the offer advertises, the answer echoes, and the outbound RTP
     *  header stamps. */
    std::uint8_t video_payload_type = 0;

    // ---- Video quality statistics (Phase 4.2 / D2) --------------------
    //
    // The engine drives the `nimrtc::video_stats` sink from the receive
    // pipeline: a frame arriving from the receiver is `on_frame_received`,
    // a successful decode is `on_frame_decoded`, a frame handed to the
    // sink is `on_frame_rendered`, and the drops the pipeline reports are
    // `on_frame_dropped`.
    //
    // The sink lives here (not in the engine class) because it is
    // per-session state that outlives a single callback, and because the
    // `stats()` accessor has to be callable from a `const` method.
    //
    // The bridge owns the sink and makes the module dependency optional
    // (see `video_stats_bridge.hpp`).
    VideoStatsBridge video_stats;

    /** The video receiver's `frames_incomplete` counter as of the last
     *  observation, and the value it had the previous time.
     *
     *  The receiver plugin reports *cumulative* counters, so the
     *  per-interval drop count is the difference between two snapshots.
     *  The engine polls the receiver in `tick()` (the receiver has no
     *  push-style drop callback) and feeds the difference into the
     *  statistics sink as `kJitterBufferTimeout` drops.
     *
     *  A frame that never assembled because its packets were lost is
     *  exactly a jitter-buffer timeout from the caller's point of view:
     *  the media never became a frame. */
    std::uint64_t video_jb_incomplete_frames    = 0;
    std::uint64_t video_jb_incomplete_frames_prev = 0;

    /** The negotiation concluded that we cannot decode the peer's video.
     *
     *  Set when every payload type the peer offered names an encoding
     *  NimRTC has no decoder for (the video counterpart of A-9 / B-4).
     *  The receive track is then disabled and the answer rejects the
     *  video m-line (RFC 3264 §6.1: port 0, no format list). */
    bool video_rx_disabled = false;

    /** The "the peer offered a video codec we cannot decode" error has
     *  already been reported to the host.  Reported once per
     *  negotiation, not once per packet. */
    bool video_codec_unsupported_reported = false;

    // ---- Ref-frame timeline map (v1.1 T1/T2, UNSTABLE) -----------------
    //
    // Local registry: ref_frame id (== VideoSourceFrame::frame_seq) ->
    // capture_ts_us.  Bounded; insertion-order drives eviction so the
    // registry cannot grow without bound.  Single-threaded by engine
    // contract (same as sr_tracker); no locking.
    //
    // The table is a collaborator class of its own
    // (`detail::RefFrameTable`): it owns its storage and knows nothing
    // about the engine, so it can be reasoned about — and tested — on
    // its own.  Phase 3 replaced a `std::map` + a `std::deque` pair
    // with it, because those allocated twice per sent frame, forever.
    RefFrameTable ref_frames;

    // ---- The video half of the outbound Sender Report ------------------
    std::uint32_t video_rtp_timestamp   = 0;
    std::uint32_t video_packet_count    = 0;
    std::uint32_t video_octet_count     = 0;

    // ---- Video: the send instant of the last video packet --------------
    //
    // The video counterpart of `audio_last_send_unix_us`.  The video
    // path stamps the abs-send-time extension (ADR-017) on every
    // outbound video packet; the Sender Report for the video stream
    // reuses the same instant so the report's NTP field denotes the
    // exact send instant of the packet whose RTP timestamp it
    // carries — the same pairing the audio path already had.  Without
    // it the video stream's timeline reconstruction inherits the
    // report-cadence bias the audio path fixed.
    //
    // Zero means "no packet sent yet".
    std::int64_t video_last_send_unix_us = 0;

    // ---- The capture → engine pump (remote-desktop plan A10) -------------
    //
    // The pump pops frames from the capture device's bounded queue and
    // drives them through the encoder **on the tick thread**.  The
    // counters below make the pump observable: a host that expects an
    // automatic stream sees `video_capture_pumped_frames` move; a
    // session where the pump never runs sees it stuck at zero, which
    // is the difference between "the device produced nothing" and
    // "the pump is not wired".

    /** Frames the pump took from the capture device and pushed onto the
     *  wire. */
    std::uint64_t video_capture_pumped_frames = 0;

    /** Frames the pump took but could not encode (or could not push). */
    std::uint64_t video_capture_pump_errors = 0;

    /** Metadata-only frames the pump skipped (no pixels to encode). */
    std::uint64_t video_capture_pumped_metadata = 0;

    // ---- The pump's view of the device's own counters ------------------
    //
    // The device's counters (`plugins::CaptureStats`) are cumulative, so
    // the pump keeps the baseline it has already accounted for and
    // publishes the *delta*.  Without the baseline a plain comparison
    // would either fire on every tick (the counters only grow) or
    // underflow after a device restart (they restart from zero).

    /** The device's error counter as the pump last saw it. */
    std::uint64_t capture_seen_device_errors = 0;

    /** The device's captured-frame counter as the pump last saw it. */
    std::uint64_t capture_seen_frames_captured = 0;

    /** The device's dropped-frame counter as the pump last saw it. */
    std::uint64_t capture_seen_frames_dropped = 0;

    /** The device's copied-byte counter as the pump last saw it. */
    std::uint64_t capture_seen_bytes_copied = 0;

    /** The format the device negotiated, as the pump last saw it.  A
     *  change means the device renegotiated mid-session. */
    std::uint32_t capture_negotiated_width  = 0;
    std::uint32_t capture_negotiated_height = 0;
    std::string   capture_negotiated_tag;

    // ---- The reconnect state machine (v1-device-policy D4) ---------------
    //
    // Lives in the video state (a private engine member, not a global) so
    // both the "device lost" path (`recover_capture_device()` on a
    // `device_errors` growth) and the "device healthy" path observe the
    // same machine.
    detail::CaptureReconnect capture_reconnect;

    /** The device-change poll's last run time (monotonic us).  Zero until
     *  the first poll. */
    std::int64_t capture_last_poll_us = 0;

    /** The device-id set from the last poll (Route B — devices that do
     *  not implement `ICaptureDeviceEventSource`).  Empty until the first
     *  poll seeds it. */
    std::set<std::string> capture_seen_device_ids;

    /** True once the first poll has seeded `capture_seen_device_ids`.
     *  The seed is not a change, so the first diff counts nothing. */
    bool capture_device_ids_seeded = false;

    // ---- The GPU-frame mailbox (remote-desktop plan B10) ----------------
    //
    // The zero-copy capture seam delivers a GPU surface on the
    // *capture device's* thread; the codec may only be touched on the
    // *tick* thread (RD-6).  The mailbox is the boundary between them:
    // a single-slot hand-off whose semantics are "the newest frame is
    // the truth".
    //
    // It lives in the video state because the pump is the only reader
    // and the capture wiring is the only writer.
    detail::GpuFrameMailbox gpu_mailbox;

    /** True once the engine has wired the capture device's GPU callback
     *  to the mailbox.  A host that wants to know whether the
     *  zero-copy path is *live* (not merely requested) reads this
     *  together with `video_capture_gpu_frames`. */
    bool capture_gpu_wired = false;

    /** Frames the tick thread encoded straight from a GPU surface —
     *  the count that proves the zero-copy hand-off actually ran. */
    std::uint64_t video_capture_gpu_frames = 0;

    /** Frames the GPU path handed to the encoder but the encoder
     *  refused (so the CPU path had to be used instead). */
    std::uint64_t video_capture_gpu_errors = 0;

    /** True once the pump has established its media-clock origin. */
    bool capture_rtp_base_valid = false;

    // ---- The format normalisation counters (remote-desktop plan C3) -----
    //
    // The capture path may deliver BGRA / NV12 / I420; the encoder path
    // wants one canonical format.  The engine does the conversion and
    // counts what it did, so a host can see the cost.
    /** Frames that needed a colour-space conversion (BGRA → I420, ...). */
    std::uint64_t video_format_conversions = 0;
    /** Frames that were copied without a colour conversion. */
    std::uint64_t video_format_copies = 0;
    /** Frames that reached the encoder as a native GPU surface. */
    std::uint64_t video_format_zero_copy = 0;
    /** The canonical format the encoder is fed. */
    plugins::VideoPixelFormat video_format_canonical =
        plugins::VideoPixelFormat::kUnknown;
    /** The format the capture device most recently delivered. */
    plugins::VideoPixelFormat video_format_source =
        plugins::VideoPixelFormat::kUnknown;

    // ---- The windowed outbound rate (v1.2 plan Track E / E6) -----------
    //
    // The rate controller's second input.  `on_bandwidth_estimate()`
    // says what the *link* can carry; `on_measured_bitrate()` says what
    // the *encoder* is actually putting on the wire.  The controller
    // compares the two and applies a multiplicative decrease when the
    // encoder overruns the estimate — but only if something feeds it
    // the measurement, and until this collaborator existed nothing
    // did.  The engine had the byte counter; the controller had the
    // seam; the two were never joined.
    //
    // The rule (a one-second closed window, and what a broken counter
    // means) lives in `engine_rate_window.hpp`, next to the unit test
    // that pins it.
    //
    // The *default* stream's measurement is here; each extra stream
    // keeps its own, next to its own byte counter (see
    // `video_stream_set.hpp`).
    detail::RateWindow video_rate_window;

    // ---- The backend preference (remote-desktop plan B2) ----------------
    //
    // The class of backend the host asked for.  The engine reports it in
    // the stats next to the backend it actually got, so a mismatch is
    // visible without reading a log.
    plugins::VideoCodecBackendPreference video_codec_backend_preference =
        plugins::VideoCodecBackendPreference::kAuto;

    /** The capture timestamp (microseconds) the media clock's origin is
     *  anchored at. */
    std::int64_t capture_rtp_base_us = 0;

    /** The RTP timestamp (90 kHz) the media clock's origin is anchored
     *  at. */
    std::uint32_t capture_rtp_base_ts = 0;

    // ---- The capture cadence (v1.2 plan Track S / S7) -------------------
    //
    // How many frames the *device* produced and over what span of its
    // own clock.  The counting rule (a delivery is identified by its
    // sequence number *and* its timestamp; the rate comes from the
    // sequence span, so a frame the device dropped at its own bounded
    // queue still counts) lives in `engine_capture_cadence.hpp`, next
    // to the unit test that pins it.
    CaptureCadence capture_cadence;

    /** Record one delivered frame (its timestamp and its sequence). */
    void note_captured_frame(std::int64_t capture_ts_us,
                             std::uint32_t frame_seq) noexcept {
        capture_cadence.note(capture_ts_us, frame_seq);
    }

    /** The device's frame rate, in frames per second (0 when unknown). */
    [[nodiscard]] double capture_fps() const noexcept {
        return capture_cadence.fps();
    }

    /** How many frames the device *produced* (the frames it dropped at
     *  its own bounded queue included). */
    [[nodiscard]] std::uint64_t capture_frames_produced() const noexcept {
        return capture_cadence.produced();
    }

    /** How many deliveries the pump actually saw. */
    [[nodiscard]] std::uint64_t capture_frames_seen_count() const noexcept {
        return capture_cadence.frames;
    }

    // ---- The incremental (dirty-rect) encode mechanism (plan B9) --------
    //
    // The dirty rectangles the capture device reported for the frame the
    // pump is encoding.  They are handed to the sender's arbiter, which
    // decides whether the frame can be coded incrementally.
    //
    // The buffer lives here (not on the stack) because the pump runs
    // every tick and the vectors would otherwise be reallocated on
    // every frame — the zero-allocation gate of Phase 3 §3.5.
    std::vector<plugins::VideoRegion> dirty_rects;

    /** The media SSRC the region-refresh message names (the outbound
     *  video stream's SSRC). */
    std::uint32_t video_media_ssrc = 0;

    /** The SSRC the region-refresh message is sent under (the engine's
     *  own RTCP reporter SSRC). */
    std::uint32_t video_region_feedback_ssrc = 0;

    /** True once the region-refresh SSRCs have been handed to the
     *  sender. */
    bool video_region_ssrcs_set = false;

    /** The number of region-refresh messages the engine put on the wire.
     *  It is the evidence that the peer was *told* which region
     *  changed — without it the mechanism would be invisible to the
     *  peer and therefore useless. */
    std::uint64_t video_region_refreshes_sent = 0;

    // ---- The encoder's parameter set (remote-desktop plan B12 / B13) -----
    //
    // The engine computes the parameter set in one place (see
    // `engine_video_params.hpp`) and pushes it through
    // `IVideoCodec::set_params()`.  These two fields are the memory of
    // that: what the encoder was last told, and what geometry it was
    // last told about.
    //
    // The geometry matters separately because a *geometry* change is a
    // parameter-set change (B13): the encoder must restart and emit the
    // new SPS / PPS with the next frame, so the peer decodes it without
    // asking for a keyframe.
    /** The parameter set currently in force (the last one the codec
     *  accepted). */
    plugins::VideoEncoderParams video_encoder_params{};

    /** True once the engine has pushed a parameter set to the codec. */
    bool video_encoder_params_set = false;
    /** The number of times the engine had to restart the encoder because
     *  the geometry changed.  A non-zero value means the ladder (or the
     *  capture device) changed resolution mid-session. */
    std::uint64_t video_encoder_restarts = 0;

    // ---- The per-stage CPU-time instrumentation (plan J1) -----------------
    //
    // The plan's exit measurement is written in terms of time ("CPU time
    // per frame (capture → encode → packetize)"), so the engine measures
    // each stage of the pipeline.  The accumulator lives here so it is
    // reset with the rest of the session state.
    StageTimings stage_timings{};

    // ---- The video stream set (remote-desktop plan H1 / H2) -------------
    //
    // The set owns the *extra* video streams — everything except the
    // default one, whose plugin instances stay in the engine's own
    // members (`video_codec_`, `video_sender_`, ...; see the plan's R-3
    // row: the refactor is incremental and revertible).
    //
    // It is the single view the iteration, the statistics (plan H4) and
    // the inbound routing use, so a host that never touches the
    // multi-stream API sees exactly the behaviour it saw before.
    VideoStreamSet video_streams;

    // ---- The simulcast negotiation (r4-simulcast-negotiation) -----------
    //
    // The offer-side rid list, the answerer's requested rid, the
    // receiver's BWE-driven selected rid and the sender's full-rate set.
    // See `video_simulcast_negotiation.hpp` for the shape and for the
    // layer-selection rule.  Lives here (not in `VideoEncoding`, which is
    // not writable in this slice) because it is per-engine state.

    /** The simulcast negotiation state, empty until
     *  `ensure_simulcast_negotiation()` runs (lazily, on the first
     *  send / tick that needs it). */
    detail::VideoSimulcastNegotiation simulcast;

    // ---- The RFC 8853 / RFC 8852 RTP Stream Identifier ------------------
    //
    // The `a=rid` / `a=simulcast` lines name the layers, but they do not
    // bind a *packet* to a layer: RFC 8853 §5.5 requires the layers to be
    // related on the RTP level through the RTP Stream Identifier
    // extension (RFC 8852 §3.3), and RFC 8852 §4.3 says the extension is
    // what "identifies the RTP stream" a rid refers to.  Without it the
    // peer sees three named layers and cannot tell which packets belong
    // to which one.
    //
    // The two ids below are *per direction* (RFC 5285 §6): the id we use
    // on the wire is the one we advertised, and the id we parse the
    // peer's packets with is the one the peer advertised.

    /** The extension id *we* advertise for the RTP Stream Identifier.
     *
     *  It is the id our own outbound packets carry, so it has to be
     *  published atomically: the negotiation runs on the signalling
     *  thread and the packet path reads it on the encoder's thread.
     *
     *  0 means "not negotiated" — the element is then not emitted and the
     *  peer cannot attribute our layers. */
    std::atomic<std::uint16_t> local_rid_ext_id{0};

    /** The extension id the *peer* advertised for the RTP Stream
     *  Identifier — the id its inbound packets carry, and the one we
     *  parse them with.  0 means "the peer never advertised it". */
    std::atomic<std::uint16_t> remote_rid_ext_id{0};

    /** The rid each inbound SSRC was seen carrying.
     *
     *  The mapping is what turns the peer's packets into layers: an
     *  SSRC alone says "a source", and the rid says "which layer of the
     *  simulcast ladder".  Recorded from the RTP Stream Identifier
     *  element (RFC 8852 §3.3) on the packets themselves.
     *
     *  Keyed by SSRC; the value is the rid string. */
    std::map<std::uint32_t, std::string> inbound_rid_by_ssrc;

    /** The rids the peer's SSRCs advertised, in the order they were first
     *  seen.  Used by the stats projection so the host can see the
     *  peer's ladder without reading the per-SSRC map. */
    std::vector<std::string> inbound_rids;

    // ---- The SVC receive gate (r6-svc-receive-vp9) ----------------------
    //
    // The receive-side VP9 SVC layer selection: the requested maximum
    // spatial layer, the per-layer decode accounting and whether the
    // gating wrapper is installed on the receiver.  Lives here (not on
    // `VideoStream`) because the receive path feeds the default stream's
    // receiver (`engine_timeline.cpp`) and because it is per-engine state
    // like `simulcast` above.
    SvcReceiveState svc_receive;

    // ---- The receive / presentation plane (remote-desktop plan E5-E9) ---
    //
    // The render clock (E5), the displayed-frame record (E9), the
    // presentation configuration (E7) and the input-echo decision (E6)
    // are one concern: what the *viewer* sees and how it is driven.
    // They live in a named collaborator so this header stays a state
    // list rather than a catch-all.
    RenderState render;
};

// ---------------------------------------------------------------------------
// R5 — the second-level split (specs/slices/r5-ladder-split.md §设计)
// ---------------------------------------------------------------------------
//
// A stream's share of the session budget is divided among its encodings by
// the *very same* rule the session split uses — `allocate_bandwidth`, one
// level down: the encoding list is a set of elastic demands whose weight is
// `target_share`, and the rule's largest-remainder (Hamilton) arithmetic is
// reused as-is.  "One rule, not two": this header only adds the second
// *call* and the two derived decisions the spec pins on top of it.
//
//   - the **ladder level** of each encoding — the rung its share affords.
//     As the share tightens, the highest-resolution encoding drops first
//     (its rungs cost the most), then the next, and the lowest holds out
//     (spec §阶梯按序移动, 高 → 低);
//   - the **resolution floor** — when the weight split would starve the
//     lowest-resolution encoding that is still above its configured floor
//     (the survivor a collapsing ladder keeps), the rule tops it up to the
//     bitrate its floor resolution costs, funded deterministically from the
//     largest allocations, so a stream never becomes unwatchable while
//     still holding bandwidth (spec §分辨率下限).

/** The share one encoding was allocated by the second-level split. */
struct EncodingShareResult {
    /** The encoding's share of the stream's share, in bits per second. */
    std::uint32_t allocated_bps = 0;

    /** The rung of the ladder this share affords (0 = the top rung;
     *  larger = further down; `kMaxEncodingLadderLevel` = starved). */
    std::uint32_t ladder_level = 0;
};

/** The worst rung the ladder-level derivation reports (the "starved"
 *  rung, below nominal / 2^3 — matching the 5-rung default ladder of
 *  `video_bitrate_control`, rungs 0..4). */
inline constexpr std::uint32_t kMaxEncodingLadderLevel = 4;

/** The rung an allocation affords, measured against the encoding's
 *  nominal bitrate (`simulcast_nominal_bps`): rung 0 needs the full
 *  nominal and each further rung halves the requirement.  A share below
 *  nominal / 2^3 is the starved rung `kMaxEncodingLadderLevel`. */
inline std::uint32_t encoding_ladder_level_of(std::uint32_t allocated_bps,
                                              std::uint32_t nominal_bps) noexcept {
    if (nominal_bps == 0) return 0;  // no geometry, no ladder
    if (allocated_bps >= nominal_bps) return 0;
    std::uint32_t level = 1;
    std::uint32_t threshold = nominal_bps / 2u;
    while (level < kMaxEncodingLadderLevel && allocated_bps < threshold) {
        ++level;
        threshold /= 2u;
    }
    return level;
}

/** The area of an encoding, in pixels (used to pick the *lowest-
 *  resolution* survivor and the largest donor deterministically). */
inline std::uint64_t encoding_area(const VideoEncoding& e) noexcept {
    return static_cast<std::uint64_t>(e.width) * e.height;
}

/** The second-level split: a stream's share → its encodings' shares.
 *
 *  @param stream_share_bps  The stream's share of the session budget,
 *                           as the first-level split left it.
 *  @param encodings         The stream's encoding list (R3).  The weight
 *                           of each elastic demand is the encoding's
 *                           `target_share`; a zero weight takes nothing
 *                           and dilutes nothing (the shared rule's own
 *                           zero-weight semantics).
 *  @param fps               The frame rate the nominal-bitrate model
 *                           assumes.
 *
 *  @return One `EncodingShareResult` per encoding, in the same order.
 *          The `allocated_bps` fields sum to `stream_share_bps` whenever
 *          the share is non-zero and at least one encoding has a non-zero
 *          weight — the shared rule hands the pool out completely, so no
 *          bit is lost to integer division and none is invented.
 */
inline std::vector<EncodingShareResult> allocate_encoding_shares(
    std::uint32_t stream_share_bps,
    const std::vector<VideoEncoding>& encodings,
    std::uint32_t fps) noexcept {
    std::vector<EncodingShareResult> out(encodings.size());

    // ---- Pass 1 — the base split: the same rule, one level down -------
    // The encoding list is fed to the *same* function the first-level
    // split uses, as a set of elastic demands (weight = target_share).
    // A zero-weight encoding gets nothing and dilutes nobody.
    std::vector<BandwidthDemand> demands;
    demands.reserve(encodings.size());
    for (const auto& enc : encodings) {
        BandwidthDemand d;
        d.reserved = false;
        d.weight = enc.target_share;
        demands.push_back(d);
    }
    const BandwidthAllocation alloc =
        allocate_bandwidth(stream_share_bps, demands);
    for (std::size_t i = 0; i < encodings.size(); ++i) {
        out[i].allocated_bps =
            (i < alloc.targets.size()) ? alloc.targets[i] : 0u;
    }

    // ---- Pass 2 — the resolution floor (spec §分辨率下限) --------------
    // The survivor: the *lowest-resolution* encoding that is still above
    // its configured floor — the rung a collapsing ladder keeps.  When the
    // weight split would leave it below the bitrate its floor resolution
    // costs, top it up (or to the whole share, if even that does not fit),
    // funded deterministically from the largest allocations.
    std::size_t survivor = encodings.size();
    for (std::size_t i = 0; i < encodings.size(); ++i) {
        const auto& enc = encodings[i];
        if (enc.resolution_floor == 0) continue;
        if (enc.height < enc.resolution_floor) continue;
        if (survivor == encodings.size() ||
            encoding_area(enc) < encoding_area(encodings[survivor])) {
            survivor = i;
        }
    }

    if (survivor != encodings.size() && stream_share_bps > 0) {
        const auto& sv = encodings[survivor];
        // The floor resolution's nominal: the aspect-ratio-scaled width at
        // the floor height, priced with the same 0.1 bpp model the layer
        // bands use (video_simulcast_negotiation.hpp).
        std::uint32_t floor_width = sv.width;
        if (sv.height != 0 && sv.resolution_floor != 0) {
            floor_width = sv.width * sv.resolution_floor / sv.height;
        }
        const std::uint32_t floor_nominal =
            simulcast_nominal_bps(floor_width, sv.resolution_floor, fps);
        const std::uint32_t want =
            std::min(stream_share_bps, std::max(1u, floor_nominal));

        std::uint32_t missing =
            (want > out[survivor].allocated_bps)
                ? (want - out[survivor].allocated_bps)
                : 0u;
        while (missing > 0) {
            std::size_t donor = encodings.size();
            std::uint32_t donor_bps = 0;
            for (std::size_t i = 0; i < out.size(); ++i) {
                if (i == survivor) continue;
                if (out[i].allocated_bps > donor_bps) {
                    donor = i;
                    donor_bps = out[i].allocated_bps;
                }
            }
            if (donor == encodings.size() || donor_bps == 0) break;
            const std::uint32_t take = std::min(missing, donor_bps);
            out[donor].allocated_bps -= take;
            out[survivor].allocated_bps += take;
            missing -= take;
        }
    }

    // ---- Pass 3 — the ladder level each *final* share affords ----------
    // Computed after the floor top-up, so the reported rung matches the
    // allocation the encoding was actually left with.
    for (std::size_t i = 0; i < encodings.size(); ++i) {
        const auto& enc = encodings[i];
        const std::uint32_t nominal =
            simulcast_nominal_bps(enc.width, enc.height, fps);
        out[i].ladder_level =
            encoding_ladder_level_of(out[i].allocated_bps, nominal);
    }

    return out;
}

}  // namespace nimrtc::engine::detail
