/**
 * @file src/modules/bwe/src/goog_cc_bwe.cpp
 * @brief GoogCcBwe — delay + loss hybrid bandwidth estimator, opt-in (v1.1 Q1).
 *
 * Simplified Goog-CC mainline (NOT a full port of the WebRTC
 * delay-based controller):
 *
 *   - Delay signal: RTT exceeding the observed minimum by more than
 *     25 ms (or 20 %, whichever is larger) is treated as overuse and
 *     drives one multiplicative back-off (0.85x) per feedback.
 *   - Loss signal: edge-triggered loss event (>= 2 % after clean),
 *     one multiplicative decrease per event using
 *     `config_.decrease_factor` — same rule as the AIMD front-end.
 *   - Clean signal: after the 500 ms post-decrease cooldown and the
 *     configured `change_interval`, probe upwards by
 *     max(additive `increase_bps` share, 5 % of current per second).
 *   - REMB override, [min, max] clamping and EMA smoothing follow the
 *     AIMD front-end so scheduler behaviour stays comparable.
 *   - transport-cc delay signal: when transport-cc drives the estimate,
 *     the arrival series replaces the RTT gate (ADR-018 Decision 4).  The
 *     RTT of a Receiver Report is a windowed value that lags the
 *     per-packet arrival series, and using both would count the same
 *     congestion twice.
 *
 * The engine default stays `"aimd"`; select this backend explicitly via
 * `EngineConfig::bwe_name = "goog-cc"`.
 */

#include <nimrtc/bwe/bwe.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>

#include "loss_criterion.hpp"
#include "arrival_trend.hpp"
#include "overuse_detector.hpp"
#include "trendline_estimator.hpp"

namespace nimrtc::bwe {

namespace {

// Post-decrease cooldown before probing upwards again.
constexpr core::Milliseconds kDecreaseCooldown{500};

// Delay-overuse gate: RTT must exceed the observed minimum by this
// absolute margin AND this relative margin before we back off.
constexpr std::int64_t kOveruseAbsoluteMs = 25;
constexpr double kOveruseRelativeRatio = 1.2;

// Per-feedback multiplicative back-off on delay overuse.
constexpr double kDelayBackoffFactor = 0.85;

// Clean-path multiplicative probe rate (per second).
constexpr double kProbePerSecond = 0.05;

// Trust fraction for REMB adoption (same as the AIMD front-end).
constexpr double kRembTrustFactor = 0.8;

// How long a delay baseline stays valid.
//
// The baseline is the *smallest RTT this path has shown recently*.  It
// cannot be the smallest RTT of the whole session: the session's path
// can change under the stream's feet (P2P -> TURN relay, a different
// NAT binding, a different Wi-Fi network), and the RTT of the new path
// is *structurally* larger than the RTT of the old one.  A baseline that
// never ages out therefore compares the new path against a number that
// the new path can never reach, and the estimator sees permanent
// overuse.
//
// The window is a trade-off with the other failure mode: a baseline that
// expires too eagerly forgets the path's floor and lets a single slow
// sample re-establish a low baseline (a slow sample becomes the new
// floor, and the next normal sample then looks like a *decrease*).
// Ten seconds spans several feedback rounds on a session whose RTT is
// tens of milliseconds, and is long enough that a transient path event
// (one slow feedback burst) does not reset the baseline.
constexpr core::Milliseconds kRttBaselineWindow{10'000};

}  // namespace

struct GoogCcBwe::Impl {
    // Sanitised once, here: the `std::clamp` calls below and in
    // `update_config()` all assume `min_bitrate_bps <= max_bitrate_bps`,
    // which a raw host-supplied config does not have to satisfy.
    explicit Impl(plugins::BweConfig config)
        : config_(plugins::sanitise(config)),
          current_bps_(config_.initial_bitrate_bps),
          smoothed_bps_(config_.initial_bitrate_bps) {
        // The detector's sensitivity is relative to the target (Design 2),
        // so it starts at the configured one rather than at the calibration
        // default.
        overuse_detector_.set_target_bitrate(
            static_cast<double>(current_bps_));
    }

    plugins::BweConfig config_;
    std::uint32_t current_bps_;
    std::uint32_t smoothed_bps_;
    std::optional<core::TimePoint> last_update_time_;
    std::optional<core::TimePoint> last_change_time_;
    std::optional<core::TimePoint> decrease_start_;

    // The **probe clock**: when the target was last raised by the clean
    // probe.
    //
    // This is deliberately NOT `last_change_time_`.  That clock is
    // anchored on *any* change of the target, a decrease included, and
    // the probe measures its elapsed time against it.  On a saturated
    // link the two therefore meant different things: the decrease reset
    // the clock, and every second the link stayed congested was
    // credited to the probe that follows.
    //
    // The consequence was a single step, not a ramp: the target sat
    // still for 5.7 s while a quarter of the packets were dropped, and
    // the first clean report then computed 5.7 s of probe in one go and
    // jumped the target by 36 % — straight back into the wall it had
    // just been throttled away from.  The probe clock advances only on
    // a raise, so the time the link spent congested is not credit: the
    // first clean report after a congestion episode is credited with
    // the time since the *last raise*, which is the time the probe
    // actually ran.
    std::optional<core::TimePoint> last_probe_time_;

    plugins::BweEstimate::Reason last_reason_ =
        plugins::BweEstimate::Reason::Initial;

    // Whether the **current** report raised the target.  Reset at the
    // start of every `on_feedback()` and set only by the branches that
    // move the target up.  `last_reason_` is sticky and cannot answer
    // the per-report question.
    bool raised_this_report_ = false;

    // The receiver's opinion, held while the `change_interval` bound
    // forbids adopting it.
    //
    // A REMB is the receiver's estimate of the **maximum** bitrate the
    // path currently sustains (ADR-018 Decision 3): it is a hint about
    // capacity, not an observation of the current state.  So it may
    // raise the estimate and may never lower it — it is compared
    // against **both** the smoothed value and the current target before
    // it is adopted — and a REMB that arrives too soon after the last
    // change is **deferred** rather than discarded, because the
    // receiver's opinion does not expire because the estimator was busy.
    //
    // Zero means "no opinion pending" — a REMB of zero is below the
    // floor and is clamped to `min_bitrate_bps` anyway, so the zero
    // carries no information.
    std::uint32_t pending_remb_bps_ = 0;

    // Minimum observed RTT (delay baseline) — the smallest RTT seen
    // *within the current baseline window*.
    //
    // The window is what makes this a baseline rather than a session
    // record.  A monotonic minimum over the whole session would lock the
    // estimator to the RTT of the path the session *started* on: after a
    // path change (P2P -> TURN relay) every feedback would exceed the
    // stale baseline by a wide margin, every feedback would read as
    // overuse, and the estimate would walk down to the floor and stay
    // there — the growth branch is never reached again because the
    // overuse branch consumed every sample.
    //
    // `min_rtt_at_` is when the current minimum was observed; the
    // minimum expires when the window has passed since then.
    std::optional<core::Milliseconds> min_rtt_;
    core::TimePoint min_rtt_at_{};

    bool loss_event_pending_ = false;

    // ---- Startup probe (v1.4.x Track C, C4) ------------------------------
    //
    // Hystart-lite: at the start of a session the link has no queue,
    // so the loss and delay signals are silent and the ordinary 5 %/s
    // probe wastes the available bandwidth.  While
    // `config_.startup_probe_factor > 1.0` and no congestion signal has
    // been seen, a clean report grows the target multiplicatively at
    // that factor per second (compounded, so 1.25 means a quarter
    // more per second).  The *first* loss event or delay overuse ends
    // the startup phase for good: `startup_done_` never clears.
    //
    // The factor's default is 1.0, so `startup_active()` is false and
    // this whole block is dead code for every existing caller.
    bool startup_done_ = false;

    bool startup_active() const {
        return !startup_done_ && config_.startup_probe_factor > 1.0;
    }

    // The loss criterion (the threshold, the resolution rule and the
    // edge trigger's memory).
    //
    // It is **the same** criterion the AIMD front-end uses: a front-end
    // is a choice the host makes, and switching between them must not
    // change what the estimator believes about the link.  See
    // `loss_criterion.hpp` for why a ratio alone is not enough — the
    // threshold is finer than the measurement's own resolution.
    detail::LossCriterion loss_criterion_;

    // The delay signal (ADR-018 Decision 4): a trendline regression over the
    // arrival series plus an adaptive-threshold overuse detector.  The
    // estimator's send times are reconstructed from the arrival spacing --
    // `BweFeedback` carries no send timestamps yet (see
    // `TrendlineEstimator::update_arrival_delta`).
    detail::TrendlineEstimator trendline_;
    detail::OveruseDetector overuse_detector_;
    // The pre-v1.5 spacing trend, kept selectable (Design 5).  It is only
    // fed when `config_.legacy_arrival_trend` is set, so the default path
    // pays nothing for it.
    detail::ArrivalTrend arrival_trend_;

    bool in_cooldown(core::TimePoint now) const {
        return decrease_start_.has_value() &&
               (now - *decrease_start_ < kDecreaseCooldown);
    }

    /// True when at least `change_interval` has passed since the last
    /// bitrate change.
    ///
    /// `BweConfig::change_interval` is documented as "the minimum
    /// interval between two consecutive bitrate changes" — *any* change,
    /// not just the additive one.  The decrease path did not consult it:
    /// a loss event fired the multiplicative decrease as soon as it was
    /// latched, however recently the target had last moved.
    ///
    /// That matters because the loss event is edge-triggered on the loss
    /// *rate* crossing the threshold.  A link whose loss rate crosses
    /// the threshold and falls back retriggers the event on every
    /// crossing, and each one backed the rate off.  The interval check
    /// makes the rate of change of the target bounded, which is what
    /// the configuration says it is.
    bool may_change(core::TimePoint now) const {
        if (!last_change_time_.has_value() || config_.change_interval.count() <= 0) {
            return true;
        }
        const auto elapsed =
            std::chrono::duration_cast<core::Milliseconds>(now - *last_change_time_);
        return elapsed.count() >= config_.change_interval.count();
    }

    bool is_overuse(core::Milliseconds rtt) const {
        if (!min_rtt_.has_value() || rtt.count() <= 0) {
            return false;
        }
        const auto baseline = min_rtt_->count();
        const std::int64_t absolute_over = rtt.count() - baseline;
        const double relative =
            static_cast<double>(rtt.count()) /
            static_cast<double>(baseline > 0 ? baseline : 1);
        return absolute_over > kOveruseAbsoluteMs &&
               relative > kOveruseRelativeRatio;
    }

    /// Rebuild every delay reference after the target changes.
    ///
    /// The trendline reconstructs send spacing from arrival spacing and
    /// keeps a minimum over the recent window.  A rate change moves the
    /// sender to a different spacing, so the old minimum — and the
    /// accumulated delay derived from it — no longer describes the
    /// operating point.  Leaving it in place makes the probe's own
    /// larger spacing look like a queue and triggers an overuse
    /// back-off.  The detector's learned threshold is likewise relative
    /// to the target and must start over from the new one.
    void on_target_changed() {
        trendline_.reset();
        overuse_detector_.reset();
        overuse_detector_.set_target_bitrate(
            static_cast<double>(current_bps_));
        arrival_trend_.invalidate();
    }

    /// Refresh the delay baseline from one RTT sample.
    ///
    /// The baseline is the smallest RTT seen within the baseline window.
    /// When the window has expired the baseline is dropped entirely
    /// (rather than kept) so that the next sample establishes a fresh
    /// one: a path that changed its RTT must be able to *raise* the
    /// baseline, not merely fail to lower it.
    void observe_rtt(core::Milliseconds rtt, core::TimePoint now) {
        if (rtt.count() <= 0) {
            return;
        }

        // The baseline expired: the path this described may no longer be
        // the path we are on.  Start over from this sample.
        if (min_rtt_.has_value() && (now - min_rtt_at_) > kRttBaselineWindow) {
            min_rtt_.reset();
        }

        if (!min_rtt_.has_value() || rtt.count() < min_rtt_->count()) {
            min_rtt_ = rtt;
            min_rtt_at_ = now;
        }
    }

    void apply_decrease(std::uint32_t next,
                        core::TimePoint now,
                        plugins::BweEstimate::Reason reason) {
        next = std::clamp(next, config_.min_bitrate_bps,
                          config_.max_bitrate_bps);
        if (next != current_bps_) {
            current_bps_ = next;
            last_reason_ = reason;
            decrease_start_ = now;
            last_change_time_ = now;
            // The send spacing follows the target, so the delay baseline we
            // just compared against describes a different operating point
            // now.
            on_target_changed();
        }
        // Note what happens when the estimate is already at the floor:
        // `next == current_bps_` and nothing moves.  The feedback is
        // *not* consumed in the sense that the probe clock is reset —
        // `last_change_time_` is left alone — so the growth branch can
        // still run once the delay baseline has re-established itself.
        // (Before the baseline had a window, the path could not
        // re-establish: every feedback read as overuse, the growth
        // branch was unreachable, and the estimate was pinned at the
        // floor for the rest of the session.)
    }

    void on_feedback(plugins::BweFeedback feedback) {
        // Whether *this* report raised the target.  Reset on every
        // report and set only by the branches that actually move the
        // target up — `last_reason_` is sticky, so it cannot answer
        // the per-report question (see the AIMD front-end's comment on
        // `raised_this_report_`).
        raised_this_report_ = false;

        // Track the delay baseline first (the windowed minimum RTT).
        observe_rtt(feedback.rtt, feedback.timestamp);

        // Edge-triggered loss event (same rule as the AIMD front-end —
        // and the **same** criterion, see `loss_criterion.hpp`).
        //
        // The ratio the threshold is compared against is the **windowed**
        // one (RFC 8698 §5.1.2: measured over an observation window and
        // exponentially smoothed) when the feedback carries it; the
        // per-feedback ratio is the raw observation and is used only when
        // no windowed ratio is available.
        //
        // And the criterion adds the condition that gives the judgement
        // its resolution back: the loss must be more than a single
        // packet.  A ratio over N packets resolves to 1/N, so a 2 %
        // threshold is finer than the measurement can decide — one
        // jittered packet and a fifth of the window dropped cross it
        // alike.
        const detail::LossCriterion::Verdict loss_verdict =
            loss_criterion_.judge(feedback);
        const bool is_lossy = loss_verdict.lossy;

        if (loss_verdict.rising_edge) {
            loss_event_pending_ = true;
        }
        if (loss_verdict.falling_edge) {
            loss_event_pending_ = false;
        }

        // ---- The congested time is not probe time --------------------------
        //
        // The clean probe measures its elapsed time against the **probe
        // clock** (`last_probe_time_`).  While the link is congested the
        // probe does not run — the multiplicative decrease owns the rate
        // — so the time the link spends congested must not be credited
        // to the probe that follows.
        //
        // The clock is therefore advanced to *now* on every congested
        // report: the stretch is discarded, not carried.  Carrying it
        // is what turned a congestion episode into a single large step:
        // the target sat still for 5.7 s while a quarter of the packets
        // were dropped, and the first clean report then computed 5.7 s
        // of probe in one go and jumped the target by 36 % — straight
        // back into the wall it had just been throttled away from.
        //
        // This is the substantive half of the fix; the per-report
        // `raised_target` verdict is the half that lets the benchmark
        // *see* it.  The AIMD front-end carries the same rule; the two
        // front-ends must agree, or the choice between them changes the
        // behaviour on a lossy link.
        if (is_lossy) {
            last_probe_time_ = feedback.timestamp;
        }

        // The startup phase ends on the *first* congestion signal of
        // either kind, and never restarts (see `startup_done_`).
        if (loss_verdict.lossy) {
            startup_done_ = true;
        }

        // ---- The delay signal ---------------------------------------------
        //
        // Two paths, one signal.  The loss/RTT path uses the RTT gate
        // (the RTT against the smallest RTT seen).  The transport-cc
        // path uses the arrival-series trend instead: the RTT of a
        // Receiver Report is a windowed value that lags the per-packet
        // arrival series, and using both would count the same congestion
        // twice.
        bool overuse = false;
        bool delay_overuse = false;
        if (feedback.signal_source == plugins::NetFeedbackSource::kTransportCc &&
            config_.legacy_arrival_trend) {
            // Design 5: the pre-v1.5 spacing trend, kept selectable for an
            // A/B or a regression bisect.  It is the same signal read a
            // different way -- a spacing against a running minimum -- with
            // a fixed 1.25x gate rather than a learned threshold.
            const detail::ArrivalTrend::Sample sample =
                arrival_trend_.update(feedback.arrival_deltas_ms);
            delay_overuse = sample.overuse;
            overuse = sample.valid ? sample.overuse : is_overuse(feedback.rtt);
        } else if (feedback.signal_source ==
                   plugins::NetFeedbackSource::kTransportCc) {
            // Feed the whole series: the trendline is a per-packet
            // regression, and dropping packets would change the spacing it
            // measures.  The first delta of a feedback straddles the gap
            // between two feedback packets, so it is skipped -- it is not a
            // packet spacing.
            detail::TrendlineEstimator::Sample sample;
            for (std::size_t i = 1; i < feedback.arrival_deltas_ms.size(); ++i) {
                sample = trendline_.update_arrival_delta(
                    feedback.arrival_deltas_ms[i]);
                // The detector is fed every sample, not just the last one of
                // the series: its verdict is a *persistence* judgement
                // measured in arrival time, so skipping the intermediate
                // samples would skip the very evidence it accumulates.  The
                // clock it is given is the estimator's own per-packet
                // arrival clock -- the feedback timestamp is shared by every
                // packet inside one feedback and would not advance.
                if (sample.valid) {
                    delay_overuse =
                        overuse_detector_.detect(sample.modified_trend,
                                                 trendline_.arrival_clock_ms()) ==
                        detail::BandwidthUsage::kOverusing;
                    if (delay_overuse) {
                        break;
                    }
                }
            }
            if (sample.valid) {
                overuse = delay_overuse;
            } else {
                // A series that carried too few packets says nothing about
                // the delay; the RTT gate is the fallback for it.
                overuse = is_overuse(feedback.rtt);
            }
        } else {
            // The arrival series is not continuous any more: the baseline
            // describes an operating point we stopped watching.
            trendline_.reset();
            overuse_detector_.reset();
            arrival_trend_.invalidate();
            overuse = is_overuse(feedback.rtt);
        }

        if (overuse) {
            startup_done_ = true;
        }

        // REMB override (ignored while a loss decrease is pending, and
        // while the delay trend says the path is congested: the
        // receiver's opinion is stale in both cases).
        //
        // The `loss_event_pending_` latch is **not** enough on its own.
        // It is edge-triggered: it is set when the loss rate crosses the
        // threshold from below, and cleared as soon as the multiplicative
        // decrease has been applied.  So the *second* still-lossy report
        // arrives with the latch already down, and the REMB override
        // would adopt the receiver's (stale, higher) estimate and walk
        // the sender straight back into the wall it had just been
        // throttled away from.
        //
        // The guard is therefore the link itself: a REMB is only adopted
        // on a report that said there was **no** loss.  While the link is
        // still lossy, the multiplicative decrease owns the rate.  The
        // AIMD front-end (`bwe.cpp`) carries the same rule; the two
        // front-ends must agree, or the choice between them changes the
        // behaviour on a lossy link.
        //
        // The guard is the **whole** congestion verdict, not just the
        // delay trend: `overuse` is the delay signal's verdict (the RTT
        // gate on the loss/RTT path, the arrival-series trend on the
        // transport-cc path), and `delay_overuse` is only the
        // transport-cc half of it.  The branch consulted `delay_overuse`
        // alone, so on the **loss/RTT** path — where the congestion
        // verdict comes from the RTT gate — a REMB was adopted while the
        // path was congested.  That is the same defect the loss guard
        // fixed, one branch over: the receiver's stale opinion walked
        // the sender back into a path the estimator itself had just
        // called congested.
        //
        // ---- And the raise is a *change*, so it observes the interval ------
        //
        // The REMB override is a **raise**, and `change_interval` is
        // documented as "the minimum interval between two consecutive
        // bitrate changes" — *any* change.  The override did not consult
        // it: every clean report that carried a REMB moved the target to
        // the receiver's number, so a peer sending REMB every 50 ms moved
        // the target 20 times per second and the bound that had just
        // been added to the loss path was worth nothing on the raise
        // path.  The decrease was bounded and the raise was not, so the
        // estimate oscillated at the receiver's cadence.
        //
        // A REMB that cannot be adopted yet is **deferred**, not
        // discarded: the receiver's opinion does not expire because the
        // estimator was busy, and dropping it would make the estimator
        // ignore the receiver until the peer happened to send another
        // one.
        if (feedback.remb_bps.has_value() && !loss_event_pending_ &&
            !overuse && !is_lossy) {
            std::uint32_t remb = static_cast<std::uint32_t>(
                static_cast<double>(*feedback.remb_bps) * kRembTrustFactor);
            remb = std::clamp(remb, config_.min_bitrate_bps,
                              config_.max_bitrate_bps);

            // Remember the receiver's opinion, even when it cannot be
            // adopted yet: "the interval has not passed" is not "the
            // receiver is wrong".
            pending_remb_bps_ = remb;

            // The candidate must clear **both** the smoothed value and
            // the current target.  `smoothed_bps_` alone was not
            // enough: the smoothed value trails the current target, so
            // after a multiplicative decrease the smoothed value was
            // still *above* the target, and a REMB between the two
            // passed the `remb > smoothed_bps_` test — the override then
            // set the target to a number **below** the one the decrease
            // had just installed.  A "raise" that lowers the target is
            // not a raise, and it undid the congestion response it was
            // supposed to respect.
            if (remb > smoothed_bps_ && remb > current_bps_) {
                if (may_change(feedback.timestamp)) {
                    current_bps_ = remb;
                    last_reason_ = plugins::BweEstimate::Reason::REMBOverride;
                    raised_this_report_ = true;
                    last_change_time_ = feedback.timestamp;
                    // A raise is the end of the probe's run: the probe's
                    // elapsed time is measured against this clock, so a
                    // REMB raise consumes the probe time rather than
                    // letting the multiplicative probe claim it on top.
                    last_probe_time_ = feedback.timestamp;
                    pending_remb_bps_ = 0;
                    // The target jumped: the send spacing follows it, so the
                    // arrival-trend baseline describes a different operating
                    // point now.
                    on_target_changed();
                }
                // Otherwise the raise is deferred, not dropped.
            }
        }

        // The decrease is bounded by `change_interval`, like every other
        // bitrate change: the configuration says "the minimum interval
        // between two consecutive bitrate changes", and the loss event
        // is edge-triggered on the loss *rate* crossing the threshold.
        // A link whose loss rate crosses the threshold and falls back
        // retriggers the event on every crossing, so without the bound
        // the target could be cut several times per second.
        //
        // The *delay* back-off below is not bounded this way: a rising
        // delay is fresh congestion information and must be acted on
        // when it arrives, not held back until the probe clock allows.
        if (loss_event_pending_ && may_change(feedback.timestamp)) {
            apply_decrease(
                static_cast<std::uint32_t>(static_cast<double>(current_bps_) *
                                           config_.decrease_factor),
                feedback.timestamp,
                plugins::BweEstimate::Reason::AIMDDecrease);
            loss_event_pending_ = false;
        } else if (overuse) {
            // Delay back-off fires even inside the post-loss cooldown:
            // a rising delay while we are already backing off is fresh
            // congestion information, not a duplicate of the loss event.
            apply_decrease(
                static_cast<std::uint32_t>(static_cast<double>(current_bps_) *
                                           kDelayBackoffFactor),
                feedback.timestamp,
                delay_overuse ? plugins::BweEstimate::Reason::TransportCcDelay
                               : plugins::BweEstimate::Reason::RttIncrease);
        } else if (loss_event_pending_) {
            // A loss event is pending but the target moved too recently:
            // the event is kept pending and fires as soon as the
            // interval has passed.  Dropping it would lose the
            // congestion signal entirely, and applying it now would
            // break the bound the configuration states.
        } else if (!is_lossy && startup_active() && last_probe_time_.has_value() &&
                   may_change(feedback.timestamp)) {
            // ---- Startup probe (Hystart-lite, C4) ------------------------
            //
            // No congestion signal has been seen yet, so the link is
            // presumed to have spare capacity: grow multiplicatively
            // at `startup_probe_factor` per second (compounded).  This
            // branch sits before the ordinary clean probe because the
            // two are mutually exclusive by construction: startup
            // requires the factor to be above 1.0, which the ordinary
            // probe never reads.
            const auto elapsed = feedback.timestamp - *last_probe_time_;
            const auto elapsed_ms =
                std::chrono::duration_cast<core::Milliseconds>(elapsed).count();
            if (elapsed_ms >= config_.change_interval.count()) {
                const double elapsed_s = static_cast<double>(elapsed_ms) / 1000.0;
                const double grown =
                    static_cast<double>(current_bps_) *
                    std::pow(config_.startup_probe_factor, elapsed_s);
                // Clamp in the double domain before converting.  Both
                // factors are unbounded inputs -- `startup_probe_factor`
                // is a public double and `elapsed_s` grows with the gap
                // between reports -- so `grown` can exceed the range of
                // `uint32_t`, and converting an out-of-range double is
                // undefined behaviour, not saturation.  A NaN (a factor
                // of NaN) is folded to 0 the same way.  `max_bitrate_bps`
                // is the value it would be clamped to anyway.
                const double max_bps =
                    static_cast<double>(config_.max_bitrate_bps);
                double capped = grown;
                if (!(capped >= 0.0)) capped = 0.0;   // also catches NaN
                if (capped > max_bps) capped = max_bps;
                const std::uint32_t next = static_cast<std::uint32_t>(capped);
                if (next > current_bps_) {
                    current_bps_ = next;
                    last_reason_ = plugins::BweEstimate::Reason::AIMDIncrease;
                    raised_this_report_ = true;
                    last_change_time_ = feedback.timestamp;
                    last_probe_time_ = feedback.timestamp;
                    // The target jumped: the reconstructed send spacing
                    // follows it, so the delay baseline describes a
                    // different operating point now.  Without the reset
                    // the larger spacing looks like standing delay and
                    // the next feedback immediately calls overuse.
                    on_target_changed();
                }
            }
        } else if (!is_lossy && !in_cooldown(feedback.timestamp)) {
            // Clean probe: multiplicative 5 %/s with the additive
            // `increase_bps` share as the floor.
            //
            // The elapsed time is measured against the **probe clock**
            // (`last_probe_time_`), not against `last_change_time_`.
            // The two differ exactly when it matters: a decrease
            // resets `last_change_time_`, so measuring against it
            // credits the whole congested episode to the probe that
            // follows it — and the first clean report after 5.7 s of
            // saturation then jumped the target by 36 %, straight back
            // into the wall it had just been throttled away from.  The
            // probe clock advances only on a raise, so the time the
            // link spent congested is not credit.
            if (last_probe_time_.has_value()) {
                const auto elapsed = feedback.timestamp - *last_probe_time_;
                const auto elapsed_ms =
                    std::chrono::duration_cast<core::Milliseconds>(elapsed)
                        .count();
                if (elapsed_ms >= config_.change_interval.count()) {
                    const double elapsed_s =
                        static_cast<double>(elapsed_ms) / 1000.0;
                    const double additive =
                        static_cast<double>(config_.increase_bps) * elapsed_s;
                    const double multiplicative =
                        static_cast<double>(current_bps_) * kProbePerSecond *
                        elapsed_s;
                    std::uint32_t next =
                        current_bps_ +
                        static_cast<std::uint32_t>(
                            (std::max)(additive, multiplicative));
                    next = std::min(next, config_.max_bitrate_bps);
                    if (next > current_bps_) {
                        current_bps_ = next;
                        last_reason_ =
                            plugins::BweEstimate::Reason::AIMDIncrease;
                        raised_this_report_ = true;
                        last_change_time_ = feedback.timestamp;
                        last_probe_time_ = feedback.timestamp;
                        // A raise moves the target too: the detector's
                        // sensitivity is relative to it (Design 2), and
                        // the arrival spacing describes a different
                        // operating point after the raise.
                        on_target_changed();
                    }
                }
            } else {
                // The first probe: seed the clock, and the change clock
                // with it (the target has not moved, but the
                // change-interval bound is measured from here).
                last_probe_time_ = feedback.timestamp;
                last_change_time_ = feedback.timestamp;
            }
        }

        // ---- The deferred REMB --------------------------------------------
        //
        // A REMB that arrived too soon after the last change was **held**
        // rather than dropped (see the REMB block above).  It is applied
        // here, once the interval has passed.
        //
        // It is applied *after* the loss and delay paths on purpose: the
        // link's own signals decide the rate first, and the receiver's
        // opinion is adopted on top of that.  A REMB that was held while
        // the link was congested is therefore applied on a clean report —
        // and if the link is *still* congested on this report, the
        // pending opinion is dropped, because the receiver's estimate
        // was made against a path that has since changed.
        if (pending_remb_bps_ > 0 && !is_lossy && !overuse &&
            may_change(feedback.timestamp)) {
            const std::uint32_t remb = pending_remb_bps_;
            if (remb > smoothed_bps_ && remb > current_bps_) {
                current_bps_ = remb;
                last_reason_ = plugins::BweEstimate::Reason::REMBOverride;
                raised_this_report_ = true;
                on_target_changed();
                last_change_time_ = feedback.timestamp;
                last_probe_time_ = feedback.timestamp;
            }
            pending_remb_bps_ = 0;
        } else if (is_lossy || overuse) {
            // The link is congested: the receiver's opinion was made
            // against a path we have since changed, so it does not carry
            // over.
            pending_remb_bps_ = 0;
        }

        smoothed_bps_ = static_cast<std::uint32_t>(
            config_.smoothing_alpha * static_cast<double>(current_bps_) +
            (1.0 - config_.smoothing_alpha) *
                static_cast<double>(smoothed_bps_));

        last_update_time_ = feedback.timestamp;
        // The criterion remembers the verdict (the edge trigger's
        // memory and the ratio it judged on); there is nothing else to
        // store here.
    }

    plugins::BweEstimate estimate() const {
        plugins::BweEstimate e;
        e.target_bitrate_bps = smoothed_bps_;
        e.pacing_bitrate_bps =
            static_cast<std::uint32_t>(static_cast<double>(smoothed_bps_) *
                                       1.1);
        if (e.pacing_bitrate_bps > config_.max_bitrate_bps) {
            e.pacing_bitrate_bps = config_.max_bitrate_bps;
        }
        e.timestamp = last_update_time_.value_or(core::SteadyClock::now());
        e.reason = last_reason_;
        e.raised_target = raised_this_report_;
        return e;
    }

    void update_config(plugins::BweConfig config) {
        config_ = plugins::sanitise(config);
        current_bps_ = std::clamp(current_bps_, config_.min_bitrate_bps,
                                  config_.max_bitrate_bps);
        smoothed_bps_ = std::clamp(smoothed_bps_, config_.min_bitrate_bps,
                                   config_.max_bitrate_bps);
    }

    plugins::BweConfig config() const { return config_; }

    void reset() {
        current_bps_ = config_.initial_bitrate_bps;
        smoothed_bps_ = config_.initial_bitrate_bps;
        last_update_time_ = std::nullopt;
        last_change_time_ = std::nullopt;
        last_probe_time_ = std::nullopt;
        decrease_start_ = std::nullopt;
        last_reason_ = plugins::BweEstimate::Reason::Initial;
        raised_this_report_ = false;
        pending_remb_bps_ = 0;
        min_rtt_.reset();
        min_rtt_at_ = core::TimePoint{};
        loss_criterion_.reset();
        loss_event_pending_ = false;
        startup_done_ = false;
        trendline_.reset();
        overuse_detector_.reset();
        overuse_detector_.set_target_bitrate(
            static_cast<double>(current_bps_));
        arrival_trend_.reset();
    }
};

GoogCcBwe::GoogCcBwe(plugins::BweConfig config)
    : impl_(std::make_unique<Impl>(config)) {}

GoogCcBwe::~GoogCcBwe() = default;

GoogCcBwe::GoogCcBwe(GoogCcBwe&&) noexcept = default;
GoogCcBwe& GoogCcBwe::operator=(GoogCcBwe&&) noexcept = default;

const char* GoogCcBwe::name() const noexcept {
    return "nimrtc::bwe::GoogCcBwe (delay+loss hybrid, opt-in)";
}

plugins::Status GoogCcBwe::open() noexcept { return plugins::kOk; }

void GoogCcBwe::close() noexcept {}

void GoogCcBwe::on_feedback(plugins::BweFeedback feedback) noexcept {
    impl_->on_feedback(feedback);
}

plugins::BweEstimate GoogCcBwe::estimate() const noexcept {
    return impl_->estimate();
}

void GoogCcBwe::update_config(plugins::BweConfig config) noexcept {
    impl_->update_config(config);
}

plugins::BweConfig GoogCcBwe::config() const noexcept {
    return impl_->config();
}

void GoogCcBwe::reset() noexcept { impl_->reset(); }

}  // namespace nimrtc::bwe
