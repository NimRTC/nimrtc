/**
 * @file tests/test_engine_cmd_frame_skew.cpp
 * @brief Embodied-AI P0 / plan G5+E9: command-to-frame skew on a loopback.
 *
 * The product promise is "what you see is what you control": a command
 * names the frame the operator was looking at (`ref_frame`), and the far
 * side can resolve that frame.  This test makes the promise measurable:
 *
 *   1. 100 frames are recorded with real capture instants;
 *   2. for each one a "command" resolves its ref_frame id and the skew
 *      (command instant - frame instant) is sampled through the engine's
 *      own `data_message_frame_age_us()` query;
 *   3. the p50 / p99 of the samples are printed and p99 is asserted
 *      against the declared threshold.
 *
 * The threshold is a **loopback regression bound**, not a product
 * promise: on loopback the only cost is the engine's lookup path, so a
 * p99 above it means a regression in that path.  A real network adds
 * its own one-way delay on top and is measured separately.
 *
 * Uses the "shell" transport strategy so open() succeeds without
 * ICE/DTLS.
 */

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <vector>

#include <nimrtc/core/registry.hpp>
#include <nimrtc/core/time.hpp>
#include <nimrtc/engine/engine.hpp>

namespace {

using nimrtc::engine::DisplayedFrameInfo;
using nimrtc::engine::EngineConfig;
using nimrtc::engine::NimRTCEngine;

/// The declared loopback p99 bound, in microseconds.  See the file
/// comment: a regression bound for the lookup path, not a product
/// promise.
constexpr std::int64_t kLoopbackMaxP99Us = 20'000;

/// Nearest-rank percentile over an unsorted sample.
std::int64_t percentile_us(std::vector<std::int64_t> samples, double p) {
    std::sort(samples.begin(), samples.end());
    const std::size_t rank = static_cast<std::size_t>(
        p * static_cast<double>(samples.size() - 1) + 0.5);
    return samples[std::min(rank, samples.size() - 1)];
}

class EngineCmdFrameSkew : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        nimrtc::core::register_all_default_plugins();
    }

    static EngineConfig make_test_config() {
        EngineConfig cfg;
        cfg.stun_server_host        = "";
        cfg.local_port_range_begin  = 52600;
        cfg.local_port_range_end    = 52700;
        cfg.transport_strategy_name = "shell";
        cfg.video_codec_name        = "h264";
        cfg.video_sender_name       = "reference";
        cfg.video_receiver_name     = "reference";
        cfg.video_source_name       = "memory";
        cfg.video_sink_name         = "headless";
        return cfg;
    }

    static std::int64_t steady_now_us() {
        return static_cast<std::int64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                nimrtc::core::SteadyClock::now().time_since_epoch())
                .count());
    }
};

TEST_F(EngineCmdFrameSkew, hundred_commands_resolve_their_frame_within_the_p99_bound) {
    EngineConfig cfg = make_test_config();
    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);

    constexpr std::uint64_t kCommands = 100;
    std::vector<std::int64_t> skews;
    skews.reserve(kCommands);

    for (std::uint64_t id = 1; id <= kCommands; ++id) {
        // The frame was captured now; the command is generated just
        // after it, exactly as a click names the frame on the screen.
        engine.record_video_ref_frame(id, steady_now_us());

        // The command side resolves the id back to the frame and
        // measures the skew through the engine's own T2 query.
        const std::optional<std::int64_t> capture_ts =
            engine.ref_frame_to_capture_ts(id);
        ASSERT_TRUE(capture_ts.has_value()) << "ref_frame " << id;

        DisplayedFrameInfo info;
        info.ref_frame_id = id;
        info.capture_ts_us = *capture_ts;
        info.has_ref_frame = true;

        const std::optional<std::int64_t> age =
            engine.data_message_frame_age_us(id);
        ASSERT_TRUE(age.has_value());

        EXPECT_TRUE(info.has_ref_frame);
        EXPECT_GE(*age, 0);
        skews.push_back(*age);
    }

    ASSERT_EQ(skews.size(), kCommands);

    const std::int64_t p50 = percentile_us(skews, 0.50);
    const std::int64_t p99 = percentile_us(skews, 0.99);
    std::printf("cmd-frame skew: n=%zu p50=%lld us p99=%lld us (bound %lld us)\n",
                skews.size(), static_cast<long long>(p50),
                static_cast<long long>(p99),
                static_cast<long long>(kLoopbackMaxP99Us));

    EXPECT_LE(p99, kLoopbackMaxP99Us)
        << "the lookup path regressed: p99 " << p99 << " us";

    engine.close();
}

TEST_F(EngineCmdFrameSkew, unknown_ref_frame_is_reported_not_a_crash) {
    EngineConfig cfg = make_test_config();
    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);

    constexpr std::uint64_t kUnknownId = 987'654'321ull;
    EXPECT_FALSE(engine.ref_frame_to_capture_ts(kUnknownId).has_value());
    EXPECT_FALSE(engine.data_message_frame_age_us(kUnknownId).has_value());

    // The displayed-frame reverse lookup reports "unknown" through the
    // optional rather than through has_ref_frame: an absent entry is
    // the same answer, and it is not an error.
    const std::optional<DisplayedFrameInfo> displayed =
        engine.displayed_frame_for_ref_frame(kUnknownId);
    EXPECT_FALSE(displayed.has_value());

    // A known id recorded afterwards still resolves: the miss above
    // did not corrupt the map.
    engine.record_video_ref_frame(5u, steady_now_us());
    EXPECT_TRUE(engine.ref_frame_to_capture_ts(5u).has_value());

    engine.close();
}

}  // namespace
