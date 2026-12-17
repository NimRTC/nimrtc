/**
 * @file test_low_latency.cpp
 * @brief The low-latency profile and its resolution against a backend.
 *
 * Slice `e-p1-lowlatency-encoder`.  Three things are asserted:
 *
 *   1. the defaults reproduce the pre-existing behaviour (a parameter
 *      set that says nothing is a no-reorder, no-drop, auto-slice set);
 *   2. a profile's knobs really do reach the parameter set that is
 *      pushed to the encoder;
 *   3. a backend that cannot honour a tool is never silently agreed
 *      with: the safe tools are ignored *and reported*, the unsafe ones
 *      are refused.
 */

#include <gtest/gtest.h>

#include <nimrtc/plugins/video_codec.hpp>
#include <nimrtc/video_bitrate_control/low_latency.hpp>

namespace nimrtc::video_bitrate_control {
namespace {

using plugins::Status;
using plugins::VideoDropFramePolicy;
using plugins::VideoEncoderParams;
using plugins::VideoSliceMode;

// ---------------------------------------------------------------------------
// 1. Defaults reproduce the pre-existing behaviour
// ---------------------------------------------------------------------------

TEST(LowLatencyDefaults, APlainParameterSetIsNoReorderNoDropAutoSlice) {
    const VideoEncoderParams p;
    EXPECT_EQ(p.max_b_frames, 0u);
    EXPECT_EQ(p.slice_mode, VideoSliceMode::kAuto);
    EXPECT_EQ(p.drop_frame_policy, VideoDropFramePolicy::kNone);
    EXPECT_EQ(p.min_keyframe_interval_ms, 0u);

    // The two derived questions agree with the raw fields.
    EXPECT_TRUE(p.is_low_latency());          // no B-frames
    EXPECT_FALSE(p.has_keyframe_floor());      // no IDR-rate floor
}

// ---------------------------------------------------------------------------
// 2. The profile reaches the parameter set
// ---------------------------------------------------------------------------

TEST(LowLatencyProfile, TheTeleopProfileAsksForTheLowestLatencyShape) {
    const LowLatencyProfile p = make_teleop_profile();
    EXPECT_EQ(p.params.max_b_frames, 0u);
    EXPECT_EQ(p.params.slice_mode, VideoSliceMode::kSingleSlice);
    EXPECT_EQ(p.params.drop_frame_policy, VideoDropFramePolicy::kDropOldest);
    EXPECT_EQ(p.params.min_keyframe_interval_ms, 300u);
    EXPECT_FALSE(p.strict);
}

TEST(LowLatencyProfile, TheThroughputProfileKeepsLossResilience) {
    const LowLatencyProfile p = make_throughput_profile();
    EXPECT_EQ(p.params.max_b_frames, 0u);              // still no reorder
    EXPECT_EQ(p.params.slice_mode, VideoSliceMode::kMultiSlice);
    EXPECT_EQ(p.params.drop_frame_policy, VideoDropFramePolicy::kNone);
}

TEST(LowLatencyProfile, ApplyLeavesTheUnrelatedFieldsAlone) {
    VideoEncoderParams base;
    base.width = 1280;
    base.height = 720;
    base.fps = 60;
    base.bitrate_bps = 2'500'000;
    base.keyframe_interval = 120;
    base.qp = 30;
    base.content_hint = VideoEncoderParams::ContentHint::kDetail;

    apply_low_latency_profile(make_teleop_profile(), base);

    // The low-latency knobs moved ...
    EXPECT_EQ(base.max_b_frames, 0u);
    EXPECT_EQ(base.slice_mode, VideoSliceMode::kSingleSlice);
    EXPECT_EQ(base.drop_frame_policy, VideoDropFramePolicy::kDropOldest);
    EXPECT_EQ(base.min_keyframe_interval_ms, 300u);

    // ... and everything else did not.
    EXPECT_EQ(base.width, 1280u);
    EXPECT_EQ(base.height, 720u);
    EXPECT_EQ(base.fps, 60u);
    EXPECT_EQ(base.bitrate_bps, 2'500'000u);
    EXPECT_EQ(base.keyframe_interval, 120u);
    EXPECT_EQ(base.qp, 30u);
    EXPECT_EQ(base.content_hint, VideoEncoderParams::ContentHint::kDetail);
}

// ---------------------------------------------------------------------------
// 3. A backend that cannot honour a tool is never silently agreed with
// ---------------------------------------------------------------------------

TEST(LowLatencyResolve, AFullBackendAppliesEveryRequestedTool) {
    const auto r = resolve_low_latency(make_teleop_profile(),
                                      LowLatencySupport::all(),
                                      VideoEncoderParams{});
    EXPECT_EQ(r.status, plugins::kOk);
    EXPECT_EQ(r.rejected_mask, 0u);
    EXPECT_EQ(r.ignored_mask, 0u);

    // All four tools were requested and applied.
    EXPECT_EQ(r.outcome_of(LowLatencyTool::kNoBFrames),
              LowLatencyToolOutcome::kApplied);
    EXPECT_EQ(r.outcome_of(LowLatencyTool::kSliceMode),
              LowLatencyToolOutcome::kApplied);
    EXPECT_EQ(r.outcome_of(LowLatencyTool::kDropFramePolicy),
              LowLatencyToolOutcome::kApplied);
    EXPECT_EQ(r.outcome_of(LowLatencyTool::kKeyframeFloor),
              LowLatencyToolOutcome::kApplied);

    // And the parameter set carries the profile.
    EXPECT_EQ(r.params.slice_mode, VideoSliceMode::kSingleSlice);
    EXPECT_EQ(r.params.drop_frame_policy, VideoDropFramePolicy::kDropOldest);
    EXPECT_EQ(r.params.min_keyframe_interval_ms, 300u);
}

TEST(LowLatencyResolve, AnUnsupportedSafeToolIsIgnoredAndReported) {
    // A backend that cannot do slices.  Slice layout is safe to ignore:
    // the picture still decodes.
    LowLatencySupport s = LowLatencySupport::all();
    s.slice_mode = false;

    const auto r = resolve_low_latency(make_teleop_profile(), s,
                                       VideoEncoderParams{});
    EXPECT_EQ(r.status, plugins::kOk);
    EXPECT_EQ(r.outcome_of(LowLatencyTool::kSliceMode),
              LowLatencyToolOutcome::kIgnoredDocumented);
    EXPECT_NE(r.ignored_mask & low_latency_tool_bit(LowLatencyTool::kSliceMode), 0u);
    EXPECT_EQ(r.rejected_mask, 0u);

    // The ignored tool was reset to the backend's default ...
    EXPECT_EQ(r.params.slice_mode, VideoSliceMode::kAuto);
    // ... and the tools that were supported were kept.
    EXPECT_EQ(r.params.drop_frame_policy, VideoDropFramePolicy::kDropOldest);
}

TEST(LowLatencyResolve, AnUnsupportedKeyframeFloorIsIgnoredAndReported) {
    LowLatencySupport s = LowLatencySupport::all();
    s.keyframe_floor = false;

    const auto r = resolve_low_latency(make_teleop_profile(), s,
                                       VideoEncoderParams{});
    EXPECT_EQ(r.status, plugins::kOk);
    EXPECT_EQ(r.outcome_of(LowLatencyTool::kKeyframeFloor),
              LowLatencyToolOutcome::kIgnoredDocumented);
    EXPECT_EQ(r.params.min_keyframe_interval_ms, 0u);  // reset
}

TEST(LowLatencyResolve, AnUnsupportedUnsafeToolIsRefused) {
    // A backend that cannot disable B-frames.  Ignoring that would
    // silently restore reorder delay, so it must be an error.
    LowLatencySupport s = LowLatencySupport::all();
    s.no_b_frames = false;

    const auto r = resolve_low_latency(make_teleop_profile(), s,
                                       VideoEncoderParams{});
    EXPECT_EQ(r.status, plugins::kErrUnsupported);
    EXPECT_EQ(r.outcome_of(LowLatencyTool::kNoBFrames),
              LowLatencyToolOutcome::kRejected);
    EXPECT_NE(r.rejected_mask & low_latency_tool_bit(LowLatencyTool::kNoBFrames), 0u);
}

TEST(LowLatencyResolve, AnUnsupportedDropPolicyIsRefused) {
    LowLatencySupport s = LowLatencySupport::all();
    s.drop_frame_policy = false;

    const auto r = resolve_low_latency(make_teleop_profile(), s,
                                       VideoEncoderParams{});
    EXPECT_EQ(r.status, plugins::kErrUnsupported);
    EXPECT_EQ(r.outcome_of(LowLatencyTool::kDropFramePolicy),
              LowLatencyToolOutcome::kRejected);
}

TEST(LowLatencyResolve, StrictTurnsASafeIgnoreIntoARefusal) {
    LowLatencySupport s = LowLatencySupport::all();
    s.slice_mode = false;

    LowLatencyProfile p = make_teleop_profile();
    p.strict = true;

    const auto r = resolve_low_latency(p, s, VideoEncoderParams{});
    EXPECT_EQ(r.status, plugins::kErrUnsupported);
    EXPECT_EQ(r.outcome_of(LowLatencyTool::kSliceMode),
              LowLatencyToolOutcome::kRejected);
    EXPECT_EQ(r.ignored_mask, 0u);
}

TEST(LowLatencyResolve, ANarrowBackendRefusesEverythingUnsafeAtOnce) {
    // The conservative backend: it declares nothing.
    const auto r = resolve_low_latency(make_teleop_profile(),
                                      LowLatencySupport::none(),
                                      VideoEncoderParams{});
    EXPECT_EQ(r.status, plugins::kErrUnsupported);
    // B-frames and the drop policy are unsafe → refused.
    EXPECT_NE(r.rejected_mask & low_latency_tool_bit(LowLatencyTool::kNoBFrames), 0u);
    EXPECT_NE(r.rejected_mask & low_latency_tool_bit(LowLatencyTool::kDropFramePolicy), 0u);
    // Slices and the keyframe floor are safe → ignored, but reported.
    EXPECT_NE(r.ignored_mask & low_latency_tool_bit(LowLatencyTool::kSliceMode), 0u);
    EXPECT_NE(r.ignored_mask & low_latency_tool_bit(LowLatencyTool::kKeyframeFloor), 0u);
}

TEST(LowLatencyResolve, AnUnrequestedToolIsNotReportedAsIgnored) {
    // A profile that leaves slices at auto must not be told its slices
    // were ignored.
    LowLatencyProfile p;
    p.params.max_b_frames = 0;

    const auto r = resolve_low_latency(p, LowLatencySupport::none(),
                                       VideoEncoderParams{});
    EXPECT_EQ(r.outcome_of(LowLatencyTool::kSliceMode),
              LowLatencyToolOutcome::kNotRequested);
    EXPECT_FALSE(r.was_requested(LowLatencyTool::kSliceMode));
    EXPECT_EQ(r.ignored_mask & low_latency_tool_bit(LowLatencyTool::kSliceMode), 0u);
}

TEST(LowLatencyResolve, TheBaseParameterSetSurvives) {
    VideoEncoderParams base;
    base.width = 640;
    base.height = 480;
    base.bitrate_bps = 800'000;
    base.qp = 42;

    const auto r = resolve_low_latency(make_teleop_profile(),
                                      LowLatencySupport::all(), base);
    EXPECT_EQ(r.params.width, 640u);
    EXPECT_EQ(r.params.height, 480u);
    EXPECT_EQ(r.params.bitrate_bps, 800'000u);
    EXPECT_EQ(r.params.qp, 42u);
}

// ---------------------------------------------------------------------------
// The classification itself
// ---------------------------------------------------------------------------

TEST(LowLatencyTools, TheClassificationMatchesTheSemantics) {
    // Reorder delay and a growing queue change the stream; slices and the
    // IDR floor only lose a benefit.
    EXPECT_FALSE(low_latency_tool_ignore_is_safe(LowLatencyTool::kNoBFrames));
    EXPECT_FALSE(low_latency_tool_ignore_is_safe(LowLatencyTool::kDropFramePolicy));
    EXPECT_TRUE(low_latency_tool_ignore_is_safe(LowLatencyTool::kSliceMode));
    EXPECT_TRUE(low_latency_tool_ignore_is_safe(LowLatencyTool::kKeyframeFloor));
}

TEST(LowLatencyTools, BitsAreDistinctAndWithinTheMask) {
    std::uint32_t seen = 0;
    for (std::size_t i = 0; i < kLowLatencyToolCount; ++i) {
        const std::uint32_t bit =
            low_latency_tool_bit(static_cast<LowLatencyTool>(i));
        EXPECT_NE(bit, 0u);
        EXPECT_EQ(seen & bit, 0u) << "duplicate bit for tool " << i;
        seen |= bit;
    }
    EXPECT_EQ(seen, (1u << kLowLatencyToolCount) - 1u);
}

// ---------------------------------------------------------------------------
// A stub encoder: the acceptance criterion's "assert against a stub"
// ---------------------------------------------------------------------------

/** A minimal encoder that records the parameter set it was pushed and
 *  declares a configurable low-latency capability. */
class StubEncoder final : public plugins::IVideoEncoder {
public:
    explicit StubEncoder(LowLatencySupport support) : support_(support) {}

    const char* name() const noexcept override { return "stub-low-latency"; }
    Status open() noexcept override { return plugins::kOk; }
    void close() noexcept override {}

    plugins::VideoCodecKind kind() const noexcept override {
        return plugins::VideoCodecKind::kH264;
    }
    std::string_view codec_name() const noexcept override { return "h264"; }

    Status encode(const plugins::VideoFrame&, std::uint8_t*, std::size_t,
                  plugins::EncodedVideoFrame&) noexcept override {
        return plugins::kErrUnsupported;
    }
    Status force_keyframe() noexcept override { return plugins::kOk; }
    plugins::VideoCodecStats stats() const noexcept override { return {}; }

    Status set_params(const VideoEncoderParams& p) noexcept override {
        const auto r = resolve_low_latency(
            profile_from(p), support_, p);
        if (r.status != plugins::kOk) {
            last_status = r.status;
            return r.status;
        }
        pushed = r.params;
        last_status = plugins::kOk;
        return plugins::kOk;
    }

    VideoEncoderParams params() const noexcept override { return pushed; }

    static LowLatencyProfile profile_from(const VideoEncoderParams& p) {
        LowLatencyProfile prof;
        prof.params = p;
        return prof;
    }

    VideoEncoderParams pushed;
    Status last_status = plugins::kOk;

private:
    LowLatencySupport support_;
};

TEST(StubEncoder, AParameterSetWithNoBFramesReachesTheEncoderUnchanged) {
    StubEncoder enc(LowLatencySupport::all());
    VideoEncoderParams p;
    p.width = 640;
    p.height = 480;
    p.max_b_frames = 0;

    ASSERT_EQ(enc.set_params(p), plugins::kOk);
    EXPECT_EQ(enc.pushed.max_b_frames, 0u);
    EXPECT_EQ(enc.pushed.width, 640u);
}

TEST(StubEncoder, ASliceUnsupportedBackendSaysSoInsteadOfPretending) {
    LowLatencySupport s = LowLatencySupport::all();
    s.slice_mode = false;
    StubEncoder enc(s);

    VideoEncoderParams p;
    p.slice_mode = VideoSliceMode::kSingleSlice;

    // Safe to ignore → the push succeeds, but the encoder did not get slices.
    ASSERT_EQ(enc.set_params(p), plugins::kOk);
    EXPECT_EQ(enc.pushed.slice_mode, VideoSliceMode::kAuto);
}

TEST(StubEncoder, AnUnsafeUnsupportedToolIsRefusedByTheEncoder) {
    LowLatencySupport s = LowLatencySupport::all();
    s.drop_frame_policy = false;
    StubEncoder enc(s);

    VideoEncoderParams p;
    p.drop_frame_policy = VideoDropFramePolicy::kDropOldest;

    EXPECT_EQ(enc.set_params(p), plugins::kErrUnsupported);
    EXPECT_EQ(enc.last_status, plugins::kErrUnsupported);
}

} // namespace
} // namespace nimrtc::video_bitrate_control
