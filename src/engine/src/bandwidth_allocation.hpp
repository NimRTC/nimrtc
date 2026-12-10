/**
 * @file bandwidth_allocation.hpp
 * @brief F8 — the per-stream share rule of the session bandwidth budget.
 *
 * ## The problem this file solves
 *
 * `IBwe::estimate()` returns **one** number for the whole session: the
 * bandwidth estimate.  A session carries several streams (the audio, the
 * video, and — as the media plan grows — more than one of each), and they
 * cannot all spend the same budget: a 300 kbps link cannot carry a
 * 300 kbps video stream *and* a live voice call.
 *
 * So the estimate has to be **split** before it reaches an encoder.  That
 * split is what this file defines.  It is a pure function of
 * (estimate, demand list) — no state, no clock, no I/O — so it can be
 * unit tested on its own and reasoned about in isolation.
 *
 * ## The rule
 *
 * The streams fall into two classes.
 *
 * **Reserved streams** take their share of the estimate *first*.  A
 * reserved stream is one whose quality is not worth trading away: the
 * audio.  Its allocation is
 *
 *     alloc = clamp( round(estimate * share), floor, ceiling )
 *
 * where `floor` is a **hard** floor — the audio keeps it even when the
 * estimate collapsed below it, because a starved audio stream ends the
 * call while a starved video stream only ends the picture.  A reserved
 * stream that claims more than the estimate holds puts the session into
 * **deficit** (see below).
 *
 * **Elastic streams** share whatever is left.  The remainder
 *
 *     pool = max(0, estimate - sum(reserved allocations))
 *
 * is divided among the elastic streams in proportion to their `weight`
 * (relative units *among the elastic streams* — the weight of a reserved
 * stream does not enter the pool split).  The division uses the
 * largest-remainder (Hamilton) method, so the pool is handed out
 * completely and deterministically: no bit is lost to integer division
 * and no bit is invented.
 *
 * An elastic stream's share is clamped to its own `ceiling` (0 = no
 * ceiling).  The amount a ceiling removes is **not** redistributed to the
 * other elastic streams: a stream that asked for less than its share
 * does not get the surplus, because the surplus exists to serve the
 * stream that *needs* bandwidth, not to fill a pipe.
 *
 * ## Deficit
 *
 * When the reserved streams' allocations exceed the estimate (the audio
 * floor is above the link), the session is in **deficit**: the elastic
 * pool is zero, so the elastic streams get nothing, and the flag says so
 * explicitly.  The reserved streams keep their floors — the floor is the
 * point of a floor — and the deficit is reported rather than hidden.
 *
 * ## SVC layer groups (slice s3-svc-ladder-split)
 *
 * The rule is used at **two levels**, and the accounting contract
 * between them is "encoding ⊃ 流 ⊃ 层":
 *
 *   - an **encoding** is the unit R5 splits — one encoding, one share;
 *   - a **stream** owns a list of encodings and one share of the
 *     session budget;
 *   - a **layer** is what an encoding *is* when the stream is SVC — the
 *     stream's encodings are its spatial layers.
 *
 * When an elastic demand carries a non-zero `layer_group`, the rule
 * treats the whole group as **one encoding** for accounting: the
 * members' weights merge into a single demand (the group competes once,
 * not once per layer), the pool is split over the collapsed list, and
 * the group's share is re-divided among the members by the *same* rule,
 * one level down.  A layer is therefore never double-counted — once as
 * its own demand and again inside its stream's share — and the group's
 * floors are judged against the merged budget, so "every layer keeps
 * its floor" can never inflate the total demand to an infeasible sum.
 * With no `layer_group` set the rule is byte-identical to the pre-S3
 * behaviour (the regression contract).
 *
 * ## Edge cases
 *
 * - **No estimate.**  An estimate of 0 means "no opinion" (the estimator
 *   has not heard from the network yet), not "no bandwidth at all".  The
 *   function then allocates nothing at all and reports no deficit; the
 *   caller keeps whatever allocation it already had.  The engine's audio
 *   path relies on this: it returns early on a zero estimate instead of
 *   reading it as a zero bitrate.
 * - **Floor above ceiling.**  A misconfigured demand whose floor exceeds
 *   its ceiling is clamped to the ceiling — the ceiling is the outer
 *   bound of what the caller said it can use, and it is the one that
 *   wins.  (The engine's audio path applies the same rule: it lowers
 *   the floor to the ceiling before using it.)
 * - **Zero weight.**  An elastic stream with weight 0 takes nothing from
 *   the pool, and its weight does not dilute the other streams' weights.
 * - **Empty demand list.**  The result is an empty allocation: the
 *   estimate is not spent on anything.  The *pool* is still reported
 *   (it holds the whole estimate) -- the caller sees "nothing was
 *   allocated" in the targets, not in an emptied pool.
 *
 * ## Why the engine owns this
 *
 * Decision D3 of the video plan ("the engine computes, the encoder
 * obeys") makes the engine the only place that knows the whole picture:
 * which streams exist, what each of them is worth, and what the link can
 * carry.  The rule therefore lives *inside* the engine, next to the
 * adaptation step that consumes it, and the video rate controller (B2)
 * will be handed the resulting per-stream budget rather than the raw
 * estimate.
 *
 * The header is header-only on purpose: the rule is a pure function, and
 * keeping it inline avoids a new translation unit (and a new entry in
 * the engine's CMake source list) for a dozen lines of arithmetic.
 *
 * @see docs/plan/video-pipeline-v2-plan.md (F8)
 */
#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

namespace nimrtc::engine::detail {

/** One stream's claim on the session bandwidth budget.
 *
 *  A demand is either *reserved* (it takes its share of the estimate
 *  first) or *elastic* (it shares what is left).  The two classes use
 *  different fields; the irrelevant ones are ignored. */
struct BandwidthDemand {
    /** True for a reserved stream (the audio), false for an elastic one.
     *
     *  A reserved stream is served before any elastic stream, and its
     *  `floor_bps` is a hard floor. */
    bool reserved = false;

    /** A reserved stream's share of the estimate, in [0.0, 1.0].
     *
     *  Ignored for an elastic stream.  Clamped into range by the rule,
     *  so a misconfigured value cannot make the allocation nonsense. */
    double share = 0.0;

    /** A reserved stream's hard floor, in bits per second.
     *
     *  The allocation never drops below it, even in deficit.  Ignored
     *  for an elastic stream. */
    std::uint32_t floor_bps = 0;

    /** The stream's ceiling, in bits per second.  0 means "no ceiling".
     *
     *  For a reserved stream the ceiling bounds the share; for an
     *  elastic stream it bounds its slice of the pool. */
    std::uint32_t ceiling_bps = 0;

    /** The stream's weight among the elastic streams, in relative units.
     *
     *  A weight of 0 means "takes nothing from the pool".  Ignored for
     *  a reserved stream. */
    std::uint32_t weight = 1;

    /** The SVC layer-group id (slice s3-svc-ladder-split).
     *
     *  Elastic demands that share a non-zero `layer_group` are the
     *  spatial layers of **one** SVC stream — not independent encodings.
     *  The rule merges them into a single accounting unit (their weights
     *  sum into one elastic demand), splits the pool once, then
     *  re-divides the group's share among the layers by their own
     *  weights — the very same rule, one level down.  The layers are
     *  therefore never double-counted, and the group's floors are judged
     *  against the merged budget, not against each layer independently.
     *  0 (the default) keeps the per-encoding accounting unchanged — a
     *  stream that is not an SVC layer group simply does not opt in.
     *  Ignored for a reserved stream. */
    std::uint32_t layer_group = 0;
};

/** Build the demand of the session's *reserved* audio stream.
 *
 *  The audio is the only reserved stream today: it takes its share of
 *  the estimate first, and its `floor_bps` is hard.  The helper exists
 *  so that the two places that need the audio's demand — the audio
 *  bitrate adaptation and the pacing split — describe it *identically*.
 *  One rule, not two. */
inline BandwidthDemand reserved_audio_demand(double share,
                                             std::uint32_t floor_bps,
                                             std::uint32_t ceiling_bps) noexcept {
    BandwidthDemand d;
    d.reserved   = true;
    d.share      = share;
    d.floor_bps  = floor_bps;
    d.ceiling_bps = ceiling_bps;
    return d;
}

/** The result of the split: one target per demand, plus the totals. */
struct BandwidthAllocation {
    /** The allocation of every demand, in the order the demands were
     *  given.  A reserved stream's target is its clamped share; an
     *  elastic stream's target is its slice of the pool. */
    std::vector<std::uint32_t> targets;

    /** The sum of the reserved streams' targets. */
    std::uint32_t reserved_bps = 0;

    /** The budget left for the elastic streams (what was left of the
     *  estimate after the reserved streams took their share).  It is
     *  reported even when no elastic stream takes it — an unspent pool
     *  is information, not an error. */
    std::uint32_t elastic_pool_bps = 0;

    /** True when the reserved streams claimed more than the estimate.
     *
     *  The elastic pool is then empty and the elastic streams get
     *  nothing; the reserved streams keep their hard floors. */
    bool deficit = false;
};

/** Split a session-wide bandwidth estimate between the streams.
 *
 *  @param estimate_bps  The session estimate, in bits per second.  A
 *                       value of 0 yields an all-zero allocation (no
 *                       estimate, no promise — the caller keeps what it
 *                       had).
 *  @param demands       The streams' demands, in priority order.  The
 *                       reserved streams are served first, in the order
 *                       they appear.
 *
 *  @return The per-stream targets and the totals.  The returned
 *          `targets` vector is parallel to `demands`.
 */
inline BandwidthAllocation allocate_bandwidth(
    std::uint32_t estimate_bps,
    const std::vector<BandwidthDemand>& demands) noexcept {
    BandwidthAllocation out;
    out.targets.assign(demands.size(), 0u);

    // No estimate: no promise.  The caller keeps its current allocation.
    if (estimate_bps == 0) return out;

    // ---- S3 — collapse the SVC layer groups ----------------------------
    //
    // Elastic demands that share a non-zero `layer_group` are the
    // spatial layers of ONE SVC stream.  They are a single accounting
    // unit: each group is merged into one elastic demand (its weight is
    // the sum of the members', its ceiling is the members' combined
    // bound), the split below runs over the collapsed list, and the
    // expand step at the end re-divides each group's share among its
    // members by the *same* rule, one level down.  When no demand sets
    // `layer_group`, the collapsed list is the input list and the
    // allocation is byte-identical to the pre-S3 rule (the regression
    // contract).
    constexpr std::size_t kNpos = static_cast<std::size_t>(-1);
    std::vector<BandwidthDemand> eff;
    std::vector<std::size_t> eff_to_orig;          // eff index -> original demand index
    std::vector<std::size_t> eff_group;            // eff index -> group slot, or kNpos
    std::vector<std::size_t> group_eff;            // group slot -> eff index of the merged demand
    std::vector<std::vector<std::size_t>> groups;  // group slot -> member original indices
    std::vector<std::uint32_t> group_id;           // group slot -> the layer_group value
    eff.reserve(demands.size());
    eff_to_orig.reserve(demands.size());
    eff_group.reserve(demands.size());

    for (std::size_t i = 0; i < demands.size(); ++i) {
        const BandwidthDemand& d = demands[i];
        if (d.reserved || d.layer_group == 0) {
            eff.push_back(d);
            eff_to_orig.push_back(i);
            eff_group.push_back(kNpos);
            continue;
        }
        // Find or open this layer_group's slot.
        std::size_t slot = kNpos;
        for (std::size_t g = 0; g < group_id.size(); ++g) {
            if (group_id[g] == d.layer_group) { slot = g; break; }
        }
        if (slot == kNpos) {
            slot = groups.size();
            group_id.push_back(d.layer_group);
            groups.emplace_back();
            eff.push_back(d);
            eff_to_orig.push_back(i);
            eff_group.push_back(slot);
            group_eff.push_back(eff.size() - 1);
            groups[slot].push_back(i);
        } else {
            // Absorb into the group's merged demand.
            BandwidthDemand& m = eff[group_eff[slot]];
            m.weight = (m.weight > 0xFFFFFFFFu - d.weight)
                           ? 0xFFFFFFFFu
                           : m.weight + d.weight;
            if (m.ceiling_bps != 0 && d.ceiling_bps != 0) {
                const std::uint64_t sum =
                    static_cast<std::uint64_t>(m.ceiling_bps) + d.ceiling_bps;
                m.ceiling_bps = sum > 0xFFFFFFFFu
                                    ? 0xFFFFFFFFu
                                    : static_cast<std::uint32_t>(sum);
            } else {
                m.ceiling_bps = 0;
            }
            groups[slot].push_back(i);
        }
    }

    std::vector<std::uint32_t> shares(eff.size(), 0u);

    // ---- Pass 1 — the reserved streams ---------------------------------
    //
    // They are served first, each one taking its clamped share of the
    // estimate.  Their sum may exceed the estimate: that is the deficit
    // case, and it is reported rather than hidden.
    std::uint64_t reserved_total = 0;
    for (std::size_t i = 0; i < eff.size(); ++i) {
        const BandwidthDemand& d = eff[i];
        if (!d.reserved) continue;

        // A NaN share is treated as 0 — the comparison is written so that
        // it fails for NaN, which is what we want.
        double share = d.share;
        if (!(share > 0.0)) share = 0.0;
        if (share > 1.0) share = 1.0;

        // Round to nearest: the sub-bits of the share must not be lost to
        // truncation, but they must not be invented either.
        std::uint64_t alloc = static_cast<std::uint64_t>(
            static_cast<double>(estimate_bps) * share + 0.5);

        // The floor is hard; the ceiling is the outer bound and wins over
        // a floor that was configured above it.
        if (alloc < d.floor_bps) alloc = d.floor_bps;
        if (d.ceiling_bps > 0 && alloc > d.ceiling_bps) alloc = d.ceiling_bps;

        shares[i] = static_cast<std::uint32_t>(alloc);
        reserved_total += alloc;
    }

    // The pool is what the elastic streams may spend.  It is reported
    // even when nobody claims it (an empty demand list, a zero-weight
    // stream): the caller can tell "the estimate was not spent" from
    // "there was no estimate" by looking at the targets, not by
    // looking at an emptied pool.
    out.reserved_bps = reserved_total > 0xFFFFFFFFull
                           ? 0xFFFFFFFFu
                           : static_cast<std::uint32_t>(reserved_total);
    out.deficit = reserved_total > estimate_bps;
    out.elastic_pool_bps =
        reserved_total < estimate_bps
            ? static_cast<std::uint32_t>(estimate_bps - reserved_total)
            : 0u;

    // ---- Pass 2 — the elastic streams ----------------------------------
    //
    // They share the pool in proportion to their weights.  The split is
    // done with exact integer arithmetic (the pool, a weight and the
    // total weight are all bounded by 2^32, so the product fits in 64
    // bits without overflow), and the bits lost to integer division are
    // handed out by the largest-remainder (Hamilton) method.
    std::uint64_t total_weight = 0;
    if (out.elastic_pool_bps > 0) {
        for (const BandwidthDemand& d : eff) {
            if (d.reserved) continue;
            total_weight += d.weight;
        }
    }

    if (out.elastic_pool_bps > 0 && total_weight > 0) {
        const std::uint64_t pool = out.elastic_pool_bps;

        // The eligible streams (weight > 0) and their remainders.
        std::vector<std::size_t> eligible;
        std::vector<std::uint64_t> remainder;
        eligible.reserve(eff.size());
        remainder.reserve(eff.size());

        std::uint64_t handed_out = 0;
        for (std::size_t i = 0; i < eff.size(); ++i) {
            const BandwidthDemand& d = eff[i];
            if (d.reserved) continue;
            if (d.weight == 0) {
                // Takes nothing from the pool; its zero weight does not
                // dilute the other streams' weights either.
                continue;
            }
            const std::uint64_t numerator = pool * d.weight;
            const std::uint64_t base = numerator / total_weight;
            shares[i] = static_cast<std::uint32_t>(base);
            handed_out += base;
            eligible.push_back(i);
            remainder.push_back(numerator % total_weight);
        }

        // The bits that integer division dropped: fewer than the number
        // of eligible streams, so they can be handed out one each.
        std::uint64_t leftover = pool - handed_out;
        if (leftover > 0 && !eligible.empty()) {
            std::vector<std::size_t> order(eligible.size());
            for (std::size_t k = 0; k < order.size(); ++k) order[k] = k;
            std::stable_sort(order.begin(), order.end(),
                             [&remainder](std::size_t a, std::size_t b) {
                                 if (remainder[a] != remainder[b]) {
                                     return remainder[a] > remainder[b];
                                 }
                                 // Deterministic tie-break: the earlier
                                 // stream wins, so the same input always
                                 // gives the same allocation.
                                 return a < b;
                             });
            for (std::size_t k = 0; k < order.size() && leftover > 0; ++k) {
                shares[eligible[order[k]]] += 1u;
                --leftover;
            }
        }

        // The ceilings are applied last and what they remove is *not*
        // redistributed: the surplus exists to serve the stream that
        // needs bandwidth, not to fill a pipe.
        for (std::size_t i = 0; i < eff.size(); ++i) {
            const BandwidthDemand& d = eff[i];
            if (d.reserved) continue;
            if (d.ceiling_bps > 0 && shares[i] > d.ceiling_bps) {
                shares[i] = d.ceiling_bps;
            }
        }
    }

    // ---- S3 — expand the SVC layer groups ------------------------------
    //
    // The ungrouped demands (and single-member groups) copy their share
    // straight across; each multi-member group re-divides its share
    // among the layers by the *same* rule, one level down.
    for (std::size_t e = 0; e < eff.size(); ++e) {
        const std::size_t slot = eff_group[e];
        if (slot == kNpos || groups[slot].size() == 1) {
            out.targets[eff_to_orig[e]] = shares[e];
        }
    }
    for (std::size_t g = 0; g < groups.size(); ++g) {
        if (groups[g].size() < 2) continue;
        std::vector<BandwidthDemand> member_demands;
        member_demands.reserve(groups[g].size());
        for (const std::size_t m : groups[g]) {
            BandwidthDemand md = demands[m];
            md.layer_group = 0;  // one level down, no deeper groups
            member_demands.push_back(md);
        }
        const BandwidthAllocation sub =
            allocate_bandwidth(shares[group_eff[g]], member_demands);
        for (std::size_t k = 0; k < groups[g].size(); ++k) {
            out.targets[groups[g][k]] = sub.targets[k];
        }
    }

    return out;
}

/** One spatial layer's input to the SVC-aware second-level split. */
struct SvcLayerInput {
    /** The layer's existing relative share (R5's `target_share`).  The
     *  intra-stream split reuses these ratios — the SVC split does not
     *  build a second proportion table. */
    std::uint32_t target_share = 0;

    /** The layer's resolution. */
    std::uint32_t width = 0;
    std::uint32_t height = 0;

    /** The layer's resolution floor: the lowest picture height, in
     *  pixels, the split keeps this layer above.  0 = no floor. */
    std::uint32_t resolution_floor = 0;
};

/** One spatial layer's share of the SVC-aware second-level split. */
struct SvcLayerShare {
    /** The layer's allocation, in bits per second.  The shares sum to
     *  the stream's share: the layers are one accounting unit, so a
     *  layer is never double-counted as an independent encoding. */
    std::uint32_t allocated_bps = 0;
};

/** The SVC-aware second-level split (slice s3-svc-ladder-split): divide
 *  one stream's share among its encodings when they are the spatial
 *  layers of **one** SVC stream.
 *
 *  The layers are a single accounting unit — the *same*
 *  `allocate_bandwidth` rule (F8/R5) splits the stream's share among
 *  them by their `target_share` ratios, exactly as it would split a
 *  single-encoding stream.  The per-layer floor is then judged
 *  **after** the merge: each layer above its `resolution_floor` is
 *  topped up to the bitrate its floor resolution costs (the 0.1 bpp
 *  model, the same price the layer bands use), funded from the largest
 *  allocations of the *other* layers within the stream's share — base
 *  layer first, so the rung a collapsing ladder keeps is the lowest
 *  one, and so "every layer keeps its floor" can never inflate the
 *  stream's total demand to an infeasible sum.
 */
inline std::vector<SvcLayerShare> allocate_svc_ladder_shares(
    std::uint32_t stream_share_bps,
    const std::vector<SvcLayerInput>& layers,
    std::uint32_t fps) noexcept {
    std::vector<SvcLayerShare> out(layers.size());
    if (stream_share_bps == 0 || layers.empty()) return out;

    // ---- Pass 1 — the merged base split (the same rule) ----------------
    //
    // All layers share one `layer_group`: `allocate_bandwidth` merges
    // them into one demand and re-divides the stream's share among them
    // by their `target_share` ratios.
    std::vector<BandwidthDemand> demands;
    demands.reserve(layers.size());
    for (const SvcLayerInput& layer : layers) {
        BandwidthDemand d;
        d.weight = layer.target_share;
        d.layer_group = 1;  // one SVC stream -> one layer group
        demands.push_back(d);
    }
    const BandwidthAllocation base =
        allocate_bandwidth(stream_share_bps, demands);
    for (std::size_t i = 0; i < out.size() && i < base.targets.size(); ++i) {
        out[i].allocated_bps = base.targets[i];
    }

    // ---- Pass 2 — the per-layer floor, judged after the merge ----------
    //
    // A layer at or above its floor keeps the bitrate its floor
    // resolution costs.  The top-up is funded from the largest
    // allocations of the *other* layers, base layer first — the floors
    // never raise the stream's total demand above its share.
    std::vector<std::uint32_t> floor_nominal(out.size(), 0u);
    for (std::size_t i = 0; i < layers.size(); ++i) {
        const SvcLayerInput& layer = layers[i];
        if (layer.resolution_floor == 0) continue;
        if (layer.height == 0 || layer.height < layer.resolution_floor) continue;
        const std::uint32_t floor_width =
            layer.width * layer.resolution_floor / layer.height;
        floor_nominal[i] = (floor_width * layer.resolution_floor / 10u) * fps;
    }

    // The layers in protection order: the lowest resolution first (the
    // rung a collapsing ladder keeps).
    std::vector<std::size_t> order(out.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(),
                     [&layers](std::size_t a, std::size_t b) {
                         const std::uint64_t area_a =
                             static_cast<std::uint64_t>(layers[a].width) * layers[a].height;
                         const std::uint64_t area_b =
                             static_cast<std::uint64_t>(layers[b].width) * layers[b].height;
                         return area_a < area_b;
                     });

    // rank[i] = protection priority (0 = the base layer, protected first).
    std::vector<std::size_t> rank(out.size());
    for (std::size_t r = 0; r < order.size(); ++r) rank[order[r]] = r;

    for (const std::size_t idx : order) {
        const SvcLayerInput& layer = layers[idx];
        // R5's survivor conditions, applied per layer: a configured floor
        // on a layer at or above that floor geometry.
        if (layer.resolution_floor == 0) continue;
        if (layer.height < layer.resolution_floor) continue;
        // The floor nominal is a target, not a promise beyond the share:
        // the top-up is capped by the stream's share.  The `max(1u, ...)`
        // mirrors R5's floor rule — a set floor always keeps at least a
        // symbolic bit.
        const std::uint32_t target = std::min(
            stream_share_bps, std::max(1u, floor_nominal[idx]));
        std::uint32_t missing =
            (target > out[idx].allocated_bps)
                ? (target - out[idx].allocated_bps)
                : 0u;
        while (missing > 0) {
            // Donors are any other layer's surplus above its own floor
            // target: a top-up never drains a donor below its floor, and
            // processing in protection order (base layer first) means a
            // lower rung is secured before a higher one is topped up.
            // The scan is deterministic (the largest surplus wins), so
            // the same input always gives the same allocation.
            std::size_t donor = out.size();
            std::uint32_t donor_surplus = 0;
            for (std::size_t i = 0; i < out.size(); ++i) {
                if (i == idx) continue;
                std::uint32_t donor_floor = 0;
                if (layers[i].resolution_floor != 0 &&
                    layers[i].height >= layers[i].resolution_floor) {
                    donor_floor = std::min(
                        stream_share_bps, std::max(1u, floor_nominal[i]));
                }
                const std::uint32_t surplus =
                    out[i].allocated_bps > donor_floor
                        ? out[i].allocated_bps - donor_floor
                        : 0u;
                if (surplus > donor_surplus) {
                    donor = i;
                    donor_surplus = surplus;
                }
            }
            if (donor == out.size() || donor_surplus == 0) break;
            const std::uint32_t take =
                missing < donor_surplus ? missing : donor_surplus;
            out[donor].allocated_bps -= take;
            out[idx].allocated_bps += take;
            missing -= take;
        }
    }

    return out;
}

}  // namespace nimrtc::engine::detail
