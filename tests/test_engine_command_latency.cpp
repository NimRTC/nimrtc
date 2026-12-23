/**
 * @file tests/test_engine_command_latency.cpp
 * @brief v1.5 `p3-cmd-frame-api` — the command -> display latency rule.
 *
 * The rule lives in the engine's private collaborator
 * (`src/engine/src/engine_command_latency.hpp`), so this test includes that
 * header directly and pins the arithmetic deterministically: the caller
 * passes both instants, so nothing here reads a clock or sleeps.
 *
 * What is pinned:
 *   - the pairing rule (a command is reflected by the first displayed frame
 *     whose id is strictly greater),
 *   - an unbound command being paired with the next displayed frame,
 *   - a command whose frame never arrives being dropped at the pending
 *     bound -- and counted, so the loss is visible,
 *   - the mean / max / p99 of known injected latencies,
 *   - the bounded reservoir not changing the mean or max,
 *   - reset() forgetting everything.
 */

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <vector>

#include "engine_command_latency.hpp"

namespace {

using nimrtc::engine::detail::CommandLatencyState;

/// The id a command names.
std::optional<std::uint64_t> id(std::uint64_t v) {
    return std::optional<std::uint64_t>{v};
}

TEST(EngineCommandLatency, APendingCommandIsPairedWithALaterFrame) {
    CommandLatencyState s;
    s.note_command(1'000, id(10));
    EXPECT_EQ(s.pending(), 1u);

    // The frame the operator acted on is not "the one that reflects it".
    s.note_displayed(1'500, id(10));
    EXPECT_EQ(s.pending(), 1u) << "the same id must not pair";

    s.note_displayed(4'000, id(11));
    EXPECT_EQ(s.pending(), 0u);
    EXPECT_EQ(s.matched(), 1u);
    EXPECT_EQ(s.mean_us(), 3'000);
    EXPECT_EQ(s.max_us(), 3'000);
}

TEST(EngineCommandLatency, AnUnboundCommandIsPairedWithTheNextFrame) {
    CommandLatencyState s;
    s.note_command(1'000, std::nullopt);
    s.note_displayed(1'250, std::nullopt);
    EXPECT_EQ(s.matched(), 1u);
    EXPECT_EQ(s.max_us(), 250);
}

TEST(EngineCommandLatency, OneFramePairsOnlyOneUnboundCommand) {
    // Several unbound commands can be in flight at once.  A displayed frame
    // can only reflect the oldest of them: pairing all of them with it would
    // attribute one frame's latency to every command and hide the rest.
    CommandLatencyState s;
    s.note_command(1'000, std::nullopt);
    s.note_command(2'000, std::nullopt);
    s.note_command(3'000, std::nullopt);

    s.note_displayed(4'000, id(9));
    EXPECT_EQ(s.matched(), 1u);
    EXPECT_EQ(s.max_us(), 3'000) << "the oldest command is the one the frame reflects";
    EXPECT_EQ(s.pending(), 2u);

    s.note_displayed(5'000, id(10));
    EXPECT_EQ(s.matched(), 2u);
    EXPECT_EQ(s.pending(), 1u);

    s.note_displayed(7'000, id(11));
    EXPECT_EQ(s.matched(), 3u);
    EXPECT_EQ(s.pending(), 0u);
    EXPECT_EQ(s.max_us(), 4'000);
}

TEST(EngineCommandLatency, OneFramePairsEveryCommandItReflects) {
    CommandLatencyState s;
    s.note_command(1'000, id(1));
    s.note_command(2'000, id(2));
    s.note_command(3'000, id(3));

    // A frame with id 5 reflects all three commands.
    s.note_displayed(5'000, id(5));
    EXPECT_EQ(s.pending(), 0u);
    EXPECT_EQ(s.matched(), 3u);
    // Latencies: 4000, 3000, 2000 -> mean 3000, max 4000.
    EXPECT_EQ(s.mean_us(), 3'000);
    EXPECT_EQ(s.max_us(), 4'000);
}

TEST(EngineCommandLatency, ThePendingBoundForgetsAndCountsTheOldestCommand) {
    CommandLatencyState s;
    constexpr std::size_t kBound = CommandLatencyState::kMaxPending;

    // One more than the bound, none of them ever reflected.
    for (std::size_t i = 0; i <= kBound; ++i) {
        s.note_command(static_cast<std::int64_t>(i), id(static_cast<std::uint64_t>(i + 1)));
    }
    EXPECT_EQ(s.pending(), kBound) << "the pending set must stay bounded";
    EXPECT_EQ(s.unmatched(), 1u) << "the forgotten command must be counted";
    EXPECT_EQ(s.matched(), 0u);
    EXPECT_EQ(s.max_us(), 0) << "a dropped command contributes no sample";
}

TEST(EngineCommandLatency, ThePercentilesMatchKnownInjectedLatencies) {
    CommandLatencyState s;
    // Latencies 1..100 us, injected one command at a time.
    for (std::int64_t i = 1; i <= 100; ++i) {
        s.note_command(0, id(static_cast<std::uint64_t>(i)));
        s.note_displayed(i, id(static_cast<std::uint64_t>(i + 1)));
    }
    ASSERT_EQ(s.matched(), 100u);
    // Mean of 1..100 is 50.5 -> 51 (rounded to nearest).
    EXPECT_EQ(s.mean_us(), 51);
    EXPECT_EQ(s.max_us(), 100);
    // Nearest rank over 100 sorted samples: the 99th smallest is 99.
    EXPECT_EQ(s.p99_us(), 99);
}

TEST(EngineCommandLatency, TheReservoirBoundDoesNotChangeTheMeanOrTheMax) {
    CommandLatencyState s;
    const auto n = static_cast<std::int64_t>(CommandLatencyState::kCapacity) * 2;

    for (std::int64_t i = 1; i <= n; ++i) {
        s.note_command(0, id(static_cast<std::uint64_t>(i)));
        s.note_displayed(i, id(static_cast<std::uint64_t>(i + 1)));
    }
    ASSERT_EQ(s.matched(), static_cast<std::uint64_t>(n));
    // Mean of 1..n is (n + 1) / 2 = 1024.5, rounded to the nearest integer.
    EXPECT_EQ(s.mean_us(), 1025);
    EXPECT_EQ(s.max_us(), n);
    // The reservoir only holds the last `kCapacity` samples: 1025..2048,
    // so the p99 is well inside that window -- what matters is that it is
    // a value from the retained window, not that it is the global one.
    EXPECT_GE(s.p99_us(), static_cast<std::int64_t>(CommandLatencyState::kCapacity) + 1);
    EXPECT_LE(s.p99_us(), n);
}

TEST(EngineCommandLatency, AClockThatWentBackwardsIsClampedNotNegative) {
    CommandLatencyState s;
    s.note_command(5'000, id(1));
    s.note_displayed(4'000, id(2));
    EXPECT_EQ(s.max_us(), 0) << "a negative latency must be clamped to 0";
}

TEST(EngineCommandLatency, ResetForgetsTheSession) {
    CommandLatencyState s;
    s.note_command(1'000, id(1));
    s.note_command(2'000, std::nullopt);
    s.note_displayed(3'000, id(2));
    // Both commands pair: id 2 reflects the command bound to id 1
    // (2 > 1), and the unbound command pairs with the next frame.
    ASSERT_EQ(s.matched(), 2u);

    s.reset();
    EXPECT_EQ(s.pending(), 0u);
    EXPECT_EQ(s.matched(), 0u);
    EXPECT_EQ(s.unmatched(), 0u);
    EXPECT_EQ(s.mean_us(), 0);
    EXPECT_EQ(s.max_us(), 0);
    EXPECT_EQ(s.p99_us(), 0);
}

}  // namespace
