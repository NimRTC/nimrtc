/**
 * @file src/engine/src/engine_deadman_state.hpp
 * @brief PRIVATE engine collaborator: the dead-man watchdog
 *        (plan G6, embodied-AI P0).
 *
 * ## What this is
 *
 * The state machine behind `EngineConfig::deadman_enabled`:
 *
 *   - **armed** at control-channel resolve time, so a fresh session is
 *     not tripped before the peer had a chance to send a heartbeat;
 *   - **tripped** exactly once when the peer's heartbeats have been
 *     silent for longer than the timeout;
 *   - **recovered** when a heartbeat newer than the trip arrives.
 *
 * The *judgement* is a pure function over its inputs (the state, the
 * configuration, whether the control channel is active, the last
 * heartbeat instant and the current instant), so it is testable without
 * a clock.  The engine's `poll_deadman()` owns the clock, the channel
 * lookup and the host callback; this header owns only the rule.
 *
 * It lives in its own collaborator because `engine_impl.hpp` is under a
 * hard line budget (architecture remediation plan §4.3 / D1): new
 * feature state goes into a named collaborator, never into `Impl`.
 *
 * This header is PRIVATE: it is not installed and no public header
 * includes it (Layout Invariant 4).
 */
#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>

namespace nimrtc::engine::detail {

/** The watchdog's whole state. */
struct DeadmanState {
    /** The instant the watchdog was armed (engine monotonic clock). */
    std::int64_t armed_at_us = 0;
    /** True between a trip and the next recovery. */
    bool tripped = false;
    /** The trips so far (heartbeats lost → safe state). */
    std::uint64_t trips = 0;
    /** The recoveries so far (a heartbeat after a trip). */
    std::uint64_t recoveries = 0;
    /** The engine clock at the last transition (0 = none yet). */
    std::int64_t last_transition_us = 0;
};

/** What one judgement decided. */
enum class DeadmanTransition {
    kNone,
    kTripped,
    kRecovered,
};

/**
 * @brief Judge the watchdog once.
 *
 * @param s               the state (updated in place on a transition).
 * @param enabled         `EngineConfig::deadman_enabled`.
 * @param channel_active  whether the control channel is resolved: with
 *                        no heartbeat path the judgement is skipped,
 *                        because it could only produce a false trip.
 * @param timeout_ms      the timeout (0 = the 1000 ms default).
 * @param last_heartbeat  the instant the last heartbeat arrived, if any.
 * @param now_us          the current instant.
 * @return the transition this judgement produced, if any.
 */
inline DeadmanTransition judge_deadman(
    DeadmanState& s, bool enabled, bool channel_active,
    std::uint32_t timeout_ms, std::optional<std::int64_t> last_heartbeat,
    std::int64_t now_us) noexcept {
    if (!enabled || !channel_active) return DeadmanTransition::kNone;

    const std::uint32_t timeout =
        timeout_ms > 0 ? timeout_ms : 1000u;

    // The reference instant: the last heartbeat, or the arming moment
    // when none has arrived yet.
    const std::int64_t reference_us =
        last_heartbeat.has_value() ? std::max(*last_heartbeat, s.armed_at_us)
                                   : s.armed_at_us;
    const bool expired =
        now_us - reference_us > static_cast<std::int64_t>(timeout) * 1000;

    // The trip fires exactly once: `!s.tripped` is the one-shot guard.
    if (expired && !s.tripped) {
        s.tripped = true;
        ++s.trips;
        s.last_transition_us = now_us;
        return DeadmanTransition::kTripped;
    }

    // The recovery: a heartbeat arrived after the trip.
    if (!expired && s.tripped && last_heartbeat.has_value() &&
        *last_heartbeat > s.last_transition_us) {
        s.tripped = false;
        ++s.recoveries;
        s.last_transition_us = now_us;
        return DeadmanTransition::kRecovered;
    }

    return DeadmanTransition::kNone;
}

}  // namespace nimrtc::engine::detail
