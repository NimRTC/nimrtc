/**
 * @file src/modules/bwe/src/overuse_detector.hpp
 * @brief Internal helper — the delay-based overuse detector.
 *
 * ## What it decides
 *
 * It takes the trendline's `modified_trend` and answers one question:
 * is the delay growing *because of a queue we are causing*, or is the
 * growth noise?  The answer is a three-state verdict
 * (`Normal` / `Overuse` / `Underuse`), and the estimator acts only on
 * `Overuse` — and only after it has persisted.
 *
 * ## Why the threshold is adaptive, and how it moves
 *
 * The trend's magnitude scales with how noisy the link is: the same
 * queue, in milliseconds, looks different on a jittery Wi-Fi hop than on
 * a clean one.  The threshold therefore tracks the magnitude of the
 * recent modified trend, but **asymmetrically**:
 *
 *     k_up   (slow, 0.0087/ms)  when |trend| is above the threshold
 *     k_down (fast, 0.039/ms)   when |trend| is below it
 *
 * The asymmetry is the whole point.  If the threshold rose as fast as
 * the trend it was judging, a real, sustained queue would raise the bar
 * above itself and the detector would never fire.  Rising slowly keeps a
 * genuine queue detectable for many samples; falling quickly means that
 * once the path calms down the detector is sensitive again instead of
 * staying blind for the rest of the call.
 *
 * A single enormous excursion does not adapt the threshold at all
 * (`kMaxAdaptOffsetMs`): one wild sample is evidence about the *sample*,
 * not about the link, and letting it raise the bar would hide the next
 * real queue.
 *
 * ## Why Overuse must persist
 *
 * A single feedback whose trend crosses the threshold is a jitter
 * sample, not a queue.  The detector requires the overuse verdict to
 * hold for `overusing_time_threshold_ms` of *arrival* time before it
 * reports Overuse; a lone crossing is reported as Normal.  Without this,
 * every reordered pair would lower the bitrate.
 *
 * This header is module-internal: it is not installed, not part of the
 * public API, and carries no stability marker.
 */

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>

namespace nimrtc::bwe::detail {

/// The three-state delay verdict.
enum class BandwidthUsage {
    kNormal = 0,
    kOverusing = 1,
    kUnderusing = 2,
};

/// The delay-based overuse detector.
///
/// Not thread-safe; the estimator owns one and drives it from the engine
/// thread.
class OveruseDetector {
public:
    /// Tuning.
    struct Config {
        /// The sensitivity gain applied to the trend before it is
        /// compared against the threshold.  A real queue produces a slope
        /// of a few tenths of a millisecond per millisecond of arrival
        /// time, so the gain is what brings that into the range the
        /// threshold lives in.
        double trend_gain = 8.0;
        /// The smallest threshold the adaptation may reach -- the floor, not
        /// the starting point (see `initial_threshold`).  It is in the same
        /// unit as `trend_gain * modified_trend`, i.e. milliseconds of delay
        /// growth per window.  The arrival timestamps are quantized to 250
        /// us, so a threshold much below a millisecond would fire on
        /// quantization alone -- but a threshold far above it would never
        /// fire on the slopes a real queue produces.
        double min_threshold = 0.5;
        /// The threshold a detector starts from, and returns to on `reset()`.
        ///
        /// This is a *different* number from `min_threshold`.  The detector
        /// has to start insensitive: the first seconds of a call are exactly
        /// when the path has no learned history, so a threshold sitting on
        /// the floor would read the startup burst as a queue.  Adaptation
        /// then walks the threshold down toward `min_threshold` as the link
        /// proves itself quiet, and up as it proves itself noisy.
        ///
        /// It used to be a hard-coded `6.0` in the member initializer only:
        /// a default-constructed detector started at 6.0, while `reset()` --
        /// the "forget everything" path -- restored `min_threshold`, i.e.
        /// 0.5.  The same estimator therefore became twelve times more
        /// sensitive for the rest of the call the first time it was reset,
        /// which is a behaviour change nobody asked for.  One field, one
        /// source of truth.
        ///
        /// Clamped into [`min_threshold`, `max_threshold`] when it is used,
        /// so a config that contradicts itself still gets a valid start.
        double initial_threshold = 6.0;
        /// The largest threshold the adaptation may reach.  A cap keeps
        /// a pathological series from making the detector permanently
        /// blind.
        double max_threshold = 600.0;
        /// The adaptation rate while the trend is above the threshold.
        double k_up = 0.0087;
        /// The adaptation rate while the trend is below the threshold.
        double k_down = 0.039;
        /// An excursion beyond `threshold + this` does not adapt the
        /// threshold at all.
        double max_adapt_offset = 15.0;
        /// The time delta used for adaptation is capped here, so a long
        /// gap between feedbacks cannot adapt the threshold in one step.
        double max_time_delta_ms = 100.0;
        /// How long, in arrival time, an overuse verdict must persist
        /// before it is reported.
        double overusing_time_threshold_ms = 10.0;

        // ---- The bitrate scaling (p3-googcc-trendline Design 2) ----------
        //
        // The threshold above is learned from the link's noise, which is
        // the right unit for "is this excursion real".  It is not the
        // right unit for "is this excursion a queue": the *same* millisecond
        // of standing delay is a few kilobytes of queue at 200 kbps and a
        // few dozen at 4 Mbps.  So the comparison threshold is the learned
        // one scaled by the inverse of the target bitrate, relative to the
        // bitrate the defaults were calibrated at:
        //
        //     effective = learned * clamp(reference / bitrate, lo, hi)
        //
        // Higher bitrate -> smaller effective threshold -> more sensitive.
        // The clamp is what keeps a very low or very high target from
        // making the detector deaf or trigger-happy; the learned part keeps
        // carrying the link's actual noise.

        /// The target bitrate the learned threshold is calibrated at.
        double reference_bitrate_bps = 1'000'000.0;
        /// The smallest scale the bitrate may apply (highest sensitivity).
        double min_threshold_scale = 0.25;
        /// The largest scale the bitrate may apply (lowest sensitivity).
        double max_threshold_scale = 4.0;
    };

    OveruseDetector() = default;
    explicit OveruseDetector(Config config)
        : config_(config), threshold_(start_threshold(config_)) {}

    /// Feed one trendline sample.
    ///
    /// @param modified_trend  `TrendlineEstimator::Sample::modified_trend`.
    /// @param arrival_ms      The arrival time of the sample, in
    ///                        milliseconds.  Only its *differences*
    ///                        matter, so any monotonic clock works.
    /// @return the current verdict.
    BandwidthUsage detect(double modified_trend, double arrival_ms) {
        const double scaled = modified_trend * config_.trend_gain;
        // The bitrate-scaled threshold this sample is judged against (see
        // `Config::reference_bitrate_bps`).  `last_threshold()` reports it,
        // not the learned value, so a caller can see what actually judged
        // the sample.
        const double effective = effective_threshold();

        // The slope's sign is kept alongside the threshold comparison:
        // a scaled trend below the negative threshold means the queue
        // drained, which is the only evidence for Underuse.
        if (scaled > effective) {
            state_ = BandwidthUsage::kOverusing;
        } else if (scaled < -effective) {
            state_ = BandwidthUsage::kUnderusing;
        } else {
            state_ = BandwidthUsage::kNormal;
        }

        // Persistence: an Overuse that has not lasted long enough is
        // reported as Normal, but the state is remembered so the next
        // sample continues the clock rather than restarting it.
        BandwidthUsage reported = state_;
        if (state_ == BandwidthUsage::kOverusing) {
            if (!overuse_started_ms_.has_value()) {
                overuse_started_ms_ = arrival_ms;
            }
            if (arrival_ms - *overuse_started_ms_ <
                config_.overusing_time_threshold_ms) {
                reported = BandwidthUsage::kNormal;
            }
        } else {
            overuse_started_ms_.reset();
        }

        // Adapt the threshold *after* the decision: the threshold that
        // judged this sample was built from the samples before it, so a
        // congested sample cannot raise the bar that judges itself.
        adapt(scaled, arrival_ms);
        return reported;
    }

    /// The current verdict, without feeding a sample.
    BandwidthUsage state() const noexcept { return state_; }

    /// The threshold the most recent sample was compared against.
    ///
    /// This is the **effective** threshold -- the learned one scaled by
    /// the target bitrate -- because that is the number that actually
    /// judged the sample.
    double last_threshold() const noexcept { return effective_threshold(); }

    /// Tell the detector what the target bitrate is now.
    ///
    /// Cheap and idempotent; the estimator calls it whenever the target
    /// moves.  A non-positive value is ignored (the previous value stays),
    /// because "no bitrate" is not a bitrate.
    void set_target_bitrate(double bps) noexcept {
        if (bps > 0.0) target_bitrate_bps_ = bps;
    }

    /// Forget everything (session restart, or a path change).
    void reset() noexcept {
        state_ = BandwidthUsage::kNormal;
        overuse_started_ms_.reset();
        last_update_ms_.reset();
        threshold_ = start_threshold(config_);
    }

private:
    /// The threshold a detector starts from, clamped into the adaptation's
    /// own range so a self-contradicting config (or a NaN) cannot leave the
    /// detector outside the interval `adapt()` clamps into.
    [[nodiscard]] static double start_threshold(const Config& config) noexcept {
        const double lo = (std::min)(config.min_threshold, config.max_threshold);
        const double hi = (std::max)(config.min_threshold, config.max_threshold);
        // A non-finite initial value is not a number to compare against.
        if (!std::isfinite(config.initial_threshold)) {
            return lo;
        }
        return std::clamp(config.initial_threshold, lo, hi);
    }

    /// The learned threshold, scaled by the target bitrate.
    [[nodiscard]] double effective_threshold() const noexcept {
        const double ratio = config_.reference_bitrate_bps /
                             (target_bitrate_bps_ > 0.0 ? target_bitrate_bps_
                                                        : config_.reference_bitrate_bps);
        const double scale = std::clamp(ratio, config_.min_threshold_scale,
                                        config_.max_threshold_scale);
        return threshold_ * scale;
    }
    /// Move the threshold toward the magnitude of the scaled trend.
    void adapt(double scaled, double arrival_ms) {
        if (!last_update_ms_.has_value()) {
            last_update_ms_ = arrival_ms;
            return;
        }
        const double time_delta =
            (std::min)(arrival_ms - *last_update_ms_,
                       config_.max_time_delta_ms);
        last_update_ms_ = arrival_ms;
        if (time_delta <= 0.0) {
            return;
        }

        const double magnitude = std::abs(scaled);
        // One wild sample is evidence about the sample, not the link.
        if (magnitude > threshold_ + config_.max_adapt_offset) {
            return;
        }

        const double k = magnitude < threshold_ ? config_.k_down : config_.k_up;
        threshold_ += k * (magnitude - threshold_) * time_delta;
        threshold_ = std::clamp(threshold_, config_.min_threshold,
                                config_.max_threshold);
    }

    Config config_{};
    BandwidthUsage state_ = BandwidthUsage::kNormal;
    std::optional<double> overuse_started_ms_;
    std::optional<double> last_update_ms_;
    double threshold_ = start_threshold(Config{});
    /// The target bitrate the threshold is scaled by (Design 2).  It
    /// starts at the calibration point, so a detector that is never told
    /// a bitrate behaves exactly as the unscaled one did.
    double target_bitrate_bps_ = 1'000'000.0;
};

}  // namespace nimrtc::bwe::detail
