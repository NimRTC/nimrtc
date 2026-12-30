/**
 * @file nimrtc/plugins/bwe.hpp
 * @brief IBwe — pluggable Bandwidth Estimation interface (NimRTC §2.5 / §6).
 *
 * BWE controls the sender's outbound bitrate target. Implementations react to
 * loss / RTT / REMB feedback and produce a target + pacing bitrate that the
 * engine's scheduler + codec consume.
 *
 * Replace this interface to plug in:
 *   - A custom strategy (e.g. on-device BWE for embedded);
 *   - A Goog-CC compatible mainline (P3 default, see §6 / §11.5.1);
 *   - BBR (internal experiment only, NOT advertised — §6);
 *   - A passthrough / fixed-rate policy for SFU forwarding (§2.2 rule 3).
 *
 * ## Implementing a custom BWE plugin
 *
 * 1. Implement `plugins::IBwe` over your estimation algorithm.
 * 2. Register: `PluginRegistry::instance().register_bwe("my_bwe", factory);`
 * 3. Set `NimRTCEngine::Config::bwe_name = "my_bwe"` to wire it into the
 *    engine.  The engine does drive the BWE: `TransportManager` feeds every
 *    transport-cc / REMB sample into `IBwe::on_feedback()` and pushes the
 *    resulting `estimate().target_bitrate_bps` into
 *    `scheduler::on_bwe_update()` (see `transport_manager.cpp`).
 *
 * ## Thread safety
 *
 * Implementations must be safe to call from a single engine thread; they
 * do NOT need to be reentrant across threads. The P1 AIMD implementation
 * (see `nimrtc/bwe/bwe.hpp`) is fully reentrant (no shared state) but
 * later Goog-CC / BBR will likely carry a mutex.
 *
 * @note P1 — interface is stable; engine integration lands in P3 (§13).
 */

// base.hpp must be before include guard — see transport.hpp for rationale.
#include <nimrtc/core/api_version.hpp>
#include "nimrtc/plugins/base.hpp"

#ifndef NIMRTC_PLUGINS_BWE_HPP
#define NIMRTC_PLUGINS_BWE_HPP

// Stability classification: NIMRTC_API_STABLE (visual marker;
// see ADR-015 / docs/plan/v0.13-plan.md). Per-symbol sweep is
// a v0.13.x follow-up.

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include <nimrtc/core/time.hpp>   // core::TimePoint / core::Milliseconds

#include "nimrtc/plugins/net_feedback.hpp"   // NetFeedbackSource (v1.2.0 M1, F3)

namespace nimrtc::plugins {

// ---------------------------------------------------------------------------
// Configuration
// ---------------------------------------------------------------------------

/** Tunable parameters for a BWE implementation.
 *
 *  Implementations are free to ignore fields that don't apply to their
 *  algorithm (e.g. a fixed-rate BWE only reads `initial_bitrate_bps`).
 *  Field semantics follow §6. */
struct NIMRTC_API_STABLE BweConfig {
    /** Initial target bitrate (bits per second). */
    std::uint32_t initial_bitrate_bps = 1'000'000;   // 1 Mbps

    /** Hard upper cap the BWE will never exceed. */
    std::uint32_t max_bitrate_bps = 10'000'000;       // 10 Mbps

    /** Minimum floor (preserves tiny frames; protects against starvation).
     *  `0` means "unset", not "no floor": `sanitise()` turns it into the
     *  30 kbps default whenever that fits under `max_bitrate_bps`.  There is
     *  no way to ask for a floor of literally zero. */
    std::uint32_t min_bitrate_bps = 30'000;           // 30 kbps

    /** AIMD-only: additive increase per second (bps). */
    std::uint32_t increase_bps = 50'000;             // 50 kbps/s

    /** AIMD-only: multiplicative decrease factor on loss (0 < factor <= 1). */
    double decrease_factor = 0.5;

    /** Minimum interval between two consecutive bitrate changes. */
    core::Milliseconds change_interval = core::Milliseconds{200};

    /** Exponential moving average alpha (0 = no smoothing, 1 = no change). */
    double smoothing_alpha = 0.1;

    // ---------------------------------------------------------------------
    // v1.4.x Track C (C4) — additive field.  Everything above keeps its
    // meaning and its layout; an estimator that ignores this field
    // behaves exactly as before.
    // ---------------------------------------------------------------------

    /** Startup probe factor (Hystart-lite), 1.0 = off.
     *
     *  While the link has shown no congestion signal yet, a clean
     *  report may grow the target multiplicatively at this factor per
     *  second instead of the ordinary additive / 5 %-per-second probe.
     *  The first loss event or delay overuse ends the startup phase
     *  permanently.
     *
     *  The default 1.0 disables the behaviour, so a host that never
     *  touches it sees exactly today's estimates.  Opt in through the
     *  `"goog-cc-startup"` plugin id (or by setting this on a
     *  `GoogCcBwe` directly). */
    double startup_probe_factor = 1.0;

    // ---------------------------------------------------------------------
    // v1.5 (p3-googcc-trendline) — additive field.  The default keeps the
    // new behaviour, so a host that never touches it gets the trendline.
    // ---------------------------------------------------------------------

    /** Use the pre-v1.5 inter-arrival-spacing trend instead of the
     *  trendline regression for the delay signal.
     *
     *  Both are legitimate readings of the same arrival series and they
     *  disagree exactly where it matters (a reordered burst, a bursty
     *  sender), so the old one is kept selectable rather than deleted:
     *  it is what an A/B or a regression bisect needs.  The default is
     *  the trendline -- the adaptive threshold and the persistence rule
     *  are what make one estimator serve a 200 kbps control stream and a
     *  4 Mbps video stream.
     *
     *  Selectable through the `"goog-cc-legacy-trend"` plugin id. */
    bool legacy_arrival_trend = false;
};

/** Enforce `BweConfig`'s invariants on a copy, and return it.
 *
 *  ## Why this exists
 *
 *  `BweConfig` is a plain aggregate, so a host can set any field to any
 *  value, and the implementations take the result at face value.  The
 *  damage is not a wrong number -- it is undefined behaviour:
 *
 *    std::clamp(v, lo, hi)   // requires lo <= hi
 *
 *  is what `update_config()` uses to pull the running estimate into the
 *  new limits.  With `min_bitrate_bps > max_bitrate_bps` -- a typo, a
 *  unit mix-up (30'000 vs 3'000'000), two config sources merged in the
 *  wrong order -- that precondition is violated and the result is
 *  unspecified: in practice `clamp` returns whichever of the bounds the
 *  comparison chain happens to land on, so the estimate can jump to the
 *  *maximum* when the caller meant to lower the floor.
 *
 *  A NaN reaches the same place from another direction: every
 *  comparison against a NaN is false, so `min > max` never fires for it,
 *  `decrease_factor` and `smoothing_alpha` propagate NaN into the
 *  estimate, and the estimate is then NaN forever.
 *
 *  ## The rules
 *
 *  Each rule has one job, and each is written so that a NaN fails it
 *  (the comparisons are stated as `!(x >= lo)` rather than `x < lo`):
 *
 *    - `max_bitrate_bps == 0` means "unset", not "zero bandwidth": the
 *      hard cap falls back to the documented 10 Mbps default.  A literal
 *      0 would forbid any rate at all, which no caller wants.
 *    - `min_bitrate_bps > max_bitrate_bps` is resolved by lowering the
 *      **floor** to the cap, because the header calls the maximum a
 *      "hard upper cap the BWE will never exceed" -- it outranks the
 *      floor, which exists only to keep small frames alive.
 *    - `min_bitrate_bps == 0` means "unset" too, and becomes the 30 kbps
 *      default **when that fits under the cap**.  This is settled before
 *      the `initial_bitrate_bps` clamp, because the floor is what that
 *      clamp is measured against: raising the floor afterwards would
 *      leave an initial below the floor it was just promised to be
 *      inside of.
 *    - `initial_bitrate_bps` is clamped into the settled `[min, max]`.
 *    - `decrease_factor` must be in `(0, 1]`; anything else becomes 0.5.
 *    - `smoothing_alpha` must be in `[0, 1]` -- the field's own doc
 *      defines 1 as "no change", which is a legal setting; a NaN or an
 *      out-of-range value becomes the documented default 0.1.
 *    - `startup_probe_factor` must be `>= 1` (1 = off) or exactly 0;
 *      anything else becomes 1, i.e. the feature stays off rather than
 *      amplifying a bad number into the rate.
 *    - `change_interval` must be `>= 0`.
 *    - `increase_bps` is left alone: 0 genuinely means "never increase",
 *      which is a legitimate configuration.
 *
 *  Nothing here changes a config that was already sane, and the defaults
 *  are a fixed point -- `sanitise(BweConfig{}) == BweConfig{}`.
 *
 *  Callers: every `IBwe` implementation sanitises in its constructor and
 *  in `update_config()`, so a host that never calls this directly is
 *  still protected.
 */
NIMRTC_API_STABLE inline BweConfig sanitise(BweConfig cfg) noexcept {
    constexpr std::uint32_t kDefaultMaxBitrateBps = 10'000'000;
    constexpr std::uint32_t kDefaultMinBitrateBps = 30'000;

    // `0` for the cap means "unset", not "zero bandwidth".
    if (cfg.max_bitrate_bps == 0) {
        cfg.max_bitrate_bps = kDefaultMaxBitrateBps;
    }
    // The maximum is the hard cap and outranks the floor.
    if (cfg.min_bitrate_bps > cfg.max_bitrate_bps) {
        cfg.min_bitrate_bps = cfg.max_bitrate_bps;
    }
    // `0` for the floor means "unset" as well.  This has to settle *before*
    // `initial_bitrate_bps` is clamped: the floor is what the clamp is
    // measured against, so raising it afterwards would leave an initial
    // below the floor it was just promised to be inside of.  The default
    // floor is only applied when it fits under the cap, so a caller that
    // lowered the cap below 30 kbps keeps a floor at the cap.
    if (cfg.min_bitrate_bps == 0 && cfg.max_bitrate_bps >= kDefaultMinBitrateBps) {
        cfg.min_bitrate_bps = kDefaultMinBitrateBps;
    }
    // Both ends are settled now, so one clamp is enough.
    if (cfg.initial_bitrate_bps < cfg.min_bitrate_bps) {
        cfg.initial_bitrate_bps = cfg.min_bitrate_bps;
    } else if (cfg.initial_bitrate_bps > cfg.max_bitrate_bps) {
        cfg.initial_bitrate_bps = cfg.max_bitrate_bps;
    }
    // `decrease_factor`: strictly positive, at most 1.  `!(x > 0 && x <= 1)`
    // catches NaN as well.
    if (!(cfg.decrease_factor > 0.0 && cfg.decrease_factor <= 1.0)) {
        cfg.decrease_factor = 0.5;
    }
    // `smoothing_alpha`: [0, 1] -- the field's own doc says "0 = no
    // smoothing, 1 = no change", so 1 is a legal "freeze the average"
    // setting and must not be rewritten.  A NaN lands here: every
    // comparison against it is false.
    if (!(cfg.smoothing_alpha >= 0.0 && cfg.smoothing_alpha <= 1.0)) {
        cfg.smoothing_alpha = 0.1;
    }
    // `startup_probe_factor`: 0 (means "unset") or >= 1.
    if (!(cfg.startup_probe_factor == 0.0 || cfg.startup_probe_factor >= 1.0)) {
        cfg.startup_probe_factor = 1.0;
    }
    if (cfg.change_interval.count() < 0) {
        cfg.change_interval = core::Milliseconds{0};
    }
    return cfg;
}

// ---------------------------------------------------------------------------
// Feedback — input signals to BWE
// ---------------------------------------------------------------------------

/** Network / media feedback consumed by BWE.on_feedback().
 *
 *  Loss rate is the ratio over a single RTCP reporting window; RTT is the
 *  smoothed round-trip time; REMB is the receiver-reported estimate (when
 *  present, override local if higher after sanity checks). */
struct NIMRTC_API_STABLE BweFeedback {
    /** Loss rate in [0.0, 1.0]. */
    double loss_rate = 0.0;

    /** Round-trip time estimate. */
    core::Milliseconds rtt{};

    /** Receiver-reported estimate (REMB / CE / DLRR-derived). */
    std::optional<std::uint32_t> remb_bps;

    /** Monotonic timestamp of the feedback. */
    core::TimePoint timestamp;

    /** Packets received in this window. */
    std::uint32_t packets_received = 0;

    /** Packets lost in this window. */
    std::uint32_t packets_lost = 0;

    // ---------------------------------------------------------------------
    // v1.2.0 M1 (F3) — additive fields.  Everything above keeps its
    // meaning and its layout; an estimator that ignores these fields
    // behaves exactly as before.
    // ---------------------------------------------------------------------

    /** Which receiver-side signal produced this sample.
     *
     *  Before v1.2.0 the feedback carried no discriminator, so an
     *  estimator could not tell a loss-driven sample from a REMB-driven
     *  one.  ADR-018 makes the driving signal explicit; the default is
     *  `kLossRtt`, which is what the pre-v1.2.0 behaviour corresponded
     *  to. */
    NetFeedbackSource signal_source = NetFeedbackSource::kLossRtt;

    /** The per-packet arrival deltas of a transport-cc feedback, in
     *  milliseconds.  Empty when the sample does not come from
     *  transport-cc.
     *
     *  This is the **delay signal**: the growth of the inter-arrival
     *  spacing says a queue is building up in front of the bottleneck,
     *  which is congestion before it becomes loss (ADR-018 Decision 4).
     *  An estimator that ignores this field treats transport-cc as a
     *  loss counter and loses the reason the signal is preferred. */
    std::vector<double> arrival_deltas_ms;

    /** The size of each acknowledged packet, in bytes, when the sender's
     *  packet-size table is available.  Empty otherwise — the engine does
     *  not keep a per-sequence-number size table yet, so this stays empty
     *  until the pacing / send-side accounting lands (v1.2.0 M3 / M5). */
    std::vector<std::uint32_t> packet_sizes_bytes;

    /** The first sequence number the feedback acknowledges. */
    std::uint16_t ack_base_seq = 0;

    /** How many sequence numbers the feedback acknowledges. */
    std::uint16_t ack_seq_span = 0;

    // ---------------------------------------------------------------------
    // v1.4.x — additive fields for the windowed loss ratio.  Everything
    // above keeps its meaning and its layout; an estimator that ignores
    // these fields behaves exactly as before.
    // ---------------------------------------------------------------------

    /** The transport-cc loss ratio, measured over an observation window
     *  and exponentially smoothed.
     *
     *  RFC 8698 §5.1.2 measures the loss ratio over a window (LOGWIN) and
     *  smooths it (ALPHA).  `loss_rate` above is the *per-feedback*
     *  ratio: it is what the peer said about one feedback, and it is
     *  still reported because it is the raw observation.
     *
     *  The windowed ratio is the one a threshold judgement belongs on.
     *  One lost packet in a feedback that carries two packets is a 50 %
     *  per-feedback ratio but a single event in the window — and the
     *  difference between those two readings is the difference between
     *  "halve the bitrate" and "do nothing".
     *
     *  Meaningful only when `has_windowed_loss_rate` is true. */
    double windowed_loss_rate = 0.0;

    /** True once `windowed_loss_rate` is meaningful (the observation
     *  window is full).
     *
     *  A ratio measured over a partial window is not comparable to a
     *  threshold expressed for a full one, so the estimator keeps its
     *  previous judgement rather than deciding on a half-window. */
    bool has_windowed_loss_rate = false;

    /** The number of packets lost **inside the observation window**.
     *
     *  The ratio above has a resolution of 1/N — one packet in twenty
     *  is 5 %, and twenty packets out of a hundred is 20 %, and a
     *  threshold expressed in percent crosses both.  A ratio therefore
     *  cannot tell "one packet was jittered" from "a fifth of the
     *  window was dropped", and the two deserve different answers: one
     *  costs a moment of blur, the other is congestion.
     *
     *  The count is the number that tells them apart, so it is reported
     *  next to the ratio and the estimator judges **both**: the ratio
     *  must be over the threshold *and* the count must be more than a
     *  single lost packet.
     *
     *  Meaningful only when `has_windowed_loss_rate` is true. */
    std::uint32_t windowed_packets_lost = 0;

    /** The number of packets **accounted** inside the observation window
     *  (received + lost) — the N the ratio's resolution is measured
     *  against.
     *
     *  Meaningful only when `has_windowed_loss_rate` is true. */
    std::uint32_t windowed_packets_total = 0;
};

// ---------------------------------------------------------------------------
// Estimate — output of BWE
// ---------------------------------------------------------------------------

/** Latest bandwidth estimate + observability metadata. */
struct NIMRTC_API_STABLE BweEstimate {
    /** Target egress bitrate (bps) the sender should aim for. */
    std::uint32_t target_bitrate_bps = 0;

    /** Pacing bitrate (bps) — may be slightly higher than target to
     *  smooth bursts; the scheduler uses this for `allowed_per_drain_`. */
    std::uint32_t pacing_bitrate_bps = 0;

    /** Timestamp when this estimate was produced. */
    core::TimePoint timestamp;

    /** Why the most recent change happened (for telemetry / observability). */
    enum class Reason {
        Initial,      // first estimate after construction / reset
        AIMDIncrease, // additive increase phase (no loss)
        AIMDDecrease, // multiplicative decrease on loss
        REMBOverride, // receiver estimate higher than ours
        RttIncrease,  // RTT spike suggests congestion
        /** The transport-cc arrival series says the queue is growing
         *  (ADR-018 Decision 4): the inter-arrival spacing rose beyond
         *  its baseline, which is congestion before it becomes loss. */
        TransportCcDelay,
    };
    Reason reason = Reason::Initial;

    // ---------------------------------------------------------------------
    // v1.4.x — additive field: what *this* estimate's report did.
    // ---------------------------------------------------------------------

    /** True when the target was **raised** by the report that produced
     *  this estimate.
     *
     *  `reason` above answers "why is the target what it is", and it is
     *  **sticky**: it names the last *change*, so it survives a report
     *  that changed nothing.  A caller that wants to know whether a
     *  particular report raised the target cannot get that answer from
     *  `reason` — a report that found the link congested and therefore
     *  held the target still carries the previous clean report's
     *  `AIMDIncrease`, which reads as a raise that never happened.
     *
     *  This field is that answer, and it is exact: it is set only when
     *  the target actually moved up during the report.
     *
     *  False on every other report — including one that *held* the
     *  target on a congested link, which is the case that matters. */
    bool raised_target = false;
};

// ---------------------------------------------------------------------------
// IBwe
// ---------------------------------------------------------------------------

/** Pluggable bandwidth estimator.
 *
 *  Implementations are pure consumers of feedback signals — they do NOT
 *  send packets or own pacing timers. The caller (engine / scheduler)
 *  owns the wire side and decides how to act on the estimate. */
class NIMRTC_API_STABLE IBwe : public IPlugin {
public:
    ~IBwe() override = default;

    // IPlugin -----------------------------------------------------------
    const char* name() const noexcept override = 0;
    Status      open() noexcept override = 0;
    void        close() noexcept override = 0;

    // BWE contract --------------------------------------------------------

    /** Inject a feedback sample. Idempotent w.r.t. estimate(). */
    virtual void on_feedback(BweFeedback feedback) noexcept = 0;

    /** Latest estimate snapshot. */
    virtual BweEstimate estimate() const noexcept = 0;

    /** Live reconfigure. Thread-safety: caller guarantees no concurrent
     *  calls with on_feedback() / estimate(). */
    virtual void update_config(BweConfig config) noexcept = 0;

    /** Current configuration (as last set via ctor or update_config). */
    virtual BweConfig config() const noexcept = 0;

    /** Reset internal state (e.g. on stream restart). */
    virtual void reset() noexcept = 0;
};

// ---------------------------------------------------------------------------
// Factory
// ---------------------------------------------------------------------------

/** Factory for BWE implementations. */
class NIMRTC_API_STABLE IBweFactory {
public:
    virtual ~IBweFactory() = default;
    virtual std::string_view id()          const noexcept = 0;
    virtual std::string_view display_name()const noexcept = 0;

    /** Create a new BWE instance with the given initial config. */
    virtual IBwe* create(BweConfig config) const = 0;
};

/** Template helper — creates a factory that owns a BWE type T. */
template<class T>
class NIMRTC_API_STABLE SimpleBweFactory : public IBweFactory {
    std::string_view id_;
    std::string_view name_;
public:
    explicit SimpleBweFactory(std::string_view id,
                              std::string_view name) noexcept
        : id_(id), name_(name) {}

    std::string_view id()          const noexcept override { return id_; }
    std::string_view display_name()const noexcept override { return name_; }
    IBwe* create(BweConfig config) const override {
        return new T(translate_config_(config));
    }

private:
    /** Forward a plugins::BweConfig to the concrete module's config type.
     *  For the AIMD default, both shapes are identical (see
     *  modules/bwe/include/nimrtc/bwe/bwe.hpp) — we forward through a
     *  cast when layouts match. */
    static auto translate_config_(BweConfig cfg) {
        // The plugin and module configs share the exact same field layout
        // (both defined in this header ecosystem). Implementations that
        // diverge (e.g. Goog-CC) wrap their own config class; their
        // adapter's create() does the translation explicitly.
        return cfg;
    }
};

} // namespace nimrtc::plugins
#endif // NIMRTC_PLUGINS_BWE_HPP
