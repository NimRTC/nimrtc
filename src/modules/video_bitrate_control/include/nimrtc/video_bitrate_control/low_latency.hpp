/**
 * @file nimrtc/video_bitrate_control/low_latency.hpp
 * @brief The low-latency coding profile, and what a backend does with it.
 *
 * Slice `e-p1-lowlatency-encoder`.  A closed control loop (teleoperation,
 * a robot arm, a remote driver) cares about *delay*, not about average
 * bitrate.  The four knobs that move delay are not the ones a general
 * call tunes, and they used to live implicitly inside a per-backend
 * preset -- which meant a host could neither ask for them nor check
 * whether it got them:
 *
 *   | knob | what it buys |
 *   |------|--------------|
 *   | `max_b_frames` | no reorder delay (a B-frame waits for a later frame) |
 *   | `slice_mode` | the encoder can emit the top of the picture early |
 *   | `drop_frame_policy` | a late frame is dropped instead of queueing |
 *   | `min_keyframe_interval_ms` | a burst of IDRs cannot spike the link |
 *
 * The fields themselves live in `plugins::VideoEncoderParams` (the one
 * parameter set the engine pushes).  This header is the *policy* around
 * them: the named profiles, and the rule for what happens when a backend
 * cannot honour one.
 *
 * ## The honesty rule
 *
 * A tool a backend cannot honour is never silently dropped.  Each tool
 * is classified:
 *
 *   - **safe to ignore** -- the picture stays correct, only the benefit
 *     is lost (slice layout, keyframe floor).  The backend ignores it,
 *     `resolve` reports `kIgnoredDocumented`, and the caller can see it
 *     in `ignored_mask`.
 *   - **unsafe to ignore** -- ignoring it would silently change the
 *     stream's semantics (B-frame reordering comes back, the input
 *     queue grows without bound).  `resolve` refuses with
 *     `kErrUnsupported` and names the tool in `rejected_mask`.
 *
 * `strict` moves the safe ones into the second category, for a host that
 * would rather fail than run with half of the profile.
 *
 * @note Embodied-AI P1, slice e-p1-lowlatency-encoder.
 */

#pragma once

#include <nimrtc/core/api_version.hpp>

#include <array>
#include <cstddef>
#include <cstdint>

#include <nimrtc/plugins/video_codec.hpp>

namespace nimrtc::video_bitrate_control {

using plugins::VideoDropFramePolicy;
using plugins::VideoEncoderParams;
using plugins::VideoSliceMode;

// ---------------------------------------------------------------------------
// The tools
// ---------------------------------------------------------------------------

/** The four low-latency knobs, as a bit index. */
enum class NIMRTC_API_STABLE LowLatencyTool : std::uint8_t {
    kNoBFrames = 0,
    kSliceMode = 1,
    kDropFramePolicy = 2,
    kKeyframeFloor = 3,
};

/** How many tools there are (the width of a bitmask). */
inline constexpr NIMRTC_API_STABLE std::size_t kLowLatencyToolCount = 4;

/** Human-readable tool name (for logs / error messages). */
NIMRTC_API_STABLE const char* low_latency_tool_name(LowLatencyTool t) noexcept;

/** The bitmask bit of a tool. */
inline NIMRTC_API_STABLE std::uint32_t low_latency_tool_bit(
        LowLatencyTool t) noexcept {
    return 1u << static_cast<std::uint32_t>(t);
}

/**
 * @brief True iff ignoring this tool would change the stream's semantics.
 *
 * The classification the honesty rule above is built on:
 *
 *   - `kNoBFrames` -- ignoring it restores reorder delay.  Unsafe.
 *   - `kDropFramePolicy` -- ignoring it lets the input queue grow, which
 *     turns "late" into "lagging forever".  Unsafe.
 *   - `kSliceMode` -- ignoring it loses a latency / resilience trade-off,
 *     but the picture decodes correctly.  Safe.
 *   - `kKeyframeFloor` -- ignoring it allows *more* IDRs than asked for,
 *     never fewer.  Safe.
 */
NIMRTC_API_STABLE bool low_latency_tool_ignore_is_safe(
        LowLatencyTool t) noexcept;

// ---------------------------------------------------------------------------
// What a backend can do
// ---------------------------------------------------------------------------

/**
 * @brief The low-latency tools one backend can honour.
 *
 * A backend declares what it supports; anything it does not declare is
 * treated as unsupported (the honest default -- a codec that says
 * nothing gets nothing).
 */
struct NIMRTC_API_STABLE LowLatencySupport {
    /** The encoder can be told to insert no B-frames. */
    bool no_b_frames = false;
    /** The encoder can choose its slice layout. */
    bool slice_mode = false;
    /** The encoder can drop frames under pressure. */
    bool drop_frame_policy = false;
    /** The encoder can enforce a minimum IDR interval. */
    bool keyframe_floor = false;

    /** True iff the tool is declared supported. */
    [[nodiscard]] bool supports(LowLatencyTool t) const noexcept;

    /** A backend that honours every tool (a fully capable hardware encoder). */
    static LowLatencySupport all() noexcept;

    /** A backend that honours none (the conservative default). */
    static LowLatencySupport none() noexcept;
};

// ---------------------------------------------------------------------------
// The profile
// ---------------------------------------------------------------------------

/**
 * @brief A named set of low-latency settings.
 *
 * The profile is plain data: it is what a scene profile or a host
 * configuration selects, and it is copied into the encoder's parameter
 * set by `apply_low_latency_profile`.
 */
struct NIMRTC_API_STABLE LowLatencyProfile {
    /** The knobs, carried in the same struct the engine pushes. */
    VideoEncoderParams params{};

    /** True iff the profile was asked for in strict mode: a tool the
     *  backend cannot honour is an error rather than a documented
     *  ignore. */
    bool strict = false;
};

/**
 * @brief The teleoperation profile: the lowest-latency shape.
 *
 *   - no B-frames (decode order == display order),
 *   - one slice per frame (the top of the picture leaves early),
 *   - drop the oldest queued frame (the operator acts on the freshest
 *     picture, never on a backlog),
 *   - a 300 ms keyframe floor (a burst of IDRs cannot spike the link).
 *
 * @p keyframe_interval stays whatever the caller's parameter set says
 * (the maximum); this profile only sets the floor.
 */
NIMRTC_API_STABLE LowLatencyProfile make_teleop_profile() noexcept;

/**
 * @brief The throughput profile: latency where it is free.
 *
 * Multi-slice (better loss resilience) and no frame dropping, with the
 * same no-B-frame and keyframe-floor settings as the teleop profile.
 * This is what a one-way uplink wants: it never trades picture for
 * freshness, but it still refuses reorder delay.
 */
NIMRTC_API_STABLE LowLatencyProfile make_throughput_profile() noexcept;

/** Copy a profile's knobs into an existing parameter set, leaving the
 *  geometry / bitrate / QP / hint fields alone. */
NIMRTC_API_STABLE void apply_low_latency_profile(
        const LowLatencyProfile& profile, VideoEncoderParams& out) noexcept;

// ---------------------------------------------------------------------------
// Resolution against a backend
// ---------------------------------------------------------------------------

/** What happened to each tool when the profile met a backend. */
enum class NIMRTC_API_STABLE LowLatencyToolOutcome : std::uint8_t {
    /** The backend honours it. */
    kApplied = 0,
    /** The backend cannot honour it, and ignoring it is safe (the
     *  picture is still correct); it was dropped and documented. */
    kIgnoredDocumented = 1,
    /** The backend cannot honour it, and ignoring it would change the
     *  stream's semantics; the parameter set was refused. */
    kRejected = 2,
    /** The profile did not ask for it. */
    kNotRequested = 3,
};

/** Human-readable outcome name (for logs). */
NIMRTC_API_STABLE const char* low_latency_outcome_name(
        LowLatencyToolOutcome o) noexcept;

/**
 * @brief The result of fitting a profile to a backend.
 *
 * `status` is the answer the caller reports:
 *   - `kOk` -- every requested tool was applied or safely ignored;
 *   - `kErrUnsupported` -- at least one requested tool was refused.
 *
 * The two masks say *which*: a bit is set in `ignored_mask` for a
 * documented ignore and in `rejected_mask` for a refusal, so a host can
 * log "slices ignored" without parsing a string.
 */
struct NIMRTC_API_STABLE LowLatencyResolution {
    plugins::Status status = plugins::kOk;

    /** Per-tool outcome, indexed by `LowLatencyTool`. */
    std::array<LowLatencyToolOutcome, kLowLatencyToolCount> outcomes{};

    /** Bits of the tools that were requested but ignored. */
    std::uint32_t ignored_mask = 0;
    /** Bits of the tools that were requested but refused. */
    std::uint32_t rejected_mask = 0;
    /** Bits of the tools that were requested and applied. */
    std::uint32_t applied_mask = 0;

    /** The parameter set to push: the profile with the ignored tools
     *  reset to their defaults.  Meaningful only when `status == kOk`. */
    VideoEncoderParams params{};

    /** The outcome of one tool. */
    [[nodiscard]] LowLatencyToolOutcome outcome_of(LowLatencyTool t) const noexcept {
        return outcomes[static_cast<std::size_t>(t)];
    }

    /** True iff the tool was requested by the profile at all. */
    [[nodiscard]] bool was_requested(LowLatencyTool t) const noexcept {
        return outcome_of(t) != LowLatencyToolOutcome::kNotRequested;
    }
};

/**
 * @brief Fit a profile to what a backend can do.
 *
 * This is the function the honesty rule lives in: it never drops a tool
 * silently, and it refuses exactly the tools whose loss would change the
 * stream's semantics (or any tool, in strict mode).
 *
 * @param profile  The requested settings.
 * @param support  What the backend declares it can honour.
 * @param base     The parameter set to start from (geometry, bitrate,
 *                 hint ...).  Its existing low-latency fields are
 *                 overwritten by the profile's.
 * @return The resolution, including the parameter set to push.
 */
NIMRTC_API_STABLE LowLatencyResolution resolve_low_latency(
        const LowLatencyProfile& profile,
        const LowLatencySupport& support,
        const VideoEncoderParams& base) noexcept;

} // namespace nimrtc::video_bitrate_control
