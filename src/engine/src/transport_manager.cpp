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

#include <memory>
#include <string>
#include <utility>

#include <nimrtc/core/engine_errors.hpp>
#include <nimrtc/core/log.hpp>
#include <nimrtc/core/registry.hpp>
#include <nimrtc/dtls/dtls_session_iface.hpp>
#include <nimrtc/engine/pal/engine_plugin_resolver.hpp>
#include <nimrtc/srtp/srtp.hpp>
#include <nimrtc/transport/transport_selector.hpp>
#include <nimrtc/transport/transport_strategy.hpp>
#include <nimrtc/web_transport/web_transport_session_factory.hpp>

#include "engine_audio_bitrate_ceiling.hpp"
#include "engine_connectivity_profile.hpp"
#include "engine_ice_recovery.hpp"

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
                const std::uint32_t total =
                    snap.tc_packets_received + snap.tc_packets_lost;
                fb.loss_rate = total > 0
                    ? static_cast<double>(snap.tc_packets_lost) /
                      static_cast<double>(total)
                    : 0.0;
            }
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
    detail::XrState& xr) noexcept {
    if (!config.media_pacing_enabled) return;
    if (!scheduler || !bwe) return;

    // The session budget is the BWE estimate, clamped by the peer's
    // TMMBR limit (v1.2.0, session plan X5) — the peer is the one who
    // knows what it can receive, and the TMMBN we send is a promise
    // that the limit is in force.
    std::uint32_t estimate = bwe->estimate().target_bitrate_bps;
    const std::uint32_t peer_limit = xr.peer_tmmbr_limit_bps;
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
    std::unique_ptr<plugins::IVideoCodec>& video_codec,
    detail::XrState& xr,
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
    const std::uint32_t peer_limit = xr.peer_tmmbr_limit_bps;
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
        if (video_codec) default_ceiling = video_codec->config().bitrate_bps;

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
            d.ceiling_bps = stream->codec ? stream->codec->config().bitrate_bps : 0u;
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
    if (!config.srtp_backend_name.empty()) {
        const auto* factory = pal::resolve_srtp_backend(config.srtp_backend_name);
        if (!factory) {
            state.last_open_rc = core::kEngineInvalidParam;
            const std::string msg =
                std::string{"engine: SRTP crypto backend '"} +
                config.srtp_backend_name +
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
    srtp_context() = std::make_unique<srtp::SrtpContext>(config.srtp_backend_name);
    core::log::Logger::instance().debug(
        "engine: srtp_ created (backend=" + config.srtp_backend_name +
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

// ---- SRTP ----
void TransportManager::drain_dtls(SessionState& /*state*/) {}
void TransportManager::maybe_install_srtp_keys(SessionState& /*state*/) {}

// ---- ICE send gate / recovery ----
void TransportManager::update_ice_send_gate(SessionState& /*state*/) {}
void TransportManager::poll_ice_recovery(SessionState& /*state*/) {}

// ---- inbound demux (skeleton) ----
void TransportManager::on_transport_recv(SessionState& /*state*/) {}

}  // namespace nimrtc::engine::detail
