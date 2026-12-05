/**
 * @file nimrtc/engine/simulcast_config.hpp
 * @brief The RFC 8853 simulcast negotiation configuration — the owner
 *        header for the v1.4 R4 (simulcast) feature's configuration
 *        surface.
 *
 * ## Why this header exists
 *
 * Before v1.4 R4, every feature's configuration keys lived in
 * `EngineConfig` in `engine.hpp`.  That made `engine.hpp` the one file
 * **every** slice had to touch: the R1–R6 slices' write sets all named
 * it, so slices that the plan (§3.2) had intended to run **in parallel**
 * had to run **serially** — each one editing the same header.
 *
 * The fix is to give each feature an **owner header** and let
 * `engine.hpp` aggregate them.  A slice that changes simulcast's
 * behaviour now edits `simulcast_config.hpp` (and its own state), and
 * does **not** have to name `engine.hpp` in its write set — so its
 * write set can be disjoint from a sibling's.
 *
 * ## The one rule: the flat fields are the source of truth
 *
 * `EngineConfig` keeps its flat `simulcast_enabled` /
 * `simulcast_max_layer` / `simulcast_hysteresis_bps` fields — that is
 * where callers write them, and moving them would be a **breaking**
 * change to the public surface (ADR-015).  The grouped
 * `SimulcastConfig` below is a **derived, read-only view** of those
 * fields.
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

#ifndef NIMRTC_ENGINE_SIMULCAST_CONFIG_HPP
#define NIMRTC_ENGINE_SIMULCAST_CONFIG_HPP

#include <cstdint>
#include <string>

#include <nimrtc/core/api_version.hpp>

namespace nimrtc::engine {

/**
 * @brief The simulcast configuration **keys** — the writable form.
 *
 * `EngineConfig` inherits from this struct, so the keys stay reachable
 * as `cfg.simulcast_enabled` — exactly where callers write them, which
 * is what keeps the public surface **additive** (ADR-015).  What changed
 * in v1.4x V5 is only **where the declaration lives**: it moved out of
 * `engine.hpp` and into this header, so a slice that changes
 * simulcast's configuration no longer has to name `engine.hpp` in its
 * write set.
 *
 * The keys here are the **only writable copy**.  `SimulcastConfig` is
 * the derived, read-only grouped view.
 *
 * @see EngineConfig
 * @see SimulcastConfig
 */
struct NIMRTC_API_STABLE SimulcastConfigKeys {
    /** Whether the session negotiates simulcast (RFC 8853).  Off by
     *  default. */
    bool simulcast_enabled = false;

    /** The rid the receiver starts on.  Empty (the default) means the
     *  highest layer.  A rid that names no configured layer falls back
     *  to the highest layer too. */
    std::string simulcast_max_layer;

    /** The hysteresis band, in bps, around each layer's bitrate band.
     *
     *  The receive-side decision ignores an estimate inside a band —
     *  only a crossing by more than this band moves the selection.  The
     *  default 0 keeps the crossing rule as the spec states it. */
    std::uint32_t simulcast_hysteresis_bps = 0;
};

/**
 * @brief The grouped view of the RFC 8853 simulcast configuration.
 *
 * The three knobs that switch the simulcast machinery on.  All off by
 * default, so a host that never touches them sees exactly the
 * single-encoding behaviour it saw before.
 *
 * When `enabled` is on, the configured extra encodings with a non-empty
 * `rid` form the simulcast ladder.  The receiver's BWE estimate drives
 * which layer is decoded; the unselected layers are still sent, at a
 * reduced rate, so the receiver can switch without waiting for a
 * renegotiation.
 *
 * This is a **read-only view**.  Populate `EngineConfig`'s flat
 * `simulcast_enabled` / `simulcast_max_layer` /
 * `simulcast_hysteresis_bps` fields; the engine derives this struct
 * from them.  Assigning to a field of this struct has no effect.
 *
 * @see EngineConfig::simulcast_enabled
 * @see EngineConfig::simulcast_max_layer
 * @see EngineConfig::simulcast_hysteresis_bps
 */
struct NIMRTC_API_STABLE SimulcastConfig {
    /** Whether the session negotiates simulcast (RFC 8853). */
    bool enabled = false;

    /** The rid the receiver starts on.  Empty means the highest layer.
     *  A rid that names no configured layer falls back to the highest
     *  layer too. */
    std::string max_layer;

    /** The hysteresis band, in bps, around each layer's bitrate band.
     *
     *  The receive-side decision ignores an estimate inside a band —
     *  only a crossing by more than this band moves the selection. */
    std::uint32_t hysteresis_bps = 0;
};

}  // namespace nimrtc::engine

#endif  // NIMRTC_ENGINE_SIMULCAST_CONFIG_HPP
