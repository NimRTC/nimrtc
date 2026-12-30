// modules/bwe/tests/test_bwe.cpp
// =============================================================================
// BWE (AIMD bandwidth estimator) unit tests.
//
// Covers:
//   - Initial estimate from config.initial_bitrate_bps
//   - Loss -> multiplicative decrease (AIMDDecrease)
//   - No-loss over time -> additive increase (AIMDIncrease)
//   - REMB override when REMB > local estimate
//   - Smoothing EMA
//   - clamp to [min, max]
//   - update_config / reset semantics
// =============================================================================

#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <thread>
#include <utility>
#include <vector>

#include <nimrtc/bwe/bwe.hpp>

// Module-internal headers (src/, not include/): the delay-gradient estimator
// and the overuse detector are the algorithm itself, so they are tested
// directly.  The tests' CMakeLists adds `../src` to the include path.
#include "loss_criterion.hpp"
#include "overuse_detector.hpp"
#include "trendline_estimator.hpp"

namespace {

using namespace nimrtc;
using namespace nimrtc::bwe;

// Default scheduling step; reserved for future pacing/feedback-step tests.
// Suppress -Wunused-const-variable on toolchains that warn here.
#if defined(__clang__)
[[maybe_unused]]
#endif
constexpr auto kStep = std::chrono::milliseconds(50);

inline core::TimePoint now_plus(core::TimePoint base, std::chrono::milliseconds delta) {
    return base + delta;
}

// Build a no-loss feedback sample at the given timestamp.
Feedback no_loss(core::TimePoint t,
                 std::uint32_t packets_received = 100,
                 core::Milliseconds rtt = core::Milliseconds{50}) {
    Feedback f;
    f.loss_rate = 0.0;
    f.rtt = rtt;
    f.timestamp = t;
    f.packets_received = packets_received;
    f.packets_lost = 0;
    return f;
}

// Build a lossy feedback sample.
Feedback with_loss(double rate,
                   core::TimePoint t,
                   std::uint32_t packets_lost = 5,
                   std::uint32_t packets_received = 100) {
    Feedback f;
    f.loss_rate = rate;
    f.rtt = core::Milliseconds{50};
    f.timestamp = t;
    f.packets_received = packets_received;
    f.packets_lost = packets_lost;
    return f;
}

// Build a transport-cc feedback sample carrying an arrival series.
Feedback transport_cc(core::TimePoint t, std::vector<double> deltas_ms) {
    Feedback f = no_loss(t);
    f.signal_source = plugins::NetFeedbackSource::kTransportCc;
    f.arrival_deltas_ms = std::move(deltas_ms);
    return f;
}

// A steady arrival series: `count` packets, `spacing_ms` apart.
//
// The first delta of a transport-cc feedback is measured from the
// previous feedback's reference time, so it straddles the gap between
// two feedback packets and is not a packet spacing.  The tests make that
// visible by giving it a deliberately huge value: a series whose first
// delta is huge must not look like a queue.
std::vector<double> steady_series(std::size_t count, double spacing_ms,
                                  double first_delta_ms = 100.0) {
    std::vector<double> deltas;
    deltas.reserve(count + 1);
    deltas.push_back(first_delta_ms);
    for (std::size_t i = 0; i < count; ++i) {
        deltas.push_back(spacing_ms);
    }
    return deltas;
}

} // namespace

// -----------------------------------------------------------------------------
// Construction
// -----------------------------------------------------------------------------
TEST(BweTest, InitialEstimateMatchesConfig) {
    Config c;
    c.initial_bitrate_bps = 750'000;
    Bwe bwe(c);

    auto e = bwe.estimate();
    // The estimate's smoothed value starts at initial_bitrate_bps; allow a
    // 1% tolerance in case the constructor applies one round of smoothing
    // against itself.
    EXPECT_NEAR(static_cast<double>(e.target_bitrate_bps),
                static_cast<double>(c.initial_bitrate_bps),
                static_cast<double>(c.initial_bitrate_bps) * 0.01);
    EXPECT_EQ(e.reason, Estimate::Reason::Initial);
}

// -----------------------------------------------------------------------------
// Loss -> multiplicative decrease
// -----------------------------------------------------------------------------
TEST(BweTest, LossCausesMultiplicativeDecrease) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.decrease_factor = 0.5;       // halve on loss
    c.change_interval = core::Milliseconds{50};
    c.smoothing_alpha = 1.0;       // immediate (no smoothing lag)
    Bwe bwe(c);

    auto t0 = core::SteadyClock::now();
    bwe.on_feedback(with_loss(0.10, t0));

    auto e = bwe.estimate();
    // After 10% loss and factor=0.5, current_bps_ = 500k.  With
    // smoothing_alpha=1.0 the smoothed value mirrors current immediately.
    EXPECT_LE(e.target_bitrate_bps, 500'000u);
    EXPECT_EQ(e.reason, Estimate::Reason::AIMDDecrease);
}

TEST(BweTest, TheDecreaseIsBoundedByTheChangeInterval) {
    // `BweConfig::change_interval` is documented as "the minimum
    // interval between two consecutive bitrate changes" — *any* change,
    // not just the additive one.  The decrease path did not consult it.
    //
    // That matters because the loss event is edge-triggered on the loss
    // *rate* crossing the 2 % threshold.  A link whose loss rate
    // crosses the threshold and falls back — which is what a link with
    // occasional losses looks like, and what a transport-cc window of
    // 50 packets with one lost packet produces — retriggers the event
    // on every crossing, and each crossing halved the rate:
    //
    //     t=  0ms  loss=2%  ->  halve  (1.00 Mbps -> 0.50 Mbps)
    //     t=100ms  loss=0%  ->  -
    //     t=200ms  loss=2%  ->  halve  (0.50 Mbps -> 0.25 Mbps)
    //     t=300ms  loss=0%  ->  -
    //     t=400ms  loss=2%  ->  halve  (0.25 Mbps -> 0.125 Mbps)
    //     ...
    //
    // Five halvings per second: the estimate reached the floor in one
    // second, and the "one decrease per loss event" rule did not bound
    // it, because every crossing *was* a new event.
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.decrease_factor = 0.5;
    c.change_interval = core::Milliseconds{200};
    c.smoothing_alpha = 1.0;
    c.min_bitrate_bps = 30'000;
    Bwe bwe(c);

    auto t = core::SteadyClock::now();
    // A loss event, then a clean sample, then another loss event — the
    // shape of a link with occasional losses.
    bwe.on_feedback(with_loss(0.03, t));
    ASSERT_EQ(bwe.estimate().target_bitrate_bps, 500'000u);

    t += std::chrono::milliseconds(100);
    bwe.on_feedback(no_loss(t));

    // The second loss event arrives 200 ms after the first change — the
    // interval has passed, so it fires.  This is the bound working: at
    // most one change per `change_interval`.
    t += std::chrono::milliseconds(100);
    bwe.on_feedback(with_loss(0.03, t));
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 250'000u);

    // A third loss event 100 ms after the second change: the interval
    // has not passed, so it is deferred, not applied.
    t += std::chrono::milliseconds(100);
    bwe.on_feedback(no_loss(t));
    t += std::chrono::milliseconds(50);
    bwe.on_feedback(with_loss(0.03, t));
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 250'000u);
}

TEST(BweTest, DecreaseClampedToMinBitrate) {
    Config c;
    c.initial_bitrate_bps = 100'000;
    c.min_bitrate_bps = 30'000;
    c.decrease_factor = 0.1;
    Bwe bwe(c);

    // Many consecutive loss events should not drop below min.
    auto t = core::SteadyClock::now();
    for (int i = 0; i < 5; ++i) {
        bwe.on_feedback(with_loss(1.0, t));
        t += std::chrono::seconds(1);
    }
    auto e = bwe.estimate();
    EXPECT_GE(e.target_bitrate_bps, c.min_bitrate_bps);
}

// -----------------------------------------------------------------------------
// Sustained loss must not make the estimate climb (the P1#7 latch, taken
// to its conclusion).
//
// The AIMD front-end applies the multiplicative decrease **once per loss
// event**, and a loss event is the *rising edge* of the loss rate.  That
// is correct as long as the estimator does not treat the samples that
// follow a decrease as evidence that the link is healthy again.
//
// The bug this test pins: while the link is *still* lossy (the loss rate
// stays above the threshold), the estimator left the decrease state,
// finished its cooldown and resumed the additive increase — so the
// estimate **climbed back up while the link was still dropping a fifth
// of its packets**.  A congestion signal that turns itself off after one
// reaction is not a congestion signal; it is a single-step correction
// that then lets the sender ramp back into the wall it just hit.
//
// The Goog-CC front-end already has this guard (`!is_lossy`); the AIMD
// front-end did not, so the two estimators behaved differently under
// exactly the condition that matters.
// -----------------------------------------------------------------------------
TEST(BweTest, SustainedLossDoesNotLetTheEstimateClimb) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.max_bitrate_bps     = 5'000'000;
    c.decrease_factor     = 0.5;
    c.increase_bps        = 50'000;
    c.smoothing_alpha     = 1.0;    // no smoothing lag: the raw value
    c.change_interval     = core::Milliseconds{200};
    Bwe bwe(c);

    const auto t0 = core::SteadyClock::now();

    // The link is congested and stays congested: every sample reports
    // 20 % loss, forever.
    const std::uint32_t after_first_decrease = [&] {
        bwe.on_feedback(with_loss(0.20, t0));
        return bwe.estimate().target_bitrate_bps;
    }();
    EXPECT_EQ(after_first_decrease, 500'000u);

    // Keep the link congested.  The estimate must not climb back: the
    // multiplicative decrease is a response to the *event*, and the
    // additive increase must wait for the link to actually be clean.
    auto t = t0;
    for (int i = 0; i < 20; ++i) {
        t += std::chrono::milliseconds(500);
        bwe.on_feedback(with_loss(0.20, t));
        EXPECT_LE(bwe.estimate().target_bitrate_bps, after_first_decrease)
            << "the estimate climbed at sample " << i
            << " while the link was still reporting 20 % loss";
    }
}

// The counterpart: once the link *is* clean again, the probe resumes.
// Without this the guard above would be a ratchet that never recovers.
TEST(BweTest, ACleanSampleAfterTheLossResumesTheProbe) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.max_bitrate_bps     = 5'000'000;
    c.decrease_factor     = 0.5;
    c.increase_bps        = 50'000;
    c.smoothing_alpha     = 1.0;
    c.change_interval     = core::Milliseconds{200};
    Bwe bwe(c);

    const auto t0 = core::SteadyClock::now();
    bwe.on_feedback(with_loss(0.20, t0));
    ASSERT_EQ(bwe.estimate().target_bitrate_bps, 500'000u);

    // The link recovers: a clean sample, then a later clean sample.
    bwe.on_feedback(no_loss(t0 + std::chrono::milliseconds(500)));
    bwe.on_feedback(no_loss(t0 + std::chrono::seconds(2)));

    EXPECT_GT(bwe.estimate().target_bitrate_bps, 500'000u);
}

// The same defect, one branch over: the REMB override.
//
// The override was gated on `loss_event_pending_`, which is edge-
// triggered: the latch is set when the loss rate crosses the threshold
// from below, and cleared as soon as the multiplicative decrease has
// been applied.  So the *second* still-lossy report arrives with the
// latch already down, and the receiver's stale (higher) estimate was
// adopted — walking the sender back into the wall it had just been
// throttled away from.
//
// This is the defect the saturated-link benchmark found: it is not
// visible in the AIMD-only tests, because the guard the benchmark
// exercises covers both raise paths.
TEST(BweTest, SustainedLossDoesNotLetTheRembOverrideTheEstimate) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.max_bitrate_bps     = 5'000'000;
    c.decrease_factor     = 0.5;
    c.increase_bps        = 50'000;
    c.smoothing_alpha     = 1.0;
    c.change_interval     = core::Milliseconds{200};
    Bwe bwe(c);

    const auto t0 = core::SteadyClock::now();

    // The first lossy report: the multiplicative decrease fires.
    bwe.on_feedback(with_loss(0.20, t0));
    ASSERT_EQ(bwe.estimate().target_bitrate_bps, 500'000u);

    // The receiver keeps reporting a *higher* bandwidth (its estimate is
    // stale — it has not seen the congestion yet) while the link keeps
    // reporting loss.  The override must not be adopted: the loss path
    // owns the rate while the link is complaining.
    auto t = t0;
    for (int i = 0; i < 20; ++i) {
        t += std::chrono::milliseconds(500);
        Feedback f = with_loss(0.20, t);
        f.remb_bps = 2'000'000;
        bwe.on_feedback(f);
        EXPECT_LE(bwe.estimate().target_bitrate_bps, 500'000u)
            << "the REMB override raised the estimate at sample " << i
            << " while the link was still reporting 20 % loss";
    }
}

// The counterpart for the override: a REMB on a *clean* link is still
// adopted.  Without this the guard above would be a ratchet that never
// takes the receiver's estimate into account.
TEST(BweTest, ACleanSampleStillTakesTheRembOverride) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.max_bitrate_bps     = 5'000'000;
    c.decrease_factor     = 0.5;
    c.increase_bps        = 50'000;
    c.smoothing_alpha     = 1.0;
    c.change_interval     = core::Milliseconds{200};
    Bwe bwe(c);

    const auto t0 = core::SteadyClock::now();
    Feedback f = no_loss(t0);
    f.remb_bps = 2'000'000;
    bwe.on_feedback(f);

    // The trust factor is 0.8, so 2 Mbps becomes 1.6 Mbps.
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 1'600'000u);
}

// -----------------------------------------------------------------------------
// The REMB raise is a *change*, so it observes `change_interval`.
//
// The defect this pins: the `change_interval` bound was added to the
// **loss** path — "the minimum interval between two consecutive bitrate
// changes" — but the **REMB override** is a raise, and it moved the
// target on *every* clean report that carried a REMB.  A peer that
// sends REMB every 50 ms therefore moved the target 20 times per
// second, and the bound was worth nothing on the raise path: the
// decrease was bounded and the raise was not, so the estimate
// oscillated at the receiver's cadence.
//
// The report sequence is the ordinary one: a REMB arrives, the target
// moves to the receiver's number, and the next REMB arrives before the
// interval has passed.
// -----------------------------------------------------------------------------
TEST(BweTest, TheRembRaiseIsBoundedByTheChangeInterval) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.max_bitrate_bps     = 5'000'000;
    c.decrease_factor     = 0.5;
    c.increase_bps        = 50'000;
    c.smoothing_alpha     = 1.0;
    c.change_interval     = core::Milliseconds{200};
    Bwe bwe(c);

    const auto t0 = core::SteadyClock::now();

    // The first REMB: the target has not moved yet, so the raise is
    // allowed and the target jumps to the receiver's number.
    Feedback first = no_loss(t0);
    first.remb_bps = 2'000'000;
    bwe.on_feedback(first);
    ASSERT_EQ(bwe.estimate().target_bitrate_bps, 1'600'000u);

    // The next REMB arrives 50 ms later — inside the 200 ms interval.
    // The target must not move: the bound says "the minimum interval
    // between two consecutive bitrate changes", and this raise would be
    // the second change inside 50 ms.
    //
    // The receiver's number is *raised* on purpose: with the same REMB
    // the target would not move anyway (the raise is idempotent), so
    // the test would pass on a broken implementation.  A higher REMB
    // can only be adopted if the bound is honoured.
    Feedback second = no_loss(t0 + std::chrono::milliseconds(50));
    second.remb_bps = 4'000'000;   // 3.2 Mbps after the trust factor
    bwe.on_feedback(second);
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 1'600'000u)
        << "the REMB raise ignored the change_interval bound";

    // A third REMB, another 50 ms on, still inside the interval measured
    // from the *first* raise.
    Feedback third = no_loss(t0 + std::chrono::milliseconds(100));
    third.remb_bps = 4'000'000;
    bwe.on_feedback(third);
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 1'600'000u);

    // 200 ms after the first raise the interval has passed, so the
    // raise is allowed again.
    Feedback fourth = no_loss(t0 + std::chrono::milliseconds(210));
    fourth.remb_bps = 4'000'000;
    bwe.on_feedback(fourth);
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 3'200'000u)
        << "the bound must delay a raise, not suppress it forever";
}

// A deferred REMB is **deferred**, not discarded.
//
// "The interval has not passed" is not "the receiver is wrong".  A REMB
// that arrives too soon is held and applied as soon as the interval has
// passed — otherwise the estimator would ignore the receiver's opinion
// until the peer happened to send another one, and a peer that sends
// one REMB per report interval would never be heard at all.
//
// The test needs a REMB that arrives inside the interval and *no*
// further REMB afterwards: the deferred raise must land on its own.
// -----------------------------------------------------------------------------
TEST(BweTest, ADeferredRembIsAppliedOnceTheIntervalHasPassed) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.max_bitrate_bps     = 5'000'000;
    c.decrease_factor     = 0.5;
    c.increase_bps        = 50'000;
    c.smoothing_alpha     = 1.0;
    c.change_interval     = core::Milliseconds{200};
    Bwe bwe(c);

    const auto t0 = core::SteadyClock::now();

    // A loss event halves the target, so the interval is running when
    // the REMB arrives.
    Feedback lossy = with_loss(0.20, t0);
    bwe.on_feedback(lossy);
    ASSERT_EQ(bwe.estimate().target_bitrate_bps, 500'000u);

    // 100 ms later — inside the interval — a clean report carries a
    // REMB.  It cannot be adopted yet.
    Feedback remb = no_loss(t0 + std::chrono::milliseconds(100));
    remb.remb_bps = 2'000'000;
    bwe.on_feedback(remb);
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 500'000u)
        << "the raise was applied inside the change_interval";

    // 250 ms after the decrease the interval has passed, and no further
    // REMB arrives: the deferred raise must land by itself.
    Feedback clean = no_loss(t0 + std::chrono::milliseconds(250));
    bwe.on_feedback(clean);
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 1'600'000u)
        << "the deferred REMB was dropped instead of applied";
}

// A REMB that is *below* the target must not lower it.
//
// The guard compared the candidate against the **smoothed** value only.
// The smoothed value is an exponentially weighted average that trails
// the current target, so after a *raise* the smoothed value is still
// **below** the target — and a REMB between the two passed the test.
// The override then set the target to a number **below** the one the
// raise had just installed: a "raise" that lowers the target.
//
// The window the defect needs is narrow and this test aims at it:
//
//     after the raise:     target  = 1'600'000
//                          smoothed = 0.5*1'600'000 + 0.5*1'000'000
//                                   = 1'300'000
//
// so a REMB whose trusted value lands between 1'300'000 and 1'600'000
// passed the old guard and lowered the target under it.  A trusted value
// of 1'520'000 (a REMB of 1'900'000) is exactly in that window.
//
// The probe is taken out of the picture (`increase_bps = 0`, no RTT), so
// the only thing that can move the target on the second report is the
// REMB itself.
// -----------------------------------------------------------------------------
TEST(BweTest, ARembBetweenTheSmoothedValueAndTheTargetDoesNotLowerIt) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.max_bitrate_bps     = 5'000'000;
    c.decrease_factor     = 0.5;
    c.increase_bps        = 0;       // the probe must not move the target
    c.smoothing_alpha     = 0.5;     // the smoothed value trails the target
    c.change_interval     = core::Milliseconds{200};
    Bwe bwe(c);

    const auto t0 = core::SteadyClock::now();

    // A REMB of 2 Mbps raises the target to 1.6 Mbps.  With alpha = 0.5
    // the smoothed value is 1.3 Mbps: it trails the target.
    Feedback first = no_loss(t0);
    first.rtt = core::Milliseconds{0};
    first.remb_bps = 2'000'000;
    bwe.on_feedback(first);
    ASSERT_EQ(bwe.estimate().target_bitrate_bps, 1'300'000u);

    // 250 ms later a REMB arrives whose trusted value (1'900'000 * 0.8
    // = 1'520'000) sits between the smoothed value (1'300'000) and the
    // target (1'600'000): it passed the old guard and lowered the target
    // under it.
    //
    // The reported value is the smoothed one, so the correct outcome is
    // 0.5*1'600'000 + 0.5*1'300'000 = 1'450'000.  Under the old guard
    // the target would have been *lowered* to 1'520'000 and the
    // reported value would be 1'410'000 — smaller than before.
    Feedback remb = no_loss(t0 + std::chrono::milliseconds(250));
    remb.rtt = core::Milliseconds{0};
    remb.remb_bps = 1'900'000;
    bwe.on_feedback(remb);

    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 1'450'000u)
        << "a REMB lowered the target below the value the raise "
           "installed";
}

// The same three rules in the Goog-CC front-end.  The two front-ends must
// agree: the choice between them must not change the behaviour on a
// lossy link or on a link whose peer sends REMB at a fast cadence.
TEST(GoogCcBweTest, TheRembRaiseIsBoundedByTheChangeInterval) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.max_bitrate_bps     = 5'000'000;
    c.decrease_factor     = 0.5;
    c.increase_bps        = 50'000;
    c.smoothing_alpha     = 1.0;
    c.change_interval     = core::Milliseconds{200};
    GoogCcBwe bwe(c);

    const auto t0 = core::SteadyClock::now();

    Feedback first = no_loss(t0);
    first.remb_bps = 2'000'000;
    bwe.on_feedback(first);
    ASSERT_EQ(bwe.estimate().target_bitrate_bps, 1'600'000u);

    Feedback second = no_loss(t0 + std::chrono::milliseconds(50));
    second.remb_bps = 4'000'000;
    bwe.on_feedback(second);
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 1'600'000u)
        << "the REMB raise ignored the change_interval bound";

    Feedback third = no_loss(t0 + std::chrono::milliseconds(100));
    third.remb_bps = 4'000'000;
    bwe.on_feedback(third);
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 1'600'000u);

    Feedback fourth = no_loss(t0 + std::chrono::milliseconds(210));
    fourth.remb_bps = 4'000'000;
    bwe.on_feedback(fourth);
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 3'200'000u);
}

TEST(GoogCcBweTest, ADeferredRembIsAppliedOnceTheIntervalHasPassed) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.max_bitrate_bps     = 5'000'000;
    c.decrease_factor     = 0.5;
    c.increase_bps        = 50'000;
    c.smoothing_alpha     = 1.0;
    c.change_interval     = core::Milliseconds{200};
    GoogCcBwe bwe(c);

    const auto t0 = core::SteadyClock::now();

    Feedback lossy = with_loss(0.20, t0);
    bwe.on_feedback(lossy);
    ASSERT_EQ(bwe.estimate().target_bitrate_bps, 500'000u);

    Feedback remb = no_loss(t0 + std::chrono::milliseconds(100));
    remb.remb_bps = 2'000'000;
    bwe.on_feedback(remb);
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 500'000u);

    Feedback clean = no_loss(t0 + std::chrono::milliseconds(250));
    bwe.on_feedback(clean);
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 1'600'000u)
        << "the deferred REMB was dropped instead of applied";
}

// The Goog-CC front-end's REMB guard consulted the **delay trend**
// (`delay_overuse`) and not the **congestion verdict** (`overuse`).
//
// On the transport-cc path the two are the same thing — the trend *is*
// the verdict.  On the **loss/RTT** path the verdict comes from the RTT
// gate (`is_overuse`), and `delay_overuse` is always false there: the
// branch's congestion guard was therefore **inert** on the path it
// guarded least, and a REMB was adopted while the estimator itself had
// just called the path congested.
//
// The test drives the loss/RTT path with a rising RTT: the estimator
// backs off on the delay, and the REMB that arrives with it must not
// undo that back-off.
// -----------------------------------------------------------------------------
TEST(GoogCcBweTest, ARembDoesNotUndoTheRttDrivenBackOff) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.max_bitrate_bps     = 5'000'000;
    c.decrease_factor     = 0.5;
    c.increase_bps        = 50'000;
    c.smoothing_alpha     = 1.0;
    c.change_interval     = core::Milliseconds{200};
    GoogCcBwe bwe(c);

    const auto t0 = core::SteadyClock::now();

    // A low-RTT sample establishes the delay baseline (50 ms).
    Feedback baseline = no_loss(t0);
    baseline.rtt = core::Milliseconds{50};
    bwe.on_feedback(baseline);
    ASSERT_EQ(bwe.estimate().target_bitrate_bps, 1'000'000u);

    // Now the RTT has quadrupled: the path is congested (the gate is
    // "25 ms over the baseline *and* more than 20 % over it"), and the
    // estimator backs off by the delay factor (0.85).
    Feedback congested = no_loss(t0 + std::chrono::milliseconds(250));
    congested.rtt = core::Milliseconds{200};
    congested.remb_bps = 4'000'000;   // 3.2 Mbps after the trust factor
    congested.signal_source = plugins::NetFeedbackSource::kLossRtt;
    bwe.on_feedback(congested);

    EXPECT_EQ(bwe.estimate().reason, Estimate::Reason::RttIncrease)
        << "the rising RTT must drive the back-off";
    EXPECT_LT(bwe.estimate().target_bitrate_bps, 1'000'000u)
        << "the REMB adopted over a congested path raised the estimate";
}

// -----------------------------------------------------------------------------
// The windowed loss ratio (RFC 8698 §5.1.2)
// -----------------------------------------------------------------------------
//
// The criterion the loss judgement belongs on is the loss ratio measured
// over an observation window and exponentially smoothed -- not the ratio of
// a single feedback.
//
// The defect this pins: the per-feedback ratio made *every* single lost
// packet a congestion event.  A transport-cc feedback covers a few dozen
// packets, so one lost packet is a 2-5 % ratio, which crosses the 2 %
// threshold and halves the bitrate.  A link that loses one packet in
// every feedback was driven to the floor in a second, while never having
// carried more than 5 % of loss over any window.
//
// The windowed ratio tells the two apart: one lost packet in a full
// window is a small ratio, and only a *run* of losses crosses the
// threshold.

/// Build a feedback sample with a windowed loss ratio.
///
/// `packets_lost` / `packets_total` describe the **observation window**
/// the ratio was measured over — the same population the ratio
/// describes.  They default to "not known", which is what a caller that
/// does not produce a windowed measurement has, and in that case the
/// criterion falls back to the ratio alone.
Feedback with_windowed_loss(double windowed_rate, core::TimePoint t,
                            double per_feedback_rate = 0.0,
                            std::uint32_t packets_lost = 0,
                            std::uint32_t packets_total = 0) {
    Feedback f;
    f.loss_rate = per_feedback_rate;
    f.windowed_loss_rate = windowed_rate;
    f.has_windowed_loss_rate = true;
    f.windowed_packets_lost = packets_lost;
    f.windowed_packets_total = packets_total;
    f.rtt = core::Milliseconds{50};
    f.timestamp = t;
    f.packets_received = 100;
    f.packets_lost = 0;
    return f;
}

TEST(BweTest, ASingleLostPacketDoesNotCutTheBitrate) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.decrease_factor = 0.5;       // halve on loss
    c.change_interval = core::Milliseconds{50};
    c.smoothing_alpha = 1.0;
    Bwe bwe(c);

    const auto t0 = core::SteadyClock::now();

    // One lost packet in a feedback that carried 20 packets: the
    // *per-feedback* ratio is 5 %, well over the 2 % threshold.  The
    // windowed ratio over the observation window is 1.7 %, under it.
    //
    // The estimate must not move.
    bwe.on_feedback(with_windowed_loss(1.0 / 60.0, t0, 1.0 / 20.0));

    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 1'000'000u);
    EXPECT_NE(bwe.estimate().reason, Estimate::Reason::AIMDDecrease);
}

TEST(BweTest, SustainedLossStillCutsTheBitrate) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.decrease_factor = 0.5;
    c.change_interval = core::Milliseconds{50};
    c.smoothing_alpha = 1.0;
    Bwe bwe(c);

    const auto t0 = core::SteadyClock::now();

    // The same 5 % per-feedback ratio, but now the *window* is lossy
    // too: the window holds 10 % loss.  That is a real congestion
    // signal and it must halve the bitrate.
    bwe.on_feedback(with_windowed_loss(0.10, t0, 0.05));

    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 500'000u);
    EXPECT_EQ(bwe.estimate().reason, Estimate::Reason::AIMDDecrease);
}

TEST(BweTest, TheWindowedRatioIsWhatTheEdgeTriggerCompares) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.decrease_factor = 0.5;
    c.change_interval = core::Milliseconds{50};
    c.smoothing_alpha = 1.0;
    Bwe bwe(c);

    const auto t0 = core::SteadyClock::now();

    // A clean window with a *lossy* per-feedback ratio: the windowed
    // ratio is what the edge trigger compares, so this is not an event.
    bwe.on_feedback(with_windowed_loss(0.0, t0, 0.5));
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 1'000'000u);

    // The window becomes lossy: now it is an event, and the edge fires
    // (the previous judgement was "clean").
    bwe.on_feedback(with_windowed_loss(0.10, t0 + std::chrono::milliseconds(100),
                                       0.0));
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 500'000u);
}

TEST(BweTest, AFeedbackWithoutAWindowedRatioFallsBackToThePerFeedbackRate) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.decrease_factor = 0.5;
    c.change_interval = core::Milliseconds{50};
    c.smoothing_alpha = 1.0;
    Bwe bwe(c);

    const auto t0 = core::SteadyClock::now();

    // A caller that does not produce a windowed ratio (a custom
    // INetFeedback implementation, or an existing test) must keep the
    // old behaviour: the per-feedback ratio is judged.
    bwe.on_feedback(with_loss(0.20, t0));

    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 500'000u);
    EXPECT_EQ(bwe.estimate().reason, Estimate::Reason::AIMDDecrease);
}

// -----------------------------------------------------------------------------
// The single-packet veto's memory (a steady 1-in-N link is one event)
// -----------------------------------------------------------------------------
//
// The veto above counts consecutive over-threshold single-loss windows and
// declares congestion once the run reaches two.  The run counter has to
// *saturate*: the window that declares congestion is itself one of those
// single-loss windows, so a counter that wrapped back to zero there made
// the next window start a fresh run, get vetoed, and hand the window after
// it another rising edge.
//
// A rising edge is one multiplicative decrease.  On a link losing exactly
// one packet per window -- 2 % at N = 50, i.e. ~100 packets/s, ~0.8 Mbps --
// that halved the bitrate every second window all the way to the floor:
// the geometric collapse the veto exists to prevent, and the behaviour
// `bwe.cpp` already claims to have fixed for sustained loss.

TEST(LossCriterionTest, ASteadyOneInFiftyLinkIsOneCongestionEvent) {
    detail::LossCriterion criterion;

    int rising_edges = 0;
    int lossy_windows = 0;
    for (int i = 0; i < 8; ++i) {
        plugins::BweFeedback f;
        f.windowed_loss_rate = 1.0 / 50.0;
        f.has_windowed_loss_rate = true;
        f.windowed_packets_lost = 1;
        f.windowed_packets_total = 50;
        const detail::LossCriterion::Verdict v = criterion.judge(f);
        if (v.rising_edge) ++rising_edges;
        if (v.lossy) ++lossy_windows;
    }

    // The first window starts the run and is still vetoed; every window
    // after it is the same congestion event.
    EXPECT_EQ(rising_edges, 1)
        << "eight windows of steady 1-in-50 loss are one event, not four";
    EXPECT_EQ(lossy_windows, 7)
        << "once the run reaches the threshold it must stay lossy";
}

TEST(LossCriterionTest, ACleanWindowEndsTheEventAndAFreshRunStartsANewOne) {
    detail::LossCriterion criterion;

    const auto single_loss = [&criterion]() {
        plugins::BweFeedback f;
        f.windowed_loss_rate = 1.0 / 50.0;
        f.has_windowed_loss_rate = true;
        f.windowed_packets_lost = 1;
        f.windowed_packets_total = 50;
        return criterion.judge(f);
    };
    const auto clean = [&criterion]() {
        plugins::BweFeedback f;
        f.windowed_loss_rate = 0.0;
        f.has_windowed_loss_rate = true;
        f.windowed_packets_lost = 0;
        f.windowed_packets_total = 50;
        return criterion.judge(f);
    };

    int rising_edges = 0;
    for (int i = 0; i < 3; ++i) rising_edges += single_loss().rising_edge ? 1 : 0;
    const auto quiet = clean();
    EXPECT_TRUE(quiet.falling_edge) << "a clean window must close the event";
    EXPECT_FALSE(quiet.lossy);
    for (int i = 0; i < 3; ++i) rising_edges += single_loss().rising_edge ? 1 : 0;

    EXPECT_EQ(rising_edges, 2)
        << "a clean window resets the run, so the second burst is a second "
           "event -- separating real congestion episodes is the point of "
           "resetting";
}

TEST(BweTest, ASteadyOneInFiftyLinkHalvesOnceNotEveryTwoWindows) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.decrease_factor = 0.5;
    c.change_interval = core::Milliseconds{200};
    c.smoothing_alpha = 1.0;
    Bwe bwe(c);

    const auto t0 = core::SteadyClock::now();
    for (int i = 0; i < 8; ++i) {
        bwe.on_feedback(with_windowed_loss(
            1.0 / 50.0, t0 + std::chrono::milliseconds{200 * i}, 0.0,
            1u, 50u));
    }

    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 500'000u)
        << "a steady 2 % (1-in-50) link is one congestion event: one halving, "
           "not one per two windows";
    EXPECT_EQ(bwe.estimate().reason, Estimate::Reason::AIMDDecrease);
}

TEST(GoogCcBweTest, ASingleLostPacketDoesNotCutTheGoogCcBitrate) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.decrease_factor = 0.5;
    c.change_interval = core::Milliseconds{50};
    c.smoothing_alpha = 1.0;
    GoogCcBwe bwe(c);

    const auto t0 = core::SteadyClock::now();

    // The per-feedback ratio is 5 % (one lost packet in twenty), the
    // windowed ratio is 1.7 %.  The windowed one is the criterion.
    bwe.on_feedback(with_windowed_loss(1.0 / 60.0, t0, 1.0 / 20.0));

    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 1'000'000u);
}

TEST(GoogCcBweTest, SustainedLossStillCutsTheGoogCcBitrate) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.decrease_factor = 0.5;
    c.change_interval = core::Milliseconds{50};
    c.smoothing_alpha = 1.0;
    GoogCcBwe bwe(c);

    const auto t0 = core::SteadyClock::now();

    bwe.on_feedback(with_windowed_loss(0.10, t0, 0.05));

    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 500'000u);
}

// -----------------------------------------------------------------------------
// The loss criterion's resolution (the review's third defect)
// -----------------------------------------------------------------------------
//
// "The loss threshold is lower than its own resolution."
//
// A ratio over N packets resolves to 1/N.  A threshold of 2 % is finer
// than the finest distinction such a measurement can make, so the
// criterion was decided by **one packet** — and the same reading then
// covered every case one packet can produce:
//
//     one packet out of twenty  ->  5 %  (2.5x the threshold)
//     one packet out of fifty   ->  2 %  (exactly the threshold)
//     twenty out of a hundred   -> 20 %  (ten times the threshold)
//
// All three cross the same threshold, and the criterion treated them
// identically: one multiplicative decrease, which costs the session
// bandwidth for the whole congestion episode.  One jittered packet —
// the kind a reordering or a single queue overflow produces — was
// enough to spend twenty seconds of a video session on blur.
//
// The remedy is the **count**: the loss must be more than a single
// packet.  These cases pin that, and the two front-ends are pinned
// together, because a front-end is a choice the host makes and the two
// must not disagree about what the link looks like.

/// One lost packet in a fifty-packet window: 2 % — exactly the
/// threshold, decided by a single packet.
constexpr double kOnePacketInFifty = 1.0 / 50.0;

TEST(BweTest, ASingleLostPacketInAWindowIsNotCongestion) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.decrease_factor = 0.5;
    c.change_interval = core::Milliseconds{50};
    c.smoothing_alpha = 1.0;
    Bwe bwe(c);

    const auto t0 = core::SteadyClock::now();

    // The window holds 50 packets and lost exactly one of them: the
    // ratio is exactly the 2 % threshold, so the *ratio* alone would
    // declare a congestion event.  The count says it is one packet, and
    // one packet is the measurement's finest distinction — noise by
    // construction, not congestion.
    bwe.on_feedback(with_windowed_loss(kOnePacketInFifty, t0, 0.0,
                                       1u, 50u));

    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 1'000'000u)
        << "one lost packet must not halve the bitrate";
    EXPECT_NE(bwe.estimate().reason, Estimate::Reason::AIMDDecrease);
}

TEST(BweTest, TwoLostPacketsInAWindowAreCongestion) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.decrease_factor = 0.5;
    c.change_interval = core::Milliseconds{50};
    c.smoothing_alpha = 1.0;
    Bwe bwe(c);

    const auto t0 = core::SteadyClock::now();

    // The same window, two packets lost: 4 %.  A *run* of losses is
    // congestion, so the estimate must halve.
    bwe.on_feedback(with_windowed_loss(0.04, t0, 0.0, 2u, 50u));

    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 500'000u);
    EXPECT_EQ(bwe.estimate().reason, Estimate::Reason::AIMDDecrease);
}

TEST(BweTest, TheCountAndTheRatioMustAgree) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.decrease_factor = 0.5;
    c.change_interval = core::Milliseconds{50};
    c.smoothing_alpha = 1.0;
    Bwe bwe(c);

    const auto t0 = core::SteadyClock::now();

    // A *high* ratio with a *single* lost packet: the ratio says
    // "congestion", the count says "one packet".  The count wins — it
    // is the condition that carries the resolution.  (This is the
    // shape the review named: one packet out of twenty is 5 %, and
    // 5 % is 2.5 times the threshold.)
    bwe.on_feedback(with_windowed_loss(0.05, t0, 0.0, 1u, 20u));

    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 1'000'000u)
        << "a single lost packet must not halve the bitrate, however "
           "high the ratio it produces";
}

TEST(BweTest, AWindowedMeasurementWithoutACountFallsBackToTheRatio) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.decrease_factor = 0.5;
    c.change_interval = core::Milliseconds{50};
    c.smoothing_alpha = 1.0;
    Bwe bwe(c);

    const auto t0 = core::SteadyClock::now();

    // A windowed ratio with **no count**: the measurement did not
    // describe a window (a custom INetFeedback, an older engine, a
    // hand-built feedback).  The criterion falls back to the ratio
    // alone, which is the behaviour such a caller has always had.
    bwe.on_feedback(with_windowed_loss(0.10, t0, 0.0, 0u, 0u));

    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 500'000u);
    EXPECT_EQ(bwe.estimate().reason, Estimate::Reason::AIMDDecrease);
}

TEST(GoogCcBweTest, ASingleLostPacketInAWindowIsNotCongestion) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.decrease_factor = 0.5;
    c.change_interval = core::Milliseconds{50};
    c.smoothing_alpha = 1.0;
    GoogCcBwe bwe(c);

    const auto t0 = core::SteadyClock::now();

    // The same case as the AIMD front-end's: the two must agree.
    bwe.on_feedback(with_windowed_loss(kOnePacketInFifty, t0, 0.0,
                                       1u, 50u));

    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 1'000'000u);
    EXPECT_NE(bwe.estimate().reason, Estimate::Reason::AIMDDecrease);
}

TEST(GoogCcBweTest, TwoLostPacketsInAWindowAreCongestion) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.decrease_factor = 0.5;
    c.change_interval = core::Milliseconds{50};
    c.smoothing_alpha = 1.0;
    GoogCcBwe bwe(c);

    const auto t0 = core::SteadyClock::now();

    bwe.on_feedback(with_windowed_loss(0.04, t0, 0.0, 2u, 50u));

    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 500'000u);
    EXPECT_EQ(bwe.estimate().reason, Estimate::Reason::AIMDDecrease);
}

TEST(GoogCcBweTest, TheCountAndTheRatioMustAgree) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.decrease_factor = 0.5;
    c.change_interval = core::Milliseconds{50};
    c.smoothing_alpha = 1.0;
    GoogCcBwe bwe(c);

    const auto t0 = core::SteadyClock::now();

    bwe.on_feedback(with_windowed_loss(0.05, t0, 0.0, 1u, 20u));

    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 1'000'000u);
}

TEST(GoogCcBweTest, AWindowedMeasurementWithoutACountFallsBackToTheRatio) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.decrease_factor = 0.5;
    c.change_interval = core::Milliseconds{50};
    c.smoothing_alpha = 1.0;
    GoogCcBwe bwe(c);

    const auto t0 = core::SteadyClock::now();

    bwe.on_feedback(with_windowed_loss(0.10, t0, 0.0, 0u, 0u));

    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 500'000u);
    EXPECT_EQ(bwe.estimate().reason, Estimate::Reason::AIMDDecrease);
}

TEST(GoogCcBweTest, TheTwoFrontEndsJudgeTheSameWindowTheSameWay) {
    // The two front-ends are a *choice* the host makes.  If they
    // disagreed about what a loss event is, switching between them
    // would change the estimate — which is the defect the shared
    // criterion (`loss_criterion.hpp`) exists to prevent.
    const struct {
        double rate;
        std::uint32_t lost;
        std::uint32_t total;
        bool expect_lossy;
    } cases[] = {
        {0.0,     0u,  50u, false},   // clean
        {0.02,    1u,  50u, false},   // one packet at exactly the threshold
        {0.04,    2u,  50u, true},    // a run of losses
        {0.05,    1u,  20u, false},   // one packet, high ratio
        {0.20,   20u, 100u, true},    // a fifth of the window
        {0.10,    0u,   0u, true},    // no count: the ratio alone
    };

    for (const auto& tc : cases) {
        Config c;
        c.initial_bitrate_bps = 1'000'000;
        c.decrease_factor = 0.5;
        c.change_interval = core::Milliseconds{50};
        c.smoothing_alpha = 1.0;

        Bwe aimd(c);
        GoogCcBwe goog(c);

        const auto t0 = core::SteadyClock::now();
        const Feedback f = with_windowed_loss(tc.rate, t0, 0.0,
                                              tc.lost, tc.total);

        aimd.on_feedback(f);
        goog.on_feedback(f);

        const bool aimd_lossy =
            aimd.estimate().target_bitrate_bps == 500'000u;
        const bool goog_lossy =
            goog.estimate().target_bitrate_bps == 500'000u;

        EXPECT_EQ(aimd_lossy, tc.expect_lossy)
            << "AIMD disagreed on rate=" << tc.rate
            << " lost=" << tc.lost << "/" << tc.total;
        EXPECT_EQ(goog_lossy, tc.expect_lossy)
            << "Goog-CC disagreed on rate=" << tc.rate
            << " lost=" << tc.lost << "/" << tc.total;
        EXPECT_EQ(aimd_lossy, goog_lossy)
            << "the two front-ends disagreed on rate=" << tc.rate
            << " lost=" << tc.lost << "/" << tc.total;
    }
}

// -----------------------------------------------------------------------------
// The per-report raise verdict (`BweEstimate::raised_target`)
// -----------------------------------------------------------------------------
//
// `BweEstimate::reason` is **sticky**: it names the last *change*, so it
// survives a report that changed nothing.  A report that found the link
// congested and therefore *held* the target still therefore carries the
// previous clean report's `AIMDIncrease` -- which reads as a raise that
// never happened.
//
// The saturated-link benchmark decided its regression guard on that
// sticky reason, and went red on a link that was behaving correctly:
// the loss event had been *deferred* by the `change_interval` bound, so
// the estimator had (correctly) not raised the target, while the reason
// still said it had.
//
// `raised_target` is the per-report answer, and these tests pin it.

TEST(BweTest, ADecreaseReportsNoRaise) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.decrease_factor = 0.5;
    c.change_interval = core::Milliseconds{50};
    c.smoothing_alpha = 1.0;
    Bwe bwe(c);

    const auto t0 = core::SteadyClock::now();
    bwe.on_feedback(with_loss(0.20, t0));

    const auto e = bwe.estimate();
    EXPECT_EQ(e.reason, Estimate::Reason::AIMDDecrease);
    EXPECT_FALSE(e.raised_target);
}

TEST(BweTest, ACleanProbeReportsARaise) {
    Config c;
    c.initial_bitrate_bps = 500'000;
    c.increase_bps = 50'000;
    c.change_interval = core::Milliseconds{10};
    c.smoothing_alpha = 1.0;
    Bwe bwe(c);

    const auto t0 = core::SteadyClock::now();
    bwe.on_feedback(no_loss(t0));                    // seeds the probe clock
    bwe.on_feedback(no_loss(t0 + std::chrono::seconds(2)));

    const auto e = bwe.estimate();
    EXPECT_EQ(e.reason, Estimate::Reason::AIMDIncrease);
    EXPECT_TRUE(e.raised_target);
}

TEST(BweTest, ADeferredLossEventReportsNoRaise) {
    // The shape that made the benchmark flake: a loss event that the
    // `change_interval` bound **defers**.  The estimator must not raise
    // the target on that report -- the link is congested -- and the
    // per-report verdict must say so, even though the sticky reason
    // still names the previous clean report's increase.
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.decrease_factor = 0.5;
    c.change_interval = core::Milliseconds{200};
    c.smoothing_alpha = 1.0;
    Bwe bwe(c);

    auto t = core::SteadyClock::now();

    // A clean probe raises the target and sets the change clock.
    bwe.on_feedback(no_loss(t));
    t += std::chrono::milliseconds(300);
    bwe.on_feedback(no_loss(t));
    ASSERT_TRUE(bwe.estimate().raised_target);
    ASSERT_EQ(bwe.estimate().reason, Estimate::Reason::AIMDIncrease);

    // Now a lossy report arrives 100 ms after that change: the interval
    // has not passed, so the decrease is deferred.  The target must not
    // be raised on this report.
    t += std::chrono::milliseconds(100);
    bwe.on_feedback(with_loss(0.20, t));

    const auto e = bwe.estimate();
    EXPECT_FALSE(e.raised_target)
        << "a report that found the link congested must not report a raise";
    // The sticky reason still names the last *change* -- that is what it
    // is for, and it is why the guard cannot be decided on it.
    EXPECT_EQ(e.reason, Estimate::Reason::AIMDIncrease);

    // Once the interval has passed, the deferred decrease fires.
    t += std::chrono::milliseconds(200);
    bwe.on_feedback(with_loss(0.20, t));
    EXPECT_EQ(bwe.estimate().reason, Estimate::Reason::AIMDDecrease);
    EXPECT_FALSE(bwe.estimate().raised_target);
}

TEST(GoogCcBweTest, ADecreaseReportsNoRaise) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.decrease_factor = 0.5;
    c.change_interval = core::Milliseconds{50};
    c.smoothing_alpha = 1.0;
    GoogCcBwe bwe(c);

    const auto t0 = core::SteadyClock::now();
    bwe.on_feedback(with_loss(0.20, t0));

    const auto e = bwe.estimate();
    EXPECT_EQ(e.reason, Estimate::Reason::AIMDDecrease);
    EXPECT_FALSE(e.raised_target);
}

// -----------------------------------------------------------------------------
// The congested time is not credited to the probe.
//
// The additive increase measures its elapsed time against a clock.  The
// question this test asks is *which* clock: one that advances only when
// the target is raised, or one that advances with the wall clock.
//
// It must be the first.  The time the link spends congested is time the
// estimator was *not* probing — the multiplicative decrease owns the
// rate then, and the additive increase is (correctly) blocked.  Crediting
// that time turns a congestion episode into a single large step: the
// target sat still for 5.7 s while a quarter of the packets were
// dropped, and the first clean report then computed 5.7 s of increase
// in one go and jumped the target by 36 %, straight back into the wall
// it had just been throttled away from.
//
// That is exactly what the saturated-link benchmark's
// `estimate_did_not_climb_while_congested` invariant was built to catch,
// and it is what the trace showed before this fix.
// -----------------------------------------------------------------------------
TEST(BweTest, TheCongestedTimeIsNotCreditedToTheProbe) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.decrease_factor = 0.5;
    c.increase_bps = 50'000;        // 50 kbps per second
    c.change_interval = core::Milliseconds{200};
    c.smoothing_alpha = 1.0;
    Bwe bwe(c);

    auto t = core::SteadyClock::now();

    // A clean report seeds the probe clock.
    bwe.on_feedback(no_loss(t));

    // Ten seconds of congestion.  The target is halved on the first
    // lossy report and then held: the additive increase is blocked
    // while the link is still lossy.
    for (int i = 0; i < 50; ++i) {
        t += std::chrono::milliseconds(200);
        bwe.on_feedback(with_loss(0.20, t));
    }
    ASSERT_EQ(bwe.estimate().target_bitrate_bps, 500'000u);

    // The first clean report after the episode.  Ten seconds of
    // congestion are over, and none of them may be credited to the
    // probe: the increase may be at most the time the probe actually
    // ran, which is the time since the last raise.
    t += std::chrono::milliseconds(200);
    bwe.on_feedback(no_loss(t));

    const auto e = bwe.estimate();
    // The probe clock was seeded at the first clean report, so the
    // elapsed time is 10.4 s -- but the *congested* 10 s of it must not
    // count.  The raise is therefore bounded by the additive share of
    // the clean time alone, and it must be nowhere near the 500 kbps a
    // full 10.4 s of credit would produce.
    EXPECT_LT(e.target_bitrate_bps, 600'000u)
        << "the probe was credited with the time the link spent congested";
    EXPECT_GT(e.target_bitrate_bps, 500'000u)
        << "the probe must still be able to raise the target on a clean link";
    EXPECT_TRUE(e.raised_target);
}

TEST(GoogCcBweTest, ACleanProbeReportsARaise) {
    Config c;
    c.initial_bitrate_bps = 500'000;
    c.increase_bps = 50'000;
    c.change_interval = core::Milliseconds{10};
    c.smoothing_alpha = 1.0;
    GoogCcBwe bwe(c);

    const auto t0 = core::SteadyClock::now();
    bwe.on_feedback(no_loss(t0));
    bwe.on_feedback(no_loss(t0 + std::chrono::seconds(2)));

    const auto e = bwe.estimate();
    EXPECT_EQ(e.reason, Estimate::Reason::AIMDIncrease);
    EXPECT_TRUE(e.raised_target);
}

TEST(GoogCcBweTest, ADeferredLossEventReportsNoRaise) {
    // The same shape as the AIMD front-end's case, and the same
    // requirement: the two front-ends must agree on it.
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.decrease_factor = 0.5;
    c.change_interval = core::Milliseconds{200};
    c.smoothing_alpha = 1.0;
    GoogCcBwe bwe(c);

    auto t = core::SteadyClock::now();

    bwe.on_feedback(no_loss(t));
    t += std::chrono::milliseconds(300);
    bwe.on_feedback(no_loss(t));
    ASSERT_TRUE(bwe.estimate().raised_target);

    t += std::chrono::milliseconds(100);
    bwe.on_feedback(with_loss(0.20, t));

    EXPECT_FALSE(bwe.estimate().raised_target)
        << "a report that found the link congested must not report a raise";
    EXPECT_EQ(bwe.estimate().reason, Estimate::Reason::AIMDIncrease);
}

// -----------------------------------------------------------------------------
// The congested time is not credited to the probe (Goog-CC front-end).
//
// The same rule as the AIMD front-end's case of the same name, and the
// same requirement: the two front-ends must agree on it.
// -----------------------------------------------------------------------------
TEST(GoogCcBweTest, TheCongestedTimeIsNotCreditedToTheProbe) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.decrease_factor = 0.5;
    c.increase_bps = 50'000;        // 50 kbps per second
    c.change_interval = core::Milliseconds{200};
    c.smoothing_alpha = 1.0;
    GoogCcBwe bwe(c);

    auto t = core::SteadyClock::now();

    // A clean report seeds the probe clock.
    bwe.on_feedback(no_loss(t));

    // Ten seconds of congestion: the target is halved on the first
    // lossy report and then held.
    for (int i = 0; i < 50; ++i) {
        t += std::chrono::milliseconds(200);
        bwe.on_feedback(with_loss(0.20, t));
    }
    ASSERT_EQ(bwe.estimate().target_bitrate_bps, 500'000u);

    // The first clean report after the episode.  None of the ten
    // congested seconds may be credited to the probe.
    t += std::chrono::milliseconds(200);
    bwe.on_feedback(no_loss(t));

    const auto e = bwe.estimate();
    EXPECT_LT(e.target_bitrate_bps, 600'000u)
        << "the probe was credited with the time the link spent congested";
    EXPECT_GT(e.target_bitrate_bps, 500'000u)
        << "the probe must still be able to raise the target on a clean link";
    EXPECT_TRUE(e.raised_target);
}

// -----------------------------------------------------------------------------
// No-loss -> additive increase (cooldown + change_interval must be satisfied)
// -----------------------------------------------------------------------------
TEST(BweTest, NoLossTriggersAdditiveIncrease) {
    Config c;
    c.initial_bitrate_bps = 500'000;
    c.increase_bps = 50'000;       // +50 kbps per second
    c.change_interval = core::Milliseconds{10};
    Bwe bwe(c);

    auto t0 = core::SteadyClock::now();
    // First feedback seeds last_change_time_.
    bwe.on_feedback(no_loss(t0));

    // Advance time well past the cooldown + change_interval.
    bwe.on_feedback(no_loss(t0 + std::chrono::seconds(2)));

    auto e = bwe.estimate();
    // After 2s with no loss and +50 kbps/s, target should be at least
    // 500k + 50k = 550k (plus per-RTT bump). Just check it grew.
    EXPECT_GT(e.target_bitrate_bps, 500'000u);
    EXPECT_EQ(e.reason, Estimate::Reason::AIMDIncrease);
}

// -----------------------------------------------------------------------------
// REMB override
// -----------------------------------------------------------------------------
TEST(BweTest, RembOverrideWhenHigherThanLocal) {
    Config c;
    c.initial_bitrate_bps = 500'000;
    c.max_bitrate_bps = 5'000'000;
    c.smoothing_alpha = 1.0;       // no smoothing lag
    Bwe bwe(c);

    Feedback f = no_loss(core::SteadyClock::now());
    f.remb_bps = 3'000'000;  // well above 500k
    bwe.on_feedback(f);

    auto e = bwe.estimate();
    // Trust factor 0.8 -> 2.4M target.  With smoothing_alpha=1.0 the
    // smoothed value matches current immediately.
    EXPECT_NEAR(static_cast<double>(e.target_bitrate_bps),
                2'400'000.0,
                1.0);
    EXPECT_EQ(e.reason, Estimate::Reason::REMBOverride);
}

// F7 / ADR-018 Decision 3: "REMB is an upper bound, not a target" —
// it may raise the estimate, and it may never lower it.
TEST(BweTest, RembNeverLowersTheEstimate) {
    Config c;
    c.initial_bitrate_bps = 2'000'000;
    c.max_bitrate_bps = 5'000'000;
    c.smoothing_alpha = 1.0;
    Bwe bwe(c);

    // A REMB well *below* the local estimate must not pull it down.
    Feedback f = no_loss(core::SteadyClock::now());
    f.remb_bps = 100'000;   // 80 kbps after the trust factor
    bwe.on_feedback(f);

    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 2'000'000u);
}

// The same rule for the transport-cc path: a REMB sample that arrives
// alongside a transport-cc sample may raise the estimate but must not
// undo the transport-cc-driven value.
//
// The timestamps are spaced far enough apart to respect the default
// `change_interval` (200 ms): a REMB raise is a **change**, and the
// configuration bounds the interval between two consecutive changes of
// *any* kind.  A REMB that arrives inside the interval is deferred, not
// dropped, and it lands on the first clean report that follows it — so
// the two properties this test pins (a REMB may raise; a REMB may never
// lower) are checked on reports that are allowed to move the target.
TEST(BweTest, RembMayRaiseButNeverUndoesATransportCcSample) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.max_bitrate_bps = 5'000'000;
    c.smoothing_alpha = 1.0;
    c.decrease_factor = 0.5;
    c.change_interval = core::Milliseconds{200};
    Bwe bwe(c);

    // A transport-cc sample that reports a loss: the estimate halves.
    const auto t0 = core::SteadyClock::now();
    Feedback tc = with_loss(0.20, t0);
    tc.signal_source = plugins::NetFeedbackSource::kTransportCc;
    bwe.on_feedback(tc);
    const std::uint32_t after_loss = bwe.estimate().target_bitrate_bps;
    EXPECT_EQ(after_loss, 500'000u);

    // A REMB that is lower than the transport-cc-driven value must not
    // lower it further; a REMB that is higher may raise it (ADR-018
    // Decision 3: REMB is an upper bound, not a target).
    Feedback remb = no_loss(t0 + std::chrono::milliseconds(250));
    remb.remb_bps = 600'000;      // 480 kbps after the trust factor: below
    remb.signal_source = plugins::NetFeedbackSource::kRemb;
    bwe.on_feedback(remb);
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 500'000u);

    Feedback remb_high = no_loss(t0 + std::chrono::milliseconds(500));
    remb_high.remb_bps = 2'000'000;   // 1.6 Mbps after the trust factor: above
    remb_high.signal_source = plugins::NetFeedbackSource::kRemb;
    bwe.on_feedback(remb_high);
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 1'600'000u);
}

// -----------------------------------------------------------------------------
// Smoothing
// -----------------------------------------------------------------------------
TEST(BweTest, SmoothingKeepsEstimateStable) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.smoothing_alpha = 0.0;       // no smoothing; current_bps_ -> smoothed_bps_
    Bwe bwe(c);

    auto e0 = bwe.estimate();
    auto t0 = core::SteadyClock::now();
    bwe.on_feedback(with_loss(0.10, t0));

    // With alpha=0.0 the smoothed value stays at the initial seed until
    // future feedback. After one loss event, current_bps_ drops but
    // smoothed_bps_ should remain at the initial value.
    auto e1 = bwe.estimate();
    EXPECT_GE(e1.target_bitrate_bps, c.initial_bitrate_bps);
    (void)e0;
}

// -----------------------------------------------------------------------------
// update_config / reset
// -----------------------------------------------------------------------------
TEST(BweTest, UpdateConfigClampsCurrent) {
    Config c;
    c.initial_bitrate_bps = 2'000'000;
    c.min_bitrate_bps = 30'000;
    c.max_bitrate_bps = 5'000'000;
    Bwe bwe(c);

    Config c2;
    c2.initial_bitrate_bps = 100'000;
    c2.min_bitrate_bps = 50'000;
    c2.max_bitrate_bps = 200'000;
    bwe.update_config(c2);

    // After update, the new config should be reflected.
    EXPECT_EQ(bwe.config().min_bitrate_bps, 50'000u);
    EXPECT_EQ(bwe.config().max_bitrate_bps, 200'000u);
}

TEST(BweTest, ResetRestoresInitial) {
    Config c;
    c.initial_bitrate_bps = 800'000;
    Bwe bwe(c);

    auto t = core::SteadyClock::now();
    bwe.on_feedback(with_loss(1.0, t));  // drop

    bwe.reset();

    auto e = bwe.estimate();
    EXPECT_NEAR(static_cast<double>(e.target_bitrate_bps),
                static_cast<double>(c.initial_bitrate_bps),
                static_cast<double>(c.initial_bitrate_bps) * 0.05);
    EXPECT_EQ(e.reason, Estimate::Reason::Initial);
}

// -----------------------------------------------------------------------------
// GoogCcBwe — delay + loss hybrid, opt-in (v1.1 Q1)
// -----------------------------------------------------------------------------
TEST(GoogCcBweTest, InitialEstimateMatchesConfig) {
    Config c;
    c.initial_bitrate_bps = 750'000;
    GoogCcBwe bwe(c);

    auto e = bwe.estimate();
    EXPECT_NEAR(static_cast<double>(e.target_bitrate_bps),
                static_cast<double>(c.initial_bitrate_bps),
                static_cast<double>(c.initial_bitrate_bps) * 0.01);
    EXPECT_EQ(e.reason, Estimate::Reason::Initial);
}

TEST(GoogCcBweTest, DelayOveruseCausesBackoff) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.smoothing_alpha = 1.0;  // immediate (no smoothing lag)
    GoogCcBwe bwe(c);

    auto t0 = core::SteadyClock::now();
    // Seed the delay baseline with a low RTT.
    bwe.on_feedback(no_loss(t0, 100, core::Milliseconds{50}));
    // RTT well above baseline (+60 ms and > 1.2x) -> overuse back-off.
    bwe.on_feedback(no_loss(t0 + std::chrono::milliseconds(300), 100,
                            core::Milliseconds{110}));

    auto e = bwe.estimate();
    EXPECT_LT(e.target_bitrate_bps, 1'000'000u);
    EXPECT_EQ(e.reason, Estimate::Reason::RttIncrease);
}

TEST(GoogCcBweTest, SmallRttJitterDoesNotBackoff) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.smoothing_alpha = 1.0;
    c.change_interval = core::Milliseconds{10};
    GoogCcBwe bwe(c);

    auto t0 = core::SteadyClock::now();
    bwe.on_feedback(no_loss(t0, 100, core::Milliseconds{50}));
    // +10 ms jitter: below the 25 ms absolute gate -> no back-off.
    bwe.on_feedback(no_loss(t0 + std::chrono::seconds(2), 100,
                            core::Milliseconds{60}));

    auto e = bwe.estimate();
    EXPECT_GE(e.target_bitrate_bps, 1'000'000u);
}

TEST(GoogCcBweTest, LossCausesMultiplicativeDecrease) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.decrease_factor = 0.5;
    c.smoothing_alpha = 1.0;
    GoogCcBwe bwe(c);

    auto t0 = core::SteadyClock::now();
    bwe.on_feedback(with_loss(0.10, t0));

    auto e = bwe.estimate();
    EXPECT_LE(e.target_bitrate_bps, 500'000u);
    EXPECT_EQ(e.reason, Estimate::Reason::AIMDDecrease);
}

TEST(GoogCcBweTest, CleanFeedbackProbesUpwards) {
    Config c;
    c.initial_bitrate_bps = 500'000;
    c.increase_bps = 50'000;
    c.change_interval = core::Milliseconds{10};
    c.smoothing_alpha = 1.0;
    GoogCcBwe bwe(c);

    auto t0 = core::SteadyClock::now();
    bwe.on_feedback(no_loss(t0));
    bwe.on_feedback(no_loss(t0 + std::chrono::seconds(2)));

    auto e = bwe.estimate();
    EXPECT_GT(e.target_bitrate_bps, 500'000u);
    EXPECT_EQ(e.reason, Estimate::Reason::AIMDIncrease);
}

TEST(GoogCcBweTest, ResetClearsDelayBaseline) {
    Config c;
    c.initial_bitrate_bps = 800'000;
    c.smoothing_alpha = 1.0;
    GoogCcBwe bwe(c);

    auto t0 = core::SteadyClock::now();
    bwe.on_feedback(no_loss(t0, 100, core::Milliseconds{50}));
    bwe.on_feedback(no_loss(t0 + std::chrono::milliseconds(300), 100,
                            core::Milliseconds{110}));
    bwe.reset();

    auto e = bwe.estimate();
    EXPECT_NEAR(static_cast<double>(e.target_bitrate_bps),
                static_cast<double>(c.initial_bitrate_bps),
                static_cast<double>(c.initial_bitrate_bps) * 0.05);
    EXPECT_EQ(e.reason, Estimate::Reason::Initial);
}

// -----------------------------------------------------------------------------
// REMB in the Goog-CC front-end (F7 / ADR-018 Decision 3)
// -----------------------------------------------------------------------------

TEST(GoogCcBweTest, RembOverrideWhenHigherThanLocal) {
    Config c;
    c.initial_bitrate_bps = 500'000;
    c.max_bitrate_bps = 5'000'000;
    c.smoothing_alpha = 1.0;
    GoogCcBwe bwe(c);

    Feedback f = no_loss(core::SteadyClock::now());
    f.remb_bps = 3'000'000;
    bwe.on_feedback(f);

    auto e = bwe.estimate();
    // Trust factor 0.8 -> 2.4 Mbps; with alpha=1.0 the smoothed value
    // matches the current value immediately.
    EXPECT_NEAR(static_cast<double>(e.target_bitrate_bps), 2'400'000.0, 1.0);
    EXPECT_EQ(e.reason, Estimate::Reason::REMBOverride);
}

TEST(GoogCcBweTest, RembNeverLowersTheEstimate) {
    Config c;
    c.initial_bitrate_bps = 2'000'000;
    c.max_bitrate_bps = 5'000'000;
    c.smoothing_alpha = 1.0;
    GoogCcBwe bwe(c);

    // A REMB well *below* the local estimate must not pull it down.
    Feedback f = no_loss(core::SteadyClock::now());
    f.remb_bps = 100'000;   // 80 kbps after the trust factor
    bwe.on_feedback(f);

    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 2'000'000u);
}

// The same rule for the transport-cc path: a REMB sample may raise the
// estimate, but it must never undo a transport-cc-driven decrease.
//
// The timestamps are spaced far enough apart to respect the default
// `change_interval` (200 ms): a REMB raise is a **change**, and the
// configuration bounds the interval between two consecutive changes of
// *any* kind.
TEST(GoogCcBweTest, RembMayRaiseButNeverUndoesATransportCcSample) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.max_bitrate_bps = 5'000'000;
    c.smoothing_alpha = 1.0;
    c.decrease_factor = 0.5;
    c.change_interval = core::Milliseconds{200};
    GoogCcBwe bwe(c);

    // A transport-cc sample that reports a loss: the estimate halves.
    const auto t0 = core::SteadyClock::now();
    Feedback tc = with_loss(0.20, t0);
    tc.signal_source = plugins::NetFeedbackSource::kTransportCc;
    bwe.on_feedback(tc);
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 500'000u);

    // A REMB below the transport-cc-driven value must not lower it.
    Feedback remb = no_loss(t0 + std::chrono::milliseconds(250));
    remb.remb_bps = 600'000;      // 480 kbps after the trust factor: below
    remb.signal_source = plugins::NetFeedbackSource::kRemb;
    bwe.on_feedback(remb);
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 500'000u);

    // A REMB above it may raise it (REMB is an upper bound, not a target).
    Feedback remb_high = no_loss(t0 + std::chrono::milliseconds(500));
    remb_high.remb_bps = 2'000'000;   // 1.6 Mbps after the trust factor
    remb_high.signal_source = plugins::NetFeedbackSource::kRemb;
    bwe.on_feedback(remb_high);
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 1'600'000u);
}

// The counterpart of the guard above: a REMB on a **clean** link is
// still adopted.  Without this the guard would be a ratchet that never
// takes the receiver's estimate into account.
TEST(GoogCcBweTest, ACleanSampleStillTakesTheRembOverride) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.max_bitrate_bps     = 5'000'000;
    c.decrease_factor     = 0.5;
    c.increase_bps        = 50'000;
    c.smoothing_alpha     = 1.0;
    c.change_interval     = core::Milliseconds{200};
    GoogCcBwe bwe(c);

    Feedback f = no_loss(core::SteadyClock::now());
    f.remb_bps = 2'000'000;   // 1.6 Mbps after the trust factor
    bwe.on_feedback(f);

    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 1'600'000u);
}

// The sustained-loss case: the receiver keeps reporting a **higher**
// bandwidth (its estimate is stale -- it has not seen the congestion yet)
// while the link keeps reporting loss.  The override must not be adopted:
// the loss path owns the rate while the link is complaining.
//
// The `loss_event_pending_` latch cannot carry this on its own.  It is
// edge-triggered -- set when the loss rate crosses the threshold from
// below, cleared as soon as the multiplicative decrease has been applied --
// so the *second* still-lossy report arrives with the latch already down.
// The saturated-link benchmark caught exactly this: on roughly one run in
// five the Goog-CC estimator raised its target on a report that said the
// link was congested.
TEST(GoogCcBweTest, SustainedLossDoesNotLetTheRembOverrideTheEstimate) {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.max_bitrate_bps     = 5'000'000;
    c.decrease_factor     = 0.5;
    c.increase_bps        = 50'000;
    c.smoothing_alpha     = 1.0;
    c.change_interval     = core::Milliseconds{200};
    GoogCcBwe bwe(c);

    const auto t0 = core::SteadyClock::now();

    // The first lossy report: the multiplicative decrease fires.
    bwe.on_feedback(with_loss(0.20, t0));
    ASSERT_EQ(bwe.estimate().target_bitrate_bps, 500'000u);

    // The receiver keeps reporting a *higher* bandwidth (its estimate is
    // stale -- it has not seen the congestion yet) while the link keeps
    // reporting loss.  The override must not be adopted: the loss path
    // owns the rate while the link is complaining.
    auto t = t0;
    for (int i = 0; i < 20; ++i) {
        t += std::chrono::milliseconds(500);
        Feedback f = with_loss(0.20, t);
        f.remb_bps = 2'000'000;
        bwe.on_feedback(f);
        EXPECT_LE(bwe.estimate().target_bitrate_bps, 500'000u)
            << "the REMB override raised the estimate at sample " << i
            << " while the link was still reporting 20 % loss";
    }
}

// -----------------------------------------------------------------------------
// The transport-cc delay trend (ADR-018 Decision 4)
// -----------------------------------------------------------------------------
//
// The transport-cc path is preferred over the loss/RTT path because it
// carries the delay trend: the growth of the inter-arrival spacing says
// a queue is building up in front of the bottleneck, which is congestion
// *before* the packets start being dropped.  Without the trend, the
// "transport-cc preferred" policy would buy nothing that a fraction-lost
// counter does not already give.

namespace {

// A deterministic AIMD configuration: no smoothing lag, an exact halving.
Config delay_trend_config() {
    Config c;
    c.initial_bitrate_bps = 1'000'000;
    c.max_bitrate_bps     = 5'000'000;
    c.decrease_factor     = 0.5;
    c.smoothing_alpha     = 1.0;
    c.change_interval     = core::Milliseconds{200};
    return c;
}

}  // namespace

TEST(BweTest, TheTransportCcDelayTrendBacksOffTheEstimate) {
    Bwe bwe(delay_trend_config());
    const auto t0 = core::SteadyClock::now();

    // A steady 4 ms spacing: this is the baseline, the operating point
    // with no queue in front of the bottleneck.
    bwe.on_feedback(transport_cc(t0, steady_series(10, 4.0)));
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 1'000'000u);

    // The spacing doubles: a queue is building up.  No packet was lost,
    // so the loss path has nothing to say about it — only the delay
    // trend does.
    bwe.on_feedback(transport_cc(t0 + std::chrono::milliseconds(50),
                                 steady_series(10, 8.0)));
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 500'000u);
    EXPECT_EQ(bwe.estimate().reason, Estimate::Reason::TransportCcDelay);
}

TEST(BweTest, TheDelayTrendIgnoresASlowDrift) {
    Bwe bwe(delay_trend_config());
    const auto t0 = core::SteadyClock::now();

    bwe.on_feedback(transport_cc(t0, steady_series(10, 4.0)));

    // 4.0 ms -> 4.4 ms: the spacing moves, but not enough to be a queue.
    // A rate-control-driven drift looks exactly like this, and it must
    // not be mistaken for congestion.
    bwe.on_feedback(transport_cc(t0 + std::chrono::milliseconds(50),
                                 steady_series(10, 4.4)));
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 1'000'000u);
    EXPECT_EQ(bwe.estimate().reason, Estimate::Reason::Initial);
}

TEST(BweTest, TheDelayTrendNeedsAWindowOfPackets) {
    Bwe bwe(delay_trend_config());
    const auto t0 = core::SteadyClock::now();

    // Three packets are not a window: ADR-018 Decision 4 forbids driving
    // the estimate from a single transport-cc sample.
    bwe.on_feedback(transport_cc(t0, steady_series(3, 4.0)));
    bwe.on_feedback(transport_cc(t0 + std::chrono::milliseconds(50),
                                 steady_series(3, 40.0)));
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 1'000'000u);
}

TEST(BweTest, TheDelayTrendIgnoresTheInterFeedbackGap) {
    Bwe bwe(delay_trend_config());
    const auto t0 = core::SteadyClock::now();

    // The first delta straddles the gap between two feedback packets; it
    // is not a packet spacing and must not move the baseline.
    bwe.on_feedback(transport_cc(t0, steady_series(10, 4.0, 250.0)));

    // A series that is only slightly slower is still not a queue.
    bwe.on_feedback(transport_cc(t0 + std::chrono::milliseconds(50),
                                 steady_series(10, 4.4, 250.0)));
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 1'000'000u);
}

TEST(BweTest, AReorderedPacketIsNotAQueue) {
    Bwe bwe(delay_trend_config());
    const auto t0 = core::SteadyClock::now();

    // A negative delta means the packet arrived *before* its predecessor:
    // reordering, not congestion.  This is exactly what transport-cc
    // survives and a fraction-lost counter does not.
    //
    // The series is physically constructible: a packet that overtakes
    // its predecessor contributes a negative delta, and the packet that
    // follows it carries the *compensating* positive delta (the two
    // packets' arrival instants are unchanged, only their order is).
    // A negative delta without a compensating positive one cannot occur
    // on the wire, and a test that builds one measures nothing.
    std::vector<double> reordered = steady_series(10, 4.0);
    // p5 arrives 4 ms *before* p4: -4 ms instead of +4 ms.
    // p6 then arrives 8 ms after p4 (it was 4 ms after p5, which is now
    // 4 ms earlier): +8 ms instead of +4 ms.
    reordered[5] = -4.0;
    reordered[6] = 8.0;
    bwe.on_feedback(transport_cc(t0, std::move(reordered)));

    bwe.on_feedback(transport_cc(t0 + std::chrono::milliseconds(50),
                                 steady_series(10, 8.0)));
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 500'000u);
    EXPECT_EQ(bwe.estimate().reason, Estimate::Reason::TransportCcDelay);
}

TEST(BweTest, AReorderedPairDoesNotInflateTheMeasuredSpacing) {
    // The mean-of-positive-deltas statistic was not robust against
    // reordering.  It counted only the *positive* deltas, so a
    // reordered pair's negative delta was discarded and its
    // compensating positive delta kept — which *inflated* the measured
    // spacing instead of cancelling the swap.
    //
    // The gate needs a 1.25 *ratio* against the baseline, so the
    // inflation has to be large enough to clear it.  A series of six
    // spacings with two swapped pairs measures (4+4+8+4+4+8)/6 = 6.0 ms
    // against a 4.0 ms baseline — a ratio of 1.5, over the 1.25 gate —
    // so two reordered pairs halved the estimate:
    //
    //     steady:            +4  +4  +4  +4  +4  +4   -> 4.000 ms
    //     two pairs swapped: +4  -4  +8  +4  -4  +8   -> 6.000 ms
    //
    // The cumulative statistic is bounded by the *actual* elapsed time
    // and cannot be inflated by a swap: it reads 2.667 ms for the same
    // series.  That is an under-report rather than an over-report — the
    // error is in the safe direction, because an under-reported
    // spacing can never trigger a spurious back-off.
    Bwe bwe(delay_trend_config());
    const auto t0 = core::SteadyClock::now();

    // A steady 4 ms spacing establishes the baseline.
    bwe.on_feedback(transport_cc(t0, steady_series(6, 4.0)));
    ASSERT_EQ(bwe.estimate().target_bitrate_bps, 1'000'000u);

    // The same 4 ms spacing, but with two pairs arriving in the
    // opposite order.  Each pair's arrival instants are unchanged —
    // only their order is.
    std::vector<double> reordered = steady_series(6, 4.0);
    reordered[2] = -4.0;
    reordered[3] = 8.0;
    reordered[4] = -4.0;
    reordered[5] = 8.0;
    bwe.on_feedback(transport_cc(t0 + std::chrono::milliseconds(50),
                                 std::move(reordered)));

    // No back-off: reordered packets are not congestion.
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 1'000'000u);
    EXPECT_EQ(bwe.estimate().reason, Estimate::Reason::Initial);
}

TEST(BweTest, OurOwnDecreaseDoesNotFeedTheDelayTrend) {
    Bwe bwe(delay_trend_config());
    const auto t0 = core::SteadyClock::now();

    bwe.on_feedback(transport_cc(t0, steady_series(10, 4.0)));
    bwe.on_feedback(transport_cc(t0 + std::chrono::milliseconds(50),
                                 steady_series(10, 8.0)));
    ASSERT_EQ(bwe.estimate().target_bitrate_bps, 500'000u);

    // The sender now runs at half the rate, so *its* spacing doubled —
    // that is our own doing, not congestion.  The estimate must not halve
    // again (a decrease spiral).
    bwe.on_feedback(transport_cc(t0 + std::chrono::milliseconds(100),
                                 steady_series(10, 16.0)));
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 500'000u);
}

TEST(BweTest, TheLossRttPathDoesNotUseTheArrivalSeries) {
    Bwe bwe(delay_trend_config());
    const auto t0 = core::SteadyClock::now();

    // Only a transport-cc sample carries a delay signal; a loss/RTT
    // sample with an arrival series attached must not move the estimate.
    Feedback f = no_loss(t0);
    f.arrival_deltas_ms = steady_series(10, 40.0);
    bwe.on_feedback(f);
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 1'000'000u);
}

TEST(GoogCcBweTest, TheTransportCcDelayTrendBacksOffTheGoogCcEstimate) {
    GoogCcBwe bwe(delay_trend_config());
    const auto t0 = core::SteadyClock::now();

    bwe.on_feedback(transport_cc(t0, steady_series(10, 4.0)));
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 1'000'000u);

    bwe.on_feedback(transport_cc(t0 + std::chrono::milliseconds(50),
                                 steady_series(10, 8.0)));
    // The Goog-CC front-end backs off by its delay factor (0.85), not by
    // the loss factor.
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 850'000u);
    EXPECT_EQ(bwe.estimate().reason, Estimate::Reason::TransportCcDelay);
}

TEST(GoogCcBweTest, AnAimdRaiseResetsTheDelayBaseline) {
    // The trendline reconstructs the sender's spacing as the minimum
    // arrival spacing it has seen recently.  When the BWE itself raises
    // the target, the sender starts using a larger spacing, so compare
    // it against a fresh baseline.  Otherwise the probe's own rate
    // change looks like standing delay and is immediately backed off.
    Config c = delay_trend_config();
    c.change_interval = core::Milliseconds{10};
    c.increase_bps = 500'000;
    GoogCcBwe bwe(c);

    const auto t0 = core::SteadyClock::now();
    // Establish the 4 ms baseline on a clean report, then advance past
    // `change_interval` so the next report takes the ordinary AIMD
    // branch and raises the target.
    bwe.on_feedback(transport_cc(t0, steady_series(10, 4.0)));
    ASSERT_EQ(bwe.estimate().target_bitrate_bps, 1'000'000u);

    bwe.on_feedback(transport_cc(t0 + std::chrono::milliseconds(100),
                                 steady_series(10, 4.0)));
    const auto raised = bwe.estimate().target_bitrate_bps;
    ASSERT_GT(raised, 1'000'000u);
    ASSERT_EQ(bwe.estimate().reason, Estimate::Reason::AIMDIncrease);

    // The sender now runs at the higher rate: its spacing grows to
    // 8 ms.  That is the consequence of our own raise, not congestion,
    // and must not turn into a delay back-off.
    bwe.on_feedback(transport_cc(t0 + std::chrono::milliseconds(200),
                                 steady_series(10, 8.0)));
    EXPECT_GE(bwe.estimate().target_bitrate_bps, raised)
        << "the AIMD probe was backed off by its own spacing change";
    EXPECT_EQ(bwe.estimate().reason, Estimate::Reason::AIMDIncrease);
}

TEST(GoogCcBweTest, AReorderedPacketKeepsTheArrivalSeriesDriving) {
    // The mean-of-positive-deltas statistic counted only the *positive*
    // deltas, so the reordered packets were not merely mis-valued —
    // they were not counted at all.  Four spacings is the smallest
    // series the estimator accepts, and one swapped pair left only
    // three positive deltas, so the sample failed the minimum and was
    // discarded: the reorder destroyed the observation window, not
    // just the observation.
    //
    // In the Goog-CC front-end a discarded sample is not silent: the
    // RTT gate takes over as the fallback.  Here the RTT is set high
    // enough that the fallback would call it overuse, so the test can
    // see which signal drove the decision:
    //
    //   - the arrival series drove it -> no back-off;
    //   - the RTT gate took over      -> a back-off to 85 %.
    GoogCcBwe bwe(delay_trend_config());
    const auto t0 = core::SteadyClock::now();

    // A steady 4 ms spacing establishes the baseline.  The RTT starts
    // low, so the RTT gate is quiet too.
    Feedback first = transport_cc(t0, steady_series(4, 4.0));
    first.rtt = core::Milliseconds{8};
    bwe.on_feedback(first);
    ASSERT_EQ(bwe.estimate().target_bitrate_bps, 1'000'000u);

    // The same 4 ms spacing with one pair swapped, and an RTT that
    // would trip the RTT gate (8 ms baseline -> 60 ms is overuse).
    Feedback second = transport_cc(t0 + std::chrono::milliseconds(50),
                                   steady_series(4, 4.0));
    second.arrival_deltas_ms[2] = -4.0;
    second.arrival_deltas_ms[3] = 8.0;
    second.rtt = core::Milliseconds{60};
    bwe.on_feedback(second);

    // The arrival series drove the sample, so the RTT gate did not:
    // no back-off.
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 1'000'000u);
    EXPECT_EQ(bwe.estimate().reason, Estimate::Reason::Initial);
}

TEST(GoogCcBweTest, APathChangeDoesNotLockTheEstimateAtTheFloor) {
    // The delay baseline was the smallest RTT of the *whole session* —
    // a monotonic minimum with no window.  When the path changed under
    // the stream (P2P -> TURN relay, say), the new path's RTT was
    // structurally larger than the old one's, so every subsequent
    // feedback read as overuse:
    //
    //     8 ms  ->  60 ms  (the path changed)
    //
    // Each feedback multiplied the estimate by the back-off factor
    // until it reached the floor, and then the decrease became a no-op
    // — but the feedback had already been consumed by the overuse
    // branch, so the growth branch was never reached again.  The
    // estimate was pinned at `min_bitrate_bps` for the rest of the
    // session, with no recovery path but `reset()`.
    //
    // The baseline now has a window: when it expires the path's floor
    // is re-established from the current RTT, and the estimator can
    // probe upwards again.
    Config cfg = delay_trend_config();
    cfg.min_bitrate_bps = 30'000;   // the production floor
    GoogCcBwe bwe(cfg);
    const auto t0 = core::SteadyClock::now();

    // A fast path: the baseline is 8 ms.
    Feedback fast = no_loss(t0, 100, core::Milliseconds{8});
    bwe.on_feedback(fast);
    EXPECT_EQ(bwe.estimate().target_bitrate_bps, 1'000'000u);

    // The path changes: the relay adds 52 ms.  Every feedback now
    // exceeds the stale baseline by far more than the gate's margins.
    // The feedback interval is 50 ms, so 40 rounds reach t0 + 2 s.
    for (int i = 1; i <= 40; ++i) {
        Feedback slow = no_loss(t0 + std::chrono::milliseconds(i * 50),
                                100, core::Milliseconds{60});
        bwe.on_feedback(slow);
    }

    // The estimate walked down towards the floor: every feedback read
    // as overuse, because the baseline still described the old path.
    EXPECT_LT(bwe.estimate().target_bitrate_bps, 1'000'000u);

    // The baseline window (10 s) expires, and the path's new floor is
    // re-established from the current RTT.  The estimator is no longer
    // comparing the relay's RTT against the direct path's RTT, so the
    // growth branch is reachable again.
    //
    // 10 s of feedback at 50 ms per round is 200 rounds; the loop runs
    // to 300 so that the window is comfortably past.
    for (int i = 41; i <= 300; ++i) {
        Feedback slow = no_loss(t0 + std::chrono::milliseconds(i * 50),
                                100, core::Milliseconds{60});
        bwe.on_feedback(slow);
    }

    // The estimate has left the floor and is probing upwards again.
    EXPECT_GT(bwe.estimate().target_bitrate_bps, 30'000u);
}

// ---------------------------------------------------------------------------
// The startup probe (Hystart-lite, C4)
// ---------------------------------------------------------------------------

namespace {
Config startup_config(double factor) {
    Config cfg;
    cfg.initial_bitrate_bps = 1'000'000;
    cfg.min_bitrate_bps = 30'000;
    cfg.max_bitrate_bps = 10'000'000;
    cfg.change_interval = core::Milliseconds{100};
    cfg.startup_probe_factor = factor;
    return cfg;
}
}  // namespace

TEST(GoogCcBweTest, TheStartupProbeDefaultsToOff) {
    // The field's default is 1.0: an estimator that never sets it must
    // behave exactly as before, so the startup branch is dead code.
    EXPECT_DOUBLE_EQ(Config{}.startup_probe_factor, 1.0);

    GoogCcBwe bwe(startup_config(1.0));
    const auto t0 = core::SteadyClock::now();
    for (int i = 0; i <= 10; ++i) {
        bwe.on_feedback(no_loss(t0 + std::chrono::milliseconds(i * 100),
                                100, core::Milliseconds{50}));
    }
    // The ordinary 5 %/s probe: one second of elapsed time is +5 %.
    EXPECT_LE(bwe.estimate().target_bitrate_bps, 1'060'000u);
}

TEST(GoogCcBweTest, TheStartupProbeGrowsFasterThanTheOrdinaryProbe) {
    GoogCcBwe slow(startup_config(1.0));
    GoogCcBwe fast(startup_config(1.25));
    const auto t0 = core::SteadyClock::now();
    for (int i = 0; i <= 20; ++i) {
        const auto t = t0 + std::chrono::milliseconds(i * 100);
        slow.on_feedback(no_loss(t, 100, core::Milliseconds{50}));
        fast.on_feedback(no_loss(t, 100, core::Milliseconds{50}));
    }
    EXPECT_GT(fast.estimate().target_bitrate_bps,
              slow.estimate().target_bitrate_bps);
    // 1.25 per second, compounded over two seconds, then EMA-smoothed:
    // comfortably above the ordinary probe's ~1.1 M.
    EXPECT_GT(fast.estimate().target_bitrate_bps, 1'300'000u);
}

TEST(GoogCcBweTest, ALossEndsTheStartupPhaseForGood) {
    GoogCcBwe bwe(startup_config(1.25));
    const auto t0 = core::SteadyClock::now();

    // A clean second of startup.
    for (int i = 0; i <= 10; ++i) {
        bwe.on_feedback(no_loss(t0 + std::chrono::milliseconds(i * 100),
                                100, core::Milliseconds{50}));
    }
    const std::uint32_t before_loss = bwe.estimate().target_bitrate_bps;

    // One lossy report ends the startup phase.
    bwe.on_feedback(with_loss(0.10, t0 + std::chrono::milliseconds(1100),
                              5, 100));
    const std::uint32_t after_loss = bwe.estimate().target_bitrate_bps;
    EXPECT_LT(after_loss, before_loss);

    // The link is clean again, but startup does not restart: the growth
    // is the ordinary probe, which is far slower than 1.25/s.
    for (int i = 12; i <= 22; ++i) {
        bwe.on_feedback(no_loss(t0 + std::chrono::milliseconds(i * 100),
                                100, core::Milliseconds{50}));
    }
    EXPECT_LT(bwe.estimate().target_bitrate_bps, after_loss * 1.10);
}

TEST(GoogCcBweTest, AHugeStartupProbeIsClampedNotUndefined) {
    // `startup_probe_factor` is a public double with no upper bound, and
    // the elapsed time between two reports is unbounded too: 1.25^40 is
    // about 7500x, which overflows the `uint32_t` the target is stored
    // in.  Converting an out-of-range double to an integer is undefined
    // behaviour, not saturation -- the result could wrap to a small
    // value and *shrink* the target, or anything else.  The clamp has to
    // happen in the double domain, before the conversion.
    GoogCcBwe bwe(startup_config(1000.0));
    const auto t0 = core::SteadyClock::now();
    // One report, then a long gap: elapsed_s is large, the factor huge.
    bwe.on_feedback(no_loss(t0, 100, core::Milliseconds{50}));
    bwe.on_feedback(no_loss(t0 + std::chrono::seconds(30), 100,
                            core::Milliseconds{50}));
    // Clamped to the ceiling, never wrapped around.
    EXPECT_LE(bwe.estimate().target_bitrate_bps,
              startup_config(1000.0).max_bitrate_bps);
    EXPECT_GE(bwe.estimate().target_bitrate_bps, 1'000'000u);
}

TEST(GoogCcBweTest, ANaNStartupProbeNeverWrapsTheTarget) {
    // A NaN factor is reachable through the same public double.  The
    // double-domain clamp folds it to 0, so the cast is defined and the
    // startup step contributes nothing: the target may still move via
    // the ordinary probe, but it must never shrink or wrap to a
    // garbage value (an out-of-range cast is UB, not saturation).
    GoogCcBwe bwe(startup_config(std::nan("")));
    const auto t0 = core::SteadyClock::now();
    bwe.on_feedback(no_loss(t0, 100, core::Milliseconds{50}));
    const std::uint32_t before = bwe.estimate().target_bitrate_bps;
    bwe.on_feedback(no_loss(t0 + std::chrono::milliseconds(500), 100,
                            core::Milliseconds{50}));
    EXPECT_GE(bwe.estimate().target_bitrate_bps, before);
    EXPECT_LE(bwe.estimate().target_bitrate_bps,
              startup_config(1.0).max_bitrate_bps);
}

// -----------------------------------------------------------------------------
// The delay-gradient (trendline) estimator and the overuse detector
// -----------------------------------------------------------------------------
//
// `p3-googcc-trendline`: the delay criterion is a least-squares slope over
// (arrival, smoothed delay) with a threshold that adapts to the target
// bitrate, and a state machine that requires Overuse to persist.  These
// tests drive the two internal pieces directly -- the front-end's bitrate
// output is covered by the `GoogCcBweTest` cases above.

TEST(TrendlineEstimatorTest, AFlatSeriesHasNoTrend) {
    // Arrival tracks send exactly: the delay never changes, so the slope is
    // zero and the detector must stay Normal.  (Acceptance criterion 1.)
    detail::TrendlineEstimator estimator;
    detail::OveruseDetector detector;
    detail::BandwidthUsage verdict = detail::BandwidthUsage::kNormal;
    double last_modified = 0.0;
    for (int i = 0; i < 60; ++i) {
        const double t = 10.0 * i;
        const detail::TrendlineEstimator::Sample s =
            estimator.update(detail::PacketTiming{t, t + 5.0});
        if (s.valid) {
            last_modified = s.modified_trend;
            verdict = detector.detect(s.modified_trend, t);
        }
    }
    EXPECT_NEAR(last_modified, 0.0, 1e-9);
    EXPECT_EQ(verdict, detail::BandwidthUsage::kNormal);
}

TEST(TrendlineEstimatorTest, AGrowingDelayIsOveruse) {
    // Arrivals fall behind sends: a queue is building.  The detector must
    // report Overuse within the first few full windows.  (Criterion 2.)
    detail::TrendlineEstimator estimator;
    detail::OveruseDetector detector;
    bool saw_overuse = false;
    double arrival = 5.0;
    double send = 0.0;
    for (int i = 0; i < 80 && !saw_overuse; ++i) {
        send += 10.0;
        // Each packet arrives 2 ms later than the one before, on top of
        // the base propagation delay.
        arrival += 10.0 + 2.0;
        const detail::TrendlineEstimator::Sample s =
            estimator.update(detail::PacketTiming{send, arrival});
        if (s.valid && detector.detect(s.modified_trend, arrival) ==
                           detail::BandwidthUsage::kOverusing) {
            saw_overuse = true;
        }
    }
    EXPECT_TRUE(saw_overuse);
}

TEST(TrendlineEstimatorTest, ADrainingQueueIsUnderuse) {
    // Arrivals catch up with sends: the queue is draining.  (Criterion 3.)
    detail::TrendlineEstimator estimator;
    detail::OveruseDetector detector;
    bool saw_underuse = false;
    double send = 0.0;
    double arrival = 1000.0;
    for (int i = 0; i < 80 && !saw_underuse; ++i) {
        send += 10.0;
        arrival += 10.0 - 1.0;
        const detail::TrendlineEstimator::Sample s =
            estimator.update(detail::PacketTiming{send, arrival});
        if (s.valid && detector.detect(s.modified_trend, arrival) ==
                           detail::BandwidthUsage::kUnderusing) {
            saw_underuse = true;
        }
    }
    EXPECT_TRUE(saw_underuse);
}

TEST(OveruseDetectorTest, TheThresholdGrowsWithTheNoiseItHasSeen) {
    // The same magnitude, judged after a quiet history and after a noisy
    // one: the noisy detector's threshold is the larger.  This is the
    // adaptive part -- it is what lets one estimator serve a 200 kbps
    // control stream and a 4 Mbps video stream.  (Criterion 4.)
    detail::OveruseDetector quiet;
    detail::OveruseDetector noisy;
    double t = 0.0;
    for (int i = 0; i < 400; ++i) {
        t += 10.0;
        quiet.detect(0.0, t);
    }
    for (int i = 0; i < 400; ++i) {
        t += 10.0;
        // Alternating +-0.4: a jittery link whose excursions sit just above
        // the base threshold -- big enough to raise the bar, small enough
        // that the adaptation's offset guard still treats them as evidence
        // about the link (a wild sample is evidence about the sample).
        noisy.detect((i % 2 == 0) ? -0.4 : 0.4, t);
    }
    EXPECT_GT(noisy.last_threshold(), quiet.last_threshold());
    // ...and the adaptation actually moved off its floor: a detector whose
    // threshold is pinned to the minimum would satisfy nothing here.
    EXPECT_GT(noisy.last_threshold(), detail::OveruseDetector::Config{}.min_threshold);
}

TEST(OveruseDetectorTest, ADefaultDetectorStartsWhereAConfigBuiltOneStarts) {
    // The starting threshold has exactly one source of truth
    // (`Config::initial_threshold`).  It used to live in two places: a
    // hard-coded 6.0 in the member initializer, which default
    // construction used, and `min_threshold` (0.5) in both the
    // config-taking constructor and `reset()`.  A default-constructed
    // detector therefore became twelve times more sensitive the first
    // time anything reset it.
    const auto cfg = detail::OveruseDetector::Config{};
    detail::OveruseDetector fresh;
    detail::OveruseDetector configured{cfg};

    EXPECT_EQ(fresh.last_threshold(), configured.last_threshold());
    EXPECT_NEAR(fresh.last_threshold(), cfg.initial_threshold, 1e-12);
    EXPECT_GT(cfg.initial_threshold, cfg.min_threshold)
        << "the start must be above the adaptation floor, or the detector "
           "would open a call sitting on its floor";
}

TEST(OveruseDetectorTest, ResetRestoresTheStartNotTheFloor) {
    detail::OveruseDetector detector;
    const auto cfg = detail::OveruseDetector::Config{};

    // Walk the threshold away from its start: excursions below it pull it
    // down toward their magnitude.
    double t = 0.0;
    for (int i = 0; i < 200; ++i) {
        t += 10.0;
        detector.detect((i % 2 == 0) ? -0.4 : 0.4, t);
    }
    ASSERT_LT(detector.last_threshold(), cfg.initial_threshold)
        << "the adaptation must have moved the threshold for this test to "
           "mean anything";

    detector.reset();
    EXPECT_NEAR(detector.last_threshold(), cfg.initial_threshold, 1e-12)
        << "reset is 'forget everything': the detector must come back at the "
           "sensitivity it was born with, not twelve times tighter";
}

TEST(OveruseDetectorTest, AConfiguredStartIsClampedIntoTheAdaptationRange) {
    detail::OveruseDetector::Config c;
    c.min_threshold = 1.0;
    c.max_threshold = 20.0;
    c.initial_threshold = 500.0;   // outside [min, max]
    detail::OveruseDetector too_high{c};
    EXPECT_EQ(too_high.last_threshold(), c.max_threshold);

    c.initial_threshold = 0.1;     // below the floor
    detail::OveruseDetector too_low{c};
    EXPECT_EQ(too_low.last_threshold(), c.min_threshold);
}

TEST(OveruseDetectorTest, AHighTargetTightensTheThreshold) {
    // Design 2 / criterion 4: the *same* learned history, at a higher target
    // bitrate, must judge more sensitively.  The physical reason: the same
    // millisecond of standing delay is a few kilobytes of queue at 200 kbps
    // and a few dozen at 4 Mbps, so the bar in milliseconds has to shrink as
    // the rate grows.
    detail::OveruseDetector low;
    detail::OveruseDetector high;
    low.set_target_bitrate(200'000.0);
    high.set_target_bitrate(4'000'000.0);

    // Identical input history: the learned part is the same, so any
    // difference below is the bitrate's.
    double t = 0.0;
    for (int i = 0; i < 200; ++i) {
        t += 10.0;
        low.detect((i % 2 == 0) ? -0.4 : 0.4, t);
        high.detect((i % 2 == 0) ? -0.4 : 0.4, t);
    }
    EXPECT_LT(high.last_threshold(), low.last_threshold())
        << "a higher target must be more sensitive, not less";

    // The scale is clamped: an absurd target cannot make the detector
    // trigger-happy without bound, nor deaf without bound.
    detail::OveruseDetector absurd;
    absurd.set_target_bitrate(1e12);
    absurd.detect(0.4, 10.0);
    const auto cfg = detail::OveruseDetector::Config{};
    EXPECT_GE(absurd.last_threshold(),
              cfg.min_threshold * cfg.min_threshold_scale);
    EXPECT_LE(absurd.last_threshold(),
              cfg.max_threshold * cfg.max_threshold_scale);

    // ...and a non-positive bitrate is ignored rather than dividing by zero.
    detail::OveruseDetector unchanged;
    unchanged.detect(0.4, 10.0);
    const double before = unchanged.last_threshold();
    unchanged.set_target_bitrate(0.0);
    EXPECT_EQ(unchanged.last_threshold(), before)
        << "0 bps is not a bitrate: the previous one must stay";
}

TEST(OveruseDetectorTest, ASingleSpikeIsNotOveruse) {
    // One sample above the threshold held for less than the persistence
    // window must not be reported as Overuse: a reordered pair is not a
    // queue.  (Criterion 5.)
    detail::OveruseDetector detector;
    double t = 0.0;
    for (int i = 0; i < 20; ++i) {
        t += 10.0;
        detector.detect(0.5, t);
    }
    // A single large spike, then back to normal.
    EXPECT_EQ(detector.detect(1000.0, t + 10.0),
              detail::BandwidthUsage::kNormal);
    EXPECT_NE(detector.detect(0.5, t + 20.0),
              detail::BandwidthUsage::kOverusing);
}

TEST(OveruseDetectorTest, APersistentOveruseIsReported) {
    // The same magnitude, held long enough, is reported.  (Criterion 6's
    // detector half.)
    detail::OveruseDetector detector;
    double t = 0.0;
    for (int i = 0; i < 20; ++i) {
        t += 10.0;
        detector.detect(0.5, t);
    }
    bool saw = false;
    for (int i = 0; i < 30 && !saw; ++i) {
        t += 10.0;
        saw = detector.detect(1000.0, t) == detail::BandwidthUsage::kOverusing;
    }
    EXPECT_TRUE(saw);
}

TEST(TrendlineEstimatorTest, AReorderDoesNotInflateTheTrend) {
    // transport-cc reports in sequence order: a swapped pair arrives with a
    // decreasing arrival time.  The regression sorts its window by arrival,
    // so a swap perturbs the estimate instead of corrupting it -- and it
    // must not read as overuse on an otherwise flat path.
    detail::TrendlineEstimator estimator;
    detail::OveruseDetector detector;
    double send = 0.0;
    double arrival = 0.0;
    bool overuse = false;
    for (int i = 0; i < 100; ++i) {
        send += 10.0;
        arrival += 10.0;
        // Every tenth packet is delivered 3 ms early (it overtook its
        // predecessor) and the next one pays it back.
        double this_arrival = arrival;
        if (i % 10 == 5) {
            this_arrival -= 3.0;
        } else if (i % 10 == 6) {
            this_arrival += 3.0;
        }
        const detail::TrendlineEstimator::Sample s =
            estimator.update(detail::PacketTiming{send, this_arrival});
        if (s.valid &&
            detector.detect(s.modified_trend, this_arrival) ==
                detail::BandwidthUsage::kOverusing) {
            overuse = true;
        }
    }
    EXPECT_FALSE(overuse);
}

TEST(TrendlineEstimatorTest, ResetForgetsTheHistory) {
    detail::TrendlineEstimator estimator;
    for (int i = 0; i < 40; ++i) {
        estimator.update(detail::PacketTiming{10.0 * i, 10.0 * i + 1.0});
    }
    estimator.reset();
    // The first packet after a reset only establishes the reference.
    const detail::TrendlineEstimator::Sample s =
        estimator.update(detail::PacketTiming{0.0, 1.0});
    EXPECT_FALSE(s.valid);
    EXPECT_EQ(s.samples, 0u);
}

TEST(GoogCcBweTest, TheLegacyTrendRemainsSelectable) {
    // Design 5: the old spacing criterion is kept, not deleted, so an A/B or
    // a regression bisect can select it.  The default must stay the
    // trendline -- the two are distinguishable by their config flag, which
    // is what this pins.
    plugins::BweConfig cfg;
    EXPECT_FALSE(cfg.legacy_arrival_trend)
        << "the trendline must be the default; the legacy trend is opt-in";

    GoogCcBwe trendline_impl{cfg};
    cfg.legacy_arrival_trend = true;
    GoogCcBwe legacy_impl{cfg};

    EXPECT_FALSE(trendline_impl.config().legacy_arrival_trend);
    EXPECT_TRUE(legacy_impl.config().legacy_arrival_trend);
}

// -----------------------------------------------------------------------------

// -----------------------------------------------------------------------------
// BweConfig invariants (2026-12-28 review, A3).
//
// `BweConfig` is a plain aggregate, and `update_config()` clamps the
// running estimate with `std::clamp(v, min, max)`.  `std::clamp`
// requires `min <= max`; with the other order the result is unspecified,
// and a NaN passes every `>` test so it never gets noticed at all.  These
// cases pin the sanitising that runs before any clamp, and they are
// written against `sanitise()` directly as well as through the two
// implementations, because both entry points are public.
// -----------------------------------------------------------------------------

TEST(BweConfigSanitiseTest, TheDefaultsAreAFixedPoint) {
    // Sanitising must never change a config that was already sane --
    // otherwise every host that passes `BweConfig{}` silently gets a
    // different algorithm.
    const plugins::BweConfig sane{};
    const plugins::BweConfig out = plugins::sanitise(sane);
    EXPECT_EQ(out.min_bitrate_bps, sane.min_bitrate_bps);
    EXPECT_EQ(out.max_bitrate_bps, sane.max_bitrate_bps);
    EXPECT_EQ(out.initial_bitrate_bps, sane.initial_bitrate_bps);
    EXPECT_EQ(out.increase_bps, sane.increase_bps);
    EXPECT_DOUBLE_EQ(out.decrease_factor, sane.decrease_factor);
    EXPECT_DOUBLE_EQ(out.smoothing_alpha, sane.smoothing_alpha);
    EXPECT_DOUBLE_EQ(out.startup_probe_factor, sane.startup_probe_factor);
    EXPECT_EQ(out.change_interval.count(), sane.change_interval.count());
}

TEST(BweConfigSanitiseTest, AnUnsetFloorIsSettledBeforeTheInitialIsClamped) {
    // `min_bitrate_bps == 0` means "unset" and becomes the 30 kbps
    // default.  That default has to be in place *before* `initial` is
    // clamped: when the floor was raised afterwards, an initial below it
    // survived, so the config left `sanitise()` claiming to be inside a
    // range it was outside of.  The estimators take `initial` as the
    // starting estimate, so the lie was visible as a sub-floor (or zero)
    // bitrate until the first feedback arrived.
    const std::uint32_t initials[] = {0, 100, 1'000, 29'999, 30'000};
    for (const std::uint32_t initial : initials) {
        plugins::BweConfig cfg;
        cfg.min_bitrate_bps = 0;
        cfg.initial_bitrate_bps = initial;
        const plugins::BweConfig out = plugins::sanitise(cfg);
        EXPECT_EQ(out.min_bitrate_bps, 30'000U) << "initial=" << initial;
        EXPECT_GE(out.initial_bitrate_bps, out.min_bitrate_bps)
            << "initial=" << initial;
        EXPECT_LE(out.initial_bitrate_bps, out.max_bitrate_bps)
            << "initial=" << initial;
    }

    // The floor default must not be raised back over a cap the caller
    // lowered below it -- that would trade one violated invariant for
    // another.
    plugins::BweConfig low_cap;
    low_cap.min_bitrate_bps = 0;
    low_cap.max_bitrate_bps = 10'000;
    low_cap.initial_bitrate_bps = 5'000;
    const plugins::BweConfig low_out = plugins::sanitise(low_cap);
    EXPECT_LE(low_out.min_bitrate_bps, low_out.max_bitrate_bps);
    EXPECT_EQ(low_out.min_bitrate_bps, 0U);
    EXPECT_GE(low_out.initial_bitrate_bps, low_out.min_bitrate_bps);
    EXPECT_LE(low_out.initial_bitrate_bps, low_out.max_bitrate_bps);
}

TEST(BweConfigSanitiseTest, AnUnsetFloorStartsTheEstimatorsAtOrAboveTheFloor) {
    // The end-to-end shape: whatever `sanitise()` promises must be what
    // `estimate()` reports before the first feedback.
    plugins::BweConfig cfg;
    cfg.min_bitrate_bps = 0;
    cfg.initial_bitrate_bps = 0;

    Bwe aimd{cfg};
    EXPECT_GE(aimd.estimate().target_bitrate_bps, 30'000U);

    GoogCcBwe goog_cc{cfg};
    EXPECT_GE(goog_cc.estimate().target_bitrate_bps, 30'000U);
}

TEST(BweConfigSanitiseTest, AFloorAboveTheCapIsLoweredToTheCap) {
    // The maximum is documented as a hard cap the estimate never
    // exceeds; it outranks the floor, which only protects small frames.
    plugins::BweConfig cfg;
    cfg.min_bitrate_bps = 5'000'000;
    cfg.max_bitrate_bps = 500'000;
    cfg.initial_bitrate_bps = 1'000'000;
    const plugins::BweConfig out = plugins::sanitise(cfg);
    EXPECT_LE(out.min_bitrate_bps, out.max_bitrate_bps);
    EXPECT_EQ(out.min_bitrate_bps, out.max_bitrate_bps);
    EXPECT_GE(out.initial_bitrate_bps, out.min_bitrate_bps);
    EXPECT_LE(out.initial_bitrate_bps, out.max_bitrate_bps);
}

TEST(BweConfigSanitiseTest, AZeroCapMeansUnsetAndFallsBackToTheDefault) {
    plugins::BweConfig cfg;
    cfg.max_bitrate_bps = 0;
    const plugins::BweConfig out = plugins::sanitise(cfg);
    EXPECT_GT(out.max_bitrate_bps, 0u);
    EXPECT_LE(out.min_bitrate_bps, out.max_bitrate_bps);
}

TEST(BweConfigSanitiseTest, ANaNAlphaBecomesTheDefault) {
    // Every comparison against a NaN is false, so a naive `if (alpha < 0
    // || alpha > 1)` lets it through and the EMA turns the estimate into
    // a NaN permanently.
    plugins::BweConfig cfg;
    cfg.smoothing_alpha = std::nan("");
    cfg.decrease_factor = std::nan("");
    const plugins::BweConfig out = plugins::sanitise(cfg);
    EXPECT_DOUBLE_EQ(out.smoothing_alpha, 0.1);
    EXPECT_DOUBLE_EQ(out.decrease_factor, 0.5);
}

TEST(BweConfigSanitiseTest, TheMultipliersStayInTheirRanges) {
    plugins::BweConfig cfg;
    cfg.decrease_factor = 1.5;      // > 1 would *increase* on loss
    cfg.smoothing_alpha = 1.5;      // out of range: would freeze the EMA"
    cfg.startup_probe_factor = 0.5; // < 1 would shrink on a clean report
    const plugins::BweConfig out = plugins::sanitise(cfg);
    EXPECT_GT(out.decrease_factor, 0.0);
    EXPECT_LE(out.decrease_factor, 1.0);
    EXPECT_GE(out.smoothing_alpha, 0.0);
    EXPECT_LE(out.smoothing_alpha, 1.0);
    EXPECT_GE(out.startup_probe_factor, 1.0);
}

TEST(BweConfigSanitiseTest, AReversedPairDoesNotReachStdClampInTheAimdBwe) {
    // The end-to-end shape of the bug: construct with the reversed pair,
    // then immediately hand it to `update_config`, which clamps.  Before
    // the fix this was `std::clamp(v, 5 M, 0.5 M)` -- an unsatisfied
    // precondition -- and the estimate could land anywhere.
    plugins::BweConfig cfg;
    cfg.min_bitrate_bps = 5'000'000;
    cfg.max_bitrate_bps = 500'000;
    cfg.initial_bitrate_bps = 1'000'000;

    Bwe bwe{cfg};
    const auto first = bwe.estimate();
    EXPECT_LE(first.target_bitrate_bps, cfg.max_bitrate_bps);
    EXPECT_GE(first.target_bitrate_bps, cfg.max_bitrate_bps == 0
                                            ? 0u : 500'000u);

    Bwe other{plugins::BweConfig{}};
    other.update_config(cfg);
    const auto second = other.estimate();
    EXPECT_LE(second.target_bitrate_bps, 500'000u);
    EXPECT_GE(second.target_bitrate_bps, 500'000u);
}

TEST(BweConfigSanitiseTest, AReversedPairDoesNotReachStdClampInGoogCc) {
    plugins::BweConfig cfg;
    cfg.min_bitrate_bps = 5'000'000;
    cfg.max_bitrate_bps = 500'000;
    cfg.initial_bitrate_bps = 1'000'000;

    GoogCcBwe bwe{cfg};
    const auto first = bwe.estimate();
    EXPECT_LE(first.target_bitrate_bps, 500'000u);
    EXPECT_GE(first.target_bitrate_bps, 500'000u);

    GoogCcBwe other{plugins::BweConfig{}};
    other.update_config(cfg);
    EXPECT_EQ(other.config().min_bitrate_bps,
              other.config().max_bitrate_bps);
}
