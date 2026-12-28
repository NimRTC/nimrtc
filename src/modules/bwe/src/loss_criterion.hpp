/**
 * @file src/modules/bwe/src/loss_criterion.hpp
 * @brief Internal helper — the resolution-aware loss criterion.
 *
 * ## Why this file exists
 *
 * A "loss event" is the thing both front-ends react to: RFC 5348 §5.2's
 * event (TFRC's "one halving per loss event"), which the AIMD and the
 * Goog-CC estimators each implement.  Two implementations of one rule
 * is one defect waiting to happen — the two front-ends already disagreed
 * once about the REMB guard, and a front-end is a *choice* the host
 * makes: switching between them must not change what the estimator
 * believes about the link.
 *
 * So the rule lives here, once, and both front-ends call it.
 *
 * ## The rule, and why a plain ratio is not enough
 *
 * The obvious criterion is "the loss ratio crosses 2 %".  That was the
 * implementation, and it has a defect the review named exactly:
 *
 * > the loss threshold is lower than its own resolution
 *
 * A ratio over N packets resolves to 1/N.  A threshold of 2 % is finer
 * than the finest distinction such a measurement can make, so the
 * criterion is decided by **one packet** — and the same reading then
 * covers every case that one packet can produce:
 *
 *     one packet out of twenty   ->  5 %  (2.5x the threshold)
 *     one packet out of fifty    ->  2 %  (exactly the threshold)
 *     twenty out of a hundred    -> 20 %  (ten times the threshold)
 *
 * All three cross the same threshold, and the criterion treats them
 * identically: one multiplicative decrease, which costs the session
 * bandwidth for the whole congestion episode.  One jittered packet —
 * the kind a reordering or a single queue overflow produces — is
 * enough to spend twenty seconds of a video session on blur.
 *
 * The remedy is not a different percentage.  A percentage is a
 * *resolution-free* statement: no value of it can distinguish "one
 * packet was jittered" from "a fifth of the window was dropped", and
 * raising or lowering it only moves which of the two cases crosses
 * first.  The remedy is to judge the **count**, because the count is
 * the thing that carries the information the ratio has thrown away.
 *
 * So the criterion is two conditions:
 *
 *   1. the ratio is at or above the threshold, **and**
 *   2. the measurement's lost-packet count is **more than one**.
 *
 * Condition 2 is what restores the resolution.  One lost packet in a
 * window is the measurement's finest distinction — it is noise by
 * construction, and it is not congestion.  Two or more lost packets is
 * a *run*, and a run is congestion.  The threshold itself is unchanged:
 * 2 % of a fifty-packet window is one packet, and that one packet is
 * now refused by condition 2 rather than accepted by condition 1.
 *
 * ## Why the count is only used when it is known
 *
 * The count is only available when the measurement described a window:
 * the transport-cc path reports the window's counts, and a caller that
 * does not (a custom `INetFeedback`, an older engine, a unit test that
 * constructs `BweFeedback` by hand) does not.  For those callers the
 * criterion falls back to the ratio alone, which is the behaviour they
 * have always had.  A criterion that silently changed the answer for
 * every existing caller would be a breaking change disguised as a fix.
 *
 * The **fallback is per measurement, not per estimator**: the same
 * estimator judges a windowed sample by both conditions and a
 * per-feedback sample by the ratio alone.  Both front-ends do the same,
 * which is the point of this file.
 *
 * ## The measurement the count describes
 *
 * The count and the ratio must describe the **same** population, or
 * the criterion is comparing two different measurements.  The
 * transport-cc path's window is de-duplicated (an overlapping feedback
 * window's packets are counted once), so the window's count is the
 * count of *distinct* packets in the window, and the ratio is over the
 * same population.  The ratio is smoothed and the count is not — the
 * smoothing is what RFC 8698 §5.1.2 prescribes for the ratio, and the
 * count is the raw observation behind it.  The two are used as
 * complementary conditions (a smoothed ratio that is over the threshold
 * means the *recent* window was lossy; the raw count says how much),
 * not as two views of one number.
 *
 * @see docs/adr/ADR-018-bandwidth-signal-policy.md
 */

#pragma once

#include <cstdint>

#include <nimrtc/plugins/bwe.hpp>

namespace nimrtc::bwe::detail {

/// The loss-event criterion, shared by both front-ends.
///
/// Not thread-safe; each estimator owns one and drives it from the
/// engine thread.
class LossCriterion {
public:
    /// The verdict on one feedback.
    struct Verdict {
        /// The ratio the judgement was made on.
        double rate = 0.0;

        /// True when this feedback describes a congestion event.
        bool lossy = false;

        /// True when this feedback *starts* a congestion event (the
        /// rising edge: clean before, lossy now).
        bool rising_edge = false;

        /// True when this feedback *ends* a congestion event (the
        /// falling edge: lossy before, clean now).
        bool falling_edge = false;

        /// True when the measurement's lost-packet count was available.
        bool count_known = false;

        /// The lost packets in the measurement window.  Zero when
        /// `count_known` is false.
        std::uint32_t packets_lost = 0;

        /// The packets accounted in the measurement window — the N the
        /// ratio's resolution is measured against.  Zero when
        /// `count_known` is false.
        std::uint32_t packets_total = 0;

        /// The ratio the **previous** verdict was made on.
        ///
        /// The current ratio is `rate`, so this is what a telemetry
        /// line needs to say "the rate went from here to there".
        double previous_rate = 0.0;
    };

    /// Judge one feedback and remember the verdict.
    ///
    /// This is the whole criterion: the edge trigger's memory lives
    /// here, so a front-end cannot judge a rising edge and then read
    /// its "was clean" state from somewhere else.
    Verdict judge(const plugins::BweFeedback& feedback) noexcept {
        Verdict v;

        // The ratio the judgement belongs on is the **windowed** one
        // (RFC 8698 §5.1.2: measured over an observation window and
        // exponentially smoothed) when the feedback carries it; the
        // per-feedback ratio is the raw observation and is used only
        // when no windowed ratio is available.
        v.rate = feedback.has_windowed_loss_rate ? feedback.windowed_loss_rate
                                                 : feedback.loss_rate;

        // The count is known when the measurement described a window
        // that held packets.  A window with no packets in it is not a
        // measurement at all, so its total of zero means "no count",
        // not "no loss".
        v.count_known = feedback.has_windowed_loss_rate &&
                        feedback.windowed_packets_total > 0;
        v.packets_lost = v.count_known ? feedback.windowed_packets_lost : 0u;
        v.packets_total = v.count_known ? feedback.windowed_packets_total : 0u;

        // Condition 1: the ratio is over the threshold.
        v.lossy = v.rate >= kLossEventThreshold;

        // Condition 2: the loss is more than a single packet.
        //
        // This is the condition that restores the resolution.  Without
        // it, one lost packet in the window is the *whole* signal the
        // measurement can carry, and the threshold decides on it — the
        // defect the review named.  With it, a single lost packet is
        // refused (it is the measurement's finest distinction, i.e.
        // noise by construction) and only a run of losses is congestion.
        if (v.lossy && v.count_known && v.packets_lost < kMinLossPackets) {
            // Single-packet veto must have a time dimension: a link
            // losing 1 packet in every window (steady 2%) is real
            // congestion, not jitter. Accumulate consecutive
            // over-threshold single-loss windows; once the run reaches
            // kMinLossPackets windows (i.e. >=2 lost packets sustained)
            // declare lossy. A clean window resets the run.
            //
            // The counter **saturates** at the threshold instead of
            // wrapping back to zero.  Wrapping made a steady 1-in-N loss
            // link alternate lossy/clean: the window that declared
            // congestion also opened a fresh run at zero, so the next
            // window was vetoed again, the window after it declared
            // congestion again, and so on.  Every one of those is a
            // rising edge, and every rising edge is one multiplicative
            // decrease -- a link losing exactly one packet per window
            // (2 % at N = 50) was halved every second window all the way
            // to the floor, which is precisely the geometric collapse the
            // single-packet veto exists to prevent.
            ++consecutive_single_loss_windows_;
            if (consecutive_single_loss_windows_ < kMinLossPackets) {
                v.lossy = false;
            } else {
                consecutive_single_loss_windows_ = kMinLossPackets;
            }
        } else {
            consecutive_single_loss_windows_ = 0;
        }

        // The edges.
        v.previous_rate = last_rate_;
        v.rising_edge = !last_lossy_ && v.lossy;
        v.falling_edge = !v.lossy && last_lossy_;

        last_lossy_ = v.lossy;
        last_rate_ = v.rate;

        return v;
    }

    /// The ratio the last verdict was made on.  For the telemetry only.
    double last_rate() const noexcept { return last_rate_; }

    /// Forget everything (session restart).
    void reset() noexcept {
        last_lossy_ = false;
        last_rate_ = 0.0;
        consecutive_single_loss_windows_ = 0;
    }

    /// The loss ratio above which a loss event is declared.
    ///
    /// This threshold is **this repository's own tuning**, not a value
    /// any specification prescribes.  RFC 8698 §5.1.2 measures the loss
    /// ratio but does not threshold it; NADA (which RFC 8698 is) folds
    /// the loss into a delay-equivalent with DLOSS and compares *that*
    /// against a reference ratio (PLRREF = 0.01), which is a different
    /// mechanism, not a threshold on the loss ratio.
    ///
    /// Why 2 %: it is the finest granularity the *windowed* ratio can
    /// decide at.  The observation window holds at least 50 packets
    /// before the ratio is reported, and one packet out of fifty is
    /// exactly 2 % — which is precisely why one packet must not be
    /// allowed to decide on its own (see `kMinLossPackets`).
    static constexpr double kLossEventThreshold = 0.02;

    /// The number of lost packets that makes a loss a congestion event.
    ///
    /// Two, not one: a single lost packet is the finest distinction the
    /// measurement can make, so it carries no information about the
    /// link beyond "something was dropped once".  A *run* of losses is
    /// congestion, and the run starts at two.
    static constexpr std::uint32_t kMinLossPackets = 2;

private:
    /// Whether the previous verdict was lossy — the edge trigger's
    /// memory.
    bool last_lossy_ = false;

    /// The ratio the previous verdict was made on.
    double last_rate_ = 0.0;

    /// Consecutive windows vetoed only by the single-packet rule.
    std::uint32_t consecutive_single_loss_windows_ = 0;
};

}  // namespace nimrtc::bwe::detail
