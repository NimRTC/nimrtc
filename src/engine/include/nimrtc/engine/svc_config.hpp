/**
 * @file nimrtc/engine/svc_config.hpp
 * @brief The VP9 SVC configuration — the owner header for the
 *        v1.4 R6 (SVC receive) and v1.4x S2 (SVC send negotiation)
 *        features' configuration surface.
 *
 * ## Why this header exists
 *
 * Before v1.4 R6, every feature's configuration keys lived in
 * `EngineConfig` in `engine.hpp`.  That made `engine.hpp` the one file
 * **every** slice had to touch: the R1–R6 slices' write sets all named
 * it, so slices that the plan (§3.2) had intended to run **in parallel**
 * had to run **serially** — each one editing the same header.
 *
 * The fix is to give each feature an **owner header** and let
 * `engine.hpp` aggregate them.  A slice that changes SVC receive's or
 * send's behaviour now edits `svc_config.hpp` (and its own state), and
 * does **not** have to name `engine.hpp` in its write set — so its write
 * set can be disjoint from a sibling's.
 *
 * ## The one rule: the flat fields are the source of truth
 *
 * `EngineConfig` keeps its flat `svc_receive_enabled` /
 * `svc_max_layer` / `svc_send_layers` fields — that is where callers
 * write them, and moving them would be a **breaking** change to the
 * public surface (ADR-015).  The grouped `SvcConfig` below is a
 * **derived, read-only view** of those fields.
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

#ifndef NIMRTC_ENGINE_SVC_CONFIG_HPP
#define NIMRTC_ENGINE_SVC_CONFIG_HPP

#include <cstdint>

#include <nimrtc/core/api_version.hpp>

namespace nimrtc::engine {

/**
 * @brief The SVC configuration **keys** — the writable form.
 *
 * `EngineConfig` inherits from this struct, so the keys stay reachable
 * as `cfg.svc_receive_enabled` — exactly where callers write them,
 * which is what keeps the public surface **additive** (ADR-015).  What
 * changed in v1.4x V5 is only **where the declaration lives**: it moved
 * out of `engine.hpp` and into this header, so a slice that changes
 * SVC receive's or send's configuration no longer has to name
 * `engine.hpp` in its write set.
 *
 * The keys here are the **only writable copy**.  `SvcConfig` is the
 * derived, read-only grouped view.
 *
 * @see EngineConfig
 * @see SvcConfig
 */
struct NIMRTC_API_STABLE SvcConfigKeys {
    /** Whether the receive side decodes a VP9 SVC stream only up to the
     *  requested spatial layer.  Off by default. */
    bool svc_receive_enabled = false;

    /** The highest spatial layer the receive side decodes (0 = base
     *  only).  The per-stream runtime override
     *  `set_video_receive_max_layer` supersedes this value. */
    std::uint32_t svc_max_layer = 0;

    /** The number of spatial layers the VP9 **sender** declares, or 0
     *  to keep today's single-layer send (slice s2-svc-negotiation).
     *  Default 0 = off.  Set to ≥ 2 and the engine passes the layer
     *  count to the encoder's SVC send-control surface; a peer that
     *  does not carry the SVC metadata back in the answer still
     *  negotiates single-layer (the negotiation is a downward gate,
     *  never an upward one). */
    std::uint32_t svc_send_layers = 0;
};

/**
 * @brief The grouped view of the VP9 SVC configuration.
 *
 * Two halves, mirroring the receive (R6) and send (S2) sides of SVC:
 *
 * The receive-side counterpart of the simulcast selection: when a VP9
 * spatial-layer stream (SS structure, RFC 9628 dependency descriptor)
 * is received, decode only up to the requested layer — ancestors must
 * decode (data dependency), higher layers must not (pure waste) —
 * switch up/down without a reset, and report the actual decoded layer
 * in the stats.
 *
 * The send side names the number of spatial layers the sender declares:
 * 0/1 = single layer (today's behaviour), ≥ 2 = layered send.  The
 * count is **same-source** with S1's actual encoder configuration
 * (`VideoCodecStats::spatial_layers`, `svc::ISvcSendControl::spatial_
 * layer_count()`): the engine forwards `EngineConfig::svc_send_layers`
 * unchanged, and the encoder reports back the same number.  The base
 * layer's resolution is likewise derived by the encoder from the stream
 * resolution (S1's `scaling_factor`, ½×½ of the top layer), never
 * re-stated here — one source of truth.
 *
 * Both off by default, so a host that never touches them sees exactly
 * the today's behaviour: every spatial layer is decoded, and the sender
 * emits a single layer.
 *
 * This is a **read-only view**.  Populate `EngineConfig`'s flat
 * `svc_receive_enabled` / `svc_max_layer` / `svc_send_layers` fields;
 * the engine derives this struct from them.  Assigning to a field of
 * this struct has no effect.
 *
 * @see EngineConfig::svc_receive_enabled
 * @see EngineConfig::svc_max_layer
 * @see EngineConfig::svc_send_layers
 */
struct NIMRTC_API_STABLE SvcConfig {
    /** Whether the receive side decodes a VP9 SVC stream only up to
     *  the requested spatial layer. */
    bool receive_enabled = false;

    /** The highest spatial layer the receive side decodes (0 = base
     *  only).  The per-stream runtime override
     *  `set_video_receive_max_layer` supersedes this value. */
    std::uint32_t max_layer = 0;

    /** The number of spatial layers the VP9 sender declares (0 or 1 =
     *  single layer — today's behaviour; ≥ 2 = layered send).  Derived
     *  from `EngineConfig::svc_send_layers`; the encoder reports the
     *  same count back in `VideoCodecStats::spatial_layers` (S1). */
    std::uint32_t send_layers = 0;
};

}  // namespace nimrtc::engine

#endif  // NIMRTC_ENGINE_SVC_CONFIG_HPP
