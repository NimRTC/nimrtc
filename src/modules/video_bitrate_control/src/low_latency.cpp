/**
 * @file src/low_latency.cpp
 * @brief The low-latency profile and its resolution against a backend.
 *
 * Slice `e-p1-lowlatency-encoder`.  The policy (which tool may be ignored,
 * which must be refused) lives here rather than in each backend, so every
 * backend answers the same way and a host sees one rule.
 */

#include <nimrtc/video_bitrate_control/low_latency.hpp>

namespace nimrtc::video_bitrate_control {

using plugins::VideoDropFramePolicy;
using plugins::VideoSliceMode;

// ---------------------------------------------------------------------------
// The tools
// ---------------------------------------------------------------------------

const char* low_latency_tool_name(LowLatencyTool t) noexcept {
    switch (t) {
        case LowLatencyTool::kNoBFrames:       return "max_b_frames";
        case LowLatencyTool::kSliceMode:       return "slice_mode";
        case LowLatencyTool::kDropFramePolicy: return "drop_frame_policy";
        case LowLatencyTool::kKeyframeFloor:   return "min_keyframe_interval_ms";
    }
    return "unknown";
}

bool low_latency_tool_ignore_is_safe(LowLatencyTool t) noexcept {
    switch (t) {
        // Ignoring these restores reorder delay / an unbounded queue:
        // the stream's semantics would silently change.
        case LowLatencyTool::kNoBFrames:
        case LowLatencyTool::kDropFramePolicy:
            return false;
        // Ignoring these loses a benefit but the picture stays correct.
        case LowLatencyTool::kSliceMode:
        case LowLatencyTool::kKeyframeFloor:
            return true;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Capability
// ---------------------------------------------------------------------------

bool LowLatencySupport::supports(LowLatencyTool t) const noexcept {
    switch (t) {
        case LowLatencyTool::kNoBFrames:       return no_b_frames;
        case LowLatencyTool::kSliceMode:       return slice_mode;
        case LowLatencyTool::kDropFramePolicy: return drop_frame_policy;
        case LowLatencyTool::kKeyframeFloor:   return keyframe_floor;
    }
    return false;
}

LowLatencySupport LowLatencySupport::all() noexcept {
    LowLatencySupport s;
    s.no_b_frames       = true;
    s.slice_mode        = true;
    s.drop_frame_policy = true;
    s.keyframe_floor    = true;
    return s;
}

LowLatencySupport LowLatencySupport::none() noexcept {
    return {};
}

// ---------------------------------------------------------------------------
// The named profiles
// ---------------------------------------------------------------------------

LowLatencyProfile make_teleop_profile() noexcept {
    LowLatencyProfile p;
    p.params.max_b_frames            = 0;
    p.params.slice_mode             = VideoSliceMode::kSingleSlice;
    p.params.drop_frame_policy      = VideoDropFramePolicy::kDropOldest;
    p.params.min_keyframe_interval_ms = 300;
    return p;
}

LowLatencyProfile make_throughput_profile() noexcept {
    LowLatencyProfile p;
    p.params.max_b_frames            = 0;
    p.params.slice_mode             = VideoSliceMode::kMultiSlice;
    p.params.drop_frame_policy      = VideoDropFramePolicy::kNone;
    p.params.min_keyframe_interval_ms = 300;
    return p;
}

void apply_low_latency_profile(const LowLatencyProfile& profile,
                               VideoEncoderParams& out) noexcept {
    out.max_b_frames             = profile.params.max_b_frames;
    out.slice_mode               = profile.params.slice_mode;
    out.drop_frame_policy        = profile.params.drop_frame_policy;
    out.min_keyframe_interval_ms  = profile.params.min_keyframe_interval_ms;
}

// ---------------------------------------------------------------------------
// Resolution
// ---------------------------------------------------------------------------

namespace {

/** True iff the profile actually asks for the tool.
 *
 *  A field at its default is "not requested": a profile that leaves
 *  `slice_mode` at `kAuto` must not be told its slices were ignored. */
bool requested(const VideoEncoderParams& p, LowLatencyTool t) noexcept {
    switch (t) {
        case LowLatencyTool::kNoBFrames:
            // max_b_frames = 0 is both the default *and* the request, so
            // this tool is always considered requested: a low-latency
            // profile that asks for no B-frames means it even though the
            // value equals the default.
            return p.max_b_frames == 0;
        case LowLatencyTool::kSliceMode:
            return p.slice_mode != VideoSliceMode::kAuto;
        case LowLatencyTool::kDropFramePolicy:
            return p.drop_frame_policy != VideoDropFramePolicy::kNone;
        case LowLatencyTool::kKeyframeFloor:
            return p.min_keyframe_interval_ms != 0;
    }
    return false;
}

/** Reset the tool's field to the value that means "the backend's own
 *  default", i.e. the pre-existing behaviour. */
void reset_tool(VideoEncoderParams& p, LowLatencyTool t) noexcept {
    switch (t) {
        case LowLatencyTool::kNoBFrames:
            // There is no "unset" for a count; leaving it at 0 is the
            // no-reorder request, which is what every backend already
            // does on its low-latency presets.
            p.max_b_frames = 0;
            break;
        case LowLatencyTool::kSliceMode:
            p.slice_mode = VideoSliceMode::kAuto;
            break;
        case LowLatencyTool::kDropFramePolicy:
            p.drop_frame_policy = VideoDropFramePolicy::kNone;
            break;
        case LowLatencyTool::kKeyframeFloor:
            p.min_keyframe_interval_ms = 0;
            break;
    }
}

} // namespace

const char* low_latency_outcome_name(LowLatencyToolOutcome o) noexcept {
    switch (o) {
        case LowLatencyToolOutcome::kApplied:            return "applied";
        case LowLatencyToolOutcome::kIgnoredDocumented:  return "ignored";
        case LowLatencyToolOutcome::kRejected:           return "rejected";
        case LowLatencyToolOutcome::kNotRequested:       return "not-requested";
    }
    return "unknown";
}

LowLatencyResolution resolve_low_latency(const LowLatencyProfile& profile,
                                          const LowLatencySupport& support,
                                          const VideoEncoderParams& base) noexcept {
    LowLatencyResolution r;
    r.params = base;
    apply_low_latency_profile(profile, r.params);

    bool refused = false;

    for (std::size_t i = 0; i < kLowLatencyToolCount; ++i) {
        const auto tool = static_cast<LowLatencyTool>(i);
        const std::uint32_t bit = low_latency_tool_bit(tool);

        if (!requested(profile.params, tool)) {
            r.outcomes[i] = LowLatencyToolOutcome::kNotRequested;
            continue;
        }

        if (support.supports(tool)) {
            r.outcomes[i] = LowLatencyToolOutcome::kApplied;
            r.applied_mask |= bit;
            continue;
        }

        // The backend cannot honour it.  The honesty rule decides
        // whether that is a documented ignore or a refusal.
        const bool safe = low_latency_tool_ignore_is_safe(tool) && !profile.strict;
        if (safe) {
            r.outcomes[i] = LowLatencyToolOutcome::kIgnoredDocumented;
            r.ignored_mask |= bit;
            reset_tool(r.params, tool);
        } else {
            r.outcomes[i] = LowLatencyToolOutcome::kRejected;
            r.rejected_mask |= bit;
            refused = true;
        }
    }

    r.status = refused ? plugins::kErrUnsupported : plugins::kOk;
    return r;
}

} // namespace nimrtc::video_bitrate_control
