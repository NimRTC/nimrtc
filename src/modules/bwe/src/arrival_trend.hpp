/**
 * @file src/modules/bwe/src/arrival_trend.hpp
 * @brief Internal helper — the transport-cc delay trend (ADR-018 Decision 4).
 *
 * ## Why this file exists
 *
 * ADR-018 §"Decision 4 — What the transport-cc path actually measures"
 * says the transport-cc path derives three things from the arrival-time
 * series: the **receive rate**, the **delay trend**, and the **loss**.
 *
 * The first and the third are derived by the collector
 * (`src/modules/net_feedback/`, which owns the wire format and the
 * aggregation).  The delay trend is a property of the *estimator's
 * algorithm* — it is the congestion signal, not a measurement — so it is
 * derived here, inside the module that owns the algorithm.  This header is
 * module-internal: it is not installed, not part of the public API, and
 * carries no stability marker.
 *
 * ## What the trend is
 *
 * The **inter-arrival spacing** of the received media packets.  On an
 * uncongested path the spacing is the send spacing.  When a queue builds
 * up in front of a bottleneck the packets leave it later, and the spacing
 * grows.  The trend therefore compares the current spacing against the
 * smallest spacing seen recently: a *rise* is the congestion signal that
 * loss-based feedback cannot produce — it arrives before the packets start
 * being dropped (ADR-018 §"The two signals are not interchangeable").
 *
 * ## The caveats, stated plainly
 *
 * * The spacing grows for two reasons: queue buildup (congestion) and a
 *   slower send rate (the sender throttled itself).  The arrival series
 *   alone cannot tell them apart.  The estimator therefore **invalidates
 *   the baseline whenever it moves its own target bitrate**: the send
 *   spacing follows the target, so the old baseline describes a different
 *   operating point, and comparing against it would turn the estimator's
 *   own action into a congestion signal (a decrease spiral).  A rate
 *   change driven by anything else — the future rate controller, the
 *   pacer — is invisible to the estimator; the send-side accounting of
 *   v1.2.0 M3/M5 is what will close that gap.
 * * The **first** delta of a transport-cc feedback straddles the gap
 *   between two feedback packets (it is measured from the previous
 *   feedback's reference time), so it is not a packet spacing and is
 *   excluded.
 * * A **non-positive** delta means the packet arrived *before* its
 *   predecessor (reordering).  The series is therefore measured as the
 *   **cumulative arrival offset** — the sum of all the deltas, negatives
 *   included, divided by their number — and not as the mean of the
 *   positive deltas.  A reordered pair's negative delta and its
 *   compensating positive delta cancel inside the sum, whereas the mean
 *   would discard the negative one and keep the positive one, and would
 *   additionally *lose the reordered packet from the count*, so a
 *   short series could fall below the sample minimum altogether.  This
 *   is exactly why transport-cc survives reordering where a
 *   fraction-lost counter does not.
 */

#pragma once

#include <algorithm>
#include <cstddef>
#include <vector>

namespace nimrtc::bwe::detail {

/// The transport-cc delay trend.
///
/// Not thread-safe; the estimator owns one and drives it from the engine
/// thread.
class ArrivalTrend {
public:
    /// The outcome of one arrival-series analysis.
    struct Sample {
        /// The series carried enough packets to form a spacing.
        bool valid = false;
        /// The spacing grew beyond the threshold: the queue is building.
        bool overuse = false;
        /// The mean inter-arrival spacing of this sample, in milliseconds.
        double spacing_ms = 0.0;
        /// The baseline the spacing was compared against, in milliseconds.
        double baseline_ms = 0.0;
    };

    /// Analyse one transport-cc arrival series.
    ///
    /// @param arrival_deltas_ms  `BweFeedback::arrival_deltas_ms`: the
    ///                           per-packet arrival deltas, in
    ///                           milliseconds.
    Sample update(const std::vector<double>& arrival_deltas_ms) {
        // The spacing samples are the deltas *between* two received
        // packets.  The first delta straddles the gap between two
        // feedback packets, so it is skipped.
        //
        // The statistic is the **mean cumulative offset**: the arrival
        // time of each packet relative to the first one, averaged.
        //
        //     spacing = (sum of all deltas) / (number of deltas)
        //
        // It is used instead of the mean of the *positive* deltas because
        // the mean of the positives is not robust against reordering.  A
        // packet that overtakes its predecessor contributes a *negative*
        // delta, and the negative and the compensating positive delta
        // that follows it cancel inside the sum — but the mean of the
        // positives throws the negative one away and keeps the positive
        // one, so a reordered pair *raises* the measured spacing:
        //
        //     steady 4 ms spacing:  +4 +4 +4 +4 +4 +4 +4 +4 +4 +4
        //     one pair swapped:     +4 +4 +4 +4 -4 +8 +4 +4 +4 +4
        //
        // The mean of the positives turns the second series into 4.444 ms
        // — an 11 % inflation, in the direction that trips the 1.25
        // overuse gate.  Two swapped pairs in a six-spacing series
        // measure 6.0 ms against a 4.0 ms baseline — a ratio of 1.5 —
        // and halve the estimate.
        //
        // The mean of the positives also *loses the reordered packets
        // from the count*, which is a second failure: four spacings is
        // the smallest series the estimator accepts, and one swapped
        // pair leaves only three positive deltas, so the sample fails
        // the minimum and is discarded outright — the reorder destroys
        // the observation window, not just the observation.
        //
        // The cumulative statistic is bounded by the *actual* elapsed
        // time and cannot be inflated by a swap: it reads 3.333 ms for
        // the six-spacing series above, and counts the reordered
        // packets like any other.  The error is in the safe direction —
        // an under-reported spacing can never trigger a spurious
        // back-off.
        double total = 0.0;
        std::size_t count = 0;
        for (std::size_t i = 1; i < arrival_deltas_ms.size(); ++i) {
            const double delta = arrival_deltas_ms[i];
            total += delta;
            ++count;
        }

        Sample sample;
        if (count < kMinSpacingSamples) {
            // Too few packets: ADR-018 Decision 4 forbids driving the
            // estimate from a single transport-cc sample.
            return sample;
        }

        sample.valid = true;
        sample.spacing_ms = total / static_cast<double>(count);
        // A series whose elapsed time is not positive describes no
        // spacing at all (the packets arrived inside each other); treat
        // it as unusable rather than as a negative spacing.
        if (sample.spacing_ms <= 0.0) {
            sample.valid = false;
            return sample;
        }

        if (window_.empty()) {
            // The first series establishes the baseline; there is nothing
            // to compare it against yet.
            window_.push_back(sample.spacing_ms);
            sample.baseline_ms = sample.spacing_ms;
            return sample;
        }

        double baseline = window_.front();
        for (const double spacing : window_) {
            baseline = (std::min)(baseline, spacing);
        }
        sample.baseline_ms = baseline;

        const double growth = sample.spacing_ms - baseline;
        sample.overuse = (growth > 0.0) &&
                         (sample.spacing_ms > baseline * kOveruseRatio) &&
                         (growth >= kOveruseAbsoluteMs);

        window_.push_back(sample.spacing_ms);
        if (window_.size() > kBaselineWindow) {
            window_.erase(window_.begin());
        }
        return sample;
    }

    /// Drop the baseline.
    ///
    /// The caller calls this whenever the send rate changed *by
    /// construction* — that is, whenever the estimator moved its own
    /// target bitrate — and whenever the arrival series stopped being
    /// continuous (the policy fell back to the loss/RTT path).  The
    /// baseline describes one operating point; after a rate change it
    /// describes another.
    void invalidate() noexcept { window_.clear(); }

    /// Forget everything (session restart).
    void reset() noexcept { window_.clear(); }

private:
    /// How many recent samples the baseline is drawn from.
    static constexpr std::size_t kBaselineWindow = 8;
    /// How many spacings a series must carry to be usable.
    static constexpr std::size_t kMinSpacingSamples = 4;
    /// How much the spacing must grow, relative to the baseline, to count
    /// as overuse.
    static constexpr double kOveruseRatio = 1.25;
    /// The absolute floor of that growth, in milliseconds.  The arrival
    /// timestamps are quantized to 250 us, so a smaller growth is noise.
    static constexpr double kOveruseAbsoluteMs = 0.5;

    /// The recent sample means, oldest first.
    std::vector<double> window_;
};

}  // namespace nimrtc::bwe::detail
