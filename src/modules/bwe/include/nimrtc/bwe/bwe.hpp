/**
 * @file nimrtc/bwe/bwe.hpp
 * @brief Bandwidth Estimator — concrete AIMD implementation (P1).
 *
 * Public API: this header re-exports `nimrtc::plugins::BweConfig /
 * BweFeedback / BweEstimate / IBwe / IBweFactory` so callers that link
 * only `nimrtc::bwe` see the same types everyone else sees. The concrete
 * default implementation is `nimrtc::bwe::Bwe`, which inherits from
 * `nimrtc::plugins::IBwe`.
 *
 * ## Algorithm
 *
 * AIMD (Additive Increase Multiplicative Decrease). P1 baseline:
 *   - No loss  -> increase bitrate by `increase_bps` per second.
 *   - Loss     -> multiply bitrate by `decrease_factor`.
 *   - REMB higher than local -> trust receiver (sanity-clamped).
 *   - EMA smoothing to avoid oscillation.
 *
 * v1.2.0 M1/M2 (ADR-018): when the driving signal is transport-cc, the
 * arrival series becomes the congestion signal, and a growing delay
 * triggers the same multiplicative decrease a loss event triggers.  That
 * signal is the one loss-based feedback cannot produce, and without it the
 * "prefer transport-cc" policy would be decorative.
 *
 * v1.5 (`p3-googcc-trendline`): `GoogCcBwe` reads that series with a
 * least-squares trendline (the delay gradient) and an overuse detector
 * whose threshold adapts to the link's noise and to the target bitrate.
 * The AIMD front-end keeps the simpler inter-arrival-spacing trend; the
 * pre-v1.5 criterion stays selectable for the Goog-CC front-end through
 * `plugins::BweConfig::legacy_arrival_trend` (plugin id
 * `"goog-cc-legacy-trend"`).
 *
 * P3: Goog-CC compatible mainline exists as a **selectable** front-end
 * (`NimRTCEngine::Config::bwe_name = "goog-cc"`).  It is not the default:
 * the engine default stays `"aimd"` (`engine.hpp`, `profiles.hpp`,
 * `bwe_plugin.cpp`), because the comparison did not justify flipping it —
 * see `docs/benchmarks/v1.4.3-bwe-default-decision.md`.  BBR stays internal
 * experiment.
 *
 * Design notes:
 *   - BWE is a pure consumer of feedback signals. It does NOT send packets.
 *   - All estimates are bits per second (bps).
 *   - The class is reentrant (no shared state) — concurrent calls from a
 *     single engine thread are safe.
 */

#pragma once


// Stability classification: NIMRTC_API_STABLE (visual marker;
// see ADR-015 / docs/plan/v0.13-plan.md). Per-symbol sweep is
// a v0.13.x follow-up.
#include <nimrtc/core/api_version.hpp>
#include <cstdint>
#include <memory>

#include <nimrtc/plugins/bwe.hpp>   // pulls BweConfig / BweFeedback / BweEstimate / IBwe

// Re-export plugin types under nimrtc::bwe:: for backwards-compatibility
// (callers can keep writing `bwe::Config`, `bwe::Feedback`, etc.).
//
// `plugins::IBwe` is re-exported via a using-declaration (not a type alias)
// so that `bwe::IBwe` and `plugins::IBwe` are *the same type* — preserving
// identity across translation units, which matters for explicit
// `dynamic_cast` and template type deduction.
namespace nimrtc::bwe {
    using NIMRTC_API_STABLE Config   = plugins::BweConfig;
    using NIMRTC_API_STABLE Feedback = plugins::BweFeedback;
    using NIMRTC_API_STABLE Estimate = plugins::BweEstimate;
    using plugins::IBwe;        // <-- using-declaration (single source of truth)
}

// =============================================================================
// nimrtc::bwe — concrete default implementation
// =============================================================================
namespace nimrtc::bwe {

// ---------------------------------------------------------------------------
// Bwe — AIMD default (P1)
// ---------------------------------------------------------------------------

/** AIMD bandwidth estimator — implements `plugins::IBwe`.
 *
 *  Used by the default `"aimd"` plugin id. Goog-CC compatible mainline
 *  (P3) will replace this as the default; the existing tests in
 *  `modules/bwe/tests/test_bwe.cpp` must continue to pass for the new
 *  default.
 */
class NIMRTC_API_STABLE Bwe final : public plugins::IBwe {
public:
    /** Construct with a BweConfig (defaults match the plugin header). */
    explicit Bwe(plugins::BweConfig config = {});
    ~Bwe() override;

    Bwe(const Bwe&)            = delete;
    Bwe& operator=(const Bwe&) = delete;
    Bwe(Bwe&&)                 noexcept;
    Bwe& operator=(Bwe&&)      noexcept;

    // plugins::IPlugin ---------------------------------------------------
    const char* name() const noexcept override;
    plugins::Status open() noexcept override;
    void close() noexcept override;

    // plugins::IBwe -----------------------------------------------------
    void on_feedback(plugins::BweFeedback feedback) noexcept override;
    plugins::BweEstimate estimate() const noexcept override;
    void update_config(plugins::BweConfig config) noexcept override;
    plugins::BweConfig config() const noexcept override;
    void reset() noexcept override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// ---------------------------------------------------------------------------
// GoogCcBwe — delay + loss hybrid, opt-in (v1.1 Q1)
// ---------------------------------------------------------------------------

/** Delay-based + loss-based bandwidth estimator, opt-in via `"goog-cc"`.
 *
 *  Goog-CC mainline: the transport-cc arrival series drives a least-squares
 *  delay gradient (the trendline), and an overuse detector whose threshold
 *  adapts to the link's noise and to the target bitrate decides when the
 *  gradient means a queue rather than jitter.  Overuse must persist before
 *  it acts, so one reordered pair cannot lower the bitrate.  Loss events
 *  drive a multiplicative decrease independently, and clean feedback drives
 *  a multiplicative probe capped by the additive `increase_bps` floor.
 *  REMB override, [min, max] clamping and EMA smoothing follow the AIMD
 *  front-end so scheduler behaviour stays comparable.  The engine default
 *  stays `"aimd"`; select this backend explicitly via
 *  `EngineConfig::bwe_name = "goog-cc"`.
 *
 *  The pre-v1.5 inter-arrival-spacing criterion is kept selectable via
 *  `plugins::BweConfig::legacy_arrival_trend` (id `"goog-cc-legacy-trend"`),
 *  and the Hystart-lite startup probe via `"goog-cc-startup"`.
 */
class NIMRTC_API_UNSTABLE GoogCcBwe final : public plugins::IBwe {
public:
    explicit GoogCcBwe(plugins::BweConfig config = {});
    ~GoogCcBwe() override;

    GoogCcBwe(const GoogCcBwe&)            = delete;
    GoogCcBwe& operator=(const GoogCcBwe&) = delete;
    GoogCcBwe(GoogCcBwe&&)                 noexcept;
    GoogCcBwe& operator=(GoogCcBwe&&)      noexcept;

    // plugins::IPlugin ---------------------------------------------------
    const char* name() const noexcept override;
    plugins::Status open() noexcept override;
    void close() noexcept override;

    // plugins::IBwe -----------------------------------------------------
    void on_feedback(plugins::BweFeedback feedback) noexcept override;
    plugins::BweEstimate estimate() const noexcept override;
    void update_config(plugins::BweConfig config) noexcept override;
    plugins::BweConfig config() const noexcept override;
    void reset() noexcept override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace nimrtc::bwe
