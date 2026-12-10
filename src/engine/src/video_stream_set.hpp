/**
 * @file src/engine/src/video_stream_set.hpp
 * @brief PRIVATE engine collaborator: the video **stream set**
 *        (remote-desktop plan H1 / H2).
 *
 * This header is PRIVATE: it is not installed and no public header
 * includes it (Layout Invariant 4).
 *
 * ## Why a stream set
 *
 * The engine used to hold **exactly one** of each video plugin
 * (`video_source_ / video_sink_ / video_receiver_ / video_sender_ /
 * video_codec_`) plus a single `video_sender_tuning.ssrc`.  A
 * remote-desktop product needs more than one video stream: the screen,
 * the camera, and often a low-resolution thumbnail of the screen.
 *
 * The plan's H1 row asks for a "stream set keyed by a stable stream id
 * (SSRC + mid)", and H2 asks that "each stream owns its own encoder,
 * sender, receiver, decoder and sink, resolved through the registry by
 * id".
 *
 * ## The design: a hybrid, additive refactor
 *
 * The refactor is **incremental and revertible** (the plan's R-3 risk
 * row): the public API change is additive, so the single-stream call
 * sites keep working.
 *
 *   - the **default stream** (id `"default"`) keeps using the engine's
 *     own plugin members (`video_codec_`, `video_sender_`, ...).  Those
 *     members are read by ~160 call sites across six translation
 *     units; migrating them into the set in one step would be a large,
 *     risky diff that touches files other work is also editing.
 *   - **every additional stream** owns its own plugin instances, which
 *     the set resolves through the registry exactly like the default
 *     stream does.
 *
 * The set therefore *tracks* every stream (the default one included) so
 * that iteration, statistics and routing have a single view, while the
 * default stream's plugins stay where they were.
 *
 * ## The stream id
 *
 * `VideoStreamId` is a `std::string` — a **stable, human-readable**
 * identifier ("default", "screen", "camera", "thumbnail").
 *
 * It has to be stable across a reconfiguration (the whole point of the
 * plan's "keyed by a stable stream id"), and it has to survive a
 * process restart for a host that persists its configuration.  An
 * integer index would satisfy neither: removing a stream would renumber
 * the others, and the id would carry no meaning to a host that reads it
 * back from a configuration file.  The id is mapped to an **SSRC** (the
 * thing the wire identifies the stream by) and to a **mid** (the SDP
 * m-line that carries it) when the stream is created.
 *
 * ## Simulcast (H3) — deferred, but the room is there
 *
 * A stream may later carry **several encodings** of the same source at
 * different resolutions (the simulcast case).  The model leaves room
 * for it: the per-stream state below is the *source* state (the id, the
 * SSRC, the mid), and the encoding list of a stream is a list of
 * encoders, not a single encoder.  When H3 is implemented, the extra
 * encodings join the list and the stream's SSRC becomes the *first*
 * encoding's SSRC (the primary one the peer picks by default).
 *
 * Until then, a stream carries exactly one encoding, and the plan's
 * "thumbnail" case is served by an **independent low-resolution
 * capture** — i.e. a second stream — which is exactly what this set
 * supports today.
 */
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <nimrtc/plugins/video_bitrate_controller.hpp>
#include <nimrtc/plugins/video_codec.hpp>
#include <nimrtc/plugins/video_codec_view.hpp>
#include <nimrtc/plugins/video_pipeline.hpp>
#include <nimrtc/plugins/video_sink.hpp>
#include <nimrtc/plugins/video_source.hpp>

#include "engine_rate_window.hpp"
#include "video_codec_config.hpp"

namespace nimrtc::engine::detail {

/** The stable identifier of a video stream.
 *
 *  A `std::string`, not an integer: the id must survive a
 *  reconfiguration (see the file header), must be readable back from a
 *  host's configuration file, and must mean something to a human
 *  looking at a log line. */
using VideoStreamId = std::string;

/** The id of the session's default (single) video stream.
 *
 *  The legacy single-stream path — `send_video(frame)` and the flat
 *  `Stats::video_*` fields — is this stream.  The overloads
 *  `send_video(stream_id, frame)` etc. accept it too, so a host can
 *  move to the multi-stream API without changing behaviour. */
inline constexpr std::string_view kDefaultVideoStreamId = "default";

/** One encoding of a stream's source (R3 — the layering model).
 *
 *  A stream carries a list of encodings, each with its own SSRC, payload
 *  type, resolution and target share (R3-1: an encoding does **not**
 *  share the stream's SSRC — the receiver's demux is SSRC-keyed, and a
 *  shared SSRC could not be switched without renegotiation).
 *
 *  Each encoding owns its own encoder and packetizer, so a
 *  multi-encoding stream emits one independent RTP sequence per encoding.
 *  The single-encoding path of a stream *is* the list of length one —
 *  `encodings[0]` — not a special-case branch: the counters below are
 *  the only per-encoding state there is.
 */
struct VideoEncoding {
    // ---- Identity -------------------------------------------------------

    /** The stable encoding id ("default", "low", "high", ...). */
    std::string id;

    /** The RFC 8853 restricted-id ("f", "h", "q", ...).  Stored only:
     *  R3 does not write the SDP restricted-id attribute (that is R4). */
    std::string rid;

    /** The encoding's own RTP SSRC. */
    std::uint32_t ssrc = 0;

    /** The encoding's own RTP payload type. */
    std::uint8_t payload_type = 0;

    /** The encoding's resolution. */
    std::uint32_t width = 0;
    std::uint32_t height = 0;

    /** The encoding's relative share of the stream's bandwidth
     *  allocation; 0 = does not participate (plan R5 applies it). */
    std::uint32_t target_share = 0;

    // ---- The bandwidth-split state (R5 — the second-level split) ------

    /** The encoding's resolution floor: the lowest picture height, in
     *  pixels, the split keeps this encoding above.  0 = no floor.
     *
     *  The floor is what the second-level split's collapse rule protects:
     *  at least one encoding of a stream stays above its floor, so the
     *  receiver always has a watchable rung. */
    std::uint32_t resolution_floor = 0;

    /** The share of the stream's bandwidth allocation this encoding was
     *  given by the second-level split, in bits per second.
     *
     *  0 until the split has run for this encoding, or when the encoding
     *  does not participate (a zero `target_share` takes nothing). */
    std::uint32_t allocated_bps = 0;

    /** The rung of the ladder this encoding's share affords: 0 = the top
     *  rung, larger = further down (R5 fills it from the split). */
    std::uint32_t ladder_level = 0;

    // ---- The encoding's own plugin instances ----------------------------

    /** The encoding's encoder (the outbound direction). */
    std::shared_ptr<plugins::IVideoEncoder> encoder;

    /** The encoding's RTP packetizer. */
    std::unique_ptr<plugins::IVideoSender> sender;

    // ---- The per-encoding counters --------------------------------------

    /** Frames the host pushed through this encoding. */
    std::uint64_t frames_sent = 0;

    /** RTP packets this encoding emitted. */
    std::uint64_t packets_sent = 0;

    /** RTP bytes this encoding emitted (header + payload). */
    std::uint64_t bytes_sent = 0;

    /** Keyframes this encoding emitted. */
    std::uint64_t keyframes_sent = 0;

    /** Frames this encoding's encoder produced. */
    std::uint64_t frames_encoded = 0;

    // ---- The encoding's scratch buffers ---------------------------------

    /** The reusable buffer the encoding's encoder writes into. */
    std::vector<std::uint8_t> enc_buf;

    /** The reusable buffer the encoding's RTP header is serialised into. */
    std::vector<std::uint8_t> rtp_scratch;

    /** The reusable buffer the encoding's outbound packet is built in
     *  (the no-scheduler path). */
    std::vector<std::uint8_t> pkt_scratch;

    /** True when the next encoded frame of this encoding is a keyframe. */
    bool keyframe_pending = false;
};

/** One video stream's own state.
 *
 *  Everything that used to be a *global* video plugin slot is a member
 *  here — per stream.  The default stream's plugin instances are not
 *  owned here (they live in the engine's own members, which the set
 *  borrows); every other stream owns its instances.
 *
 *  R3 (the layering model): the stream carries an **encoding list**
 *  (`encodings`).  The single-encoding path is the list of length one —
 *  the `ssrc` / `payload_type` / `sender` / `encoder` fields below are
 *  *mirrors* of `encodings[0]` and are kept in sync when the primary
 *  encoding is (re)created, so an existing call site that reads them sees
 *  exactly the primary encoding.  The per-encoding counters and scratch
 *  buffers live on the encodings; the stream-level counters aggregate. */
struct VideoStream {
    // ---- Identity -------------------------------------------------------

    /** The stable stream id ("default", "screen", "camera", ...). */
    VideoStreamId id;

    /** The RTP SSRC of the stream's primary encoding — a *mirror* of
     *  `encodings[0].ssrc` (R3: the single-encoding path is the list of
     *  one).
     *
     *  The SSRC is allocated when the stream is created and never
     *  changes for the lifetime of the stream: the peer identifies the
     *  stream on the wire by it. */
    std::uint32_t ssrc = 0;

    /** The RTP payload type of the stream's primary encoding — a
     *  *mirror* of `encodings[0].payload_type`.
     *
     *  Allocated from the dynamic range so that two streams of the same
     *  codec family can coexist. */
    std::uint8_t payload_type = 0;

    /** The SDP mid of the m-line that carries the stream.
     *
     *  Empty until the stream is signalled: the multi-stream SDP
     *  (a second video m-line) is a follow-up increment — see the file
     *  header. */
    std::string mid;

    /** The plugin id of the stream's codec ("h264", "av1", ...). */
    std::string codec_name;

    /** The codec family the stream's codec reports. */
    VideoCodecFamily codec_family = VideoCodecFamily::kUnknown;

    /** The identifier of the backend the stream's codec runs on
     *  ("nvenc", "openh264", "stub_h264", ...). */
    std::string backend_id;

    // ---- The stream's own plugin instances -----------------------------

    /** The stream's encoder — a *mirror* of `encodings[0].encoder`.
     *
     *  Held by `shared_ptr` for the same reason the engine's own two
     *  halves are: the **combined fallback**.  A host that registered
     *  only the deprecated combined factory has no split slot to
     *  resolve, and the combined instance serves both directions —
     *  `IVideoCodec` derives from `IVideoEncoder` *and*
     *  `IVideoDecoder`, so the two handles below can share one control
     *  block over one instance, and it is destroyed exactly once.  The
     *  mirror shares the primary encoding's control block, so the two
     *  are the *same* instance. */
    std::shared_ptr<plugins::IVideoEncoder> encoder;

    /** The stream's decoder (the inbound direction). */
    std::shared_ptr<plugins::IVideoDecoder> decoder;

    /** The borrowed combined view over the two halves above.
     *
     *  The stream's *data path* uses the two split halves directly; the
     *  view exists for the deprecated combined vocabulary (the public
     *  `StreamView::codec` field, the codec-replacement path).  It
     *  borrows — the halves above own the state. */
    std::unique_ptr<plugins::VideoCodecView> codec_view;

    /** The stream's primary RTP packetizer — a *raw* mirror of
     *  `encodings[0].sender` (the encodings own their senders). */
    plugins::IVideoSender* sender = nullptr;

    /** The stream's RTP depacketizer + jitter buffer. */
    std::unique_ptr<plugins::IVideoReceiver> receiver;

    /** The stream's decoded-frame consumer. */
    std::unique_ptr<plugins::IVideoSink> sink;

    /** The stream's frame producer (the host may drive it directly). */
    std::unique_ptr<plugins::IVideoSource> source;

    /** The stream's rate controller (the ladder). */
    std::unique_ptr<plugins::IVideoBitrateController> controller;

    /** The stream's encoding list (R3 — the layering model).
     *
     *  The list always has at least one entry: `encodings[0]` is the
     *  stream's **primary** encoding (the one the peer picks by
     *  default), and the `ssrc` / `payload_type` / `sender` / `encoder`
     *  mirrors above read it.  Extra encodings come from the
     *  `EngineConfig::video_encodings` key and join the list when the
     *  stream is created. */
    std::vector<VideoEncoding> encodings;

    // ---- The stream's configurations ------------------------------------

    /** The configuration the stream's codec was created with. */
    plugins::VideoCodecConfig codec_cfg{};

    /** The configuration the stream's sender was created with. */
    plugins::VideoSenderConfig sender_cfg{};

    /** The configuration the stream's receiver was created with. */
    plugins::VideoReceiverConfig receiver_cfg{};

    /** The parameter set currently in force for the stream's encoder. */
    plugins::VideoEncoderParams encoder_params{};

    /** True once a parameter set has been pushed to the stream's codec. */
    bool encoder_params_set = false;

    // ---- The ladder ------------------------------------------------------

    /** The rung of the ladder the stream's controller currently wants. */
    std::uint32_t ladder_level = 0;

    /** The bitrate the stream's share of the session budget allows. */
    std::uint32_t share_bps = 0;

    /** The stream's weight in the bandwidth split (plan D5).
     *
     *  The elastic pool left after the reserved audio is divided
     *  between the video streams in proportion to these weights.  The
     *  default is 1, so an unconfigured session splits the pool evenly.
     *
     *  A weight of 0 means "this stream takes nothing from the pool" —
     *  it is neither starved nor does it dilute the other streams'
     *  shares (the rule ignores a zero weight entirely). */
    std::uint32_t weight = 1;

    /** The number of spatial layers this stream's encodings represent,
     *  when they are the layers of **one** SVC stream (slice
     *  s3-svc-ladder-split).
     *
     *  0 (the default) = the encodings are independent — the simulcast
     *  ladder, or the single-encoding stream — and each encoding is
     *  split as its own accounting unit.  >= 2 = the encodings are the
     *  spatial layers of a single VP9 SVC stream: the split merges them
     *  into **one** accounting unit, divides the stream's share among
     *  them by their existing `target_share` ratios, and judges the
     *  layers' floors against the merged budget — a layer is never
     *  double-counted as an independent encoding. */
    std::uint32_t svc_send_layers = 0;

    /** True iff this stream's encodings are the spatial layers of one
     *  SVC stream (a layer group, not independent encodings). */
    bool is_svc_layered() const noexcept { return svc_send_layers >= 2; }

    // ---- The per-stream counters ----------------------------------------
    //
    // R3: the stream-level counters **aggregate** the encodings.  The
    // single-encoding path is the list of length one, so for it the
    // aggregate *is* `encodings[0]`'s own counter — there is no separate
    // single-encoding state to drift.

    /** Frames the host pushed through this stream (sum over encodings). */
    std::uint64_t frames_sent = 0;

    /** Frames this stream received (assembled by its receiver). */
    std::uint64_t frames_received = 0;

    /** RTP packets this stream emitted (sum over encodings). */
    std::uint64_t packets_sent = 0;

    /** RTP bytes this stream emitted (sum over encodings). */
    std::uint64_t bytes_sent = 0;

    /** Keyframes this stream emitted (sum over encodings). */
    std::uint64_t keyframes_sent = 0;

    /** Frames this stream's encoders produced (sum over encodings). */
    std::uint64_t frames_encoded = 0;

    /** The windowed outbound rate of this stream (v1.2 plan E6).
     *
     *  Each stream owns its own measurement: the streams share the
     *  session's bandwidth budget, but each one has its own byte
     *  counter and its own controller, so each one is measured on its
     *  own.  The rule lives in `engine_rate_window.hpp`. */
    detail::RateWindow rate_window;

    // ---- Bookkeeping -----------------------------------------------------

    /** When the stream was created (the engine's monotonic clock). */
    std::int64_t created_us = 0;
};

/** The engine's set of video streams.
 *
 *  The set owns every stream **except** the default one, whose plugin
 *  instances live in the engine's own members (see the file header for
 *  why).  The default stream is still *tracked* here, so that the
 *  iteration, the statistics and the inbound routing have a single
 *  view. */
struct VideoStreamSet {
    /** The extra streams (everything except the default one). */
    std::vector<std::unique_ptr<VideoStream>> streams;

    /** The offset of the last allocated SSRC.
     *
     *  The extra streams start above the *configured* SSRC (which
     *  belongs to the default stream), so two streams never share one.
     *
     *  The counter is a member of the set rather than a static: a
     *  static would be global mutable state (L6) shared by every engine
     *  in the process, and two engines would then hand out the same
     *  SSRC. */
    std::uint32_t next_ssrc_offset = 0;

    /** The offset of the last allocated payload type (see above). */
    std::uint8_t next_payload_type_offset = 0;

    /** When the set was started (the engine's monotonic clock).
     *
     *  The per-stream rates are measured against it: a rate is "bytes
     *  since the stream started, divided by the time since then", so
     *  the number is well defined from the first frame on. */
    std::int64_t started_us = 0;

    /** The **default** stream's share of the session budget, in bps.
     *
     *  The default stream's plugin instances live in the engine's own
     *  members (see the file header), so its share is kept here rather
     *  than in a `VideoStream`.  The pacing split writes it, and the
     *  rate controller reads it: the controller is handed the stream's
     *  *share* of the estimate, not the whole session estimate (that is
     *  what `IVideoBitrateController::on_bandwidth_estimate()`'
     *  contract says — "the engine has already applied the per-stream
     *  share rule before calling this").
     *
     *  Zero means "not computed yet" (pacing off, or no estimate). */
    std::uint32_t default_share_bps = 0;

    /** The **default** stream's weight in the bandwidth split (plan D5).
     *
     *  The default stream's plugin instances live in the engine's own
     *  members, so its weight lives here for the same reason its share
     *  does.  The default is 1 (an even split), matching the extra
     *  streams' default weight. */
    std::uint32_t default_weight = 1;

    /** Mark the set as started (called at open()). */
    void mark_started(std::int64_t now_us) noexcept {
        if (started_us == 0) started_us = now_us;
    }

    /** Find an extra stream by id (nullptr when there is none). */
    [[nodiscard]] VideoStream* find(std::string_view id) noexcept {
        for (auto& s : streams) {
            if (s->id == id) return s.get();
        }
        return nullptr;
    }

    /** Find an extra stream by id (const overload). */
    [[nodiscard]] const VideoStream* find(std::string_view id) const noexcept {
        for (const auto& s : streams) {
            if (s->id == id) return s.get();
        }
        return nullptr;
    }

    /** Find an extra stream by its RTP payload type. */
    [[nodiscard]] VideoStream* find_by_payload_type(
        std::uint8_t payload_type) noexcept {
        for (auto& s : streams) {
            if (s->payload_type == payload_type) return s.get();
        }
        return nullptr;
    }

    /** True iff the given SSRC is already taken by a stream or by one
     *  of its encodings. */
    [[nodiscard]] bool ssrc_in_use(std::uint32_t ssrc) const noexcept {
        for (const auto& s : streams) {
            if (s->ssrc == ssrc) return true;
            for (const auto& enc : s->encodings) {
                if (enc.ssrc == ssrc) return true;
            }
        }
        return false;
    }

    /** True iff the given payload type is already taken by a stream or
     *  by one of its encodings. */
    [[nodiscard]] bool payload_type_in_use(std::uint8_t payload_type) const noexcept {
        for (const auto& s : streams) {
            if (s->payload_type == payload_type) return true;
            for (const auto& enc : s->encodings) {
                if (enc.payload_type == payload_type) return true;
            }
        }
        return false;
    }

    /** The ids of every active stream — the default one first. */
    [[nodiscard]] std::vector<VideoStreamId> ids() const {
        std::vector<VideoStreamId> out;
        out.reserve(streams.size() + 1);
        out.emplace_back(kDefaultVideoStreamId);
        for (const auto& s : streams) out.push_back(s->id);
        return out;
    }
};

}  // namespace nimrtc::engine::detail
