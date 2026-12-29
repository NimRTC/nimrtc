/**
 * @file src/modules/bwe/src/bwe.cpp
 * @brief BWE — AIMD bandwidth estimator implementation (P1).
 *
 * ## Algorithm
 *
 * - **AIMD** (Additive Increase / Multiplicative Decrease):
 *   - No loss: increase bitrate by `increase_bps` per second
 *   - Loss event (RFC 5348 §5.2): one multiplicative decrease per loss
 *     event, triggered on the rising edge of the loss rate crossing the
 *     2% threshold — *not* on every feedback with loss>0 (avoids
 *     geometric decay under persistent loss; P1#7).
 *   - The ratio the threshold is compared against is the **windowed** one
 *     (RFC 8698 §5.1.2: measured over an observation window, LOGWIN, and
 *     exponentially smoothed, ALPHA).  The per-feedback ratio is the raw
 *     observation and is used only when no windowed ratio is available.
 *   - Cooldown (500 ms) before resuming additive increase.
 *
 * - **REMB passthrough**: if receiver reports higher bandwidth, adopt it
 *   (after sanity check against min/max); ignored while a loss event is
 *   pending (receiver's estimate is stale during congestion).
 *
 * - **transport-cc delay trend** (v1.2.0 M1, ADR-018 Decision 4): when
 *   the driving signal is transport-cc, the arrival series is turned into
 *   an inter-arrival-spacing trend (see `src/arrival_trend.hpp`).  A
 *   growing spacing means a queue is building up in front of the
 *   bottleneck — congestion *before* the packets start being dropped.
 *   The trend triggers the same multiplicative decrease as a loss event.
 *   It is the one signal that loss-based feedback cannot produce, and
 *   without it the "transport-cc preferred" policy would be decorative.
 *
 * - **Smoothing**: exponential moving average to avoid oscillation.
 *
 * @note P1 — simple AIMD. Goog-CC mainline lands in P3.
 */

#include <nimrtc/bwe/bwe.hpp>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>

#include <nimrtc/core/log.hpp>

#include "arrival_trend.hpp"
#include "loss_criterion.hpp"

namespace nimrtc::bwe {

namespace {

// Minimum fraction of REMB we must trust (avoid sudden jumps)
constexpr double kRembTrustFactor = 0.8;

// How much to increase per RTT when in increase phase
constexpr double kIncreasePerRtt = 0.05;  // 5% per RTT

constexpr auto kLog = core::log::Level::Debug;

// __attribute__((format(printf, ...))) tells GCC/Clang that `fmt` is a
// printf-style format string. Without it, vsnprintf(fmt, ...) below
// trips -Werror=format-nonliteral on Clang (the format string is a
// parameter, not a string literal). The attribute is harmless on
// MSVC (which silently ignores __attribute__).
#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 1, 2)))
#endif
// Format-string attribute required by Clang/GCC to suppress
// -Wformat-nonliteral on this variadic helper (the format string
// comes from the caller; the compiler cannot prove it is a literal).
// Forward-declare with the attribute, then define separately so GCC
// (which rejects attributes on inline function *definitions*) is
// happy with the same syntax as Clang.
#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 1, 2)))
#endif
inline void bwe_debug(const char* fmt, ...);

inline void bwe_debug(const char* fmt, ...) {
    if (core::log::Logger::instance().level() <= kLog) {
        char buf[256];
        va_list args;
        va_start(args, fmt);
        std::vsnprintf(buf, sizeof(buf), fmt, args);
        va_end(args);
        core::log::Logger::instance().debug(buf);
    }
}

} // anonymous namespace

// -----------------------------------------------------------------------------
// Bwe::Impl
// -----------------------------------------------------------------------------

struct Bwe::Impl {
    // The config is sanitised once, here, so every later `std::clamp`
    // against `[min_bitrate_bps, max_bitrate_bps]` has a satisfied
    // precondition (`min <= max`).  A raw `BweConfig` straight from a host
    // can violate it, and `std::clamp` with `lo > hi` is undefined.
    explicit Impl(plugins::BweConfig config)
        : config_(plugins::sanitise(config))
        , current_bps_(config_.initial_bitrate_bps)
        , smoothed_bps_(config_.initial_bitrate_bps)
        , last_update_time_()
        , state_(State::kIncrease)  // start in increase mode
    {}

    plugins::BweConfig config_;
    std::uint32_t current_bps_;
    std::uint32_t smoothed_bps_;
    std::optional<core::TimePoint> last_update_time_;
    std::optional<core::TimePoint> last_change_time_;

    // The **probe clock**: when the target was last raised by the
    // additive increase.
    //
    // This is deliberately NOT `last_change_time_`.  That clock is
    // anchored on *any* change of the target, a decrease included, and
    // the additive increase measures its elapsed time against it.  On a
    // saturated link the two therefore meant different things: the
    // decrease reset the clock, and every second the link stayed
    // congested was credited to the probe that follows.
    //
    // The consequence was a single step, not a ramp.  The target sat at
    // 800 kbps for 5.7 s while a quarter of the packets were dropped,
    // and the first clean report then computed 5.7 s of additive
    // increase in one go and jumped the target from 799 998 bps to
    // 1 085 200 bps — 36 % — straight back into the wall it had just
    // been throttled away from.  (The saturated-link benchmark's
    // `estimate_did_not_climb_while_congested` invariant is the guard;
    // see `tools/benchmark_saturation.py`.)
    //
    // The probe clock advances only on a raise, so the time the link
    // spent congested is simply not credit: the first clean report
    // after a congestion episode is credited with the time since the
    // *last raise*, which is the time the probe actually ran.
    std::optional<core::TimePoint> last_probe_time_;

    plugins::BweEstimate::Reason last_reason_ = plugins::BweEstimate::Reason::Initial;

    // Whether the **current** report raised the target.  Reset at the
    // start of every `on_feedback()` and set only by the branches that
    // move the target up.
    //
    // `last_reason_` cannot serve this purpose: it is sticky.  A report
    // that found the link congested and therefore held the target still
    // leaves `last_reason_` at the previous clean report's
    // `AIMDIncrease`, so a caller reading the reason would conclude the
    // congested report raised the target — the exact opposite of what
    // happened.
    bool raised_this_report_ = false;

    // The receiver's opinion, held while the `change_interval` bound
    // forbids adopting it.
    //
    // A REMB is the receiver's estimate of the **maximum** bitrate the
    // path currently sustains (ADR-018 Decision 3): it is a hint about
    // capacity, not an observation of the current state.  Two things
    // follow from that:
    //
    // * It may raise the estimate and may never lower it — so it is
    //   compared against **both** the smoothed value and the current
    //   target before it is adopted.
    // * It is a **raise**, and `change_interval` bounds the interval
    //   between two consecutive bitrate changes of *any* kind.  A REMB
    //   that arrives too soon after the last change is therefore
    //   **deferred**, not discarded: the receiver's opinion does not
    //   expire because the estimator was busy, and dropping it would
    //   make the estimator ignore the receiver until the peer happened
    //   to send another one.
    //
    // Zero means "no opinion pending" — a REMB of zero is below the
    // floor and is clamped to `min_bitrate_bps` anyway, so the zero
    // carries no information.
    std::uint32_t pending_remb_bps_ = 0;

    // The loss criterion (the threshold, the resolution rule and the
    // edge trigger's memory).
    //
    // It lives in `loss_criterion.hpp` because the Goog-CC front-end
    // must judge exactly the same thing: a front-end is a *choice* the
    // host makes, and switching between them must not change what the
    // estimator believes about the link.
    //
    // Loss-event detection (RFC 5348 §5.2 — AIMD applies the
    // multiplicative decrease *once per loss event*, not once per
    // feedback with loss>0).  A "loss event" is the rising-edge
    // transition from clean to lossy.  We latch `loss_event_pending_`
    // on that rising edge and clear it once the decrease has fired or
    // the network returns to clean.
    //
    // Without this latch the original code applied the multiplicative
    // decrease on every RTCP feedback that reported loss>0; persistent
    // loss would drop the rate geometrically to zero.  With the latch the
    // decrease fires exactly once per observed congestion event and the
    // increase phase resumes after the cooldown.
    detail::LossCriterion loss_criterion_;
    bool loss_event_pending_ = false;

    enum class State {
        kIncrease,  // probing, no recent loss
        kDecrease,  // loss detected, backing off
    };
    State state_ = State::kIncrease;

    // Time we entered decrease state
    std::optional<core::TimePoint> decrease_start_;

    // The transport-cc delay trend (ADR-018 Decision 4).  Only the
    // transport-cc path feeds it; the loss/RTT path has no arrival
    // series to offer.
    detail::ArrivalTrend arrival_trend_;

    /// Apply a multiplicative decrease.
    ///
    /// The baseline of the arrival trend is dropped whenever the target
    /// moves: the send spacing follows the target, so the baseline we
    /// just compared against describes a different operating point now.
    /// Keeping it would turn our own action into a congestion signal.
    void decrease_to(std::uint32_t new_rate, core::TimePoint now,
                     plugins::BweEstimate::Reason reason) {
        new_rate = std::max(new_rate, config_.min_bitrate_bps);
        new_rate = std::min(new_rate, config_.max_bitrate_bps);
        if (new_rate == current_bps_) {
            // A decrease that cannot move (at floor) still consumed the
            // loss event: stamp the change clock so may_change() bounds
            // the next attempt instead of retrying every feedback.
            last_change_time_ = now;
            last_reason_ = reason;
            decrease_start_ = now;
            state_ = State::kDecrease;
            return;
        }
        current_bps_    = new_rate;
        last_reason_    = reason;
        decrease_start_ = now;
        state_          = State::kDecrease;
        // The decrease is a bitrate change, so it starts the interval
        // that bounds the next one.
        last_change_time_ = now;
        arrival_trend_.invalidate();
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
    /// the threshold and falls back — which is what a link with
    /// occasional losses looks like — retriggers the event on every
    /// crossing, and each one halved the rate.  At a transport-cc
    /// cadence of 100 ms that is five halvings per second: the estimate
    /// reached the floor in one second, and the "one decrease per loss
    /// event" rule (RFC 5348 §5.2) did not bound it, because every
    /// crossing *was* a new event.
    ///
    /// The interval check makes the rate of change of the target
    /// bounded, which is what the configuration says it is.
    bool may_change(core::TimePoint now) const {
        if (!last_change_time_.has_value() || config_.change_interval.count() <= 0) {
            return true;
        }
        const auto elapsed =
            std::chrono::duration_cast<core::Milliseconds>(now - *last_change_time_);
        return elapsed.count() >= config_.change_interval.count();
    }

    void on_feedback(plugins::BweFeedback feedback) {
        // Whether *this* report raised the target.  It is reset on
        // every report and set only by the branches that actually move
        // the target up, so it answers the per-report question that
        // `last_reason_` cannot: `last_reason_` is sticky, so a report
        // that held the target still (because the link was congested)
        // carries the previous clean report's `AIMDIncrease`.
        raised_this_report_ = false;

        // ---- Loss event detection (P1#7 fix) --------------------------------
        //
        // Edge-triggered: a "loss event" fires when the loss rate crosses the
        // threshold from below.  Subsequent feedback samples at the same or
        // higher loss rate do NOT retrigger the decrease — only one
        // multiplicative decrease per event (RFC 5348 §5.2 — TFRC's loss
        // event, whose stated reason is that "TCP ... typically only
        // performs one halving of the congestion window during any single
        // RTT").
        //
        // The criterion itself lives in `loss_criterion.hpp`, because the
        // Goog-CC front-end must judge exactly the same thing: a
        // front-end is a choice the host makes, and switching between
        // them must not change what the estimator believes about the
        // link.  It judges the **windowed** ratio (RFC 8698 §5.1.2:
        // measured over an observation window, LOGWIN, and exponentially
        // smoothed, ALPHA) when the feedback carries it, and it adds the
        // condition that gives the criterion its resolution back — the
        // loss must be more than a single packet.
        const detail::LossCriterion::Verdict loss_verdict =
            loss_criterion_.judge(feedback);
        const double judged_loss_rate = loss_verdict.rate;
        const bool is_loss_now = loss_verdict.lossy;

        if (loss_verdict.rising_edge) {
            loss_event_pending_ = true;
        }

        // ---- The congested time is not probe time --------------------------
        //
        // The additive increase measures its elapsed time against the
        // **probe clock** (`last_probe_time_`).  While the link is
        // congested the probe does not run — the multiplicative
        // decrease owns the rate — so the time the link spends
        // congested must not be credited to the probe that follows.
        //
        // The clock is therefore advanced to *now* on every congested
        // report: the stretch is discarded, not carried.  Carrying it
        // is what turned a congestion episode into a single large step:
        // the target sat still for 5.7 s while a quarter of the packets
        // were dropped, and the first clean report then computed 5.7 s
        // of increase in one go and jumped the target by 36 % — straight
        // back into the wall it had just been throttled away from.
        //
        // This is the substantive half of the fix; the per-report
        // `raised_target` verdict is the half that lets the benchmark
        // *see* it.
        if (is_loss_now) {
            last_probe_time_ = feedback.timestamp;
        }
        // Clear the latch on a clean (sub-low) feedback so a future loss
        // event retriggers the decrease path.
        if (loss_verdict.falling_edge) {
            loss_event_pending_ = false;
        }

        // ---- The transport-cc delay trend (ADR-018 Decision 4) --------------
        //
        // The arrival series is the one signal that loss-based feedback
        // cannot produce: the growth of the inter-arrival spacing says a
        // queue is building up in front of the bottleneck, which is
        // congestion *before* the packets start being dropped.
        //
        // The trend is only read from a transport-cc sample: the loss/RTT
        // path carries no arrival series, and a sample of another kind
        // breaks the continuity of the observation, so the baseline is
        // dropped (it describes an operating point we stopped watching).
        bool delay_overuse = false;
        if (feedback.signal_source == plugins::NetFeedbackSource::kTransportCc) {
            const detail::ArrivalTrend::Sample sample =
                arrival_trend_.update(feedback.arrival_deltas_ms);
            delay_overuse = sample.overuse;
            if (sample.overuse) {
                bwe_debug("BWE: transport-cc delay trend: spacing %.2f ms "
                         "vs baseline %.2f ms",
                         sample.spacing_ms, sample.baseline_ms);
            }
        } else {
            arrival_trend_.invalidate();
        }

        // ---- REMB override (P1#7 fix: skip during loss events) ------------
        // REMB during an active loss event is suspect (the receiver's
        // estimate is also stale), so we ignore REMB while a decrease is
        // pending and let the loss-event path own the rate update.
        //
        // The `loss_event_pending_` latch is **not** enough on its own.
        // It is edge-triggered: it is set when the loss rate crosses the
        // threshold from below, and cleared as soon as the multiplicative
        // decrease has been applied.  So the *second* still-lossy report
        // arrives with the latch already down, and the REMB override
        // would adopt the receiver's (stale, higher) estimate and walk
        // the sender straight back into the wall it had just been
        // throttled away from.  That is the same defect the additive
        // increase had, in the same place in the loop -- a raise gated
        // on a transient state rather than on the state of the link.
        //
        // The guard is therefore the link itself: a REMB is only adopted
        // on a report that said there was **no** loss.  While the link is
        // still lossy, the multiplicative decrease owns the rate.
        //
        // ---- And the raise is a *change*, so it observes the interval ------
        //
        // The REMB override is a **raise**, and `change_interval` is
        // documented as "the minimum interval between two consecutive
        // bitrate changes" — *any* change.  The override did not consult
        // it: the branch above fired on every clean report that carried
        // a REMB, and every one of them moved the target to the
        // receiver's number.  A peer that sends REMB every 50 ms therefore
        // moved the target 20 times per second, and the bound that had
        // just been added to the *loss* path was worth nothing on the
        // *raise* path.
        //
        // The consequence is the same shape as the loss path's: the
        // decrease was bounded, the raise was not, so the estimate
        // oscillated at the receiver's cadence with the
        // `change_interval` doing nothing.  And a REMB that is *not*
        // adopted is not a REMB that is forgotten: the receiver's
        // opinion is still valid, so the deferred REMB is **latched** and
        // applied as soon as the interval has passed.  Dropping it would
        // make the estimator ignore the receiver for the rest of the
        // report interval; latching it keeps the receiver's opinion
        // without letting it bypass the bound.
        if (feedback.remb_bps.has_value() && !loss_event_pending_ &&
            !delay_overuse && !is_loss_now) {
            std::uint32_t remb = *feedback.remb_bps;
            // Apply trust factor and clamp
            remb = static_cast<std::uint32_t>(remb * kRembTrustFactor);
            if (remb > config_.max_bitrate_bps) remb = config_.max_bitrate_bps;
            if (remb < config_.min_bitrate_bps) remb = config_.min_bitrate_bps;

            // Remember the receiver's opinion.  It is kept even when it
            // cannot be adopted yet, because "the interval has not
            // passed" is not "the receiver is wrong" — and a REMB that
            // is dropped is a REMB the estimator will not see again
            // until the peer sends another one.
            pending_remb_bps_ = remb;

            // If REMB suggests we should go higher, adopt it — subject
            // to the same interval bound as every other change.
            //
            // The candidate must clear **both** the smoothed value and
            // the current target.  `smoothed_bps_` alone was not
            // enough: the smoothed value is an exponentially weighted
            // average that trails the current target, so after a
            // multiplicative decrease the smoothed value was still
            // *above* the target, and a REMB between the two passed the
            // `remb > smoothed_bps_` test — the override then set the
            // target to a number **below** the target the decrease had
            // just installed.  A "raise" that lowers the target is not a
            // raise, and it undid the congestion response it was
            // supposed to respect.
            if (remb > smoothed_bps_ && remb > current_bps_) {
                if (may_change(feedback.timestamp)) {
                    current_bps_  = remb;
                    last_reason_  = plugins::BweEstimate::Reason::REMBOverride;
                    raised_this_report_ = true;
                    // The target jumped: the send spacing follows it, so the
                    // arrival-trend baseline describes a different operating
                    // point now.
                    arrival_trend_.invalidate();
                    // A raise is a change: it starts the interval that
                    // bounds the next one, and it is the end of the
                    // probe's run (the probe's elapsed time is measured
                    // against this clock, so a REMB raise consumes the
                    // probe time rather than letting the additive
                    // increase claim it on top).
                    last_change_time_ = feedback.timestamp;
                    last_probe_time_   = feedback.timestamp;
                    pending_remb_bps_  = 0;
                    bwe_debug("BWE: REMB override: %u bps", remb);
                }
                // Otherwise the raise is deferred, not dropped: the
                // latch above holds it until the interval has passed.
            }
        }

        // ---- Apply multiplicative decrease on loss event -------------------
        //
        // The decrease is bounded by `change_interval`, like every other
        // bitrate change: the configuration says "the minimum interval
        // between two consecutive bitrate changes", and the loss event
        // is edge-triggered on the loss *rate* crossing the threshold.
        // A link whose loss rate crosses the threshold and falls back
        // retriggers the event on every crossing, so without the bound
        // the estimate could be halved several times per second.
        if (loss_event_pending_ && may_change(feedback.timestamp)) {
            // Compute new rate and clamp.
            const std::uint32_t new_rate = static_cast<std::uint32_t>(
                current_bps_ * config_.decrease_factor);
            const std::uint32_t before = current_bps_;

            decrease_to(new_rate, feedback.timestamp,
                        plugins::BweEstimate::Reason::AIMDDecrease);

            if (current_bps_ != before) {
                bwe_debug("BWE: loss event (rate %.1f%%, was %.1f%%), "
                         "decreased to %u bps",
                         judged_loss_rate * 100.0,
                         loss_verdict.previous_rate * 100.0, current_bps_);
            }
            // One decrease per loss event — clear the latch so a second
            // feedback at the same loss rate does not decrease again.
            loss_event_pending_ = false;
        } else if (delay_overuse) {
            // ---- The delay trend: congestion before loss ------------------
            //
            // The spacing grew: a queue is building up in front of the
            // bottleneck.  This is congestion that has not become loss
            // yet, so it gets the same multiplicative decrease — but it is
            // reported separately, because a delay-driven back-off and a
            // loss-driven one need different diagnoses.
            //
            // It is not bounded by `change_interval`: a rising delay is
            // fresh congestion information and must be acted on when it
            // arrives, not held back until the probe clock allows.
            const std::uint32_t new_rate = static_cast<std::uint32_t>(
                current_bps_ * config_.decrease_factor);
            const std::uint32_t before = current_bps_;

            decrease_to(new_rate, feedback.timestamp,
                        plugins::BweEstimate::Reason::TransportCcDelay);

            if (current_bps_ != before) {
                bwe_debug("BWE: transport-cc delay trend, decreased to %u bps",
                         current_bps_);
            }
        } else if (loss_event_pending_) {
            // A loss event is pending but the target moved too recently:
            // the event is kept pending and fires as soon as the
            // interval has passed.  Dropping it would lose the
            // congestion signal entirely, and applying it now would
            // break the bound the configuration states.
            bwe_debug("BWE: loss event deferred (the target moved %d ms ago)",
                     last_change_time_.has_value()
                         ? static_cast<int>(std::chrono::duration_cast<
                               core::Milliseconds>(feedback.timestamp -
                                                   *last_change_time_)
                                                 .count())
                         : 0);
        } else {
            // ---- No loss event: cooldown check + additive increase ---------
            //
            // The additive increase is a **probe**, and a probe is only
            // meaningful on a link that is actually clean.  When the
            // link is *still* lossy — the loss rate stays above the
            // threshold — the estimate must hold its value: the
            // multiplicative decrease already fired for this congestion
            // event, and raising the target again would walk the sender
            // back into the wall it just hit.
            //
            // Without this guard the AIMD front-end behaved like a
            // single-step correction: one halving, then a slow climb
            // back to (and past) the original rate while a fifth of the
            // packets were still being dropped.  The Goog-CC front-end
            // already carried this guard (`!is_lossy`); the two
            // estimators therefore disagreed under exactly the condition
            // that matters.
            //
            // The **cooldown** is not the guard: it only bounds how long
            // the decrease state lasts, and it expires on a clock, not
            // on the state of the link.
            if (state_ == State::kDecrease) {
                // Was decreasing, check if cooldown passed.
                constexpr core::Milliseconds kDecreaseCooldown{500};
                if (decrease_start_.has_value() &&
                    feedback.timestamp - *decrease_start_ >= kDecreaseCooldown) {
                    state_ = State::kIncrease;
                    bwe_debug("BWE: cooldown complete, resuming increase");
                }
            }

            if (state_ == State::kIncrease && !is_loss_now) {
                // Additive increase: add increase_bps proportional to elapsed time.
                //
                // The elapsed time is measured against the **probe
                // clock** (`last_probe_time_`), not against
                // `last_change_time_`.  The two differ exactly when it
                // matters: a decrease resets `last_change_time_`, so
                // measuring against it credits the whole congested
                // episode to the probe that follows it.  On a saturated
                // link that turned a 5.7 s congestion episode into a
                // single 36 % jump in the target — the estimator walked
                // straight back into the wall it had just been
                // throttled away from.  The probe clock advances only
                // on a raise, so the time the link spent congested is
                // simply not credit.
                if (last_probe_time_.has_value()) {
                    const auto elapsed = feedback.timestamp - *last_probe_time_;
                    const auto elapsed_ms =
                        std::chrono::duration_cast<core::Milliseconds>(elapsed).count();

                    if (elapsed_ms >= config_.change_interval.count()) {
                        const double increase_amount =
                            (static_cast<double>(elapsed_ms) / 1000.0) * config_.increase_bps;

                        std::uint32_t new_rate = current_bps_ +
                            static_cast<std::uint32_t>(increase_amount);

                        // Also consider per-RTT increase (CC-style boost).
                        if (feedback.rtt.count() > 0) {
                            const double rtt_factor =
                                static_cast<double>(feedback.rtt.count()) / 1000.0;  // seconds
                            const double rtt_increase =
                                current_bps_ * kIncreasePerRtt * rtt_factor;
                            new_rate += static_cast<std::uint32_t>(rtt_increase);
                        }

                        new_rate = std::min(new_rate, config_.max_bitrate_bps);

                        if (new_rate > current_bps_) {
                            current_bps_    = new_rate;
                            last_reason_    = plugins::BweEstimate::Reason::AIMDIncrease;
                            raised_this_report_ = true;
                            last_change_time_ = feedback.timestamp;
                            last_probe_time_   = feedback.timestamp;
                            bwe_debug("BWE: increased to %u bps", current_bps_);
                        }
                    }
                } else {
                    // The first probe: seed the clock, and the change
                    // clock with it (the target has not moved, but the
                    // change-interval bound is measured from here).
                    last_probe_time_ = feedback.timestamp;
                    last_change_time_ = feedback.timestamp;
                }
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
        // the link was congested is therefore applied on a clean report
        // — and if the link is *still* congested on this report, the
        // pending opinion is dropped, because the receiver's estimate
        // was made against a path that has since changed.
        if (pending_remb_bps_ > 0 && !is_loss_now && !delay_overuse &&
            may_change(feedback.timestamp)) {
            const std::uint32_t remb = pending_remb_bps_;
            if (remb > smoothed_bps_ && remb > current_bps_) {
                current_bps_  = remb;
                last_reason_  = plugins::BweEstimate::Reason::REMBOverride;
                raised_this_report_ = true;
                arrival_trend_.invalidate();
                last_change_time_ = feedback.timestamp;
                last_probe_time_   = feedback.timestamp;
                bwe_debug("BWE: REMB override (deferred): %u bps", remb);
            }
            pending_remb_bps_ = 0;
        } else if (is_loss_now || delay_overuse) {
            // The link is congested: the receiver's opinion was made
            // against a path we have since changed, so it does not carry
            // over.
            pending_remb_bps_ = 0;
        }

        // ---- Smoothing ---------------------------------------------------
        smoothed_bps_ = static_cast<std::uint32_t>(
            config_.smoothing_alpha * current_bps_ +
            (1.0 - config_.smoothing_alpha) * smoothed_bps_);

        last_update_time_ = feedback.timestamp;
        // The criterion remembers the verdict (the edge trigger's
        // memory and the ratio it judged on); there is nothing else to
        // store here.
    }

    plugins::BweEstimate estimate() const {
        plugins::BweEstimate e;
        e.target_bitrate_bps = smoothed_bps_;
        // Pacing slightly higher for burst smoothing
        e.pacing_bitrate_bps = static_cast<std::uint32_t>(smoothed_bps_ * 1.1);
        if (e.pacing_bitrate_bps > config_.max_bitrate_bps) {
            e.pacing_bitrate_bps = config_.max_bitrate_bps;
        }
        e.timestamp = last_update_time_.value_or(core::SteadyClock::now());
        e.reason = last_reason_;
        e.raised_target = raised_this_report_;
        return e;
    }

    void update_config(plugins::BweConfig config) {
        // Sanitise before the clamp below: `std::clamp` requires
        // `min <= max`, and a host is free to hand us the other order.
        config_ = plugins::sanitise(config);
        // Clamp current values to new limits
        current_bps_ = std::clamp(current_bps_,
                                  config_.min_bitrate_bps,
                                  config_.max_bitrate_bps);
        smoothed_bps_ = std::clamp(smoothed_bps_,
                                   config_.min_bitrate_bps,
                                   config_.max_bitrate_bps);
    }

    plugins::BweConfig config() const { return config_; }

    void reset() {
        current_bps_ = config_.initial_bitrate_bps;
        smoothed_bps_ = config_.initial_bitrate_bps;
        last_update_time_ = std::nullopt;
        last_change_time_ = std::nullopt;
        last_probe_time_ = std::nullopt;
        loss_criterion_.reset();
        loss_event_pending_ = false;
        state_ = State::kIncrease;
        decrease_start_ = std::nullopt;
        last_reason_ = plugins::BweEstimate::Reason::Initial;
        raised_this_report_ = false;
        pending_remb_bps_ = 0;
        arrival_trend_.reset();
    }
};

// -----------------------------------------------------------------------------
// Bwe public interface (plugins::IBwe)
// -----------------------------------------------------------------------------

Bwe::Bwe(plugins::BweConfig config)
    : impl_(std::make_unique<Impl>(config)) {}

Bwe::~Bwe() = default;

Bwe::Bwe(Bwe&&) noexcept = default;
Bwe& Bwe::operator=(Bwe&&) noexcept = default;

const char* Bwe::name() const noexcept {
    return "nimrtc::bwe::Bwe (AIMD bandwidth estimator)";
}

plugins::Status Bwe::open() noexcept {
    return plugins::kOk;
}

void Bwe::close() noexcept {
    // No-op — Bwe holds no external resources.
}

void Bwe::on_feedback(plugins::BweFeedback feedback) noexcept {
    impl_->on_feedback(feedback);
}

plugins::BweEstimate Bwe::estimate() const noexcept {
    return impl_->estimate();
}

void Bwe::update_config(plugins::BweConfig config) noexcept {
    impl_->update_config(config);
}

plugins::BweConfig Bwe::config() const noexcept {
    return impl_->config();
}

void Bwe::reset() noexcept {
    impl_->reset();
}

} // namespace nimrtc::bwe
