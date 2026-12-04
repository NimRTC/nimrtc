/**
 * @file nimrtc/engine/redundancy_config.hpp
 * @brief The RFC 2198 RED redundancy configuration — the owner header for
 *        the v1.4 R1 (redundancy) feature's configuration surface.
 *
 * ## Why this header exists
 *
 * Before v1.4 R1, every feature's configuration keys lived in
 * `EngineConfig` in `engine.hpp`.  That made `engine.hpp` the one file
 * **every** slice had to touch: the R1–R6 slices' write sets all named
 * it, so slices that the plan (§3.2) had intended to run **in parallel**
 * had to run **serially** — each one editing the same header.
 *
 * The fix is to give each feature an **owner header** and let
 * `engine.hpp` aggregate them.  A slice that changes RED's behaviour
 * now edits `redundancy_config.hpp` (and its own state), and does
 * **not** have to name `engine.hpp` in its write set — so its write set
 * can be disjoint from a sibling's.
 *
 * ## The one rule: the flat fields are the source of truth
 *
 * `EngineConfig` keeps its flat `redundancy_codec_name` /
 * `redundancy_payload_type` fields — that is where callers write them
 * (`cfg.redundancy_codec_name = "red"`), and moving them would be a
 * **breaking** change to the public surface (ADR-015).  The grouped
 * `RedundancyConfig` below is a **derived, read-only view** of those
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
 * @see specs/slices/v1.4x-parallel-enablement.md
 */

#ifndef NIMRTC_ENGINE_REDUNDANCY_CONFIG_HPP
#define NIMRTC_ENGINE_REDUNDANCY_CONFIG_HPP

#include <cstdint>
#include <string>

#include <nimrtc/core/api_version.hpp>

namespace nimrtc::engine {

/**
 * @brief The redundancy configuration **keys** — the writable form.
 *
 * `EngineConfig` inherits from this struct, so the keys stay reachable
 * as `cfg.redundancy_codec_name` — exactly where callers write them,
 * which is what keeps the public surface **additive** (ADR-015).  What
 * changed in v1.4x V5 is only **where the declaration lives**: it moved
 * out of `engine.hpp` and into this header, so a slice that changes
 * redundancy's configuration no longer has to name `engine.hpp` in its
 * write set.
 *
 * The keys here are the **only writable copy**.  `RedundancyConfig` is
 * the derived, read-only grouped view.
 *
 * @see EngineConfig
 * @see RedundancyConfig
 */
struct NIMRTC_API_STABLE RedundancyConfigKeys {
    /** The redundancy codec to use (empty = redundancy off).
     *
     *  The codec is resolved **per packet** from the registry; there
     *  is no owned engine-side codec state. */
    std::string redundancy_codec_name;  // empty = redundancy off

    /** The inbound RTP payload type carrying the redundancy blocks
     *  (0 = redundancy off). */
    std::uint8_t redundancy_payload_type = 0;  // 0 = redundancy off
};

/**
 * @brief The grouped view of the RFC 2198 RED redundancy configuration.
 *
 * The redundancy is **off by default**: with an empty codec name (and
 * thus a zero payload type) the engine treats every inbound payload
 * type as ordinary media and the RTP / SDP paths stay byte-identical
 * to a session without redundancy.
 *
 * When enabled, inbound packets on `payload_type` are unwrapped by the
 * codec resolved through `plugins::resolve_redundancy_codec(codec_name)`
 * and the restored primary block is forwarded into the media path; a
 * packet whose RED framing is corrupt is dropped whole — it costs
 * exactly one packet.
 *
 * This is a **read-only view**.  Populate `EngineConfig`'s flat
 * `redundancy_codec_name` / `redundancy_payload_type` fields; the
 * engine derives this struct from them.  Assigning to a field of this
 * struct has no effect.
 *
 * @see EngineConfig::redundancy_codec_name
 * @see EngineConfig::redundancy_payload_type
 */
struct NIMRTC_API_STABLE RedundancyConfig {
    /** The redundancy codec to use (empty = redundancy off).
     *
     *  The codec is resolved **per packet** from the registry; there
     *  is no owned engine-side codec state. */
    std::string codec_name;

    /** The inbound RTP payload type carrying the redundancy blocks
     *  (0 = redundancy off). */
    std::uint8_t payload_type = 0;
};

}  // namespace nimrtc::engine

#endif  // NIMRTC_ENGINE_REDUNDANCY_CONFIG_HPP
