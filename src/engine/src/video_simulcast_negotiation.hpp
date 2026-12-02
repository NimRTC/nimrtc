/**
 * @file src/engine/src/video_simulcast_negotiation.hpp
 * @brief PRIVATE engine collaborator: the simulcast negotiation state and
 *        the layer-selection decision (r4-simulcast-negotiation).
 *
 * ## Why this file exists
 *
 * RFC 8853 simulcast appears in four places, and they must all agree:
 *
 *   1. the **offer** — one `rid:` line per send encoding, plus one
 *      `simulcast:send` line whose list names them in priority order
 *      (high to low);
 *   2. the **answer** — one `rid:<rid> recv` line plus one
 *      `simulcast:recv <rid>` line naming the single layer the answerer
 *      wants to receive;
 *   3. the **sender** — the requested layers go out at full rate, the
 *      unrequested ones at a reduced rate (they are *not* stopped: a
 *      stopped layer is indistinguishable from a dead one to the
 *      receiver, and the whole point of simulcast is that the receiver
 *      can switch layers without waiting for a renegotiation);
 *   4. the **receiver** — a BWE estimate drives which layer is decoded;
 *      the decision is *hysteretic* so in-band jitter does not flip it.
 *
 * This header holds the negotiation *state* and the pure *decision*
 * functions.  The SDP module writes the `rid:` / `simulcast:` lines from
 * the fields here; the engine reads the same fields to reduce the
 * send side and to pick the receive side.  One source of truth, four
 * readers — the R4 counterpart of `video_rtx_negotiation.hpp`.
 *
 * ## Why it is header-only
 *
 * The engine's internal headers are header-only collaborators (the
 * existing `video_rtx_negotiation.hpp` is the pattern).  Everything here
 * is small and inline; the only non-function is the state struct.
 *
 * ## The layer bands (spec §接收端层选择)
 *
 * The spec pins the *rule* — an estimate below a band (minus hysteresis)
 * drops one layer, above a band (plus hysteresis) rises one layer,
 * otherwise nothing changes — but leaves the band *values* open.  This
 * slice derives them from each layer's resolution: a layer's nominal
 * bitrate is `width * height * fps * 0.1 bpp`, a standard pixel-based
 * model, and the boundary between two layers sits at the midpoint of
 * their nominals.  The test pins the *rule*, not the model.
 */

#pragma once

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nimrtc::engine::detail {

/** The send rate of a layer the peer did not request, as a percentage of
 *  the full rate.
 *
 *  The spec (§发送端) says such a layer is sent at a *reduced* rate — not
 *  stopped, and not necessarily at full rate — but does not pin a number.
 *  This slice fixes it at half rate. */
inline constexpr std::uint32_t kSimulcastReducedRatePercent = 50;

/** Send every Nth frame of a reduced layer.  100 / 50 = 2, i.e. a
 *  reduced layer carries half the pushed frames — the concrete
 *  "不送满帧率" mechanism this slice implements (observable through
 *  `VideoEncodingStats::frames_sent`). */
inline constexpr std::uint32_t kSimulcastDecimationEveryNFrames =
    100u / kSimulcastReducedRatePercent;

/** One simulcast layer's bitrate band.
 *
 *  The band is the range of BWE estimates for which the layer is the
 *  receiver's choice.  The switching rule (spec §接收端层选择):
 *
 *    estimate + hysteresis < lower_bps  -> drop one layer
 *    estimate              > upper_bps + hysteresis  -> rise one layer
 *    otherwise                               -> no change (the band's point)
 */
struct SimulcastLayerBand {
    std::string rid;
    std::uint32_t lower_bps = 0;
    std::uint32_t upper_bps = 0;
};

/** The input to `derive_simulcast_bands`: one configured layer. */
struct SimulcastLayerInput {
    std::string rid;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

/** The private simulcast negotiation state (spec §协商状态).
 *
 *  Not a public type: the host sees the effect through `EngineConfig`
 *  and the video stats, never by touching this state directly. */
struct VideoSimulcastNegotiation {
    /** Whether the session negotiates simulcast (`simulcast_enabled`). */
    bool enabled = false;

    /** The stream that carries the simulcast encodings. */
    std::string stream_id;

    /** The offer-side rid list, in priority order — the order the host
     *  listed the encodings in `video_encodings`. */
    std::vector<std::string> offer_rids;

    /** The rid the answer requests (the answerer's chosen layer). */
    std::string requested_rid;

    /** The rid the receiver currently decodes (BWE-driven). */
    std::string selected_rid;

    /** The rids the sender may send at full rate. */
    std::vector<std::string> enabled_rids;

    /** The hysteresis band (`simulcast_hysteresis_bps`). */
    std::uint32_t hysteresis_bps = 0;

    /** The layers' bitrate bands, derived from the stream's encodings. */
    std::vector<SimulcastLayerBand> bands;

    /** Per-encoding decimation counters (keyed by encoding id).
     *
     *  The decimation state lives here because `VideoEncoding` (in
     *  `video_stream_set.hpp`) is not writable in this slice — the
     *  layer-selection state must live in the per-engine `VideoState`. */
    std::map<std::string, std::uint64_t> decimation_tick;
};

/** The nominal bitrate of a layer, from its resolution and the frame
 *  rate — 0.1 bit per pixel per frame.  This slice's concrete bitrate
 *  model for the band table (the spec leaves the band values open). */
inline std::uint32_t simulcast_nominal_bps(std::uint32_t width,
                                           std::uint32_t height,
                                           std::uint32_t fps) noexcept {
    return (width * height / 10u) * fps;
}

/** Derive the layer bands from the configured layers.
 *
 *  Layers are ordered by nominal bitrate ascending; the boundary between
 *  two neighbours sits at the midpoint of their nominals, so a
 *  consecutive pair's shared edge is the *same* number for both.  The
 *  lowest band's lower edge is 0 and the highest band's upper edge is
 *  unbounded (max uint32), so an estimate always falls in exactly one
 *  band. */
inline std::vector<SimulcastLayerBand> derive_simulcast_bands(
    const std::vector<SimulcastLayerInput>& layers,
    std::uint32_t fps) noexcept {
    std::vector<SimulcastLayerBand> bands;
    bands.reserve(layers.size());

    std::vector<std::pair<std::uint32_t, const SimulcastLayerInput*>> order;
    order.reserve(layers.size());
    for (const auto& l : layers) {
        order.emplace_back(simulcast_nominal_bps(l.width, l.height, fps), &l);
    }
    std::stable_sort(order.begin(), order.end(),
                     [](const auto& a, const auto& b) {
                         return a.first < b.first;
                     });

    for (std::size_t i = 0; i < order.size(); ++i) {
        SimulcastLayerBand b;
        b.rid = order[i].second->rid;
        const std::uint32_t n = order[i].first;
        const std::uint32_t lo =
            (i > 0) ? (order[i - 1].first + n) / 2u : 0u;
        const std::uint32_t hi =
            (i + 1 < order.size()) ? (n + order[i + 1].first) / 2u
                                   : std::uint32_t(-1);
        b.lower_bps = lo;
        b.upper_bps = hi;
        bands.push_back(std::move(b));
    }
    return bands;
}

/** True iff `rid` is in the enabled (full-rate) set. */
inline bool is_enabled_rid(const std::vector<std::string>& enabled_rids,
                           std::string_view rid) noexcept {
    for (const auto& e : enabled_rids) {
        if (e == rid) return true;
    }
    return false;
}

/** The send rate (percent) of one encoding under the negotiation.
 *
 *  A layer the peer requested sends at 100 %; a layer the peer did not
 *  request sends at `kSimulcastReducedRatePercent` (reduced, not
 *  stopped).  An encoding that is not part of the simulcast ladder at
 *  all (the primary encoding, or an unrelated stream's encoding) always
 *  sends at full rate. */
inline std::uint32_t send_rate_percent_of(
    const VideoSimulcastNegotiation& n, std::string_view rid) noexcept {
    if (!n.enabled || rid.empty()) return 100;
    bool in_ladder = false;
    for (const auto& r : n.offer_rids) {
        if (r == rid) { in_ladder = true; break; }
    }
    if (!in_ladder) return 100;
    return is_enabled_rid(n.enabled_rids, rid)
               ? 100
               : kSimulcastReducedRatePercent;
}

/** The next selection per the band-crossing rule (spec §接收端层选择).
 *
 *  The rule, applied to the band of the current selection:
 *
 *    estimate + hysteresis < band.lower  -> drop one layer
 *    estimate > band.upper + hysteresis  -> rise one layer
 *    otherwise                            -> stay
 *
 *  "One step" means the *adjacent* entry of the sorted band table, and
 *  the result is clamped to the table's ends.  Returns the index of the
 *  new selection into `bands`; equal to `current` when nothing changes.
 */
inline std::size_t decide_simulcast_switch(
    const std::vector<SimulcastLayerBand>& bands,
    std::size_t current,
    std::uint32_t estimate_bps,
    std::uint32_t hysteresis_bps) noexcept {
    if (bands.empty()) return current;
    if (current >= bands.size()) return bands.size() - 1;
    const auto& band = bands[current];
    if (estimate_bps + hysteresis_bps < band.lower_bps) {
        return current > 0 ? current - 1 : current;
    }
    if (estimate_bps > band.upper_bps + hysteresis_bps) {
        return current + 1 < bands.size() ? current + 1 : current;
    }
    return current;
}

/** The comma-separated rid list of the offer — the `offer_rids` order
 *  (the priority order, high to low).  The SDP module writes this as the
 *  body of the `simulcast:send` line. */
inline std::string offer_rid_list(const VideoSimulcastNegotiation& n) {
    std::string out;
    for (std::size_t i = 0; i < n.offer_rids.size(); ++i) {
        if (i) out += ',';
        out += n.offer_rids[i];
    }
    return out;
}

/** The answer's rid list — the single rid the answerer requests.  The
 *  SDP module writes this as the body of the `simulcast:recv` line. */
inline std::string answer_rid_list(const VideoSimulcastNegotiation& n) {
    return n.requested_rid;
}

} // namespace nimrtc::engine::detail
