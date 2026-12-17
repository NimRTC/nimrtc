/**
 * @file nimrtc/plugins/video_codec.hpp
 * @brief IVideoCodec — pluggable video encoder/decoder interface.
 *
 * Per ARCHITECTURE.md §2.3 + §1.4 + §6: NimRTC's core does NOT bundle any
 * video encoder or decoder (H.264 / VP8 / VP9 / AV1 / H.265 all have patent
 * or licence concerns, see §11.3). The shipped `nimrtc_h264` library is one
 * possible plugin implementation (a stub decoder behind this interface,
 * registered under id `"h264"`); users can register their own codec by:
 *
 * @code
 * class MyH264 : public plugins::IVideoCodec { ... };
 * class MyH264Factory : public plugins::IVideoCodecFactory { ... };
 * nimrtc::core::PluginRegistry::instance().register_video_codec(
 *     "my_h264", &factory);
 * @endcode
 *
 * and selecting it via `EngineConfig::video_codec_name = "my_h264"`.
 *
 * ## Codec kind
 *
 * `IVideoCodec::kind()` distinguishes encoder-only, decoder-only, or both.
 * Native RTC stacks usually need both (encode outbound frames, decode inbound
 * frames); some specialised gateways are send-only or receive-only.
 *
 * ## Frame I/O
 *
 * Two operations on raw frames:
 *   - `encode(raw, encoded_out)`     — raw VideoFrame → compressed EncodedVideoFrame
 *   - `decode(encoded, raw_out)`     — compressed EncodedVideoFrame → raw VideoFrame
 *
 * `EncodedVideoFrame` is codec-agnostic (NAL units for H.264, raw bitstream
 * for VP8/VP9/AV1); the codec implementation does the format conversion.
 *
 * ## Type identity vs the concrete h264::Decoder
 *
 * The concrete h264 module exposes a single `Decoder` class; IVideoCodec
 * exposes both encode and decode paths in one factory. If a user needs
 * asymmetric encoding/decoding (e.g. send-only), they can construct two
 * separate `IVideoCodec` instances (one per direction).
 *
 * @note P1 R2-Batch1 candidate. Interface is stable; binary layout TBD P3.
 */

// base.hpp must be before include guard — see transport.hpp for rationale.
#include <nimrtc/core/api_version.hpp>
#include "nimrtc/plugins/base.hpp"

#ifndef NIMRTC_PLUGINS_VIDEO_CODEC_HPP
#define NIMRTC_PLUGINS_VIDEO_CODEC_HPP

// Stability classification: NIMRTC_API_STABLE (visual marker;
// see ADR-015 / docs/plan/v0.13-plan.md). Per-symbol sweep is
// a v0.13.x follow-up.

#include <cstdint>
#include <cstddef>
#include <optional>
#include <string_view>

#include <nimrtc/core/bytes.hpp>
#include <nimrtc/video_frame/frame.hpp>  // VideoFrame / EncodedVideoFrame — single source of truth

#include <memory>
#include <string>
#include <vector>

namespace nimrtc::plugins {

// ---------------------------------------------------------------------------
// Backend selection policy (remote-desktop plan B2 / RD-1)
// ---------------------------------------------------------------------------

/**
 * @brief Which class of encoder the host insists on.
 *
 * Hardware-first is the *default* (RD-1): the engine picks a hardware
 * encoder whenever one exists and supports the requested configuration,
 * and the software path is the fallback.  The override exists for the
 * two cases the default cannot serve:
 *
 *   - a host that **must** have hardware (a fanless embedded box whose
 *     CPU budget does not allow a software encode) and therefore needs
 *     to be told *at startup* when the demand cannot be met, rather
 *     than discovering it as a CPU saturation weeks later;
 *   - a **test** that needs a reproducible encoder, and therefore must
 *     not depend on which GPU happens to be in the machine.
 *
 * The policy travels with `VideoCodecConfig` because the *selection*
 * happens inside the codec module (which owns the backend table), and
 * the engine is the one that knows the host's intent.
 */
enum class NIMRTC_API_STABLE CodecBackend : std::uint8_t {
    /** Hardware when available, software otherwise.  The default. */
    kAuto     = 0,
    /** Hardware only.  Selection *fails* when no hardware encoder for
     *  the requested codec is available — it never silently falls back
     *  to software. */
    kHardware = 1,
    /** Software only.  Selection never picks a hardware encoder. */
    kSoftware = 2,
};

/** Human-readable backend-policy name (for logs and config parsing). */
inline NIMRTC_API_STABLE std::string_view codec_backend_name(
        CodecBackend p) noexcept {
    switch (p) {
        case CodecBackend::kHardware: return "hardware";
        case CodecBackend::kSoftware: return "software";
        default:                     return "auto";
    }
}

/** Parse a backend policy from its configuration spelling
 *  ("auto" / "hardware" / "software").  Returns false for an unknown
 *  spelling — the caller reports the bad value rather than guessing. */
inline NIMRTC_API_STABLE bool codec_backend_from_string(
        std::string_view s, CodecBackend& out) noexcept {
    if (s == "auto")     { out = CodecBackend::kAuto;     return true; }
    if (s == "hardware") { out = CodecBackend::kHardware; return true; }
    if (s == "software") { out = CodecBackend::kSoftware; return true; }
    return false;
}

// ---------------------------------------------------------------------------
// Pixel format / codec kind — re-exported from video_frame so plugin code
// can stay in the `nimrtc::plugins` namespace.
// ---------------------------------------------------------------------------

using NIMRTC_API_STABLE VideoPixelFormat = video_frame::PixelFormat;
using NIMRTC_API_STABLE VideoCodecKind   = video_frame::CodecKind;
using NIMRTC_API_STABLE NaluFormat       = video_frame::NaluFormat;
using NIMRTC_API_STABLE GpuBackend       = video_frame::GpuBackend;
using NIMRTC_API_STABLE GpuHandle        = video_frame::GpuHandle;
using NIMRTC_API_STABLE GpuBuffer        = video_frame::GpuBuffer;
using NIMRTC_API_STABLE GpuBufferPool    = video_frame::GpuBufferPool;
using NIMRTC_API_STABLE GpuContext       = video_frame::GpuContext;

inline NIMRTC_API_STABLE std::string_view pixel_format_name(VideoPixelFormat f) noexcept {
    return video_frame::pixel_format_name(f);
}
inline NIMRTC_API_STABLE std::string_view video_codec_name(VideoCodecKind k) noexcept {
    return video_frame::codec_name(k);
}
inline NIMRTC_API_STABLE std::string_view gpu_backend_name(GpuBackend b) noexcept {
    return video_frame::gpu_backend_name(b);
}

/** Per-pixel-format compatibility shims — video_frame uses PixelFormat,
 *  but old plugin code may still reference VideoPixelFormat (same values). */

// ---------------------------------------------------------------------------
// VideoFrame — unified frame reference (CPU + GPU + info)
// ---------------------------------------------------------------------------
//
// Canonical definition lives in video_frame::VideoFrame (with GpuBuffer,
// GpuHandle, etc.). `plugins::VideoFrame` is a typedef so all plugin code
// can keep using `plugins::VideoFrame`.
//
// Plugins SHOULD now access GPU zero-copy via VideoFrame::has_gpu() and
// VideoFrame::gpu_buffer(); CPU fallback via VideoFrame::cpu_buffer().
//
// The old CPU-only fields (plane_y/u/v, stride_y/u/v) are gone — use the
// GpuBuffer's `cpu_mirror` plane pointers instead. See codec_plugin.cpp's
// StubEncoder below for a migration example.

using NIMRTC_API_STABLE VideoFrame       = video_frame::VideoFrame;
using NIMRTC_API_STABLE EncodedVideoFrame = video_frame::EncodedVideoFrame;

// ---------------------------------------------------------------------------
// Codec backend selection (remote-desktop plan B2)
// ---------------------------------------------------------------------------

/**
 * @brief Which class of codec backend the engine should use.
 *
 * ## Why this is a separate knob from `video_codec_name`
 *
 * `video_codec_name` names a *codec* ("h264", "vp9", ...).  This names
 * a *class of implementation* for that codec.  The two are orthogonal:
 * "H.264" can be encoded by NVENC, by VA-API, by VideoToolbox or by
 * OpenH264, and a host may want to pin the choice.
 *
 * ## The three values
 *
 * - `kAuto` — pick the best available backend: hardware first, then
 *   software.  This is the default, and it is what the plan's
 *   "hardware-first" claim means.  The choice is reported in the stats,
 *   so a host can see which backend was actually used.
 * - `kHardware` — **only** hardware backends are eligible.  When none
 *   is available the selection **fails** rather than silently falling
 *   back to software: a host that asked for hardware and got software
 *   has a 1080p30 frame budget it cannot meet, and the failure must be
 *   loud.
 * - `kSoftware` — **only** software backends are eligible.  This is the
 *   explicit override, and it is what the plan's acceptance criterion
 *   ("an explicit `software` override really does use software") needs.
 *
 * ## The reporting rule
 *
 * Whatever the selection, the engine reports the outcome:
 * `Stats::video_codec_backend` names the backend and
 * `Stats::video_codec_hardware_accelerated` says whether it is hardware.
 * A machine with no hardware encoder running in `kAuto` mode therefore
 * "still runs (software path) and *says so* in the stats".
 */
enum class NIMRTC_API_STABLE VideoCodecBackendPreference : std::uint8_t {
    kAuto = 0,      ///< hardware first, software as the fallback
    kHardware = 1,  ///< hardware only — fail rather than fall back
    kSoftware = 2,  ///< software only — the explicit override
};

/**
 * @brief The same question as `VideoCodecBackendPreference`, in the
 *        codec module's own vocabulary.
 *
 * The two enums answer the identical question — "which class of
 * encoder may be picked?" — and they carry the identical values, so
 * one converts into the other without a table.  The seam keeps both
 * spellings because the *engine* parses the host's configuration into
 * the short one while the *codec module* speaks the long one.
 */
constexpr NIMRTC_API_STABLE VideoCodecBackendPreference
to_backend_preference(CodecBackend policy) noexcept {
    switch (policy) {
        case CodecBackend::kHardware: return VideoCodecBackendPreference::kHardware;
        case CodecBackend::kSoftware: return VideoCodecBackendPreference::kSoftware;
        case CodecBackend::kAuto:     break;
    }
    return VideoCodecBackendPreference::kAuto;
}

/**
 * @brief Parse a backend preference from its configuration string.
 *
 * Accepts "auto" (the default), "hardware" and "software", case
 * insensitively.  An empty string means "auto".
 *
 * @return The preference, and whether the string was understood.
 */
inline NIMRTC_API_STABLE bool parse_video_codec_backend_preference(
        std::string_view text, VideoCodecBackendPreference& out) noexcept {
    if (text.empty() || text == "auto") {
        out = VideoCodecBackendPreference::kAuto;
        return true;
    }
    if (text == "hardware" || text == "hw") {
        out = VideoCodecBackendPreference::kHardware;
        return true;
    }
    if (text == "software" || text == "sw") {
        out = VideoCodecBackendPreference::kSoftware;
        return true;
    }
    return false;
}

/**
 * @brief The configuration-string spelling of a backend preference.
 */
inline NIMRTC_API_STABLE std::string_view video_codec_backend_preference_name(
        VideoCodecBackendPreference pref) noexcept {
    switch (pref) {
        case VideoCodecBackendPreference::kHardware: return "hardware";
        case VideoCodecBackendPreference::kSoftware: return "software";
        case VideoCodecBackendPreference::kAuto:     break;
    }
    return "auto";
}

// ---------------------------------------------------------------------------
// Video codec configuration
// ---------------------------------------------------------------------------

// Content hint (remote-desktop plan B7 / RD-3)
// ---------------------------------------------------------------------------

/**
 * @brief What kind of picture the encoder is looking at.
 *
 * A screen capture is *not* a camera pointed at a monitor (RD-3): it
 * has flat regions, sharp edges, text and very little motion, and a
 * camera-style encoder setting (high QP on detail, motion estimation
 * everywhere, a fixed quantiser) spends most of its bitrate on noise
 * the viewer does not care about.
 *
 * The hint is what lets the encoder switch to screen-content coding:
 * intra block copy, a palette / text mode, a higher quantiser on flat
 * regions, and a lower motion search depth.  It is also what the SDP
 * carries (`a=content-hint:` media-level attribute, plus the
 * `x-google-content-hint` fmtp parameter for H.264), so the *sender*
 * can tune the encoder and the *receiver* can know what to expect.
 *
 * The values mirror the WebRTC `RTCContentHint` vocabulary so a
 * WebRTC-compatible peer understands the SDP attribute unchanged.
 */
enum class NIMRTC_API_STABLE ContentHint : std::uint8_t {
    /** No hint — the encoder uses its default (camera-style) tuning. */
    kUnspecified = 0,
    /** The picture has motion; favour temporal prediction. */
    kMotion      = 1,
    /** The picture has fine detail (a camera, a document scan). */
    kDetail      = 2,
    /** The picture is text (a terminal, an editor, a spreadsheet). */
    kText        = 3,
};

/** Human-readable content-hint name (for logs and SDP). */
inline NIMRTC_API_STABLE std::string_view content_hint_name(ContentHint h) noexcept {
    switch (h) {
        case ContentHint::kMotion: return "motion";
        case ContentHint::kDetail: return "detail";
        case ContentHint::kText:   return "text";
        default:                   return "";
    }
}

/** The `a=content-hint:` SDP attribute value for a hint.
 *  Empty for `kUnspecified` — the attribute is then omitted entirely. */
inline NIMRTC_API_STABLE std::string_view content_hint_sdp_value(
        ContentHint h) noexcept {
    return content_hint_name(h);
}

// ---------------------------------------------------------------------------
// Colour description (remote-desktop plan C5)
// ---------------------------------------------------------------------------

/** The range of the luma and chroma values (ITU-T H.273 "video_full_range"
 *  / "video_range").
 *
 *  This is not a cosmetic detail: getting it wrong produces a picture
 *  that looks washed out or crushed, and the usual reaction is "the
 *  codec is broken".  A desktop compositor delivers **full range**
 *  (the whole 0..255 code range carries signal); a camera in the
 *  default BT.601 studio setup delivers **limited range** (16..235).
 *  Conflating the two shifts the picture by a visible amount. */
// The seam's colour vocabulary is the `video_frame` module's: the frame is
// what carries the description, so the module is where it is defined, and
// the seam re-exports it.
//
// The `VideoColor*` spellings are the seam's own (they predate the module
// type) and are kept as aliases, so a plug-in written against either
// spelling compiles — and, more importantly, the two spellings are the
// *same* type, so a value written with one can be read with the other.
using NIMRTC_API_STABLE VideoColorRange  = video_frame::ColorRange;
using NIMRTC_API_STABLE VideoColorMatrix = video_frame::ColorMatrix;
using NIMRTC_API_STABLE VideoColorDescription = video_frame::ColorDescription;

// ---- The shorter spellings (the same types, not a second set) -------------
//
// `plugins::ColorRange` and friends are what a plug-in that was written
// against the shorter vocabulary expects; they are aliases of the
// `VideoColor*` types above, so the two spellings cannot drift.

using NIMRTC_API_STABLE ColorRange  = VideoColorRange;
using NIMRTC_API_STABLE ColorMatrix = VideoColorMatrix;
using NIMRTC_API_STABLE ColorDescription = VideoColorDescription;

/** Human-readable colour-range name (for logs and SDP). */
inline NIMRTC_API_STABLE std::string_view color_range_name(
        ColorRange r) noexcept {
    return video_frame::color_range_name(r);
}

/** Human-readable colour-matrix name (for logs and SDP). */
inline NIMRTC_API_STABLE std::string_view color_matrix_name(
        ColorMatrix m) noexcept {
    return video_frame::color_matrix_name(m);
}

/** Video codec configuration (passed at open() time).
 *
 *  The open-time *negotiation*: geometry, codec family, payload type,
 *  and the handful of policies the codec module needs while it builds
 *  the backend.  Everything that changes while the session runs lives
 *  in `VideoEncoderParams` instead. */
struct NIMRTC_API_STABLE VideoCodecConfig {
    /** Target width in pixels. */
    std::uint32_t width = 0;

    /** Target height in pixels. */
    std::uint32_t height = 0;

    /** Target frame rate in frames per second. */
    std::uint32_t fps = 30;

    /** Target bitrate in bits per second (0 = codec default). */
    std::uint32_t bitrate_bps = 0;

    /** Keyframe interval (max frames between IDR frames). */
    std::uint32_t keyframe_interval = 60;

    /** Pixel format codec accepts as input / produces as output. */
    VideoPixelFormat pixel_format = VideoPixelFormat::kI420;

    /** Codec family this config applies to. */
    VideoCodecKind codec = VideoCodecKind::kUnknown;

    /** RTP payload type (e.g. 102 for H264, 96 for VP8 in WebRTC). */
    std::uint8_t payload_type = 0;

    /** Human-readable codec name (e.g. "h264"). */
    std::string_view name;

    // ---- Backend selection (remote-desktop plan B2) ------------------------
    //
    // Two spellings of the same question, kept in step by the engine:
    // `backend_preference` is the codec seam's own vocabulary, and
    // `backend_policy` is the one the engine's configuration parses
    // into.  A plug-in written against either spelling compiles, and
    // because both are plain enums the engine copies one into the
    // other when it fills the config.

    /** Which class of backend to use (remote-desktop plan B2).
     *
     * The engine fills this from `EngineConfig::video_codec_backend` and
     * the module's backend selector honours it.  `kAuto` (the default)
     * is "hardware first, software as the fallback"; `kHardware` and
     * `kSoftware` restrict the selection to one class and *fail* rather
     * than fall back. */
    VideoCodecBackendPreference backend_preference =
        VideoCodecBackendPreference::kAuto;

    /** Which class of encoder the host insists on (B2).
     *
     * The same question as `backend_preference` above, spelled with
     * the codec module's own vocabulary. */
    CodecBackend backend_policy = CodecBackend::kAuto;

    // ---- The GPU device the encoder should create its session on (B2) -----
    //
    // A hardware encoder registers the input surface with the driver's
    // encode session, and the driver accepts the registration **only
    // if the surface was created on the same device the session was
    // opened with**.  On Windows this is not a policy choice - a
    // texture from a different `ID3D11Device` (even on the same
    // physical adapter) is refused with
    // `NV_ENC_ERR_RESOURCE_REGISTER_FAILED` (status 9).
    //
    // So the encoder has to be told *which* device to use, and the
    // answer comes from the capture device that produces the frames.
    // The engine fills this in from the capture device's
    // `gpu_context()` before the codec is opened.
    //
    // Left empty (the default), the encoder creates its **own** device -
    // which is correct for a codec that only ever sees CPU pixels, and
    // wrong for one that is handed foreign surfaces.  A host that feeds
    // its own GPU frames sets this explicitly.
    GpuContext gpu_context;

    // ---- The picture the encoder is looking at (B7 / C5) -------------------
    //
    // These ride along with the open-time configuration so the codec
    // module can honour them while it builds the backend: the encoder's
    // tuning needs the content hint (B7) and the colour description (C5).

    /** What kind of picture the encoder is looking at (B7).
     *
     * The same question as the content hint in `VideoEncoderParams`
     * below - the open-time value is what the backend is *built* for,
     * the live one is what it is *tuned* for. */
    ContentHint content_hint = ContentHint::kUnspecified;

    /** The luma/chroma range of the picture (C5). */
    ColorRange color_range = ColorRange::kUnspecified;

    /** The YUV/RGB matrix of the picture (C5). */
    ColorMatrix color_matrix = ColorMatrix::kUnspecified;
};

// ---------------------------------------------------------------------------
// Encoder parameter set (remote-desktop plan B12)
// ---------------------------------------------------------------------------

/**
 * @brief A rectangle in *source* pixels.
 *
 * The unit is the pixel of the **captured** surface, before any scaling
 * the pipeline may apply — the same convention `plugins::CaptureRegion`
 * uses, so a capture rectangle can be handed to the encoder unchanged.
 */
struct NIMRTC_API_STABLE VideoRegion {
    std::uint32_t x      = 0;
    std::uint32_t y      = 0;
    std::uint32_t width  = 0;
    std::uint32_t height = 0;

    /** True iff the rectangle covers no pixels at all. */
    [[nodiscard]] bool empty() const noexcept {
        return width == 0 || height == 0;
    }
};

// ---------------------------------------------------------------------------
// Low-latency coding tools (embodied-AI P1, slice e-p1-lowlatency-encoder)
// ---------------------------------------------------------------------------

/**
 * @brief How a frame is split into slices.
 *
 * A slice is an independently decodable strip of one picture.  The
 * choice is a latency / resilience trade-off, not a quality one:
 *
 *   - **one slice per frame** is the lowest-latency shape.  The encoder
 *     can hand the first slice to the packetiser before it has finished
 *     the last one, and a decoder can start on the first slice as soon
 *     as it arrives.
 *   - **several slices** cost a little coding efficiency (each slice
 *     restarts entropy coding) but bound the damage of a lost packet:
 *     only the slice that was lost is unrecoverable, not the frame.
 *
 * A closed control loop (teleoperation) wants the first shape; a lossy
 * uplink wants the second.  `kAuto` means "the backend's own default",
 * which is what every existing backend does today.
 */
enum class NIMRTC_API_STABLE VideoSliceMode : std::uint8_t {
    /** The backend's own default (today: whatever it did before). */
    kAuto = 0,
    /** One slice per frame — the lowest-latency shape. */
    kSingleSlice = 1,
    /** Several slices per frame — better loss resilience. */
    kMultiSlice = 2,
    /** As many slices as the backend allows. */
    kMaxSlices = 3,
};

/** Human-readable slice-mode name (for logs / stats). */
inline NIMRTC_API_STABLE std::string_view video_slice_mode_name(
        VideoSliceMode m) noexcept {
    switch (m) {
        case VideoSliceMode::kSingleSlice: return "single";
        case VideoSliceMode::kMultiSlice:  return "multi";
        case VideoSliceMode::kMaxSlices:   return "max";
        case VideoSliceMode::kAuto:        break;
    }
    return "auto";
}

/**
 * @brief Which frame to drop when the encoder cannot keep up.
 *
 * The encoder's input queue is bounded, and a closed control loop would
 * rather lose a frame than fall behind: a late frame is worthless to a
 * teleoperator, and an unbounded queue turns "late" into "lagging
 * forever".  Which frame to drop is the policy:
 *
 *   - **drop the oldest** keeps the freshest picture, which is what a
 *     control loop wants (the operator acts on what is in front of them);
 *   - **drop the newest** preserves temporal order, which is what an
 *     offline-quality stream wants.
 *
 * `kNone` never drops: the encoder blocks or the caller handles it, and
 * that is the default, so an existing deployment is unchanged.
 */
enum class NIMRTC_API_STABLE VideoDropFramePolicy : std::uint8_t {
    /** Never drop (the default, and the pre-existing behaviour). */
    kNone = 0,
    /** Discard the oldest queued frame to make room for the newest. */
    kDropOldest = 1,
    /** Discard the arriving frame, keeping the queued ones. */
    kDropNewest = 2,
};

/** Human-readable drop-policy name (for logs / stats). */
inline NIMRTC_API_STABLE std::string_view video_drop_frame_policy_name(
        VideoDropFramePolicy p) noexcept {
    switch (p) {
        case VideoDropFramePolicy::kDropOldest: return "drop-oldest";
        case VideoDropFramePolicy::kDropNewest: return "drop-newest";
        case VideoDropFramePolicy::kNone:       break;
    }
    return "none";
}

/** The *one* parameter set the engine computes and pushes to the encoder.
 *
 *  ## Why this struct exists
 *
 *  The encoder is a **passive** component: it does not know about the
 *  bandwidth estimator, the rate controller, the feedback stream, or the
 *  resolution ladder.  Everything it needs to know about the stream it
 *  is coding arrives through this one struct, pushed by the engine
 *  through `IVideoCodec::set_params()`.
 *
 *  Before this struct the encoder learned its parameters implicitly, at
 *  `open()` time, through `VideoCodecConfig` — and then the only live
 *  update path was `update_config()`, which took a whole *config* and
 *  was used for one thing only (the bitrate).  That left three gaps:
 *
 *    - a resolution change could not be expressed (the geometry lives in
 *      `VideoCodecConfig`, but the encoder was never told to re-init);
 *    - a quality target (QP) had no home;
 *    - the content hint (screen vs camera) had no home.
 *
 *  ## The contract
 *
 *  The engine computes the whole set in **one** place and pushes it.  A
 *  codec never derives a parameter from a neighbouring field, and never
 *  asks a rate controller for one.  The struct is therefore the complete
 *  description of "what the encoder should be producing right now".
 */
struct NIMRTC_API_STABLE VideoEncoderParams {
    /** Target width in pixels.  A change means a parameter-set change
     *  (B13): the encoder must restart and emit the new SPS / PPS (or
     *  VPS / AV1 sequence header) with the next frame. */
    std::uint32_t width = 0;

    /** Target height in pixels.  See `width`. */
    std::uint32_t height = 0;

    /** Target frame rate in frames per second. */
    std::uint32_t fps = 30;

    /** Target bitrate in bits per second (0 = the codec's own default). */
    std::uint32_t bitrate_bps = 0;

    /** Maximum number of frames between two IDR frames.
     *
     *  A keyframe *request* from the peer overrides this for one frame
     *  (`IVideoCodec::force_keyframe()`); this is the steady-state
     *  interval. */
    std::uint32_t keyframe_interval = 60;

    /** Quality target (quantiser).  0 = best quality, 51 = worst for
     *  H.264; the exact range is codec-family specific.  255 means
     *  "unset" — the codec uses its own rate-control default. */
    std::uint8_t qp = 255;

    /** The pixel format the encoder expects as input. */
    VideoPixelFormat pixel_format = VideoPixelFormat::kI420;

    /** The content hint — screen content and camera content want
     *  different coding tools (remote-desktop plan B7 / RD-3).
     *
     *  `kUnspecified` means "the engine has no opinion", which is the
     *  correct value for a camera stream.
     *
     *  It is the *same* type as the seam-level `plugins::ContentHint`
     *  above — the nested spelling is an alias, not a second enum, so a
     *  value written with one spelling can be read with the other. */
    using ContentHint = ::nimrtc::plugins::ContentHint;

    /** The content hint for this stream. */
    ContentHint content_hint = ContentHint::kUnspecified;

    /** The colour description of the stream (remote-desktop plan C5).
     *
     *  The encoder honours it: a full-range picture must not be coded
     *  as if it were limited, and the matrix must match the one the
     *  pixels were produced with.  `known() == false` means "nobody
     *  said", which is the correct value when the source does not
     *  know. */
    VideoColorDescription color;

    /**
     * @brief The region of higher fidelity (remote-desktop plan C4).
     *
     * The ROI is the sub-rectangle the encoder should code at higher
     * fidelity — the cursor, the region the operator is looking at, the
     * window being dragged.  ADR-022 is explicit that the ROI is *not*
     * the capture region: the capture region says *what* to capture, the
     * ROI says *where to spend the bits*.
     *
     * The rectangle is in **output (encoder) pixels** — the engine scales
     * the capture-space ROI when it computes the parameter set, so the
     * encoder never has to know the capture resolution.  That is what
     * makes the ROI survive a ladder resolution change: the engine
     * rescales it, the encoder just sees the rectangle it must honour.
     *
     * `std::nullopt` means "no ROI" — the encoder codes the whole frame
     * at one quality, which is the correct value for camera content and
     * for a screen whose whole picture matters equally.
     */
    std::optional<VideoRegion> roi;

    // ---- Low-latency coding tools (embodied-AI P1) ------------------------
    //
    // The knobs a closed control loop (teleoperation) needs and a
    // general call does not.  Every default below reproduces the
    // pre-existing behaviour exactly, so a codec that ignores them
    // entirely codes byte-for-byte what it coded before.

    /** Maximum number of B-frames the encoder may insert.
     *
     *  Zero (the default) means **no B-frames** in the sense the phrase
     *  is used here: the encoder never reorders, so the decode order is
     *  the display order and there is no reorder delay.  A B-frame costs
     *  one frame interval of latency twice over (it cannot be decoded
     *  until a later frame exists, and it cannot be displayed until it
     *  is decoded).
     *
     *  Note the pre-existing behaviour: backends are configured with
     *  zero B-frames already on the low-latency presets, and this field
     *  makes the request explicit and checkable rather than implicit in
     *  a preset.  A backend that cannot disable B-frames reports
     *  `kErrUnsupported` from `set_params()` rather than silently
     *  keeping them. */
    std::uint32_t max_b_frames = 0;

    /** How the picture is split into slices.  `kAuto` = the backend's
     *  own default. */
    VideoSliceMode slice_mode = VideoSliceMode::kAuto;

    /** Which frame to drop when the encoder cannot keep up.
     *  `kNone` = never drop. */
    VideoDropFramePolicy drop_frame_policy = VideoDropFramePolicy::kNone;

    /** The shortest interval between two IDRs, in milliseconds.
     *
     *  `keyframe_interval` is a *maximum* (frames between IDRs); this is
     *  a *minimum*.  It exists because the rate controller, the
     *  keyframe-request feedback and a scene cut can each force an IDR,
     *  and a burst of IDRs is a bandwidth spike exactly when the link is
     *  congested.  Zero (the default) means "no minimum": a forced
     *  keyframe is honoured immediately, which is the pre-existing
     *  behaviour. */
    std::uint32_t min_keyframe_interval_ms = 0;

    /** True iff the parameter set asks for a no-reorder configuration
     *  (no B-frames). */
    [[nodiscard]] bool is_low_latency() const noexcept {
        return max_b_frames == 0;
    }

    /** True iff the parameter set carries a keyframe-rate floor. */
    [[nodiscard]] bool has_keyframe_floor() const noexcept {
        return min_keyframe_interval_ms != 0;
    }

    /** True iff `qp` carries a meaningful value (i.e. != 255). */
    [[nodiscard]] bool has_qp() const noexcept { return qp != 255; }

    /** True iff the geometry is set (non-zero width and height). */
    [[nodiscard]] bool has_geometry() const noexcept {
        return width != 0 && height != 0;
    }

    /** True iff a region of higher fidelity was requested. */
    [[nodiscard]] bool has_roi() const noexcept { return roi.has_value(); }
};

// ---------------------------------------------------------------------------
// Incremental (dirty-rect) encode — remote-desktop plan B9
// ---------------------------------------------------------------------------

/**
 * @brief How the changed region must be signalled to the peer.
 *
 * The sender has to tell the peer *which* region changed, otherwise the
 * peer cannot invalidate it.  Two honest options exist:
 *
 *  - `kRegionRefresh` — a region-scoped refresh notification (the
 *    NimRTC RTCP "region refresh" message; see
 *    `nimrtc::video_rtcp_feedback::build_region_refresh`).  The peer
 *    learns the region and refreshes exactly that area.
 *  - `kFullKeyframe` — the codec cannot express a region, so the sender
 *    falls back to a full key frame and says so.
 */
enum class NIMRTC_API_STABLE VideoRegionSignalling : std::uint8_t {
    kNone          = 0,  ///< do not signal the region
    kRegionRefresh = 1,  ///< signal the region (region-refresh message)
    kFullKeyframe  = 2,  ///< fall back to a full key frame
};

/**
 * @brief An opt-in request to encode only the changed region of a frame.
 *
 * ## What this is for
 *
 * Remote-desktop plan **B9**: "the encoder encodes only the changed
 * region and signals the region to the peer (a region-invalidation /
 * loss-region refresh mechanism)".
 *
 * This is a **screen-content-specific optimisation** and is explicitly
 * *not* part of the generic video path: the request is inert until a
 * host asks for it, and the encoder-side capability query
 * (`IVideoEncoder::supports_incremental_encode()`) says whether the
 * codec can honour it at all.
 *
 * ## The contract
 *
 *  - `enabled == false` means "no incremental request" — the encoder
 *    codes the whole frame, exactly as before.  This is the default, so
 *    a codec that ignores the request entirely behaves unchanged.
 *  - `full_frame == true` means "everything changed" — the request
 *    carries no information and the encoder must code the whole frame.
 *  - `regions` lists the changed areas, in source pixels.
 *  - `allow_skip_unchanged` says whether the encoder may *skip* the
 *    unchanged area (true) or must still code it (false — some codecs
 *    can code a region without skipping the rest, which is a
 *    different, cheaper win).
 *  - `signalling` says how the region must reach the peer.
 */
struct NIMRTC_API_STABLE VideoIncrementalEncodeRequest {
    /** True iff the request is meaningful. Default = false. */
    bool enabled = false;

    /** True iff the whole frame changed (no incremental benefit). */
    bool full_frame = true;

    /** The changed regions, in source pixels. */
    std::vector<VideoRegion> regions;

    /** True iff the encoder may skip the unchanged area. */
    bool allow_skip_unchanged = false;

    /** How the changed region is signalled to the peer. */
    VideoRegionSignalling signalling = VideoRegionSignalling::kRegionRefresh;

    /** True iff the request asks for an incremental encode of a sub-region. */
    [[nodiscard]] bool is_incremental() const noexcept {
        return enabled && !full_frame && !regions.empty();
    }
};

// ---------------------------------------------------------------------------
// Codec statistics
// ---------------------------------------------------------------------------

/** Per-spatial-layer encode counts (VP9 SVC send, slice s1).
 *
 *  One entry per declared spatial layer; index i counts frames/bytes for
 *  the frames the encoder *emitted* at layer i (layers above the active
 *  selection are encoded but not counted). */
struct NIMRTC_API_STABLE VideoCodecLayerStats {
    /** Frames emitted at this spatial layer. */
    std::uint64_t frames_encoded = 0;
    /** Compressed bytes emitted at this spatial layer. */
    std::uint64_t bytes_encoded = 0;
};

struct NIMRTC_API_STABLE VideoCodecStats {
    /** Total frames successfully encoded. */
    std::uint64_t frames_encoded = 0;
    /** Total bytes of encoded payload output. */
    std::uint64_t bytes_encoded = 0;
    /** Total frames successfully decoded. */
    std::uint64_t frames_decoded = 0;
    /** Total bytes of encoded payload consumed by decoder. */
    std::uint64_t bytes_decoded = 0;
    /** Encode errors. */
    std::uint64_t encode_errors = 0;
    /** Decode errors (malformed packet, codec error). */
    std::uint64_t decode_errors = 0;
    /** Total frames skipped by the encoder (e.g. rate-limiting). */
    std::uint64_t frames_skipped = 0;
    /** Frames encoded through the GPU zero-copy path (no CPU staging).
     *
     *  The counterpart of the engine's own `video_zero_copy_frames`
     *  counter: this one is the codec's own statement that it consumed
     *  a native handle (remote-desktop plan B15). */
    std::uint64_t frames_encoded_zero_copy = 0;
    /** Frames encoded through the CPU staging path. */
    std::uint64_t frames_encoded_staged = 0;
    /** Keyframes produced (IDR frames). */
    std::uint64_t keyframes_encoded = 0;
    /** Bytes copied CPU↔GPU inside the codec (0 on a pure hardware path). */
    std::uint64_t bytes_copied = 0;
    /** The sum of the per-frame encode durations, in microseconds.
     *
     *  The engine divides it by `frames_encoded` to get the mean encode
     *  latency; the codec owns the measurement because only it knows
     *  where the encode actually starts and ends. */
    std::uint64_t encode_latency_us_total = 0;
    /** The largest single encode duration seen, in microseconds. */
    std::uint64_t encode_latency_us_max = 0;


    // ---- Telemetry (remote-desktop plan B15) -------------------------------
    //
    // The numbers that make a live session *explainable*: which backend
    // is actually running, whether the frames took the zero-copy path
    // or were staged through the CPU, what the encoder is actually
    // producing, and how long it takes.

    /** The backend identifier that produced this codec ("nvenc", "h264",
     *  "qsv", ...).  Empty when the codec does not know. */
    std::string backend_id;

    /** True iff this codec instance runs on a hardware encoder. */
    bool hardware = false;

    /** True iff the *last* frame took the zero-copy path (the GPU handle
     *  went straight into the encoder).  False means the frame was
     *  staged through the CPU. */
    bool zero_copy = false;

    /** The bitrate the encoder was *asked* for, in bits per second. */
    std::uint32_t configured_bitrate_bps = 0;

    /** The bitrate the encoder actually produced, in bits per second,
     *  averaged over the session.  0 until enough frames have been
     *  encoded to make the average meaningful. */
    std::uint32_t actual_bitrate_bps = 0;

    /** The average encode latency, in microseconds. */
    std::uint32_t avg_encode_latency_us = 0;

    /** The number of frames that took the zero-copy path.
     *
     *  The counterpart of `frames_encoded_zero_copy` above: the two
     *  count the same frames from two sides — the codec's own
     *  statement and the engine's own accounting.  They are kept
     *  apart because they are read by different consumers (the
     *  benchmark reads the codec's, the engine's telemetry reads its
     *  own), and a disagreement between them is a *finding*, not
     *  noise. */
    std::uint64_t zero_copy_frames = 0;

    /** The number of frames that had to be staged through the CPU. */
    std::uint64_t staged_frames = 0;

    /** How many frames the encoder had to skip because its input queue
     *  was full (the encoder is behind the capture). */
    std::uint64_t queue_drops = 0;

    /** How many times the encoder tore down and rebuilt its hardware
     *  session after a driver error (e.g. VA-API `recover_session()`).
     *  The first frame after a rebuild is a forced IDR, so this counter
     *  is what makes a silent recovery visible to operators. */
    std::uint64_t recoveries = 0;

    /** How many encode() calls returned the "no output yet, retry later"
     *  answer (`kErrTryAgain`) instead of a packet.  Normal for an
     *  asynchronous encoder still filling its pipeline; a spike means
     *  the pipeline is draining slower than frames arrive. */
    std::uint64_t try_again = 0;

    // ---- Spatial-layer statistics (VP9 SVC send, slice s1) ----------------
    //
    // The send side of SVC reports how many layers it declared, which
    // layer the most recent frame was emitted at, and the per-layer
    // frame/byte counts.  Single-layer encoders leave the first two at
    // their defaults (1 and 0) and the per-layer vector empty, so the
    // fields are additive for existing backends (ADR-015).

    /** Number of declared spatial layers (1 when not layered). */
    std::uint32_t spatial_layers = 1;

    /** The SID of the most recent frame the encoder wrote (0 when the
     *  encoder is single-layer or only layer 0 is emitted). */
    std::uint32_t encoded_layer = 0;

    /** Per-spatial-layer emit counts; size == 0 for a single-layer
     *  encoder, size == spatial_layers for a layered one. */
    std::vector<VideoCodecLayerStats> layers_encoded;
};

// ---------------------------------------------------------------------------
// Codec capabilities (remote-desktop plan B1)
// ---------------------------------------------------------------------------

/**
 * @brief What a codec implementation can actually do.
 *
 * ## Why this exists
 *
 * The plan's B1 row asks for a **capability query** on the split codec
 * seam: "supported profiles, resolutions, pixel formats, fps, max
 * bitrate, zero-copy".
 *
 * The reason is not politeness.  Before the query existed, a host
 * asking for a geometry the codec cannot handle discovered the problem
 * at the **first frame** -- the encoder returned an error, the frame was
 * dropped, and the session looked like a network problem.  B1's
 * acceptance criterion says it must be caught at `open()` instead:
 *
 *   > "the engine rejects an unsupported resolution at `open()` with a
 *   >  clear error instead of failing at the first frame"
 *
 * The query is what makes that possible.
 *
 * ## The shape
 *
 * The capability struct describes the *limits*, not the configuration.
 * A codec that can do 4K at 60 fps and 1080p at 120 fps reports both
 * the maximum resolution and the maximum frame rate; it does not claim
 * that every combination works.
 */
struct NIMRTC_API_STABLE VideoCodecCapabilities {
    /** The pixel formats the codec accepts as input / produces as output. */
    std::vector<VideoPixelFormat> pixel_formats{};

    /** The codec profiles the implementation supports.
     *
     *  The values are codec-family specific (H.264: "baseline",
     *  "main", "high"; AV1: "main", "high"; ...).  An empty list means
     *  "the implementation does not enumerate its profiles", which is
     *  the honest answer for a stub. */
    std::vector<std::string> profiles{};

    /** The largest width the codec accepts, in pixels (0 = unlimited). */
    std::uint32_t max_width = 0;
    /** The largest height the codec accepts, in pixels (0 = unlimited). */
    std::uint32_t max_height = 0;
    /** The smallest width the codec accepts, in pixels (0 = unlimited). */
    std::uint32_t min_width = 0;
    /** The smallest height the codec accepts, in pixels (0 = unlimited). */
    std::uint32_t min_height = 0;

    /** The largest frame rate the codec accepts (0 = unlimited). */
    std::uint32_t max_fps = 0;

    /** The largest bitrate the codec accepts, in bits per second
     *  (0 = unlimited / the codec has no ceiling). */
    std::uint32_t max_bitrate_bps = 0;

    /** True iff the codec can consume a GPU handle without staging. */
    bool zero_copy_encode = false;
    /** True iff the codec can produce a GPU surface. */
    bool zero_copy_decode = false;

    /**
     * @brief True iff the codec accepts the given geometry.
     *
     * A dimension of 0 in the *request* means "unconstrained" (the host
     * did not pin it), and a dimension of 0 in the *capability* means
     * "this codec has no limit in that direction".
     */
    [[nodiscard]] bool accepts_size(std::uint32_t width,
                                    std::uint32_t height) const noexcept {
        if (width == 0 || height == 0) return false;
        if (max_width != 0 && width > max_width) return false;
        if (max_height != 0 && height > max_height) return false;
        if (min_width != 0 && width < min_width) return false;
        if (min_height != 0 && height < min_height) return false;
        return true;
    }

    /** True iff the codec accepts the given frame rate. */
    [[nodiscard]] bool accepts_fps(std::uint32_t fps) const noexcept {
        if (fps == 0) return true;
        return max_fps == 0 || fps <= max_fps;
    }

    /** True iff the codec accepts the given bitrate. */
    [[nodiscard]] bool accepts_bitrate(std::uint32_t bps) const noexcept {
        if (bps == 0) return true;
        return max_bitrate_bps == 0 || bps <= max_bitrate_bps;
    }

    /** True iff the codec accepts the given pixel format. */
    [[nodiscard]] bool accepts_pixel_format(VideoPixelFormat fmt) const noexcept {
        if (pixel_formats.empty()) return true;   // not enumerated
        for (const auto f : pixel_formats) {
            if (f == fmt) return true;
        }
        return false;
    }
};

// ---------------------------------------------------------------------------
// HevcPtsSummary — the H.265 parameter sets of one keyframe (plan Q1b)
// ---------------------------------------------------------------------------

/**
 * @brief What an H.265 keyframe's parameter sets said, in the terms a
 *        parameter-set *switch* is asserted in.
 *
 * Q1b (`docs/plan/v1.3-plan.md` §9, Track R) asks for one thing: a
 * mid-stream VPS / SPS / PPS change must be decoded by the *same* NVDEC
 * session, with the new picture's geometry, and without the receiver
 * asking for a key frame.  Three of those four facts live in the
 * bitstream, not in a status code:
 *
 *   - *the geometry* — `sps_width` x `sps_height`, read from the SPS the
 *     encoder wrote (an independent parse of ITU-T H.265 §7.3.2.2.1, not
 *     the driver's report of what it decoded);
 *   - *the parameter sets themselves* — `sps_hash` / `pps_hash`, so
 *     "they changed" is observable even when the geometry did not;
 *   - *which profile the sequence is in* — `ptl`, which is what a
 *     decoder session is created for and what a profile switch changes.
 *
 * The struct is deliberately *plain data* with no pointers: it crosses
 * the plugin boundary by value, in `IVideoEncoder::last_hevc_pts()`
 * / `IVideoDecoder::last_hevc_pts()`.
 */
struct NIMRTC_API_STABLE HevcPtsSummary {
    /** True iff the summarised access unit carried an SPS / PPS at all. */
    bool has_sps = false;
    bool has_pps = false;

    /** True iff it carried a VPS too.  A VPS change is its own switch:
     *  two sequences can share byte-identical SPS / PPS and still differ
     *  in a VPS the SPS references only by id (`vps_max_dec_pic_buffering`,
     *  the sub-layer structure, the profiling block). */
    bool has_vps = false;

    /** The *visible* picture size (conformance window applied). */
    std::uint32_t sps_width  = 0;
    std::uint32_t sps_height = 0;

    /** FNV-1a over the VPS / SPS / PPS RBSP (the NAL unit minus its
     *  header, emulation-prevention bytes removed).  Two access units
     *  whose parameter sets are byte-identical hash identically;
     *  anything a decoder could notice changing the picture's
     *  interpretation changes the hash. */
    std::uint64_t vps_hash = 0;
    std::uint64_t sps_hash = 0;
    std::uint64_t pps_hash = 0;

    /** `general_profile_idc` of the SPS's profile_tier_level. */
    std::uint8_t profile_idc = 0;
    /** True iff the SPS advertises a profile other than
     *  `general_profile_idc` through the compatibility flags or a
     *  sub-layer's profile_idc (ITU-T H.265 §A.3.2). */
    bool has_compatible_profiles = false;
};

// ---------------------------------------------------------------------------
// IVideoEncoder
// ---------------------------------------------------------------------------

/**
 * @brief The encode half of the codec seam.
 *
 * ## Why the split (plan B1)
 *
 * The combined `IVideoCodec` interface has a shape that does not match
 * reality.  A hardware encoder (NVENC) and a hardware decoder (NVDEC)
 * are *different libraries on different devices*; a composite wrapper
 * was needed to present them as one object.  The same is true for
 * asymmetric deployments: a camera gateway encodes but never decodes, a
 * viewer decodes but never encodes.
 *
 * Splitting the seam lets each side be provided by the thing that
 * actually implements it, and it removes the need for a composite.
 *
 * ## The compatibility promise
 *
 * `IVideoCodec` **stays**.  It is now a deprecated compatibility shim
 * that derives from both halves, so existing code that implements or
 * consumes `IVideoCodec` keeps compiling unchanged for one MINOR
 * cycle (ADR-015 Decision 3).
 */
class NIMRTC_API_STABLE IVideoEncoder : public virtual IPlugin {
public:
    /** The codec family this encoder produces. */
    virtual VideoCodecKind kind() const noexcept = 0;

    /** Human-readable codec name (e.g. "h264"). */
    virtual std::string_view codec_name() const noexcept = 0;

    /**
     * @brief Encode one raw frame to compressed bitstream.
     *
     * @param raw            Raw frame (must remain valid for the call).
     * @param output         Caller-owned buffer for compressed output.
     * @param output_capacity Capacity of @p output in bytes.
     * @param encoded_out    On success, populated with the encoded frame.
     * @return kOk on success; error code on failure.
     */
    virtual Status encode(const VideoFrame& raw,
                          std::uint8_t* output,
                          std::size_t   output_capacity,
                          EncodedVideoFrame& encoded_out) noexcept = 0;

    /** Force the encoder to emit a keyframe on the next encode() call.
     *  Used by PLI / FIR feedback handlers. */
    virtual Status force_keyframe() noexcept = 0;

    /**
     * @brief What this encoder can do (plan B1).
     *
     * The default implementation returns an *unconstrained* capability
     * set: it accepts every size, frame rate, bitrate and pixel format.
     * A codec that has real limits overrides this -- and an encoder
     * that does not know its own limits is the reason the plan asks
     * for the query at all.
     */
    virtual VideoCodecCapabilities capabilities() const noexcept {
        return {};
    }

    /** True iff this encoder can consume a GPU handle directly. */
    virtual bool supports_zero_copy_encode() const noexcept { return false; }

    /** Encode one GPU-handle frame.  The caller MUST keep @p gpu alive
     *  until this returns.  Default: kErrUnsupported. */
    virtual Status encode_zero_copy(const GpuBuffer& gpu,
                                    EncodedVideoFrame& encoded_out) noexcept {
        (void)gpu; (void)encoded_out;
        return kErrUnsupported;
    }

    /** The pool this encoder acquires its input surfaces from. */
    virtual std::shared_ptr<GpuBufferPool> input_pool() const noexcept {
        return nullptr;
    }

    /**
     * @brief Push the encoder's parameter set (remote-desktop plan B12).
     *
     * The engine computes the whole set in one place and pushes it; the
     * encoder is passive (it never asks a rate controller for anything).
     *
     * The default implementation derives a configuration from the
     * parameter set and forwards it to `update_config()`, so an encoder
     * that only knows how to reconfigure through its configuration
     * needs no code here.  An encoder that applies the parameters
     * differently (a hardware session that has to be rebuilt, say)
     * overrides this.
     */
    virtual Status set_params(const VideoEncoderParams& params) noexcept {
        VideoCodecConfig cfg = config();
        if (params.has_geometry()) {
            cfg.width  = params.width;
            cfg.height = params.height;
        }
        if (params.fps != 0)            cfg.fps = params.fps;
        if (params.bitrate_bps != 0)    cfg.bitrate_bps = params.bitrate_bps;
        if (params.keyframe_interval != 0) {
            cfg.keyframe_interval = params.keyframe_interval;
        }
        cfg.pixel_format = params.pixel_format;
        return update_config(cfg);
    }

    /**
     * @brief The encoder's current parameter set.
     *
     * The default implementation derives it from `config()`, so a codec
     * that does not override `set_params()` still reports something
     * coherent.  A codec that overrides `set_params()` should override
     * this too, so the reported parameters match what was actually
     * applied.
     */
    virtual VideoEncoderParams params() const noexcept {
        const VideoCodecConfig cfg = config();
        VideoEncoderParams p;
        p.width            = cfg.width;
        p.height           = cfg.height;
        p.fps              = cfg.fps;
        p.bitrate_bps      = cfg.bitrate_bps;
        p.keyframe_interval = cfg.keyframe_interval;
        p.pixel_format     = cfg.pixel_format;
        return p;
    }

    // ---- Incremental (dirty-rect) encode — remote-desktop plan B9 ---------
    //
    // The request is **opt-in** and the capability query defaults to
    // **false**, so a third-party codec that knows nothing about this
    // compiles unchanged and behaves unchanged: it keeps coding whole
    // frames, and the sender's fallback path reports it.

    /**
     * @brief True iff this encoder can code only the changed region.
     *
     *  A codec that cannot express a region answers false, and the
     *  sender falls back to a full key frame — and *says so* through its
     *  fallback counter (plan B9: "the mechanism is disabled when the
     *  codec does not support it and the fallback is reported").
     */
    virtual bool supports_incremental_encode() const noexcept { return false; }

    /**
     * @brief Push the incremental-encode request for the next frame.
     *
     *  The request describes which region(s) of the next frame changed
     *  and whether the encoder may skip the unchanged area.  The default
     *  implementation returns `kErrUnsupported`, which is the honest
     *  answer for a codec that does not implement the mechanism.
     */
    virtual Status set_incremental_request(
            const VideoIncrementalEncodeRequest& request) noexcept {
        (void)request;
        return kErrUnsupported;
    }

    /** The incremental-encode request currently in force. */
    virtual VideoIncrementalEncodeRequest incremental_request() const noexcept {
        return {};
    }

    /**
     * @brief The region the encoder actually coded in the last encode().
     *
     *  A codec that supports incremental encode reports the region it
     *  coded, so the sender can verify that the encoded area is the one
     *  that was requested (and can report a mismatch instead of
     *  pretending).
     */
    virtual VideoRegion last_encoded_region() const noexcept { return {}; }

    /** Snapshot of the encoder's statistics. */
    virtual VideoCodecStats stats() const noexcept = 0;

    // ---- Configuration ----------------------------------------------------
    //
    // The configuration a codec was *created* with is a property of the
    // instance, and an adaptive-bitrate host needs to be able to change
    // it live.  The split seam therefore carries the same two hooks the
    // combined `IVideoCodec` has.
    //
    // They are **not** pure virtual: an implementation that genuinely
    // cannot change its configuration (a decoder whose geometry comes
    // from the bitstream, for instance) inherits the default, which
    // reports the configuration it was created with and refuses the
    // change with `kErrUnsupported` -- the honest answer, and one that
    // keeps an existing implementation compiling unchanged.

    /** The configuration this encoder currently runs with. */
    virtual VideoCodecConfig config() const noexcept { return {}; }

    /**
     * @brief Update the configuration live (e.g. an adaptive-bitrate change).
     *
     * Default: `kErrUnsupported` -- the configuration is fixed at
     * creation time.
     */
    virtual Status update_config(VideoCodecConfig cfg) noexcept {
        (void)cfg;
        return kErrUnsupported;
    }

    /**
     * @brief The RTP payload type this encoder emits.
     *
     * The payload type belongs to the *outbound* stream, so it lives on
     * the encoder half.  The default reads it out of the configuration;
     * an encoder that negotiates its payload type dynamically overrides
     * this.
     */
    virtual std::uint8_t payload_type() const noexcept {
        return config().payload_type;
    }

    /** The identifier of the backend this encoder runs on. */
    virtual std::string_view backend_id() const noexcept { return "unknown"; }

    /** True iff this encoder runs on a hardware accelerator. */
    virtual bool is_hardware_accelerated() const noexcept { return false; }

    /** Q1b (`1.3.x` line) — the H.265 parameter sets this encoder last
     *  *wrote* with a keyframe, if it tracks them.
     *
     *  An encoder fills it after it writes a keyframe's VPS / SPS / PPS;
     *  a receiver compares it with the decoder's own answer to assert
     *  that a mid-stream parameter-set change was noticed on both sides
     *  of the wire without a key-frame round trip.
     *
     *  Default = nullopt: an encoder that does not track parameter sets
     *  (every encoder but the NVIDIA H.265 one today) says so honestly.
     *  The summary type is defined above, before the two seams */
    virtual std::optional<HevcPtsSummary> last_hevc_pts() const noexcept {
        return std::nullopt;
    }
};

// ---------------------------------------------------------------------------
// IVideoDecoder
// ---------------------------------------------------------------------------

/**
 * @brief The decode half of the codec seam.
 *
 * See `IVideoEncoder` for why the seam is split.
 */
class NIMRTC_API_STABLE IVideoDecoder : public virtual IPlugin {
public:
    /** The codec family this decoder consumes. */
    virtual VideoCodecKind kind() const noexcept = 0;

    /** Human-readable codec name (e.g. "h264"). */
    virtual std::string_view codec_name() const noexcept = 0;

    /**
     * @brief Decode one compressed frame to raw pixels.
     *
     * @param encoded        Compressed payload (codec-specific format).
     * @param raw_out        Caller-owned raw frame descriptor.
     * @param output_buffers Pre-allocated pixel buffers, or nullptr to
     *                       let the codec allocate its own (which is
     *                       what the engine does, because only the
     *                       codec knows the native geometry).
     * @return kOk on success; error code on failure.
     */
    virtual Status decode(const EncodedVideoFrame& encoded,
                          VideoFrame& raw_out,
                          std::uint8_t* const* output_buffers) noexcept = 0;

    /** True iff this decoder can produce a GPU surface. */
    virtual bool supports_zero_copy_decode() const noexcept { return false; }

    /** Decode one bitstream frame into a GPU surface.  Default:
     *  kErrUnsupported. */
    virtual Status decode_zero_copy(const EncodedVideoFrame& encoded,
                                    GpuBuffer& out_surface) noexcept {
        (void)encoded; (void)out_surface;
        return kErrUnsupported;
    }

    /** The pool this decoder fills its output surfaces from. */
    virtual std::shared_ptr<GpuBufferPool> output_pool() const noexcept {
        return nullptr;
    }

    /**
     * @brief What this decoder can do (plan B1).
     *
     * The default implementation returns an unconstrained capability set.
     */
    virtual VideoCodecCapabilities capabilities() const noexcept {
        return {};
    }

    /** Snapshot of the decoder's statistics. */
    virtual VideoCodecStats stats() const noexcept = 0;

    // ---- Configuration ----------------------------------------------------
    //
    // The same two hooks the encoder half carries.  A decoder that
    // derives its geometry from the bitstream cannot change it live, so
    // the default refuses the change with `kErrUnsupported` -- the
    // honest answer, and one that keeps an existing implementation
    // compiling unchanged.

    /** The configuration this decoder currently runs with. */
    virtual VideoCodecConfig config() const noexcept { return {}; }

    /** Update the configuration live.  Default: `kErrUnsupported`. */
    virtual Status update_config(VideoCodecConfig cfg) noexcept {
        (void)cfg;
        return kErrUnsupported;
    }

    /** The identifier of the backend this decoder runs on. */
    virtual std::string_view backend_id() const noexcept { return "unknown"; }

    /** True iff this decoder runs on a hardware accelerator. */
    virtual bool is_hardware_accelerated() const noexcept { return false; }

    /** Q1b (`1.3.x` line) — the H.265 parameter sets the decoder last
     *  created or refreshed its session for, if it tracks them.
     *
     *  A receiver compares it with the encoder's answer to assert that a
     *  mid-stream parameter-set change was noticed on both sides of the
     *  wire without a key-frame round trip.
     *
     *  Default = nullopt: a decoder that does not track parameter sets
     *  (every decoder but the NVIDIA H.265 one today) says so honestly.
     *  The summary type is defined above, before the two seams */
    virtual std::optional<HevcPtsSummary> last_hevc_pts() const noexcept {
        return std::nullopt;
    }
};

// ---------------------------------------------------------------------------
// IVideoCodec — the deprecated compatibility shim (plan B1)
// ---------------------------------------------------------------------------

/**
 * @brief Encoder + decoder for one video codec implementation.
 *
 * One `IVideoCodec` instance owns the encoder state and decoder state for
 * one peer-connection / one stream. Thread-safety: NOT thread-safe; caller
 * must serialize encode() and decode() calls (engine does this).
 *
 * @deprecated This is the **compatibility shim** the plan's B1 row
 * requires: "IVideoCodec stays as a deprecated compatibility shim for one
 * MINOR cycle (ADR-015 Decision 3)".  New code should use
 * `IVideoEncoder` and `IVideoDecoder`, which describe the two directions
 * separately -- the shape the hardware reality has, where the encoder
 * (NVENC) and the decoder (NVDEC) are different devices.
 *
 * The class derives from **both** halves, so:
 *
 *   - existing code that *implements* `IVideoCodec` keeps compiling --
 *     it simply satisfies the two split interfaces at once;
 *   - existing code that *consumes* `IVideoCodec` keeps compiling --
 *     `IVideoCodec` is still an `IVideoEncoder` and an
 *     `IVideoDecoder`.
 *
 * The deprecation is a *marker*, not a removal: nothing in the tree
 * breaks, and a host that wants to migrate has a MINOR cycle to do it.
 */
class NIMRTC_API_STABLE [[deprecated(
    "IVideoCodec is the deprecated compatibility shim for the split codec "
    "seam (remote-desktop plan B1, ADR-015 Decision 3).  Use "
    "IVideoEncoder and IVideoDecoder instead; this class will be removed "
    "after one MINOR cycle.")]] IVideoCodec
    : public IVideoEncoder,
      public IVideoDecoder {
public:
    // ---- Direction flags (one instance may support both) -------------------

    /** Whether this instance supports encoding (raw → compressed). */
    virtual bool can_encode() const noexcept = 0;

    /** Whether this instance supports decoding (compressed → raw). */
    virtual bool can_decode() const noexcept = 0;

    // ---- Codec metadata ----------------------------------------------------

    /** Codec family this implementation handles.
     *
     *  This is the **authoritative** statement of the wire format.  The
     *  engine derives the SDP `a=rtpmap:` encoding name, the RTP payload
     *  type, and the packetizer / depacketizer selection from this
     *  value — NOT from the plugin id.
     *
     *  Contract:
     *   - A plugin that implements exactly one family MUST return that
     *     family.  `VideoCodecKind::kUnknown` is reserved for a codec
     *     that genuinely does not know (a composite / future-proofing
     *     implementation).
     *   - A composite codec (e.g. NVENC + NVDEC) reports the family of
     *     the sub-codec it wraps.
     *   - The engine falls back to parsing the plugin id only when this
     *     returns `kUnknown`; when *both* are unknown the engine fails
     *     the session with `kEngineInvalidParam` rather than
     *     negotiating a codec family it cannot describe.
     *
     *  @see VideoCodecKind */
    virtual VideoCodecKind kind() const noexcept = 0;

    /** Human-readable codec name (e.g. "h264", "vp8"). */
    virtual std::string_view codec_name() const noexcept = 0;

    // ---- Encode / decode ---------------------------------------------------

    /**
     * @brief What this codec can do (plan B1).
     *
     * The declaration is repeated here on purpose.  Both halves of the
     * split declare `capabilities()`, and a class that inherits from
     * both without repeating the declaration would have an *ambiguous*
     * `capabilities()` — the name would be found in two different base
     * sub-objects and the call would not compile.
     *
     * The repeated declaration resolves the ambiguity in favour of this
     * class, and it becomes the single override point for a combined
     * encoder + decoder.
     */
    virtual VideoCodecCapabilities capabilities() const noexcept {
        return {};
    }

    /**
     * @brief Encode one raw frame to compressed bitstream.
     *
     * @param raw            Raw frame (must remain valid for the call).
     * @param output         Caller-owned buffer for compressed output.
     * @param output_capacity Capacity of @p output in bytes.
     * @param encoded_out    On success, populated with the encoded frame.
     * @return kOk on success; error code on failure.
     */
    virtual Status encode(const VideoFrame& raw,
                          std::uint8_t* output,
                          std::size_t   output_capacity,
                          EncodedVideoFrame& encoded_out) noexcept = 0;

    /**
     * @brief Decode one compressed frame to raw pixels.
     *
     * @param encoded       Compressed payload (codec-specific format).
     * @param raw_out       Caller-owned raw frame descriptor. The codec
     *                      writes into @p output_buffers (must remain valid).
     * @param output_buffers Pre-allocated pixel buffers. For I420 this is
     *                       {plane_y, plane_u, plane_v}; for NV12 it's
     *                       {plane_y, plane_uv, nullptr}.
     * @return kOk on success; error code on failure.
     */
    virtual Status decode(const EncodedVideoFrame& encoded,
                          VideoFrame& raw_out,
                          std::uint8_t* const* output_buffers) noexcept = 0;

    /** Force the encoder to emit a keyframe on the next encode() call.
     *  Used by PLI / FIR feedback handlers. No-op for decoder-only
     *  implementations. */
    virtual Status force_keyframe() noexcept = 0;

    // ---- Zero-copy (HW surface) path --------------------------------------
    //
    // Per ARCHITECTURE.md §6.4 the zero-copy path is:
    //
    //   capture_src ──► GpuBuffer ──► encode_zero_copy ──► bitstream
    //   bitstream   ──► decode_zero_copy ──► GpuBuffer ──► display_sink
    //
    // Default implementations of the methods below operate in CPU-staging
    // mode (read from `gpu_y/u/v` mirrors or call the regular encode/decode
    // with a CPU-backed VideoFrame). Concrete HW codecs override them with
    // implementations that pass the GPU handle directly to the HW encoder/
    // decoder API without staging to RAM.
    //
    // When the backend's `zero_copy_supported = true`, the engine uses
    // these entry points instead of the CPU `encode`/`decode`. When
    // false (or for software codecs), the engine stays on the CPU path.
    //
    // **Lifetime contract**:
    //   - For `encode_zero_copy`, the caller (capture pipeline) keeps the
    //     `GpuBuffer*` alive (ref-counted) until the encoder returns.
    //   - For `decode_zero_copy`, the callee (decoder) acquires one ref
    //     on `out_surface` (decoded picture ready to be consumed) and
    //     releases it when the next decode is submitted / the codec is
    //     destroyed. Caller must therefore acquire an additional ref
    //     before holding onto the surface past the call.

    /// True if this codec instance can accept a GPU handle directly. When
    /// false, the engine must stage CPU pixels via `encode()` instead.
    virtual bool supports_zero_copy_encode() const noexcept { return false; }

    /// True if this codec instance can output a GPU surface. When false,
    /// the engine must call `decode()` and consume `cpu_y/u/v` mirrors.
    virtual bool supports_zero_copy_decode() const noexcept { return false; }

    /** Encode one GPU-handle frame. Caller MUST keep `gpu` alive until
     *  this returns. Default implementation returns kErrUnsupported. */
    virtual Status encode_zero_copy(const GpuBuffer& gpu,
                                    EncodedVideoFrame& encoded_out) noexcept {
        (void)gpu; (void)encoded_out;
        return kErrUnsupported;
    }

    /** Decode one bitstream frame into a GPU surface. `out_surface` must
     *  come from `pool_for_encode().acquire(w,h,format)` and is filled
     *  by the decoder. Default implementation returns kErrUnsupported. */
    virtual Status decode_zero_copy(const EncodedVideoFrame& encoded,
                                    GpuBuffer& out_surface) noexcept {
        (void)encoded; (void)out_surface;
        return kErrUnsupported;
    }

    /** Pool used by this codec for zero-copy decode output. May be null
     *  for codecs that don't support zero-copy. The engine uses this pool
     *  to pre-allocate output surfaces in the steady state. */
    virtual std::shared_ptr<GpuBufferPool> output_pool() const noexcept {
        return nullptr;
    }

    /** Pool used by this codec to acquire zero-copy input surfaces
     *  (e.g. for encoder input pre-allocation). May be null. */
    virtual std::shared_ptr<GpuBufferPool> input_pool() const noexcept {
        return nullptr;
    }

    // ---- Configuration / stats --------------------------------------------

    /** Get current configuration (for diagnostics / logs). */
    virtual VideoCodecConfig config() const noexcept = 0;

    /** Update configuration live (e.g. adaptive bitrate change). */
    virtual Status update_config(VideoCodecConfig cfg) noexcept = 0;

    /** Push the encoder's parameter set (remote-desktop plan B12).
     *
     *  This is the **single** entry point through which the engine
     *  describes the stream the encoder is supposed to be producing.
     *  The encoder is passive: it has no access to the bandwidth
     *  estimator, to the rate controller, or to the feedback stream —
     *  it only ever learns what it needs from this call.
     *
     *  The default implementation forwards the fields that the legacy
     *  `VideoCodecConfig` already carried (geometry, fps, bitrate,
     *  keyframe interval, pixel format) to `update_config()`, so a
     *  third-party codec that only implements `update_config()` keeps
     *  working unchanged.  A codec that wants the extra knobs (QP,
     *  content hint) or wants to handle a geometry change itself
     *  overrides this.
     *
     *  ## The geometry contract (B13)
     *
     *  When `params.width` / `params.height` differ from the codec's
     *  current geometry, the parameter set changed, and the *next*
     *  encoded frame must carry the new parameter set (SPS / PPS, or
     *  VPS, or the AV1 sequence header) so the peer can decode it
     *  without a keyframe request.  The default implementation cannot
     *  promise that (it does not know the codec's internals), so a
     *  codec that can restart must override this method.
     *
     *  @param params  The complete parameter set for the stream.
     *  @return kOk on success; an error code when the codec rejects the
     *          parameters (e.g. a geometry the codec cannot handle). */
    virtual Status set_params(const VideoEncoderParams& params) noexcept {
        VideoCodecConfig cfg = config();
        if (params.has_geometry()) {
            cfg.width  = params.width;
            cfg.height = params.height;
        }
        if (params.fps != 0)            cfg.fps = params.fps;
        if (params.bitrate_bps != 0)    cfg.bitrate_bps = params.bitrate_bps;
        if (params.keyframe_interval != 0) {
            cfg.keyframe_interval = params.keyframe_interval;
        }
        cfg.pixel_format = params.pixel_format;
        return update_config(cfg);
    }

    /** The encoder's current parameter set (remote-desktop plan B12).
     *
     *  The default implementation derives it from `config()`, so a codec
     *  that does not override `set_params()` still reports something
     *  coherent.  A codec that overrides `set_params()` should override
     *  this too, so the reported parameters match what was actually
     *  applied. */
    virtual VideoEncoderParams params() const noexcept {
        const VideoCodecConfig cfg = config();
        VideoEncoderParams p;
        p.width            = cfg.width;
        p.height           = cfg.height;
        p.fps              = cfg.fps;
        p.bitrate_bps      = cfg.bitrate_bps;
        p.keyframe_interval = cfg.keyframe_interval;
        p.pixel_format     = cfg.pixel_format;
        return p;
    }

    /** Snapshot of codec statistics. */
    virtual VideoCodecStats stats() const noexcept = 0;

    /** RTP payload type this codec emits. */
    virtual std::uint8_t payload_type() const noexcept = 0;

    // ---- Codec telemetry (remote-desktop plan B15) ------------------------
    //
    // The engine reports the codec's identity in its stats snapshot: which
    // backend was selected, whether it runs on the CPU or on the GPU, and
    // whether the frames actually took the zero-copy path.  The codec is
    // the only party that knows the answer, so the engine asks.

    /** The identifier of the backend this codec runs on.
     *
     *  A short, stable string: "openh264", "nvenc", "dav1d",
     *  "stub_h264", ...  The engine reports it verbatim in
     *  `Stats::video_codec_backend`, so a host can tell which encoder
     *  produced the bitstream it is receiving.
     *
     *  Default = "unknown": a codec that does not name its backend. */
    virtual std::string_view backend_id() const noexcept { return "unknown"; }

    /** True iff this codec runs on a hardware accelerator.
     *
     *  Default = false (software).  A hardware codec overrides this to
     *  true — *when it is actually open*, because a hardware backend
     *  that failed to initialise falls back to software. */
    virtual bool is_hardware_accelerated() const noexcept { return false; }
};

// ---------------------------------------------------------------------------
// Factory
// ---------------------------------------------------------------------------

// The combined factory is the seam the engine resolves (the engine drives
// one codec instance in both directions), so the library has to name the
// deprecated shim in the factory's return type.  The suppression is
// scoped to the two declarations below -- the deprecation itself is
// untouched, and a host that spells `IVideoCodec` still gets the warning.
NIMRTC_SUPPRESS_DEPRECATION_BEGIN

class NIMRTC_API_STABLE IVideoCodecFactory {
public:
    virtual ~IVideoCodecFactory() = default;
    virtual std::string_view id()           const noexcept = 0;
    virtual std::string_view display_name() const noexcept = 0;

    /**
     * @brief Create a video codec instance with the given configuration.
     *
     * The returned IVideoCodec is in kConstructed state; caller must call
     * `open()` before encode()/decode(). Engine's open() does this.
     */
    virtual IVideoCodec* create(VideoCodecConfig cfg) const = 0;
};

template<class T>
class NIMRTC_API_STABLE SimpleVideoCodecFactory : public IVideoCodecFactory {
    std::string_view id_;
    std::string_view name_;
public:
    explicit SimpleVideoCodecFactory(std::string_view id,
                                     std::string_view name) noexcept
        : id_(id), name_(name) {}

    std::string_view id()           const noexcept override { return id_; }
    std::string_view display_name() const noexcept override { return name_; }

    IVideoCodec* create(VideoCodecConfig cfg) const override {
        return new T(std::move(cfg));
    }
};

NIMRTC_SUPPRESS_DEPRECATION_END

// ---------------------------------------------------------------------------
// The split factories (plan B1)
// ---------------------------------------------------------------------------

/**
 * @brief The factory for the *encode* half of the codec seam.
 *
 * The split seam (plan B1) is only half-useful if the two halves still
 * have to be created through one combined factory: a host that only
 * ever encodes (a camera gateway) would still have to instantiate a
 * decoder, and a host that only decodes (a viewer) would still have to
 * instantiate an encoder — neither of which exists on the other side of
 * an asymmetric deployment.
 *
 * These two factories let a plugin register the halves it actually
 * implements.  A plugin that implements both keeps using
 * `IVideoCodecFactory` — the combined factory stays, and the
 * deprecated `IVideoCodec` stays, so nothing that works today stops
 * working.
 *
 * The engine does **not** require these: the engine resolves the
 * combined factory (`pal::resolve_video_codec`) and drives one codec
 * instance in both directions.  The split factories exist for the
 * *asymmetric* case — a plugin that genuinely cannot do both — and for
 * third-party hosts that want one direction only.
 */
class NIMRTC_API_STABLE IVideoEncoderFactory {
public:
    virtual ~IVideoEncoderFactory() = default;
    virtual std::string_view id()           const noexcept = 0;
    virtual std::string_view display_name() const noexcept = 0;

    /** Create an encoder. The caller owns the returned instance. */
    virtual IVideoEncoder* create_encoder(VideoCodecConfig cfg) const = 0;
};

/**
 * @brief The factory for the *decode* half of the codec seam.
 *
 * @see IVideoEncoderFactory
 */
class NIMRTC_API_STABLE IVideoDecoderFactory {
public:
    virtual ~IVideoDecoderFactory() = default;
    virtual std::string_view id()           const noexcept = 0;
    virtual std::string_view display_name() const noexcept = 0;

    /** Create a decoder. The caller owns the returned instance. */
    virtual IVideoDecoder* create_decoder(VideoCodecConfig cfg) const = 0;
};

} // namespace nimrtc::plugins
#endif // NIMRTC_PLUGINS_VIDEO_CODEC_HPP
