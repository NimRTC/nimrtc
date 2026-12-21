/**
 * @file src/modules/bwe/src/trendline_estimator.hpp
 * @brief Internal helper — the delay-gradient (trendline) estimator.
 *
 * ## What it measures
 *
 * The one-way delay of packet i is
 *
 *     d_i = arrival_i - send_i
 *
 * and the congestion signal is its *slope*, not its value: a queue in
 * front of a bottleneck makes d grow over time, and the growth rate is
 * proportional to how fast the queue is building.  Taking the slope
 * instead of the level is what makes the signal immune to the constant
 * offset between the two clocks (which is unknown and large) and to a
 * path whose propagation delay simply changed.
 *
 * The slope is estimated by least squares over a sliding window of
 * (arrival, smoothed delay) pairs, which is the "trendline" of the
 * Google congestion control family.  The accumulated delay is
 * exponentially smoothed first, because the per-packet deltas are
 * quantized (transport-cc arrival timestamps are in 250 us units) and a
 * raw regression over them is dominated by that quantization noise.
 *
 * ## Why the arrival time is the regression's abscissa
 *
 * The window is a slice of *time*, so the x-axis must be a clock that
 * advances with the packets.  The arrival clock is the only one the
 * receiver side of this module can see; using the send clock instead
 * would make the slope depend on the sender's pacing, which the
 * estimator is trying to judge rather than assume.
 *
 * ## Reordering
 *
 * transport-cc reports statuses in sequence order, so a reordered
 * packet appears with an arrival time *earlier* than its predecessor's
 * and the window stops being monotonic in x.  The regression sorts its
 * window by arrival time before fitting (the window is small, and the
 * fit runs once per feedback rather than once per packet), so a swap
 * perturbs the estimate instead of corrupting it.
 *
 * This header is module-internal: it is not installed, not part of the
 * public API, and carries no stability marker.
 */

#pragma once

#include <algorithm>
#include <cstddef>
#include <deque>
#include <vector>

namespace nimrtc::bwe::detail {

/// One packet's timing, as the estimator sees it.
struct PacketTiming {
    /// The packet's send time, in milliseconds, on the sender's clock.
    double send_ms = 0.0;
    /// The packet's arrival time, in milliseconds, on the receiver's clock.
    double arrival_ms = 0.0;
};

/// The delay-gradient estimator (the "trendline" of the Goog-CC family).
///
/// Not thread-safe; the estimator owns one and drives it from the engine
/// thread.
class TrendlineEstimator {
public:
    /// Tuning.  The defaults are the ones the algorithm is documented
    /// with; a host changes them only to A/B a variant.
    struct Config {
        /// How many (arrival, smoothed delay) pairs the regression uses at
        /// most.
        std::size_t window_size = 20;
        /// The smallest window the regression will fit.  A slope over fewer
        /// points than this is not distinguishable from the quantization
        /// noise of the arrival timestamps, so the sample is reported as
        /// invalid and the caller falls back to its RTT gate.  Fitting as
        /// soon as this is reached (rather than waiting for the full
        /// window) is what keeps the estimator responsive when feedback
        /// arrives in small batches.  Three pairs is the smallest window
        /// that has any slack at all (two pairs fit a line exactly, so the
        /// residual says nothing about whether the line is meaningful).
        std::size_t min_samples = 3;
        /// The EWMA coefficient of the delay smoothing.  Higher weighs
        /// history more; 0.9 is the published value.
        double smoothing_coef = 0.9;
        /// The scale counter is capped here.  The scale exists to make the
        /// trend comparable across window sizes; unbounded it would grow
        /// with the session length and make every long call look congested.
        std::size_t max_counter = 60;
    };

    /// The outcome of one packet's update.
    struct Sample {
        /// The window was full enough to fit a line.
        bool valid = false;
        /// The fitted slope: ms of delay growth per ms of arrival time.
        double trend = 0.0;
        /// `trend` scaled by the (capped) size of the fitted window.
        /// This is the quantity the overuse detector compares against
        /// its threshold.
        double modified_trend = 0.0;
        /// How many pairs the fit used (0 before the window fills).
        std::size_t samples = 0;
    };

    TrendlineEstimator() = default;
    explicit TrendlineEstimator(Config config) : config_(config) {}

    /// Feed one packet.
    ///
    /// The first packet only establishes the reference; it produces an
    /// invalid sample because no delta exists yet.
    Sample update(const PacketTiming& timing) {
        Sample sample;
        if (!has_last_) {
            has_last_ = true;
            last_send_ms_ = timing.send_ms;
            last_arrival_ms_ = timing.arrival_ms;
            return sample;
        }

        // The delay delta of this packet: how much later it arrived than
        // the send spacing alone would explain.
        //
        //   recv_delta - send_delta = (arrival_i - arrival_{i-1})
        //                           - (send_i - send_{i-1})
        const double recv_delta_ms = timing.arrival_ms - last_arrival_ms_;
        const double send_delta_ms = timing.send_ms - last_send_ms_;
        last_send_ms_ = timing.send_ms;
        last_arrival_ms_ = timing.arrival_ms;

        accumulated_delay_ms_ += recv_delta_ms - send_delta_ms;

        // The EWMA of the accumulated delay.  The accumulated delay is a
        // random walk around zero on an uncongested path; smoothing it
        // turns the walk into something a slope can be fitted to.
        smoothed_delay_ms_ =
            config_.smoothing_coef * smoothed_delay_ms_ +
            (1.0 - config_.smoothing_coef) * accumulated_delay_ms_;

        history_.push_back(Entry{timing.arrival_ms, smoothed_delay_ms_});
        while (history_.size() > config_.window_size) {
            history_.pop_front();
        }
        // The window must carry at least `min_samples` pairs: a slope over a
        // handful of points is not distinguishable from the quantization
        // noise, and ADR-018 Decision 4 forbids driving the estimate from a
        // single sample.
        if (history_.size() < config_.min_samples) {
            return sample;
        }

        sample.valid = true;
        sample.trend = fit_slope();
        sample.samples = history_.size();
        const double counter = static_cast<double>(
            (std::min)(history_.size(), config_.max_counter));
        sample.modified_trend = sample.trend * counter;
        return sample;
    }

    /// Feed one inter-arrival spacing, when the sender's send times are not
    /// available.
    ///
    /// `BweFeedback` carries the arrival deltas but not the send times (the
    /// send-side accounting is not landed yet), so the send spacing has to
    /// be *estimated*.  On an uncongested path the arrival spacing **is**
    /// the send spacing, and the smallest spacing seen recently is the
    /// best available estimate of it: a queue can only ever make the
    /// spacing larger, never smaller.  The baseline is the minimum over a
    /// sliding window, so a path that changes its rate can re-establish
    /// it.
    ///
    /// The caveat is the same one the previous spacing trend carried: a
    /// rate change the estimator did not cause is indistinguishable from a
    /// queue.  The caller therefore resets this on its own rate changes.
    Sample update_arrival_delta(double delta_ms) {
        if (!spacing_baseline_valid_) {
            spacing_baseline_ms_ = delta_ms;
            spacing_baseline_valid_ = true;
        }
        spacing_window_.push_back(delta_ms);
        while (spacing_window_.size() > kSpacingWindow) {
            spacing_window_.pop_front();
        }
        spacing_baseline_ms_ =
            *std::min_element(spacing_window_.begin(), spacing_window_.end());

        send_acc_ms_ += spacing_baseline_ms_;
        arrival_acc_ms_ += delta_ms;
        return update(PacketTiming{send_acc_ms_, arrival_acc_ms_});
    }

    /// The reconstructed arrival clock, in milliseconds.
    ///
    /// The overuse detector's persistence window is measured in arrival
    /// time, so it needs a clock that advances *per packet*.  The
    /// feedback's own timestamp does not: every packet inside one
    /// feedback shares it.  This is the sum of the arrival deltas fed so
    /// far, which advances per packet and is continuous across feedbacks.
    double arrival_clock_ms() const noexcept { return arrival_acc_ms_; }

    /// Forget everything (session restart, or a path change).
    void reset() noexcept {
        history_.clear();
        accumulated_delay_ms_ = 0.0;
        smoothed_delay_ms_ = 0.0;
        has_last_ = false;
        last_send_ms_ = 0.0;
        last_arrival_ms_ = 0.0;
        spacing_window_.clear();
        spacing_baseline_valid_ = false;
        spacing_baseline_ms_ = 0.0;
        send_acc_ms_ = 0.0;
        arrival_acc_ms_ = 0.0;
    }

private:
    struct Entry {
        double arrival_ms = 0.0;
        double smoothed_delay_ms = 0.0;
    };

    /// Least-squares slope of smoothed delay against arrival time.
    ///
    /// The window is copied and sorted by arrival time first: transport-cc
    /// reports in sequence order, so a reordered packet would otherwise
    /// make the abscissa non-monotonic and the slope meaningless.
    double fit_slope() const {
        std::vector<Entry> sorted(history_.begin(), history_.end());
        std::sort(sorted.begin(), sorted.end(),
                  [](const Entry& a, const Entry& b) {
                      return a.arrival_ms < b.arrival_ms;
                  });

        // Work relative to the first arrival: the absolute arrival clock is
        // a large number and squaring deviations from it loses precision.
        const double x0 = sorted.front().arrival_ms;
        const double n = static_cast<double>(sorted.size());

        double sum_x = 0.0;
        double sum_y = 0.0;
        for (const Entry& e : sorted) {
            sum_x += e.arrival_ms - x0;
            sum_y += e.smoothed_delay_ms;
        }
        const double mean_x = sum_x / n;
        const double mean_y = sum_y / n;

        double cov = 0.0;
        double var = 0.0;
        for (const Entry& e : sorted) {
            const double dx = (e.arrival_ms - x0) - mean_x;
            const double dy = e.smoothed_delay_ms - mean_y;
            cov += dx * dy;
            var += dx * dx;
        }
        // A window whose arrival times are all equal has no abscissa
        // spread: there is no slope to speak of.
        if (var <= 0.0) {
            return 0.0;
        }
        return cov / var;
    }

    Config config_;
    /// The recent (arrival, smoothed delay) pairs, oldest first.
    std::deque<Entry> history_;
    /// The running sum of (recv delta - send delta).
    double accumulated_delay_ms_ = 0.0;
    /// The EWMA of `accumulated_delay_ms_`.
    double smoothed_delay_ms_ = 0.0;
    bool has_last_ = false;
    double last_send_ms_ = 0.0;
    double last_arrival_ms_ = 0.0;

    // ---- The no-send-time path (see `update_arrival_delta`) --------------
    /// How many recent spacings the send-spacing baseline is drawn from.
    static constexpr std::size_t kSpacingWindow = 8;
    std::deque<double> spacing_window_;
    bool spacing_baseline_valid_ = false;
    double spacing_baseline_ms_ = 0.0;
    /// Reconstructed send and arrival clocks, in milliseconds.
    double send_acc_ms_ = 0.0;
    double arrival_acc_ms_ = 0.0;
};

}  // namespace nimrtc::bwe::detail
