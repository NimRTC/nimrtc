/**
 * @file src/engine/src/transport_manager.cpp
 * @brief The engine's ICE / DTLS / SRTP orchestration.
 *
 * A4a (v1-transport-manager-scaffold) ships the class skeleton and this
 * empty implementation so the engine target still compiles.  A4b1
 * (v1-transport-manager-facade) adds the injected constructor and the
 * five narrow accessors: the class becomes a facade over the engine's
 * transport state, holding references and owning nothing.  A4b2
 * (v1-transport-manager-session) moves the four transport-session init
 * methods out of `engine_transport.cpp` into this file — a mechanical
 * move, behaviour unchanged.  The engine members the moved bodies reach
 * (`EngineConfig`, the callbacks, `ice_t_`, the engine-method hooks) are
 * passed in as parameters by the forwarding stubs.
 */
#include "transport_manager.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <nimrtc/core/bytes.hpp>
#include <nimrtc/core/engine_errors.hpp>
#include <nimrtc/core/log.hpp>
#include <nimrtc/core/registry.hpp>
#include <nimrtc/dtls/dtls.hpp>
#include <nimrtc/dtls/dtls_session_iface.hpp>
#include <nimrtc/engine/pal/engine_plugin_resolver.hpp>
#include <nimrtc/rtp/packet.hpp>
#include <nimrtc/srtp/srtp.hpp>
#include <nimrtc/transport/transport_selector.hpp>
#include <nimrtc/transport/transport_strategy.hpp>
#include <nimrtc/web_transport/web_transport_session_factory.hpp>

#include "engine_audio_bitrate_ceiling.hpp"
#include "engine_connectivity_profile.hpp"
#include "engine_ice_recovery.hpp"
#include "engine_srtp_profile.hpp"

// Brings `pal::make_plugin` and `detail::parse_net_feedback_policy`
// (v1-transport-manager-bwe).  The header itself must stay free of
// engine_impl.hpp; the translation unit may pull it in.
#include "engine_impl.hpp"

namespace nimrtc::engine::detail {

struct TransportManager::Impl {
    // References, not ownership.  The engine's `Impl` owns the state and
    // outlives this facade; these references die with this pimpl.
    std::weak_ptr<nimrtc::dtls::IDtlsSession>& dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext>& srtp;
    nimrtc::TransportSession& session;
    detail::SecurityState& security;
    detail::FeedbackState& feedback;
};

TransportManager::TransportManager(
    std::weak_ptr<nimrtc::dtls::IDtlsSession>& dtls,
    std::unique_ptr<nimrtc::srtp::SrtpContext>& srtp,
    nimrtc::TransportSession& session,
    detail::SecurityState& security,
    detail::FeedbackState& feedback)
    : impl_(std::make_unique<Impl>(Impl{dtls, srtp, session, security, feedback})) {}

TransportManager::~TransportManager() = default;

std::weak_ptr<nimrtc::dtls::IDtlsSession>& TransportManager::dtls_session() { return impl_->dtls; }
std::unique_ptr<nimrtc::srtp::SrtpContext>& TransportManager::srtp_context() { return impl_->srtp; }
nimrtc::TransportSession& TransportManager::transport_session() { return impl_->session; }
detail::SecurityState& TransportManager::security_state() { return impl_->security; }
detail::FeedbackState& TransportManager::feedback_state() { return impl_->feedback; }

// ---------------------------------------------------------------------------
// BWE / scheduler (moved from `engine_transport.cpp`; behaviour unchanged).
// The engine members the bodies used to reach are passed in as parameters
// by the forwarding stubs (A4b2's "参数传入" pattern).
// ---------------------------------------------------------------------------
void TransportManager::init_bwe_scheduler(
    const EngineConfig& config,
    const EngineErrorCallback& on_error,
    plugins::IICETransport* ice,
    std::unique_ptr<plugins::IBwe>& bwe,
    std::unique_ptr<plugins::INetFeedback>& net_feedback,
    std::unique_ptr<plugins::IXrReport>& xr_report,
    std::unique_ptr<plugins::IScheduler>& scheduler) noexcept {
    // ---- BWE plugin -------------------------------------------------------
    // Created and opened here; injected into the ICE transport via set_bwe().
    // If bwe_name is empty, BWE is skipped (passthrough — "transport" profile).
    if (!config.bwe_name.empty() && !bwe) {
        // Failure policy: Warn (matches pre-Slice-1.5 behaviour — BWE is
        // optional, so a missing or broken plugin degrades to "no BWE"
        // with a diagnostic log line, not an on_error fire).
        (void)pal::make_plugin<&pal::resolve_bwe>(
            config.bwe_name,
            bwe,
            config.bwe_config,
            {.err_open_failed = core::kEngineInternal,  // unused (Warn)
             .err_missing = core::kEngineInternal,      // unused (Warn)
             .open_fail_mode = pal::PluginFailureMode::Warn,
             .missing_mode = pal::PluginFailureMode::Warn,
             .on_error = on_error});
    }

    // ---- Net feedback collector (v1.2.0 M1, F2) --------------------------
    //
    // The collector is the *producer* side of the bandwidth loop: the
    // engine routes the receiver-side network signals of every inbound
    // RTCP compound datagram to it, and the engine hands its aggregated
    // snapshot to the estimator.  Without it the estimator is never fed
    // and the bandwidth target stays pinned at its initial value.
    //
    // Failure policy: Warn, like BWE and the scheduler — a missing
    // collector degrades to "no adaptive bandwidth" with a diagnostic,
    // not to a failed session.
    if (!config.net_feedback_name.empty() && !net_feedback) {
        (void)pal::make_plugin<&pal::resolve_net_feedback>(
            config.net_feedback_name,
            net_feedback,
            nullptr,   // the collector's factory takes no config
            {.err_open_failed = core::kEngineInternal,  // unused (Warn)
             .err_missing = core::kEngineInternal,      // unused (Warn)
             .open_fail_mode = pal::PluginFailureMode::Warn,
             .missing_mode = pal::PluginFailureMode::Warn,
             .on_error = on_error});

        // The jitter in a Receiver Report is expressed in RTP timestamp
        // units of the stream the report describes, so the collector
        // needs that stream's clock rate to convert it to milliseconds.
        // The peer reports on *our* outbound stream, whose clock rate is
        // the audio codec's (the outbound media the engine sends is
        // audio; the video stream shares the 90 kHz video clock, which
        // the collector does not model separately).
        if (net_feedback) {
            net_feedback->set_stream_clock_rate(config.audio_codec.clock_rate);

            // The signal-selection policy (ADR-018 Decision 2).  The
            // collector owns the decision; the engine only states the
            // host's intent and the freshness window it wants.
            plugins::NetFeedbackConfig nfc;
            nfc.policy = detail::parse_net_feedback_policy(
                config.net_feedback_signal);
            nfc.transport_cc_timeout =
                core::Milliseconds{config.net_feedback_transport_cc_timeout_ms};
            net_feedback->set_config(nfc);
        }
    }

    // ---- XR report consumer (v1.2.0, session plan X1) -------------------
    //
    // The consumer decodes the peer's RFC 3611 extended reports.  The
    // engine's RTCP demux routes the XR sub-packets (payload type 207)
    // into it; without a consumer the XR sub-packet is recognised and
    // dropped, which is the pre-v1.2.0 behaviour.
    //
    // Failure policy: Warn, like BWE and the net-feedback collector — a
    // missing consumer degrades to "no XR statistics" with a diagnostic,
    // not to a failed session.
    if (!config.xr_report_name.empty() && !xr_report) {
        (void)pal::make_plugin<&pal::resolve_xr_report>(
            config.xr_report_name,
            xr_report,
            nullptr,   // the consumer's factory takes no config
            {.err_open_failed = core::kEngineInternal,  // unused (Warn)
             .err_missing = core::kEngineInternal,      // unused (Warn)
             .open_fail_mode = pal::PluginFailureMode::Warn,
             .missing_mode = pal::PluginFailureMode::Warn,
             .on_error = on_error});
    }

    // ---- Scheduler plugin ------------------------------------------------
    // Created and opened here; injected into the ICE transport via
    // set_scheduler().  If scheduler_config.enabled is false, scheduler is
    // skipped (direct ICE send).
    if (config.scheduler_config.enabled && !scheduler) {
        (void)pal::make_plugin<&pal::resolve_scheduler>(
            config.scheduler_name,
            scheduler,
            config.scheduler_config,
            {.err_open_failed = core::kEngineInternal,
             .err_missing = core::kEngineInternal,
             .open_fail_mode = pal::PluginFailureMode::Warn,
             .missing_mode = pal::PluginFailureMode::Warn,
             .on_error = on_error});
    }

    // ---- Inject into ICE transport ---------------------------------------
    // The ICE transport is set by the time init_bwe_scheduler() is called
    // (pre_open / open both create it first).
    if (ice) {
        ice->set_bwe(bwe.get());
        ice->set_scheduler(scheduler.get());
    }
}

void TransportManager::feed_bwe_from_net_feedback(
    std::unique_ptr<plugins::INetFeedback>& net_feedback,
    std::unique_ptr<plugins::IBwe>& bwe) noexcept {
    if (!net_feedback || !bwe) return;

    // ---- "Fail loudly" (ADR-018 Decision 2) -----------------------------
    //
    // Under the kRequireTransportCc policy the collector reports the
    // transport-cc path as unavailable instead of falling back silently.
    // The engine surfaces that once per session.  The estimator keeps
    // running on the loss/RTT path — a starved estimator is a worse
    // failure than a degraded one — but the host learns that its
    // transport-cc path is broken.
    if (net_feedback->transport_cc_unavailable() &&
        !feedback_state().transport_cc_unavailable_reported) {
        feedback_state().transport_cc_unavailable_reported = true;
        core::log::Logger::instance().warn(
            "engine[bwe]: transport-cc was required but is unavailable "
            "(the peer did not negotiate it, or its feedback stopped "
            "arriving) — the estimate is driven by the loss/RTT path");
    }

    const plugins::NetFeedbackSnapshot snap = net_feedback->snapshot();

    // Nothing new since the last feed.
    if (feedback_state().has_fed_feedback &&
        snap.timestamp == feedback_state().last_fed_feedback_ts) {
        return;
    }
    feedback_state().last_fed_feedback_ts = snap.timestamp;
    feedback_state().has_fed_feedback = true;

    // The collector has not seen any signal yet — nothing to report.
    if (!snap.has_loss_rtt && !snap.has_transport_cc &&
        !snap.remb_bps.has_value()) {
        return;
    }

    plugins::BweFeedback fb{};
    fb.timestamp      = snap.timestamp;
    fb.signal_source  = snap.source;
    fb.rtt            = snap.rtt;
    fb.remb_bps       = snap.remb_bps;

    switch (snap.source) {
        case plugins::NetFeedbackSource::kTransportCc:
            fb.packets_received = snap.tc_packets_received;
            fb.packets_lost     = snap.tc_packets_lost;
            fb.arrival_deltas_ms = snap.tc_arrival_deltas_ms;
            fb.ack_base_seq     = snap.tc_base_seq;
            fb.ack_seq_span     = snap.tc_packet_count;
            {
                // Single loss figure per feedback (A7): when a windowed
                // ratio exists it IS fb.loss_rate (loss_criterion already
                // prefers it, and telemetry must read the same number).
                // The per-feedback ratio is only the fallback when no
                // window has been measured yet.
                const std::uint32_t total =
                    snap.tc_packets_received + snap.tc_packets_lost;
                fb.loss_rate = snap.has_tc_loss_ratio
                    ? snap.tc_loss_ratio
                    : (total > 0
                        ? static_cast<double>(snap.tc_packets_lost) /
                              static_cast<double>(total)
                        : 0.0);
            }
            // The windowed, smoothed ratio (RFC 8698 §5.1.2): measured
            // over an observation window, with the overlapping feedback
            // windows de-duplicated by the collector.  This is the one
            // the estimator judges on.
            fb.windowed_loss_rate    = snap.tc_loss_ratio;
            fb.has_windowed_loss_rate = snap.has_tc_loss_ratio;
            // The window's **counts** travel with the ratio: a ratio
            // over N packets resolves to 1/N, so the ratio alone cannot
            // tell one jittered packet from a fifth of the window
            // dropped.  The count is what tells them apart.
            fb.windowed_packets_lost  = snap.tc_window_packets_lost;
            fb.windowed_packets_total = snap.tc_window_packets_total;
            break;

        case plugins::NetFeedbackSource::kLossRtt:
            fb.loss_rate        = snap.loss_rate;
            fb.packets_received = snap.packets_received;
            fb.packets_lost     = snap.packets_lost;
            break;

        case plugins::NetFeedbackSource::kRemb:
            // REMB alone carries no loss information; the estimator
            // treats a REMB-only sample as "clean" and applies its
            // trust factor.
            fb.loss_rate        = 0.0;
            fb.packets_received = snap.packets_received;
            fb.packets_lost     = snap.packets_lost;
            break;
    }

    bwe->on_feedback(fb);
    ++feedback_state().bwe_feedback_samples;
}

void TransportManager::shutdown_bwe_scheduler(
    plugins::IICETransport* ice,
    std::unique_ptr<plugins::IBwe>& bwe,
    std::unique_ptr<plugins::INetFeedback>& net_feedback,
    std::unique_ptr<plugins::IXrReport>& xr_report,
    std::unique_ptr<plugins::IScheduler>& scheduler) noexcept {
    auto close_plugin = [](auto& p) {
        if (p) p->close();
        p.reset();
    };
    close_plugin(bwe);
    close_plugin(net_feedback);
    // v1.2.0 (session plan X1): the XR report consumer.
    close_plugin(xr_report);
    close_plugin(scheduler);
    if (ice) {
        ice->set_bwe(nullptr);
        ice->set_scheduler(nullptr);
    }
}

// ---------------------------------------------------------------------------
// Pacing / bitrate allocation (moved from `engine_transport.cpp`; behaviour
// unchanged).  The engine members the bodies used to reach are passed in as
// parameters by the forwarding stubs (A4b2's "参数传入" pattern); `xr` rides
// the same path — the injected-constructor contract is frozen (A4b1), so the
// state stays in the engine's `Impl` and is handed over per call (spec §二's
// preferred fallback).  `video_state` does **not** ride the path: ADR-080
// narrows the contract to its unconditionally-compiled pieces
// (`VideoStreamSet` / `video_bytes_sent` / `RateWindow`) — see the header.
// ---------------------------------------------------------------------------
void TransportManager::update_pacing_rates(
    const EngineConfig& config,
    std::unique_ptr<plugins::IScheduler>& scheduler,
    std::unique_ptr<plugins::IBwe>& bwe,
    int audio_bitrate_current_bps,
    std::uint32_t peer_tmmbr_limit_bps) noexcept {
    if (!config.media_pacing_enabled) return;
    if (!scheduler || !bwe) return;

    // The session budget is the BWE estimate, clamped by the peer's
    // TMMBR limit (v1.2.0, session plan X5) — the peer is the one who
    // knows what it can receive, and the TMMBN we send is a promise
    // that the limit is in force.
    std::uint32_t estimate = bwe->estimate().target_bitrate_bps;
    const std::uint32_t peer_limit = peer_tmmbr_limit_bps;
    if (peer_limit > 0 && (estimate == 0 || estimate > peer_limit)) {
        estimate = peer_limit;
    }
    if (estimate == 0) {
        // No estimate yet — the estimator has not heard from the network.
        // Reading that as "no bandwidth at all" would freeze the stream,
        // so the pacer keeps the rates it has.
        return;
    }

    // ---- The split ----------------------------------------------------
    //
    // The rule itself lives in `bandwidth_allocation.hpp` (v1.2.0, video
    // plan F8) and is the very same rule the audio bitrate adaptation
    // uses — one rule, not two.
    //
    // The split was already computed by `tick()` — in
    // `compute_video_stream_shares()`, the one function that owns it.
    // The pacer reads the result rather than recomputing it, so the
    // class rates and the per-stream shares can never disagree.
    const detail::BandwidthAllocation& alloc = feedback_state().pacing_allocation_;
    if (alloc.targets.empty()) return;

    // ---- The class rates ------------------------------------------------
    //
    // The audio class runs at the rate its encoder is really sending, or
    // at its allocation if that is higher: the reserved floor is a
    // *right*, not a cap.  Using the encoder's current rate (rather than
    // the allocation) matters while the bitrate adaptation is still
    // ramping down — pacing the audio below the rate its encoder is
    // still producing would add latency to the call for no gain.
    std::uint32_t audio_rate = alloc.targets[0];
    if (audio_bitrate_current_bps > 0 &&
        static_cast<std::uint32_t>(audio_bitrate_current_bps) > audio_rate) {
        audio_rate = static_cast<std::uint32_t>(audio_bitrate_current_bps);
    }

    // ...but never above the peer's TMMBR limit.  The encoder may still
    // be ramping down towards the limit (the adaptation step is
    // rate-limited), and the pacer must not let the *old* rate through
    // in the meantime: the TMMBN is a promise that the limit is in
    // force, and the pacer is the last thing between the encoder and the
    // wire.  The tighter of the two wins (v1.2.0, session plan X5).
    if (peer_limit > 0 && audio_rate > peer_limit) {
        audio_rate = peer_limit;
    }

    // The video class runs at the sum of the streams' shares of what the
    // audio left, capped by what the encoders produce.  The class rate
    // is the *sum* because the scheduler paces the whole video class as
    // one queue; the per-stream share is what the individual stream's
    // rate controller (plan D) and the per-stream statistics (H4) use.
    std::uint32_t video_rate = 0;
    for (std::size_t i = 1; i < alloc.targets.size(); ++i) {
        video_rate += alloc.targets[i];
    }
    const std::uint32_t video_ceiling_total = feedback_state().video_ceiling_total_bps;
    if (video_ceiling_total > 0 && video_rate > video_ceiling_total) {
        video_rate = video_ceiling_total;
    }

    // The scheduler ignores an unchanged rate, so pushing the same
    // numbers every tick costs a comparison, not a reconfiguration.
    scheduler->set_pacing_rate(plugins::PacedClass::kAudio, audio_rate);
    scheduler->set_pacing_rate(plugins::PacedClass::kVideo, video_rate);
}

void TransportManager::feed_video_measured_bitrate(
    std::unique_ptr<plugins::IVideoBitrateController>& controller,
    detail::VideoStreamSet& video_streams,
    std::uint64_t& video_bytes_sent,
    detail::RateWindow& video_rate_window) noexcept {
    // The default stream's controller is the engine's own member; the
    // extra streams each have their own.
    const bool have_default = (controller != nullptr);
    const bool have_extra = !video_streams.streams.empty();
    if (!have_default && !have_extra) return;

    const std::int64_t now_us = static_cast<std::int64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            core::SteadyClock::now().time_since_epoch()).count());

    // ---- The default stream ----------------------------------------------
    //
    // `video_bytes_sent` counts the bytes the engine put on the wire
    // (post-SRTP, so it is what the peer actually receives).
    if (have_default) {
        std::uint32_t measured_bps = 0;
        if (video_rate_window.observe(video_bytes_sent, now_us, measured_bps)) {
            controller->on_measured_bitrate(measured_bps);
        }
    }

    // ---- The extra streams ------------------------------------------------
    //
    // Each extra stream keeps its own counter (`VideoStream::bytes_sent`)
    // and its own window, and is handed its own rate.
    for (auto& stream : video_streams.streams) {
        if (!stream->controller) continue;
        std::uint32_t measured_bps = 0;
        if (stream->rate_window.observe(stream->bytes_sent, now_us,
                                        measured_bps)) {
            stream->controller->on_measured_bitrate(measured_bps);
        }
    }
}

void TransportManager::compute_video_stream_shares(
    std::uint32_t estimate,
    const EngineConfig& config,
    std::shared_ptr<plugins::IVideoEncoder>& video_encoder,
    std::uint32_t peer_tmmbr_limit_bps,
    detail::VideoStreamSet& video_streams) noexcept {
    detail::BandwidthAllocation& alloc = feedback_state().pacing_allocation_;
    alloc.targets.clear();
    if (estimate == 0) return;

    // ---- The demands ---------------------------------------------------
    //
    // The audio is the *reserved* stream (it takes its share first and
    // keeps a hard floor); the video is the *elastic* one (it shares
    // what the audio left).  The split rule itself lives in
    // `bandwidth_allocation.hpp` (v1.2.0, video plan F8) and is the very
    // same rule the audio bitrate adaptation uses — one rule, not two.
    std::vector<detail::BandwidthDemand>& demands = feedback_state().pacing_demands_;
    demands.clear();

    const int audio_ceiling = resolve_audio_bitrate_ceiling(config);
    int audio_floor = config.audio_min_bitrate_bps > 0
                          ? config.audio_min_bitrate_bps
                          : 1000;
    // The peer's TMMBR limit wins over the local floor here too — the
    // same "peer-wins" rule the audio encoder adaptation uses (OD-E
    // decision 3).  Without it the reserved demand would claim more
    // than the (peer-limited) estimate, the session would report a
    // deficit, and the elastic video stream would be starved by a
    // promise the engine is about to break anyway.
    int audio_cap = audio_ceiling;
    const std::uint32_t peer_limit = peer_tmmbr_limit_bps;
    if (peer_limit > 0) {
        if (audio_floor > static_cast<int>(peer_limit)) {
            audio_floor = static_cast<int>(peer_limit);
        }
        if (audio_cap <= 0 || audio_cap > static_cast<int>(peer_limit)) {
            audio_cap = static_cast<int>(peer_limit);
        }
    }
    demands.push_back(detail::reserved_audio_demand(
        config.audio_bwe_share,
        static_cast<std::uint32_t>(audio_floor),
        static_cast<std::uint32_t>(audio_cap > 0 ? audio_cap : 0)));

    // The video's ceiling is what its encoder is configured to produce:
    // the video may not be paced faster than it encodes, and a video
    // that cannot use its whole share does not hold it hostage.
    //
    // Remote-desktop plan H1: there is now **one demand per active
    // video stream** — the default stream plus every extra one.  The
    // rule (`allocate_bandwidth`) was already designed for that (it
    // takes a demand *list* and returns a parallel target list), so the
    // multi-stream case needs no new arithmetic: the elastic pool is
    // split between the streams by their weights, and each stream's
    // share is written back to its own state (`VideoStream::share_bps`)
    // so the per-stream statistics (H4) and the per-stream rate
    // controller (plan D) see the same number the pacer uses.
    const std::size_t video_demands = 1u + video_streams.streams.size();
    demands.reserve(1u + video_demands);

    std::uint32_t video_ceiling_total = 0;
    {
        std::uint32_t default_ceiling = 0;
        if (video_encoder) default_ceiling = video_encoder->config().bitrate_bps;

        detail::BandwidthDemand video_demand;
        video_demand.reserved   = false;
        video_demand.weight      = video_streams.default_weight;
        video_demand.ceiling_bps = default_ceiling;
        demands.push_back(video_demand);
        video_ceiling_total += default_ceiling;

        for (const auto& stream : video_streams.streams) {
            detail::BandwidthDemand d;
            d.reserved   = false;
            d.weight      = stream->weight;
            // The encoder is what produces the stream's frames, so its
            // configured bitrate is the stream's ceiling.  (`IVideoCodec`
            // was split into an encoder / decoder pair; the *encoder*
            // half carries the outbound configuration.)
            d.ceiling_bps = stream->encoder ? stream->encoder->config().bitrate_bps : 0u;
            demands.push_back(d);
            video_ceiling_total += d.ceiling_bps;
        }
    }

    // The total ceiling, for the pacer's class rate.
    feedback_state().video_ceiling_total_bps = video_ceiling_total;

    alloc = detail::allocate_bandwidth(estimate, demands);
    if (alloc.targets.size() != demands.size()) {
        alloc.targets.clear();
        return;
    }

    // ---- The write-back -------------------------------------------------
    //
    // Each stream keeps the share the rule gave it, so the number the
    // pacer uses and the number the stream's own controller sees are the
    // same one.  The default stream's share lives in the set (its plugin
    // instances are the engine's own members).
    {
        const auto& streams = video_streams;
        for (std::size_t i = 0; i < streams.streams.size(); ++i) {
            const std::size_t idx = 2 + i;
            if (idx < alloc.targets.size()) {
                streams.streams[i]->share_bps = alloc.targets[idx];
            } else {
                // No target for this stream (the demand list and the
                // stream list disagree): the share is *unknown*, not
                // zero — the controller falls back to the raw estimate.
                streams.streams[i]->share_bps = 0;
            }
        }
        if (alloc.targets.size() > 1) {
            video_streams.default_share_bps =
                alloc.targets[1];
        }
    }
}

// ---------------------------------------------------------------------------
// tick() orchestration (moved from the `NimRTCEngine::tick()` body; behaviour
// unchanged).  The three transport-plane steps used to be inlined in the
// engine's main loop; the engine members they reach are passed in as
// parameters by the tick() body (A4b2's "参数传入" pattern).
// ---------------------------------------------------------------------------
void TransportManager::push_bwe_estimate_to_scheduler(
    std::unique_ptr<plugins::IBwe>& bwe,
    std::unique_ptr<plugins::IScheduler>& scheduler,
    std::uint32_t peer_tmmbr_limit_bps) noexcept {
    if (!bwe || !scheduler) return;

    // estimate() is cheap (reads an atomic snapshot in the AIMD impl) and
    // tick() is on the engine thread, so no extra locks.  The push is
    // skipped when target_bps == 0 so the scheduler keeps its previous
    // budget rather than reading "0 = total sender pause" on a transient
    // BWE startup glitch.
    std::uint32_t target_bps = bwe->estimate().target_bitrate_bps;
    const std::uint32_t peer_limit = peer_tmmbr_limit_bps;
    if (peer_limit > 0 && (target_bps == 0 || target_bps > peer_limit)) {
        target_bps = peer_limit;
    }
    if (target_bps > 0) {
        scheduler->on_bwe_update(target_bps);
    }
}

void TransportManager::compute_video_stream_shares_from_bwe(
    std::unique_ptr<plugins::IBwe>& bwe,
    const EngineConfig& config,
    std::shared_ptr<plugins::IVideoEncoder>& video_encoder,
    std::uint32_t peer_tmmbr_limit_bps,
    detail::VideoStreamSet& video_streams) noexcept {
    if (!bwe) return;

    // The peer's TMMBR limit wins over the estimate here (v1.2.0, session
    // plan X5) — the tightest of the two is the budget the split sees.
    std::uint32_t budget = bwe->estimate().target_bitrate_bps;
    const std::uint32_t peer_limit = peer_tmmbr_limit_bps;
    if (peer_limit > 0 && (budget == 0 || budget > peer_limit)) {
        budget = peer_limit;
    }
    if (budget > 0) {
        compute_video_stream_shares(budget, config, video_encoder, peer_limit,
                                    video_streams);
    }
}

void TransportManager::drain_scheduler(
    SessionState& state,
    plugins::IICETransport* ice,
    std::unique_ptr<plugins::IScheduler>& scheduler) noexcept {
    if (!scheduler) return;
    // Q5: when the transport is dead (ICE failed, or dropped after having
    // been up), the packets in the scheduler cannot go anywhere — libjuice
    // refuses every one of them.  Draining them anyway is what produced
    // 26 627 refusals in the 24 h soak, so the drain is skipped entirely.
    if (state.ice_send_blocked.load(std::memory_order_acquire)) return;

    scheduler->drain_with(
        64,
        [&](plugins::Priority, core::ByteSpan data) noexcept -> bool {
            if (!ice) return false;
            // Same gate, one level down: a packet that was queued before
            // the outage must not be pushed into a dead transport.
            if (state.ice_send_blocked.load(std::memory_order_acquire)) {
                return false;
            }
            plugins::BufferView bv{data.data(), data.size()};
            ice->send(bv, {});
            return true;
        });
}

// ---------------------------------------------------------------------------
// Transport strategy resolution — the Selector run (moved from
// `engine_transport.cpp`; behaviour unchanged).
// ---------------------------------------------------------------------------
std::uint32_t TransportManager::init_transport_strategy(
    SessionState& state, const EngineConfig& config,
    const EngineErrorCallback& on_error) noexcept {
    {
        // Sentinel: `cfg.transport_strategy_name == "shell"` opts out of
        // real ICE/DTLS entirely and picks the Slice 8 shell factory
        // (id="default", whose accessors return references to
        // null-instance singletons whose methods are no-ops /
        // kErrNotReady).
        const bool is_shell = (config.transport_strategy_name == "shell");

        // ---- The strategy name → TransportRequirements ------------------
        std::string resolved_name;
        TransportRequirements req;
        if (is_shell) {
            resolved_name = "shell";
            req = kStrategyBrowserCall;
        } else {
            try {
                ProfileTransportInput in;
                in.strategy = config.transport_strategy_name;
                in.media_max_p99_ms = config.transport_media_max_p99_ms;
                req = requirements_from_profile_input(in);
                resolved_name = config.transport_strategy_name.empty()
                    ? std::string_view{"browser-call"}
                    : config.transport_strategy_name;
            } catch (const std::invalid_argument& e) {
                state.last_open_rc = core::kEngineInvalidParam;
                const std::string msg = std::string{"transport_strategy_name: "} + e.what();
                core::log::Logger::instance().error(msg);
                if (on_error) on_error(core::kEngineInvalidParam, msg);
                return core::kEngineInvalidParam;
            }
        }
        state.resolved_strategy_name = resolved_name;
        state.resolved_media_max_p99_ms = req.max_p99_ms;

        // ---- The per-stack backend selection (from EngineConfig) --------
        StackConfig scfg;
        scfg.ice_id  = config.transport_name.empty() ? std::string{"ice"}
                                                      : config.transport_name;
        scfg.dtls_id = config.dtls_name.empty() ? std::string{"wolfssl"}
                                                  : config.dtls_name;
        scfg.sctp_id = config.sctp_socket_name.empty() ? std::string{"stub"}
                                                        : config.sctp_socket_name;
        // `scfg.rtp_id` keeps the struct default ("webrtc" — the id the
        // RTP module registers).  There is deliberately no
        // `EngineConfig::rtp_name` knob: the RTP layer is not a
        // user-pluggable seam yet.
        scfg.raw_id  = config.raw_udp_name;

        // ---- The SRTP protection profile (v1-gm-srtp-profile) ----------
        //
        // `EngineConfig::srtp_profile` is a **wire profile name**
        // (RFC 5764 §4.1.2), not a backend id and not a seam id.  It is
        // resolved here -- once, at open() time -- into the profile the
        // DTLS handshake must negotiate.
        //
        // An unknown name is a **hard failure**.  The engine must not
        // silently fall back to AES-128-CM: "the host declared national
        // crypto, the media is actually protected with AES" is a
        // fail-open, and it is worse than refusing the session
        // (ADR-081 §3).
        //
        // The matching wire name is also stashed in `state` so the SRTP
        // layer can install the keys under the same suite the handshake
        // negotiated (the "engine thinks X, the handshake thinks Y"
        // failure mode the slice spec calls out).
        {
            const SrtpProfileBinding* binding =
                find_srtp_profile_binding(config.srtp_profile);
            if (!binding) {
                state.last_open_rc = core::kEngineInvalidParam;
                const std::string msg =
                    std::string{"engine: unknown SRTP protection profile '"} +
                    config.srtp_profile +
                    "'. Known profiles: " + [] {
                        std::string names;
                        std::size_t count = 0;
                        const SrtpProfileBinding* all =
                            all_srtp_profile_bindings(count);
                        for (std::size_t i = 0; i < count; ++i) {
                            if (!names.empty()) names += ", ";
                            names += all[i].wire_name;
                        }
                        return names.empty() ? std::string{"<none>"} : names;
                    }() +
                    ". The profile name must match exactly (it is a "
                    "protocol string).";
                core::log::Logger::instance().error(msg);
                if (on_error) on_error(core::kEngineInvalidParam, msg);
                return core::kEngineInvalidParam;
            }
            scfg.srtp_profile = binding->dtls_profile;
            state.resolved_srtp_profile = binding->dtls_profile;
            state.resolved_srtp_suite = binding->suite;
            state.resolved_srtp_backend_id = std::string{binding->backend_id};
            core::log::Logger::instance().info(
                std::string{"engine: SRTP profile resolved: "} +
                std::string{binding->wire_name} + " (backend=" +
                std::string{binding->backend_id} + ")");
        }

        // The control stack opens its **own** UDP socket (plan G2), so
        // it needs its own bind address.  The port stays 0 (OS picks).
        scfg.raw_local_host = config.local_bind_address;

        // ---- Bind the Selector to the plugin registry --------------------
        CapabilitySelector selector(
            [](std::string_view id) -> const ITransportStackFactory* {
                return core::PluginRegistry::instance().get_transport_stack(id);
            },
            [](const ITransportStackFactory* factory,
               const StackConfig& cfg) -> std::unique_ptr<ITransportStack> {
                return factory ? factory->create(cfg) : nullptr;
            },
            scfg);

        // ---- The user's explicit media-stack choice ----------------------
        if (is_shell) {
            selector.set_media_factory_override("default");
        } else if (!config.transport_stack_name.empty()) {
            selector.set_media_factory_override(config.transport_stack_name);
        }

        // ---- Apply the Selector -----------------------------------------
        TransportSession session = selector.select(req);
        const auto trace = selector.last_trace();

        if (trace.media_factory_id.empty()) {
            state.last_open_rc = core::kEngineInvalidParam;
            const std::string msg =
                std::string{"engine: transport strategy '"} +
                state.resolved_strategy_name +
                "' did not resolve a media stack (the §5.3 rule set "
                "produced no factory id). The webrtc-quic stack "
                "(Slice 7.x 二期) is not implemented yet.";
            core::log::Logger::instance().error(msg);
            if (on_error) on_error(core::kEngineInvalidParam, msg);
            return core::kEngineInvalidParam;
        }
        state.resolved_media_factory_id = trace.media_factory_id;
        state.resolved_control_factory_id = trace.control_factory_id;

        // The Selector built the stacks; the engine owns them from here.
        transport_session() = std::move(session);

        if (is_shell) {
            core::log::Logger::instance().info(
                "engine: transport strategy 'shell' — using Slice 8 "
                "shell stack factory (id=\"default\"); ICE/DTLS/SRTP "
                "are inactive by design");
        }

        core::log::Logger::instance().info(
            std::string{"transport: strategy '"} +
            state.resolved_strategy_name +
            "' resolved — media_factory_id='" +
            state.resolved_media_factory_id +
            "', control_factory_id='" +
            state.resolved_control_factory_id + "'");
    }
    return 0;
}

// ---------------------------------------------------------------------------
// TransportSession wiring + ICE pre-open configuration (moved from
// `engine_transport.cpp`; behaviour unchanged).
// ---------------------------------------------------------------------------
std::uint32_t TransportManager::init_transport_session(
    SessionState& state, const EngineConfig& config,
    const EngineErrorCallback& on_error,
    plugins::IICETransport*& ice,
    const plugins::OnIceRestart& on_ice_restart,
    const NimRTCEngine::EnginePeerRestartCallback& on_peer_restart,
    std::function<std::optional<IceCandidatePairInfo>()> current_pair,
    std::function<void(std::span<const std::uint8_t>)> on_control_bytes) noexcept {
    {
        if (!transport_session().media_stack) {
            state.last_open_rc = core::kEngineInternal;
            // The parked ICE block belongs to the session that is being
            // abandoned.  Leaving it in place would let it be applied to
            // a *later* session -- a latch of exactly the kind the
            // `fatal_rc_` guard exists to prevent: the next open() would
            // install credentials from a peer that is no longer there.
            state.pending_remote_ice.clear();
            const std::string msg =
                std::string{"engine: media stack factory '"} +
                state.resolved_media_factory_id +
                "' not registered or returned null (did "
                "nimrtc::transport::register_default_plugins() run "
                "before engine construction?).";
            core::log::Logger::instance().error(msg);
            if (on_error) on_error(core::kEngineInternal, msg);
            return core::kEngineInternal;
        }

        // Extract handles into the owned session.
        //   - ice: raw pointer (out of v0.13.0 scope; still safe because
        //     the engine never outlives the session's media_stack — see
        //     ~NimRTCEngine's delete impl_ ordering).
        //   - dtls_session(): weak_ptr (v0.13.0; auto-expires after close()).
        ice               = &transport_session().media_stack->ice();
        dtls_session()    = transport_session().media_stack->dtls_weak();

        // ---- The peer's ICE description, applied before gathering -------
        //
        // The answerer learns the offerer's ICE credentials before it
        // opens, and `set_remote_ice()` may have been called before the
        // transport existed -- in which case the block was parked in the
        // session state.  Apply it NOW: the ICE transport has been
        // created but `open()` (which starts candidate gathering) has not
        // run yet, so libjuice still gets to choose the CONTROLLED role
        // (RFC 8445 §6.1.2).
        //
        // Applying it any later would be too late: libjuice fixes the
        // role when gathering starts, and two agents that both gather as
        // CONTROLLING end up nominating different winners -- which is
        // what made the relayed verdict non-deterministic.
        if (!state.pending_remote_ice.empty()) {
            const std::string block = std::move(state.pending_remote_ice);
            state.pending_remote_ice.clear();
            if (ice->set_remote_description(block) != plugins::kOk) {
                // A rejected remote description is **fatal for this
                // session**, and the error says so.  Continuing here
                // used to leave the session gathering as CONTROLLING
                // with no remote credentials -- so the ICE role was
                // wrong, the peer never connected, and the only symptom
                // was "the call did not connect", several steps removed
                // from the cause.
                state.last_open_rc = core::kEngineInvalidParam;
                const std::string msg =
                    "engine: the peer's ICE description was rejected by the "
                    "ICE transport";
                core::log::Logger::instance().error(msg);
                if (on_error) on_error(core::kEngineInvalidParam, msg);
                return core::kEngineInvalidParam;
            }
            core::log::Logger::instance().info(
                "engine: the peer's ICE description was applied before "
                "gathering (the answerer takes the CONTROLLED role)");
        }

        // ---- Forward the peer's ICE restart to the host ------------------
        //
        // The transport detects a peer-initiated restart (new ICE
        // credentials in the remote description, RFC 8445 §9.1.1.1) and
        // regenerates its own credentials.  The host has to answer with
        // those, so we forward the event.
        //
        // The three references (`state` / `on_ice_restart` / `on_peer_restart`)
        // refer to engine-owned long-lived objects, so capturing them by
        // reference is safe in a lambda that outlives this method — and it
        // keeps the callbacks late-bound (the host may call set_on_ice_restart()
        // after open()).  `current_pair` is a std::function hook into the
        // engine, captured by value (its target holds the engine `this`).
        ice->set_on_ice_restart(
            [&state, &on_ice_restart, &on_peer_restart, current_pair] {
                if (on_ice_restart) on_ice_restart();

                // v1.4 N8: alongside the unchanged `set_on_ice_restart`, report
                // the path context.  A peer restart changes the *credentials*,
                // not the local path, so the old and new pairs are both the
                // current selection — empty `new_pair` means "not selected yet",
                // and the host reads that as "the local path has not changed,
                // the negotiation to answer is the peer's" (spec §五 三).
                if (on_peer_restart) {
                    const auto now_pair = current_pair();
                    NimRTCEngine::PeerRestartReport report;
                    report.old_pair = now_pair;
                    report.new_pair = now_pair;
                    report.reason = "peer-restart";
                    state.last_path_change_reason = report.reason;
                    state.last_path_change_new_pair = now_pair;
                    on_peer_restart(report);
                }
            });

        // Rule 2 warning: raw-udp-arq media has no DTLS.
        if (!dtls_session().lock()) {
            core::log::Logger::instance().warn(
                std::string{"engine: strategy '"} +
                state.resolved_strategy_name +
                "' uses media_factory_id='" +
                state.resolved_media_factory_id +
                "' with no DTLS (Rule 2 — raw-udp-arq media). "
                "Audio pipeline uses null-encoder; "
                "DTLS-dependent features (SRTP, DataChannel) inactive.");
        }

        core::log::Logger::instance().info(
            std::string{"engine: TransportSession built — "
                        "media='"} +
            state.resolved_media_factory_id +
            "', control='" +
            state.resolved_control_factory_id +
            "'");

        // ---- The control stack's raw-UDP receive path (plan G2) -----------
        if (transport_session().control_stack) {
            const bool wants_raw_control =
                config.control_channel_transport ==
                    plugins::ControlChannelTransport::kRawUdp ||
                config.control_channel_transport ==
                    plugins::ControlChannelTransport::kAuto;

            if (wants_raw_control) {
                transport_session().control_stack->start();
                core::log::Logger::instance().info(
                    "engine[control]: the control stack was started (plan "
                    "G2 — the control plane gets its own transport)");
            }

            if (transport_session().control_stack->has_control_path()) {
                // `on_control_bytes` is captured by value: the std::function
                // wraps the engine's `on_control_bytes` through the stub, so
                // its target is stable (the engine `this`).
                transport_session().control_stack->on_control(
                    [on_control_bytes](plugins::BufferView view) {
                        on_control_bytes(std::span<const std::uint8_t>(
                            view.data(), view.size()));
                    });
                core::log::Logger::instance().info(
                    "engine[control]: the control stack's raw-UDP path is "
                    "wired to the remote-desktop control channel (plan G2)");
            } else if (wants_raw_control) {
                core::log::Logger::instance().warn(
                    "engine[control]: the control stack was started but "
                    "exposes no control path — the control plane cannot "
                    "use the raw-UDP transport");
            }
        }
    }

    // ---- Apply pre-open ICE configuration ---------------------------------
    // set_bind_address / set_stun_server / set_local_port_range are safe
    // on null-instance ICE returns from RawUdpArqStack (they are no-ops).
    ice->set_bind_address(config.local_bind_address);

    // The connectivity profile (D6) fills the keys the host left unset.
    const auto stun = detail::resolve_stun_server(config.connectivity_profile,
                                                  config.stun_server_host,
                                                  config.stun_server_port);
    if (!stun.host.empty()) {
        ice->set_stun_server(stun.host, stun.port);
    }

    // The ICE-recovery policy (v1.4 N3, ADR-031 §2.2): resolved here so
    // poll_ice_recovery() can gate on it.
    state.ice_recovery_policy =
        detail::resolve_ice_recovery_policy(config.ice_recovery_policy);

    ice->set_local_port_range(config.local_port_range_begin,
                              config.local_port_range_end);
    // TURN servers are added via NimRTCEngine::add_turn_server() *before*
    // open() — they're applied to ice at that time, so no loop here.

    return 0;
}

// ---------------------------------------------------------------------------
// DataChannel factory verification (moved from `engine_transport.cpp`;
// behaviour unchanged).
// ---------------------------------------------------------------------------
std::uint32_t TransportManager::init_datachannel_registry(
    SessionState& state, const EngineConfig& config,
    const EngineErrorCallback& on_error, std::string& resolved_dc_factory_id) noexcept {
    // Step 1: backward-compat normalisation.
    std::string backend = config.datachannel_backend;
    bool legacy_direct_factory_id = false;
    if (backend.empty() && !config.datachannel_name.empty()) {
        if (config.datachannel_name == "sctp") {
            backend = "sctp";   // explicit: the retired family, rejected below
        } else {
            // Power-user factory override.
            backend              = config.datachannel_name;
            legacy_direct_factory_id = true;
        }
    }

    // Step 2: dispatch.
    if (backend.empty()) {
        // Disabled — resolved id stays empty, no factory resolution.
        core::log::Logger::instance().debug(
            "engine: DataChannel disabled (datachannel_backend == \"\" "
            "&& datachannel_name.empty())");
        return 0;
    }

    if (legacy_direct_factory_id) {
        // v0.x power-user path: `datachannel_name` held a custom factory id.
        resolved_dc_factory_id = backend;
        const plugins::IDataChannelFactory* dcf =
            pal::resolve_datachannel(resolved_dc_factory_id);
        if (dcf) {
            core::log::Logger::instance().info(
                std::string("engine: DataChannel plugin '")
                    .append(dcf->id())
                    .append("' ready (legacy datachannel_name resolved via "
                            "core::PluginRegistry::get_datachannel)"));
        } else {
            core::log::Logger::instance().warn(
                std::string("engine: DataChannel plugin '")
                    .append(resolved_dc_factory_id)
                    .append("' not registered (legacy datachannel_name; "
                            "create_data_channel() will return nullptr)"));
        }
        return 0;
    }

    if (backend == "sctp") {
        // ---- Retired backend (v1.2.0, DataChannel capability plan
        //      WP-A / DEC-4 decision A1) --------------------------
        std::string msg =
            std::string("engine: datachannel_backend='sctp' is a test-only "
                        "backend (an in-process loopback socket) and "
                        "was retired from the public backend selector; it "
                        "cannot reach a peer. Use \"web_transport\" (the "
                        "default) for the WebTransport/QUIC data plane, or "
                        "\"\" to disable the data plane.");
        core::log::Logger::instance().error(msg);
        state.last_open_rc = core::kEngineInternal;
        if (on_error) on_error(core::kEngineInternal, msg);
        resolved_dc_factory_id.clear();   // force nullptr path in create_data_channel
        return core::kEngineInternal;
    }

    if (backend == "web_transport") {
        // v1.0.0 production data plane.  Factory id is fixed to
        // "web_transport".
        resolved_dc_factory_id = "web_transport";

        const plugins::IDataChannelFactory* dcf =
            pal::resolve_datachannel(resolved_dc_factory_id);
        if (dcf) {
            core::log::Logger::instance().info(
                std::string("engine: DataChannel backend='web_transport' "
                            "ready (factory '")
                    .append(dcf->id())
                    .append("' resolved via core::PluginRegistry::get_datachannel)"));
        } else {
            core::log::Logger::instance().warn(
                "engine: DataChannel backend='web_transport' but factory "
                "'web_transport' is not registered (was "
                "NIMRTC_ENABLE_WEB_TRANSPORT_MSQUIC=OFF at build time? "
                "create_data_channel() will return nullptr)");
        }

        // Also verify the WebTransport session factory (readiness only).
        if (config.web_transport_name.empty()) {
            core::log::Logger::instance().warn(
                "engine: DataChannel backend='web_transport' but "
                "web_transport_name is empty (skipping session factory lookup)");
        } else {
            const web_transport::IWebTransportSessionFactory* wtf =
                pal::resolve_web_transport(config.web_transport_name);
            if (wtf) {
                core::log::Logger::instance().info(
                    std::string("engine: WebTransport session factory '")
                        .append(wtf->id())
                        .append("' ready (factory resolved via "
                                "core::PluginRegistry::get_web_transport)"));
            } else {
                core::log::Logger::instance().warn(
                    std::string("engine: WebTransport session factory '")
                        .append(config.web_transport_name)
                        .append("' not registered (the engine will not be "
                                "able to create the session; this becomes "
                                "fatal in the rc.1 PR that wires "
                                "DTLS↔WebTransport plumbing)"));
            }
        }
        return 0;
    }

    // Unknown backend — hard error.  No silent fallback to "sctp".
    std::string msg = std::string("engine: datachannel_backend='") + backend
        + "' is not recognised (valid: \"web_transport\", \"\"; "
          "see docs/plan/v0.14-plan.md §2.1 / docs/plan/v1.0-plan.md §2.1.1)";
    core::log::Logger::instance().error(msg);
    state.last_open_rc = core::kEngineInternal;
    if (on_error) on_error(core::kEngineInternal, msg);
    resolved_dc_factory_id.clear();   // force nullptr path in create_data_channel
    return core::kEngineInternal;
}

// ---------------------------------------------------------------------------
// SRTP context creation + DTLS open + ICE callbacks (moved from
// `engine_transport.cpp`; behaviour unchanged).
// ---------------------------------------------------------------------------
std::uint32_t TransportManager::init_dtls_handshake(
    SessionState& state, const EngineConfig& config,
    const EngineErrorCallback& on_error, plugins::IICETransport* ice,
    std::function<void(const plugins::BufferView&)> on_transport_recv) noexcept {
    // ---- SRTP ----------------------------------------------------------
    // The crypto backend is resolved through the registry.  An unknown id
    // is a HARD failure: the engine must not silently fall back to libsrtp.
    //
    // Which id is used depends on the resolved SRTP profile
    // (v1-gm-srtp-profile): a **known** profile decides its own backend
    // (`state.resolved_srtp_backend_id`), and `EngineConfig::srtp_backend_name`
    // is ignored for it.  Only a profile the engine does not know falls
    // back to `srtp_backend_name` -- and an unknown profile is already a
    // hard failure in `init_transport_strategy()`, so this branch is the
    // "the host drove the SRTP layer directly" case.
    //
    // **Empty `srtp_backend_name` keeps its old meaning**: "do not resolve
    // a crypto backend" (the host drives the SRTP layer itself).  That is
    // a pre-existing contract, so the profile must NOT switch the backend
    // back on behind the host's back -- an empty name is an explicit
    // opt-out, not "unset".
    const bool backend_disabled = config.srtp_backend_name.empty();
    const std::string& srtp_backend_id = backend_disabled
        ? config.srtp_backend_name
        : (state.resolved_srtp_backend_id.empty()
               ? config.srtp_backend_name
               : state.resolved_srtp_backend_id);
    if (!srtp_backend_id.empty()) {
        const auto* factory = pal::resolve_srtp_backend(srtp_backend_id);
        if (!factory) {
            state.last_open_rc = core::kEngineInvalidParam;
            const std::string msg =
                std::string{"engine: SRTP crypto backend '"} +
                srtp_backend_id +
                "' is not registered (known backends: " +
                [&] {
                    std::string ids;
                    for (const auto& id :
                         core::PluginRegistry::instance().list_srtp_backends()) {
                        if (!ids.empty()) ids += ", ";
                        ids += id;
                    }
                    return ids.empty() ? std::string{"<none>"} : ids;
                }() +
                ")";
            core::log::Logger::instance().error(msg);
            if (on_error) on_error(core::kEngineInvalidParam, msg);
            return core::kEngineInvalidParam;
        }
    }
    srtp_context() = std::make_unique<srtp::SrtpContext>(srtp_backend_id);
    core::log::Logger::instance().debug(
        "engine: srtp_ created (backend=" + srtp_backend_id +
        "), about to open dtls_");

    // ---- DTLS ----------------------------------------------------------
    if (auto* d = dtls_session().lock().get()) {
        auto open_rc = d->open();
        if (!open_rc.ok()) {
            state.last_open_rc = core::kDtlsOpenFailed;
            core::log::Logger::instance().error(
                std::string("engine: dtls_->open() failed: ") +
                open_rc.error().message());
            if (on_error) on_error(core::kDtlsOpenFailed,
                "DTLS open failed: " + open_rc.error().message());
            return core::kDtlsOpenFailed;
        }
        core::log::Logger::instance().debug("engine: dtls_->open() returned ok");
    } else if (state.resolved_media_factory_id == "raw-udp-arq" ||
               state.resolved_media_factory_id == "default") {
        // No-DTLS-by-design media stack ("raw-udp-arq" — Rule 2;
        // "default" — Slice 8 shell stack).
        core::log::Logger::instance().debug(
            "engine: dtls_->open() skipped — media stack id='" +
            state.resolved_media_factory_id +
            "' has no DTLS in its media path by design");
    } else {
        // Media stack requires DTLS (webrtc-classic) but dtls is null.
        // A misconfigured DTLS backend is a hard error, not a silent
        // degradation.
        state.last_open_rc = core::kEngineInternal;
        const std::string msg =
            std::string{"engine: DTLS plugin '"} +
            config.dtls_name +
            "' not registered (required by media stack '" +
            state.resolved_media_factory_id +
            "' — no DTLS in the resolved stack). Check "
            "nimrtc::dtls::register_default_plugins() ran before "
            "engine construction.";
        core::log::Logger::instance().error(msg);
        if (on_error) on_error(core::kEngineInternal, msg);
        return core::kEngineInternal;
    }

    // ---- ICE recv / error callbacks ------------------------------------
    // `on_transport_recv` is captured by value (its target holds the engine
    // `this` through the stub); `on_error` is captured by reference to the
    // engine's long-lived `on_error_` member, so the callback stays
    // late-bound.
    ice->set_callbacks(
        [on_transport_recv](plugins::BufferView bv) { on_transport_recv(bv); },
        [&on_error](plugins::Status err, std::string_view msg) {
            if (on_error) on_error(static_cast<std::uint32_t>(err), msg);
        });

    return 0;
}

// ---------------------------------------------------------------------------
// ICE flap → DTLS rehandshake (moved from `engine_transport.cpp`; behaviour
// unchanged).  v1.1 Dtls2: NAT-rebinding recovery.  Engine thread only
// (called from tick()); the ice handle's lifetime is guaranteed by the
// engine's is_open() gate.
// ---------------------------------------------------------------------------
void TransportManager::poll_ice_flap_for_rehandshake(
    SessionState& state, plugins::IICETransport* ice) noexcept {
    if (!ice) return;
    const plugins::IceState cur = ice->state();
    if (cur == state.last_ice_state) return;
    const plugins::IceState prev = state.last_ice_state;
    state.last_ice_state = cur;
    const auto name = [](plugins::IceState s) {
        switch (s) {
            case plugins::IceState::Disconnected: return "disconnected";
            case plugins::IceState::Gathering:    return "gathering";
            case plugins::IceState::Connecting:   return "connecting";
            case plugins::IceState::Connected:    return "connected";
            case plugins::IceState::Completed:    return "completed";
            case plugins::IceState::Failed:       return "failed";
        }
        return "unknown";
    };
    const bool cur_up = (cur == plugins::IceState::Connected ||
                         cur == plugins::IceState::Completed);
    const bool prev_up = (prev == plugins::IceState::Connected ||
                          prev == plugins::IceState::Completed);
    if (cur_up && !prev_up) {
        if (!state.ice_connected_once) {
            state.ice_connected_once = true;
        } else if (state.ice_rehandshake_armed) {
            state.ice_rehandshake_armed = false;
            auto d = dtls_session().lock();
            if (d && d->state() == dtls::DtlsState::Connected) {
                core::log::Logger::instance().info(
                    "engine[dtls]: ICE flap disconnected->connected, "
                    "triggering DTLS rehandshake");
                const auto rc = d->rehandshake();
                if (rc == plugins::kOk) {
                    security_state().srtp_installed = false;
                } else {
                    core::log::Logger::instance().warn(
                        std::string("engine[dtls]: rehandshake rejected rc=") +
                        std::to_string(static_cast<int>(rc)));
                }
            } else {
                core::log::Logger::instance().info(
                    std::string("engine[dtls]: ICE flap ") + name(prev) +
                    "->" + name(cur) + ", no Connected DTLS session "
                    "(rule-2/raw-udp-arq or pre-handshake); skip rehandshake");
            }
        }
        return;
    }
    if (!cur_up && state.ice_connected_once) {
        state.ice_rehandshake_armed = true;
        core::log::Logger::instance().info(
            std::string("engine[ice]: connected->") + name(cur) +
            ", arming DTLS rehandshake on next reconnect");
    }
}

// ---------------------------------------------------------------------------
// v1.4 N3 — the engine-driven reconnection policy (ADR-031)
// ---------------------------------------------------------------------------
//
// `poll_ice_recovery()` drives the private `IceRecovery` machine from the
// engine's own ICE-state observations (the same observation point as the
// DTLS-rehandshake poll above, but a *separate* state machine — neither
// changes the other's logic).  When the machine comes due, the engine
// restarts ICE itself by calling `plugins::IICETransport::restart()`
// directly — NOT the public `restart_ice()`, which would recurse into the
// same budget bookkeeping.
void TransportManager::poll_ice_recovery(
    SessionState& state, plugins::IICETransport* ice,
    std::function<std::optional<IceCandidatePairInfo>()> current_pair,
    std::function<void(std::string_view, std::string_view)> report_terminal,
    std::function<void()> refresh_turn_credentials,
    std::function<void(std::string_view, bool, std::string_view)>
        fire_ice_recovery_report,
    std::function<void(NimRTCEngine::CallStateReport)> fire_call_state) noexcept {
    if (!ice) return;
    if (state.ice_recovery_policy != IceRecoveryPolicy::kAuto) {
        return;
    }
    const std::int64_t now_us = steady_now_us();
    auto& rec = state.ice_recovery;
    auto& last = state.ice_recovery_last_state;

    const plugins::IceState cur = ice->state();
    const plugins::IceState prev = last;
    last = cur;

    // Feed the machine on transitions only.  The gate mirrors
    // poll_ice_flap_for_rehandshake(): a session that never connected is
    // "the session never got up", not "the network changed", and must not
    // trigger a restart storm (spec §七 — the second gate beyond grace).
    if (cur != prev) {
        const bool cur_up = (cur == plugins::IceState::Connected ||
                             cur == plugins::IceState::Completed);
        if (cur_up) {
            rec.note_up(now_us);
        } else if (state.ice_connected_once) {
            if (cur == plugins::IceState::Failed) {
                // Explicit failure is not a blip: skip the grace window.
                rec.note_failed(now_us);
            } else if (cur == plugins::IceState::Disconnected) {
                rec.note_disconnected(now_us);
            }
        }
    }

    // The grace window and the backoff run on the wall of time, so they
    // are checked every tick, not only on transitions.
    if (rec.state() == IceRecovery::State::kGrace &&
        rec.grace_expired(now_us)) {
        rec.note_grace_expired(now_us);
    }
    // While a restart is in flight (Gathering / Connecting) another one
    // must not start even if the backoff lapsed.
    if (rec.due(now_us) && cur != plugins::IceState::Gathering &&
        cur != plugins::IceState::Connecting) {
        execute_ice_recovery_restart(
            state, ice, now_us, std::move(current_pair),
            std::move(report_terminal), std::move(refresh_turn_credentials),
            std::move(fire_ice_recovery_report), std::move(fire_call_state));
    }
}

void TransportManager::execute_ice_recovery_restart(
    SessionState& state, plugins::IICETransport* ice, std::int64_t now_us,
    std::function<std::optional<IceCandidatePairInfo>()> current_pair,
    std::function<void(std::string_view, std::string_view)> report_terminal,
    std::function<void()> refresh_turn_credentials,
    std::function<void(std::string_view, bool, std::string_view)>
        fire_ice_recovery_report,
    std::function<void(NimRTCEngine::CallStateReport)> fire_call_state) noexcept {
    auto& rec = state.ice_recovery;
    const std::string reason(rec.pending_reason());
    // v1.4 N8: record the pair the session is on **before** the restart, so
    // the report after it can say "from where to where".
    state.path_change.note_before(current_pair());
    if (!rec.note_restart_attempted(now_us, "budget-exhausted")) {
        report_terminal(reason, "budget-exhausted");
        return;
    }
    const auto rc = ice->restart();
    if (rc != plugins::kOk) {
        // The attempt already consumed a budget slot and doubled the
        // backoff (spec §方案 语义 3): the transport stays down and the
        // machine keeps waiting in kBackoff.  No callback fires — there
        // are no new credentials to offer the peer.
        rec.note_restart_failed(now_us);
        core::log::Logger::instance().error(
            std::string{"engine[ice-recovery]: ICE restart failed, status="} +
            plugins::status_string(rc));
        return;
    }
    core::log::Logger::instance().info(
        std::string("engine[ice-recovery]: ICE restarted after ") + reason +
        " (restarts this window: " +
        std::to_string(rec.restarts_used(now_us)) + ")");

    // v1.4 N7 (ADR-032): the rebuilt ICE agent re-reads the transport's
    // TURN config, and the old credentials may have expired while the
    // session was down — so the engine re-consults the host's provider
    // and re-applies only when the pulled set differs from the last one
    // (spec §二 8 / §二 9).  Static servers and a null provider make this
    // a no-op (spec §二 7).
    refresh_turn_credentials();

    fire_ice_recovery_report(reason, false, "");

    // v1.4 D7: the engine has entered an N3 recovery episode — the call is
    // reconnecting.  The report carries the N3 details (restart count /
    // remaining budget / terminal) read from the machine at fire time.
    if (state.call_state.enter_reconnecting()) {
        NimRTCEngine::CallStateReport report;
        report.state = NimRTCEngine::CallState::kReconnecting;
        fire_call_state(std::move(report));
    }
}

// ---------------------------------------------------------------------------
// v1.4 N3 / N8 — the report construction the engine-side callback entries
// wrap.  `fire_ice_recovery_report` / `report_ice_recovery_terminal` /
// `fail_call_state` / `fire_call_state` stay in `engine_transport.cpp` as
// engine actions (A3); the report building / once-per-episode gate decisions
// live here so the moved bodies and the callbacks share one implementation.
// ---------------------------------------------------------------------------
void TransportManager::build_ice_recovery_report(
    SessionState& state, std::string_view reason, bool terminal,
    std::string_view terminal_reason, NimRTCEngine::IceRecoveryReport& report,
    std::function<std::optional<IceCandidatePairInfo>()> current_pair) noexcept {
    auto& rec = state.ice_recovery;
    const std::int64_t now_us = steady_now_us();
    report.reason = std::string(reason);
    report.restart_count = rec.restarts_used(now_us);
    report.remaining_budget = rec.remaining_budget(now_us);
    report.terminal = terminal;
    report.terminal_reason = std::string(terminal_reason);

    // v1.4 N8: carry the path context.  `old_pair` is the pair the caller
    // recorded before the restart (empty = none was selected yet); `new_pair`
    // is the current selection (empty = the new pair is still gathering).
    // The reason is refined from the two pairs: a relay-bit flip reports
    // "relay-fallback" whatever the restart's trigger; anything else keeps
    // the trigger's reason ("local-address-changed" / "ice-failed" /
    // "manual"), so the N3 vocabulary is unchanged (spec §二).
    const auto& before = state.path_change.before();
    const auto now_pair = current_pair();
    report.old_pair = before;
    report.new_pair = now_pair;
    const auto classified = PathChangeTracker::classify(before, now_pair);
    if (classified == "relay-fallback") {
        report.reason = std::string(classified);
    }

    // The flat `Stats` projection: a host that only polls `stats()` can
    // still tell "the path changed since I last looked".
    state.last_path_change_reason = report.reason;
    state.last_path_change_new_pair = now_pair;
}

bool TransportManager::begin_terminal_episode(
    SessionState& state, std::string_view reason) noexcept {
    // The three-place terminal report (ADR-031 §2.4): the warn log line
    // fires ONCE per terminal episode (not once per blocked attempt — spec
    // §六 21); the engine-side on_error_ callback and the terminal
    // IceRecoveryReport fire on every episode, so the host also sees the
    // specific blocked reason.
    if (state.ice_recovery_terminal_reported) {
        return false;
    }
    state.ice_recovery_terminal_reported = true;
    core::log::Logger::instance().warn(
        std::string("engine[ice-recovery]: budget exhausted (reason=") +
        std::string(reason) + "), giving up on automatic ICE restarts");
    return true;
}

// ---------------------------------------------------------------------------
// v1.4 D7 — the call-state machine's engine-side wiring
// ---------------------------------------------------------------------------
//
// `poll_call_state()` drives the private `CallStateMachine` from the engine's
// ICE-state observations (the same observation point as the N3 poll, running
// after it so the recovering gate sees the recovery machine's state on the
// same tick).  The N3 / N8 details each report carries are attached at
// report time from the owning collaborators, so the machine itself stays
// pure (no clock / transport — C3).
bool TransportManager::ice_recovery_active(const SessionState& state) const noexcept {
    const auto s = state.ice_recovery.state();
    return s == IceRecovery::State::kGrace ||
           s == IceRecovery::State::kBackoff;
}

void TransportManager::poll_call_state(
    SessionState& state, plugins::IICETransport* ice,
    std::function<std::string()> current_ice_failure_reason,
    std::function<void(NimRTCEngine::CallStateReport)> fire_call_state) noexcept {
    if (!ice) return;
    auto& cs = state.call_state;
    const plugins::IceState cur = ice->state();

    // While the N3 machine is mid-recovery (grace / backoff), the ICE-down
    // observations are absorbed into the ongoing reconnecting episode: the
    // drop is expected and being repaired, so reporting kConnecting /
    // kFailed here would fight N3's own ordering (spec §风险 / ADR-035 §2).
    // Only an ICE-up observation (Connected / Completed) ends the episode.
    if (ice_recovery_active(state)) {
        if (cur != plugins::IceState::Connected &&
            cur != plugins::IceState::Completed) {
            return;
        }
    }

    if (!cs.observe(cur)) return;  // no migration — no report
    NimRTCEngine::CallStateReport report;
    report.state = cs.state();
    report.failure = cs.failure();
    report.failure_reason = cs.reason();
    // A kFailed from an ICE `Failed` observation: the machine knows only the
    // state, the caller knows why — attach the ICE failure (N4 reason).
    if (report.state == NimRTCEngine::CallState::kFailed) {
        if (report.failure == NimRTCEngine::CallFailure::kNone) {
            report.failure = NimRTCEngine::CallFailure::kIceFailed;
        }
        if (report.failure_reason.empty()) {
            report.failure_reason = current_ice_failure_reason();
        }
    }
    fire_call_state(std::move(report));
}

bool TransportManager::try_fail_call_state(
    SessionState& state, NimRTCEngine::CallFailure failure,
    std::string_view reason, NimRTCEngine::CallStateReport& report) noexcept {
    auto& cs = state.call_state;
    if (!cs.fail(failure, reason)) return false;  // already failed / closed — no repeat
    report.state = NimRTCEngine::CallState::kFailed;
    report.failure = failure;
    report.failure_reason = std::string(reason);
    return true;
}

void TransportManager::attach_call_state_context(
    SessionState& state, NimRTCEngine::CallStateReport& report) noexcept {
    // Attach the N3 reconnection details (spec §三's sketch).
    const std::int64_t now_us = steady_now_us();
    auto& rec = state.ice_recovery;
    report.restart_count = rec.restarts_used(now_us);
    report.remaining_budget = rec.remaining_budget(now_us);
    report.terminal = rec.terminal();

    // Attach the N8 path-change details — the *last* change, because a
    // call-state migration and a path change do not always coincide: the
    // report carries the context this migration can actually see (spec §三).
    if (!state.last_path_change_reason.empty()) {
        report.path_change_reason = state.last_path_change_reason;
        report.old_pair = state.path_change.before();
        report.new_pair = state.last_path_change_new_pair;
    }
}

// ---------------------------------------------------------------------------
// Q5 — stop sending once the transport is gone
// ---------------------------------------------------------------------------
//
// The gate is deliberately narrower than "ICE is not connected".  The window
// between `open()` and the first successful connectivity check is a *normal*
// phase in which the host may already be feeding PCM; rejecting the media
// there would change a behaviour the host cannot see and cannot diagnose.
// Only a transport that **was** connected and then stopped counts as dead —
// which is exactly the `ice_connected_once` condition the flap tracker keeps.
// RFC 7675 §5.1 is the reason this is a *stop* and not a *retry*.
void TransportManager::update_ice_send_gate(
    SessionState& state, plugins::IICETransport* ice) noexcept {
    if (!ice) return;

    const plugins::IceState cur = ice->state();
    const bool up = (cur == plugins::IceState::Connected ||
                     cur == plugins::IceState::Completed);

    if (up) {
        // The transport is up.  Record that it has been up, and clear the
        // latch so a *later* outage is reported again.
        state.ice_ever_connected.store(true, std::memory_order_release);
        if (state.ice_send_blocked.exchange(false, std::memory_order_acq_rel)) {
            core::log::Logger::instance().info(
                "engine[ice]: the transport is back; media sending resumes");
        }
        return;
    }

    // Not up.  Before the transport has ever been up this is the normal
    // startup phase -- not an outage -- so the gate stays closed.
    if (!state.ice_ever_connected.load(std::memory_order_acquire)) {
        return;
    }

    if (state.ice_send_blocked.exchange(true, std::memory_order_acq_rel)) {
        return;   // already said it
    }

    state.ice_send_blocked_events.fetch_add(1, std::memory_order_acq_rel);
    core::log::Logger::instance().warn(
        std::string("engine[ice]: the transport is ") +
        (cur == plugins::IceState::Failed ? "failed" : "no longer connected") +
        "; media sending is stopped until it recovers");
}

// ---------------------------------------------------------------------------
// Inbound demux / DTLS / SRTP (moved from `engine_transport.cpp`; behaviour
// unchanged).
// ---------------------------------------------------------------------------
void TransportManager::on_transport_recv(
    SessionState& state, plugins::IICETransport* ice,
    const plugins::BufferView& pkt, std::function<bool()> is_open,
    std::function<bool()> is_ice_connected,
    std::shared_ptr<plugins::IVideoEncoder>& video_encoder, bool is_open_state,
    std::function<void(plugins::BufferView)> handle_rtcp,
    std::function<void(const rtp::PacketView&)> handle_rtp,
    std::function<void(NimRTCEngine::CallFailure, std::string_view)>
        fail_call_state,
    std::function<void(std::span<const std::uint8_t>)> on_control_bytes) noexcept {
    // P0 (v0.12.0): guard against post-close use.  The ICE recv callback
    // can race with close(): a buffered packet may arrive on the transport
    // thread after close() has torn down the media_stack.  Without this
    // guard we'd hit a use-after-free in d->state() / feed_inbound()
    // below.  Mirrors the send_audio() pattern.
    //
    // v0.13.0: impl_->dtls is a weak_ptr; .lock() returns nullptr
    // automatically after close(), so the inner if (auto d = ...) check
    // below catches the closed-engine case.  This is_open() guard
    // remains as a defence-in-depth short-circuit that avoids the
    // weak_ptr::lock() atomic increment on every non-DTLS packet.
    if (!is_open()) return;
    if (pkt.empty() || pkt.size() < 1) return;
    std::uint8_t b0 = pkt.data()[0];
    bool looks_like_dtls = (b0 == 22 || b0 == 23 || b0 == 21);
    if (looks_like_dtls) {
        auto d = dtls_session().lock();
        if (!d) return;  // weak_ptr expired — engine is closed; drop packet
        core::log::Logger::instance().info(
            std::string("engine[dtls]: rx dtls ct=") + std::to_string(b0) +
            " len=" + std::to_string(pkt.size()) +
            " state=" + std::string(nimrtc::dtls::DtlsSession::state_name(d->state())));
        std::span<const std::uint8_t> bytes(pkt.data(), pkt.size());
        // The ITransport::RecvCallback interface carries only the payload, no
        // source address.  For DTLS over ICE there is only one peer at a time
        // (the selected ICE candidate pair), so we derive the peer address from
        // the ICE transport's current selected remote endpoint.  This is correct
        // for both the initial ClientHello and all subsequent handshake records.
        //
        // NOTE: `ice->remote_addr()` returns a text-encoded "host:port"
        // string packed into a plugins::Addr structure.  The DtlsAddr uses
        // plain "host" + port fields — the parsing below extracts those fields.
        nimrtc::dtls::DtlsAddr from;
        if (ice) {
            plugins::Addr raw = ice->remote_addr();
            // Text encoding: "host\0port\0" packed in raw.data[0..len-1].
            std::string_view sv(reinterpret_cast<const char*>(raw.data), raw.len);
            std::size_t colon = sv.find(':');
            if (colon != std::string_view::npos) {
                from.host.assign(sv.data(), colon);
                auto port_str = sv.substr(colon + 1);
                if (!port_str.empty()) {
                    // NOLINTNEXTLINE(cert-env33-c): port is always numeric here
                    int p = std::atoi(std::string(port_str).c_str());
                    from.port = static_cast<std::uint16_t>(p);
                }
            }
        }
        d->feed_inbound(bytes, from);
        // Only flush outbound DTLS records once ICE has selected a pair,
        // mirroring the gate in tick().  Without this, the first inbound
        // ClientHello (which arrives as soon as the peer's ICE connectivity
        // check reaches us) enqueues a HelloVerifyRequest that libjuice
        // silently drops with "Send while ICE is not connected"; the peer
        // never sees our cookie and keeps retransmitting its cookie-less
        // ClientHello forever.
        if (is_ice_connected()) {
            drain_dtls(state, ice, video_encoder, is_open_state,
                       fail_call_state, on_control_bytes);
        }
        return;
    }
    // CCS (content type 20) isn't recognised as DTLS above; process it so
    // the receiving side can complete its state machine.
    if (b0 == nimrtc::dtls::kDtlsChangeCipherSpec) {
        auto d = dtls_session().lock();
        if (!d) return;  // weak_ptr expired — engine is closed; drop packet
        std::span<const std::uint8_t> bytes(pkt.data(), pkt.size());
        // Same peer-address derivation as the DTLS path above.
        nimrtc::dtls::DtlsAddr from;
        if (ice) {
            plugins::Addr raw = ice->remote_addr();
            std::string_view sv(reinterpret_cast<const char*>(raw.data), raw.len);
            std::size_t colon = sv.find(':');
            if (colon != std::string_view::npos) {
                from.host.assign(sv.data(), colon);
                auto port_str = sv.substr(colon + 1);
                if (!port_str.empty()) {
                    int p = std::atoi(std::string(port_str).c_str()); // NOLINT(cert-env33-c)
                    from.port = static_cast<std::uint16_t>(p);
                }
            }
        }
        d->feed_inbound(bytes, from);
        if (is_ice_connected()) {
            drain_dtls(state, ice, video_encoder, is_open_state,
                       fail_call_state, on_control_bytes);
        }
        return;
    }
    std::vector<std::uint8_t> plaintext;
    core::ByteSpan view(pkt.data(), pkt.size());
    bool tried_srtp = false;
    if (security_state().srtp_installed && srtp_context()) {
        auto* sess = srtp_context()->get_session(0, /*outgoing=*/false);
        if (sess) {
            // SRTP and SRTCP use *different* key derivations and independent
            // sequence-index spaces (RFC 3711 §3.3), so an SRTCP packet fed
            // to srtp_unprotect fails the auth tag and is reported as a
            // decryption error.  The two are indistinguishable on the wire
            // under rtcp-mux (RFC 5761 — same 5-tuple, no port to demux on),
            // so the only way to tell them apart is to try one and fall back
            // to the other.  Trying RTP first preserves the existing hot
            // path: a media packet succeeds on the first attempt and never
            // pays for the RTCP branch.
            auto r = sess->unprotect_rtp(view, nullptr, nullptr);
            if (r) {
                view = r.value();
                tried_srtp = true;
            } else {
                // Not an SRTP packet — try the RTCP context before giving up.
                auto rc = sess->unprotect_rtcp(view);
                if (rc) {
                    handle_rtcp(rc.value());
                    return;
                }
                ++security_state().srtp_stats_drop;
                return;
            }
        }
    }
    dispatch_media_inbound(view, tried_srtp, handle_rtcp, handle_rtp);
}

void TransportManager::dispatch_media_inbound(
    plugins::BufferView view, bool tried_srtp,
    std::function<void(plugins::BufferView)> handle_rtcp,
    std::function<void(const rtp::PacketView&)> handle_rtp) noexcept {
    // ---- RTCP demux before RTP (ADR-017) ---------------------------------
    // RFC 3550 §6.1: an RTCP packet is identified by the second octet's
    // payload-type field falling in 192..223, which cannot collide with an
    // RTP payload type (0..127) or an RTCP packet riding the same socket
    // under rtcp-mux (RFC 5761).  Sender Reports are the anchor the
    // timeline seam needs, so they get parsed here rather than falling
    // through to the RTP parser (which would reject them) and being
    // dropped as "non-RTP".
    //
    // This catches the *unencrypted* case (SRTP not yet keyed, or a peer
    // that negotiated plaintext RTCP).  The SRTCP case is handled by the
    // caller (on_transport_recv) with the unprotect_rtcp fallback, where
    // the plaintext PT byte is only readable after decryption.
    if (view.size() >= 2) {
        const std::uint8_t pt2 = view[1];
        if (pt2 >= 192 && pt2 <= 223) {
            handle_rtcp(view);
            return;
        }
    }

    rtp::Parser rp;
    auto parsed = rp.parse(view);
    if (parsed) {
        handle_rtp(parsed.value());
        return;
    }
    if (!tried_srtp) {
        core::log::Logger::instance().debug(
            "engine: non-RTP and non-DTLS packet (likely STUN handled by libjuice)");
    }
}

void TransportManager::feed_media_inbound(
    const std::uint8_t* pkt, std::size_t len, std::function<bool()> is_open,
    std::function<void(plugins::BufferView)> handle_rtcp,
    std::function<void(const rtp::PacketView&)> handle_rtp) noexcept {
    if (!pkt || len == 0) return;
    // Same post-close guard as on_transport_recv(): a harness may deliver
    // a buffered packet after close() has torn down the state the
    // handlers below read.
    if (!is_open()) return;
    // tried_srtp = true: no SRTP attempt happened on this path, so bytes
    // that parse as neither RTP nor RTCP are a malformed packet rather than
    // "probably STUN handled by libjuice". Skip that misleading debug line.
    dispatch_media_inbound(plugins::BufferView(pkt, len), /*tried_srtp=*/true,
                           handle_rtcp, handle_rtp);
}

int TransportManager::drain_dtls(
    SessionState& state, plugins::IICETransport* ice,
    std::shared_ptr<plugins::IVideoEncoder>& video_encoder, bool is_open_state,
    std::function<void(NimRTCEngine::CallFailure, std::string_view)>
        fail_call_state,
    std::function<void(std::span<const std::uint8_t>)> on_control_bytes) noexcept {
    auto d = dtls_session().lock();
    if (!d) return 0;

    // Drive the wolfSSL retransmit timer (RFC 6347 §4.2.4).  Without
    // this pump, a stalled handshake (e.g. lost HelloVerifyRequest
    // cookie exchange) hangs forever.  tick() is a no-op once the
    // session reaches Connected/Failed/Closed.
    d->tick();

    auto recs = d->take_outbound();
    int sent = 0;
    for (auto& rec : recs) {
        plugins::BufferView bv{rec.bytes.data(), rec.bytes.size()};
        if (ice->send(bv, {}) == plugins::kOk) ++sent;
    }

    // Trace DTLS state transitions for debuggability.  Uses a per-engine
    // member (not a static local) so two engines in the same process
    // (e.g. the loopback test) log their transitions independently.
    const auto new_state = d->state();
    const bool dtls_transitioned = (new_state != security_state().last_dtls_state);
    if (dtls_transitioned) {
        core::log::Logger::instance().info(
            "engine[dtls]: state transition " +
            std::string(nimrtc::dtls::DtlsSession::state_name(security_state().last_dtls_state)) + " → " +
            std::string(nimrtc::dtls::DtlsSession::state_name(new_state)));
        security_state().last_dtls_state = new_state;
    }

    if (new_state == nimrtc::dtls::DtlsState::Failed) {
        // v1.4 D7: a definitive DTLS failure ends the call — but not while
        // N3 is actively recovering (the failed handshake may belong to the
        // restarted path; the recovery's own terminal is the definitive
        // failure, ADR-035 §2).
        if (!ice_recovery_active(state)) {
            fail_call_state(NimRTCEngine::CallFailure::kDtlsFailed,
                            "dtls-handshake-failed");
        }
    }

    if (new_state == nimrtc::dtls::DtlsState::Connected) {
        // SRTP key installation happens here — this is the critical
        // handshake boundary the P1 interop tests verify.
        //
        // The *call* stays on every tick: `maybe_install_srtp_keys()`
        // is idempotent, but its idempotency is not the same as its
        // readiness — the keying material (RFC 5764 §4.2) is only
        // available once the Finished message has been processed, and
        // the tick that observes `Connected` is not necessarily the
        // tick that can read the material.  Retrying on the next tick
        // is what makes the install eventual rather than lucky, so the
        // call must not be narrowed to the transition.
        //
        // The *log line* is what was narrowed.  An earlier version
        // logged on `state() == Connected`, which is true on every tick
        // for the whole life of the connection: the 2026-11-20 Q5 soak
        // printed "DTLS reached Connected" 169 983 times in 22½
        // minutes — 15 % of every log line, and a projected 2.6 GB over
        // a 24 h window.  A line that repeats once per tick is not a
        // handshake trace; it is noise that buries the transitions it
        // is meant to announce.  The message is now emitted once per
        // handshake, at the transition.
        if (dtls_transitioned) {
            core::log::Logger::instance().info(
                "engine[dtls→srtp]: DTLS reached Connected, "
                "calling maybe_install_srtp_keys()");
        }
        maybe_install_srtp_keys(state, video_encoder, is_open_state);
    }

    // ---- The control channel's inbound path (plan G1) --------------------
    //
    // The DTLS session's application-data seam carries the remote
    // desktop's control messages (plan G1).  The record layer keeps
    // record boundaries intact, so each element of the returned vector
    // is one decrypted record's payload — the control channel's own
    // framing (a magic byte, a version and a varint length) turns
    // those records back into whole messages.
    auto app_data = d->take_app_data();
    for (const auto& record : app_data) {
        on_control_bytes(std::span<const std::uint8_t>(record.data(),
                                                        record.size()));
    }

    return sent;
}

void TransportManager::maybe_install_srtp_keys(
    SessionState& state, std::shared_ptr<plugins::IVideoEncoder>& video_codec,
    bool is_open_state) noexcept {
    // Idempotency: only install once per DTLS connection.
    if (security_state().srtp_installed) {
        core::log::Logger::instance().debug(
            "engine[dtls→srtp]: already installed, skipping");
        return;
    }
    auto d = dtls_session().lock();
    if (!d) {
        core::log::Logger::instance().debug(
            "engine[dtls→srtp]: dtls_ is null, skipping");
        return;
    }
    if (!srtp_context()) {
        core::log::Logger::instance().debug(
            "engine[dtls→srtp]: srtp_ is null, skipping");
        return;
    }

    // Pre-condition: DTLS MUST be Connected (RFC 5764 §4.2 — keying material
    // is only available after the Finished message).  Re-check inside this
    // function to avoid races between drain_dtls()'s state read and our own.
    const auto dtls_state = d->state();
    if (dtls_state != nimrtc::dtls::DtlsState::Connected) {
        core::log::Logger::instance().debug(
            "engine[dtls→srtp]: dtls_state=" +
            std::to_string(static_cast<int>(dtls_state)) +
            " (not Connected, skipping key install)");
        return;
    }

    auto km = d->srtp_keying_material();
    if (!km) {
        core::log::Logger::instance().warn(
            "engine[dtls→srtp]: dtls reports Connected but no keying material");
        return;
    }

    // RFC 5764 §4.2 — DTLS-SRTP key derivation produces:
    //   client_master_key || client_master_salt || server_master_key || server_master_salt
    // Each side uses its OWN direction's keys for outbound, the peer's for
    // inbound.  Which half is "ours" depends on the DTLS role we ended up
    // playing (RFC 5763 §5):
    //
    //   we are the DTLS **Client** → we send the ClientHello, so the
    //     *client* master key is ours: client_* for outbound, server_* for
    //     inbound.
    //   we are the DTLS **Server** → the peer sends the ClientHello, so the
    //     *server* master key is ours: server_* for outbound, client_* for
    //     inbound.
    //
    // The previous code hard-coded the server assumption ("NimRTC uses
    // client_master_key for inbound, we are the controlled/answerer"),
    // which silently produced undecryptable inbound traffic whenever the
    // negotiation made NimRTC the client — the case a NimRTC-to-NimRTC
    // session hits.
    auto& log = core::log::Logger::instance();
    log.info("engine[dtls→srtp]: derived keying material:");
    log.info("  - profile        = 0x" + std::to_string(static_cast<int>(km->profile)));
    log.info("  - key_len        = " + std::to_string(km->client_master_key.size()));
    log.info("  - salt_len       = " + std::to_string(km->master_salt_len));
    log.info("  - lifetime       = " + std::to_string(km->lifetime));
    log.info("  - dtls role      = " +
             std::string(state.dtls_is_client ? "Client" : "Server"));

    // ---- The suite the keys are installed under -------------------------
    //
    // The DTLS backend reports the profile it actually negotiated
    // (`SrtpKeyingMaterial::profile`).  The SRTP layer must install the
    // keys under the **same** protection algorithm -- "the engine thinks
    // X, the handshake thinks Y" is precisely the silent failure mode
    // this slice exists to prevent, so the negotiated profile is
    // authoritative and any disagreement with the engine's own resolution
    // is logged loudly.
    //
    // A profile the DTLS backend reports that the engine did not resolve
    // (i.e. the two layers disagree) is a **hard error**: installing the
    // keys under a suite the peer did not agree to would produce
    // undecryptable media with no diagnosable cause.
    const nimrtc::dtls::SrtpProfile negotiated = km->profile;
    const nimrtc::dtls::SrtpProfile expected = state.resolved_srtp_profile;
    if (negotiated != expected) {
        core::log::Logger::instance().error(
            "engine[dtls→srtp]: the DTLS handshake negotiated SRTP profile 0x" +
            std::to_string(static_cast<int>(negotiated)) +
            " but the engine resolved 0x" +
            std::to_string(static_cast<int>(expected)) +
            " — the two sides would protect the media differently");
        return;
    }
    const srtp::CryptoSuite suite = state.resolved_srtp_suite;

    // ---- The meaningful master-salt length ------------------------------
    //
    // The AEAD profiles (AES-GCM / SM4-GCM) use a 12-byte master salt
    // (RFC 7714 Table 2); the AES-CM profiles use 14 bytes (RFC 5764
    // §4.2).  The `SrtpKeyingMaterial` arrays are sized for the longest
    // salt, so the tail must be **cut** here -- passing all 14 bytes to
    // an AEAD backend would derive the wrong session salt.
    const std::size_t salt_len =
        std::min<std::size_t>(km->master_salt_len, km->client_master_salt.size());
    if (salt_len == 0) {
        core::log::Logger::instance().error(
            "engine[dtls→srtp]: the DTLS backend reported a zero-length "
            "master salt — refusing to install SRTP keys");
        return;
    }

    // The keying material is a set of fixed-size std::array members, so
    // the four views below are *spans into the optional's storage* — the
    // `std::optional` local outlives every use of them.  (A ternary of
    // two arrays would yield a prvalue copy whose lifetime the span
    // cannot extend; binding each branch explicitly avoids that.)
    const std::span<const std::uint8_t> own_key =
        state.dtls_is_client
            ? std::span<const std::uint8_t>(km->client_master_key)
            : std::span<const std::uint8_t>(km->server_master_key);
    const std::span<const std::uint8_t> own_salt =
        state.dtls_is_client
            ? std::span<const std::uint8_t>(km->client_master_salt).first(salt_len)
            : std::span<const std::uint8_t>(km->server_master_salt).first(salt_len);
    const std::span<const std::uint8_t> peer_key =
        state.dtls_is_client
            ? std::span<const std::uint8_t>(km->server_master_key)
            : std::span<const std::uint8_t>(km->client_master_key);
    const std::span<const std::uint8_t> peer_salt =
        state.dtls_is_client
            ? std::span<const std::uint8_t>(km->server_master_salt).first(salt_len)
            : std::span<const std::uint8_t>(km->client_master_salt).first(salt_len);

    if (!own_key.empty()) {
        log.info("  - own master_key[0..7] = " + [&]{
            std::string s;
            for (std::size_t i = 0; i < std::min<std::size_t>(8, own_key.size()); ++i) {
                char buf[8]; std::snprintf(buf, sizeof(buf), "%02x", own_key[i]);
                s += buf;
                if (i + 1 < std::min<std::size_t>(8, own_key.size())) s += ":";
            }
            return s;
        }());
    }

    // Install the PEER's keys for INBOUND (decrypting the peer's packets).
    srtp_context()->derive_keys_for_remote(peer_key, peer_salt, suite);

    // Install our OWN keys for OUTBOUND (encrypting our packets).
    if (!own_key.empty() && !own_salt.empty()) {
        srtp_context()->derive_keys_for_local(own_key, own_salt, suite);
    } else {
        core::log::Logger::instance().warn(
            "engine[dtls→srtp]: own master_key/salt missing — outbound SRTP will fail");
    }

    // Mark installed; subsequent calls will short-circuit.
    security_state().srtp_installed = true;

    log.info("engine[dtls→srtp]: SRTP keys INSTALLED ✓ "
             "(state=" + std::string(is_open_state ? "Open" : "Other") +
             ") — RTP from peer will now be unprotectable");

    // ---- Arm the encoder for an IDR (the first frame on the wire) --------
    //
    // Everything the encoder produced *before* this moment went nowhere:
    // the outbound path could not protect it (no key), so it was dropped.
    // The first IDR — the one that carries the SPS / PPS — was almost
    // certainly one of those dropped frames.
    //
    // The peer therefore never received a parameter set, and a decoder
    // that has no SPS cannot create its decoder context at all: it
    // drops every P-frame it is handed, and the picture only appears
    // when the *next* IDR comes around (GOP frames later — on a static
    // desktop that is tens of seconds).
    //
    // So the transport-ready moment is exactly the moment the encoder
    // has to produce a *fresh* IDR: the first frame that actually
    // reaches the peer must carry the parameter sets.
    //
    // `force_keyframe()` is the same door an inbound PLI uses, so the
    // encoder's own policy (the key-frame storm limiter) still applies.
    if (video_codec) {
        (void)video_codec->force_keyframe();
        log.info("engine[dtls→srtp]: armed the video encoder for an IDR — "
                 "the first frame on the wire will carry the parameter sets");
    }
}

std::uint32_t TransportManager::feed_srtp_inbound(const std::uint8_t* srtp_packet,
                                                  std::size_t len) noexcept {
    if (!srtp_packet || len == 0 || !srtp_context()) return core::kEngineInvalidParam;
    auto sess = srtp_context()->get_session(0, /*outgoing=*/false);
    if (!sess) return 0;
    core::ByteSpan span(srtp_packet, len);
    auto un = sess->unprotect_rtp(span, nullptr, nullptr);
    return un ? 0 : 0xDEAD;
}

}  // namespace nimrtc::engine::detail
