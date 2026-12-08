/**
 * @file nimrtc/engine/fec_config.hpp
 * @brief The FEC protection configuration — the owner header for the
 *        v1.4 R2 (FEC) feature's configuration surface.
 *
 * ## Why this header exists
 *
 * Before v1.4 R2, every feature's configuration keys lived in
 * `EngineConfig` in `engine.hpp`.  That made `engine.hpp` the one file
 * **every** slice had to touch: the R1–R6 slices' write sets all named
 * it, so slices that the plan (§3.2) had intended to run **in parallel**
 * had to run **serially** — each one editing the same header.
 *
 * The fix is to give each feature an **owner header** and let
 * `engine.hpp` aggregate them.  A slice that changes FEC's behaviour
 * now edits `fec_config.hpp` (and its own state), and does **not** have
 * to name `engine.hpp` in its write set — so its write set can be
 * disjoint from a sibling's.
 *
 * ## The one rule: the flat fields are the source of truth
 *
 * `EngineConfig` keeps its flat `fec_scheme_name` / `fec_overhead_percent`
 * / `fec_enabled_profiles` fields — that is where callers write them
 * (`cfg.fec_scheme_name = <scheme id>`), and moving them would be a
 * **breaking** change to the public surface (ADR-015).  The grouped
 * `FecConfig` below is a **derived, read-only view** of those fields.
 *
 * The scheme id itself is **not** spelled here: the engine resolves a
 * scheme through the FEC module's seam constants, so this header stays
 * free of concrete scheme names (the R1/R2 layering criterion).
 *
 * The derivation is **one-directional** so there is never a question of
 * "which copy is newer":
 *
 *   - the **flat** fields are the only writable copy;
 *   - the **grouped** view is rebuilt from them whenever the flat
 *     fields have changed since the view was last built;
 *   - writing to the grouped view is **ignored** (and diagnosed).
 *
 * A two-way "last writer wins" rule would be a second source of truth,
 * and two sources of truth drift — the exact failure mode this refactor
 * exists to remove.
 *
 * @see docs/plan/v1.4x-loss-layers-plan.md §2 V5, §3.2.1
 * @see docs/adr/ADR-015-api-stability-policy.md
 * @see specs/slices/v1-4x-parallel-enablement.md
 */

#ifndef NIMRTC_ENGINE_FEC_CONFIG_HPP
#define NIMRTC_ENGINE_FEC_CONFIG_HPP

#include <cstdint>
#include <string>
#include <vector>

#include <nimrtc/core/api_version.hpp>

namespace nimrtc::engine {

/**
 * @brief The FEC configuration **keys** — the writable form.
 *
 * `EngineConfig` inherits from this struct, so the keys stay reachable
 * as `cfg.fec_scheme_name` — exactly where callers write them, which
 * is what keeps the public surface **additive** (ADR-015).  What
 * changed in v1.4x V5 is only **where the declaration lives**: it moved
 * out of `engine.hpp` and into this header, so a slice that changes
 * FEC's configuration no longer has to name `engine.hpp` in its write
 * set.
 *
 * The keys here are the **only writable copy**.  `FecConfig` is the
 * derived, read-only grouped view.
 *
 * @see EngineConfig
 * @see FecConfig
 */
struct NIMRTC_API_STABLE FecConfigKeys {
    /** The FEC scheme to use (empty = FEC off).
     *
     *  The engine refers to a scheme only through the `fec` module's
     *  seam constants, never by spelling the name itself. */
    std::string fec_scheme_name;  // empty = FEC off

    /** The sender's budget: the total repair bytes stay within this
     *  percentage of the protected media bytes.
     *
     *  A repair is only taken while the media alone has not saturated
     *  the scheduler's video pacing rate — when the link is tight the
     *  sender prefers *not sending* the repair over exceeding the
     *  budget.  Both bounds are enforced in the engine's FEC state. */
    std::uint8_t fec_overhead_percent = 20;  // R2-2 fixed-overhead default

    /** The connectivity profiles that switch FEC on automatically.
     *
     *  FEC activates when `fec_scheme_name` names a scheme, or — when
     *  the session's `connectivity_profile` is one of these — with the
     *  seam's default scheme. */
    std::vector<std::string> fec_enabled_profiles = {"conference",
                                                      "remote-desktop"};
};

/**
 * @brief The grouped view of the FEC protection configuration.
 *
 * FEC protects a group of outbound video packets with a separate repair
 * packet, recovered by the peer from the FEC stream.  It is **off by
 * default**: with an empty scheme name the engine protects nothing.
 *
 * This is a **read-only view**.  Populate `EngineConfig`'s flat
 * `fec_scheme_name` / `fec_overhead_percent` / `fec_enabled_profiles`
 * fields; the engine derives this struct from them.  Assigning to a
 * field of this struct has no effect.
 *
 * @see EngineConfig::fec_scheme_name
 * @see EngineConfig::fec_overhead_percent
 * @see EngineConfig::fec_enabled_profiles
 */
struct NIMRTC_API_STABLE FecConfig {
    /** The FEC scheme to use (empty = FEC off).
     *
     *  The engine refers to a scheme only through the `fec` module's
     *  seam constants, never by spelling the name itself. */
    std::string scheme_name;

    /** The sender's budget: the total repair bytes stay within this
     *  percentage of the protected media bytes.
     *
     *  A repair is only taken while the media alone has not saturated
     *  the scheduler's video pacing rate — when the link is tight the
     *  sender prefers *not sending* the repair over exceeding the
     *  budget.  Both bounds are enforced in the engine's FEC state. */
    std::uint8_t overhead_percent = 20;

    /** The connectivity profiles that switch FEC on automatically.
     *
     *  FEC activates when `scheme_name` names a scheme, or — when the
     *  session's `connectivity_profile` is one of these — with the
     *  seam's default scheme. */
    std::vector<std::string> enabled_profiles = {"conference", "remote-desktop"};
};

}  // namespace nimrtc::engine

#endif  // NIMRTC_ENGINE_FEC_CONFIG_HPP
