/**
 * @file src/engine/src/engine_transport.cpp
 * @brief Engine Transport plane (v1.1 R1). Strategy/session init, BWE + scheduler init, DataChannel registry, DTLS handshake, inbound dispatch, DTLS/SRTP install + drain, tick(), ICE-flap rehandshake poll..
 *
 * v1.1 R1 split of engine.cpp - mechanical move,
 * behaviour unchanged. Shares engine_impl.hpp.
 */
#include "engine_impl.hpp"

namespace nimrtc::engine {


void NimRTCEngine::init_bwe_scheduler() noexcept {
    impl_->transport_manager.init_bwe_scheduler(
        config_, on_error_, ice_t_, bwe_, net_feedback_, xr_report_, scheduler_);
}


// ---------------------------------------------------------------------------
// feed_bwe_from_net_feedback() — the missing producer (v1.2.0 M1, F6).
//
// This is the step that closes the bandwidth loop.  Before v1.2.0 the
// engine read `bwe_->estimate()` in its tick but nothing ever called
// `IBwe::on_feedback()`, so the target stayed pinned at the initial
// bitrate forever.
//
// The conversion from the collector's snapshot to the estimator's
// sample is the one place where the two shapes meet, so it lives here
// and nowhere else:
//
//   - The loss rate, the RTT and the REMB figure come straight from the
//     Receiver Report / REMB path.
//   - Under transport-cc the loss rate is derived from the peer's own
//     received / lost counters (the transport-cc feedback does not
//     carry a fraction-lost field), and the arrival series rides along
//     so an estimator that understands it can use it.
//
// The snapshot is fed only when it changed: the collector's timestamp
// moves exactly when a new report arrived, so this yields one sample
// per report rather than one per engine tick.
// ---------------------------------------------------------------------------
void NimRTCEngine::feed_bwe_from_net_feedback() noexcept {
    impl_->transport_manager.feed_bwe_from_net_feedback(net_feedback_, bwe_);
}


void NimRTCEngine::shutdown_bwe_scheduler() noexcept {
    impl_->transport_manager.shutdown_bwe_scheduler(
        ice_t_, bwe_, net_feedback_, xr_report_, scheduler_);
}


// ---------------------------------------------------------------------------
// Phase 1 — transport strategy validation + CapabilitySelector.
//
// Resolve the strategy name and apply the CapabilitySelector BEFORE any
// module is created.  This is the single place where the engine validates
// the strategy id and records the resolved (media_factory_id,
// control_factory_id) pair.
//
// Failure modes:
//   - Unknown strategy name (non-empty, not in the 5-id catalog)
//     → std::invalid_argument from `strategy_by_name()`.  We catch it
//     and convert to kEngineInvalidParam (0x1001) so callers see a
//     uniform non-zero return code (the engine API does not throw).
//   - Selector returning an empty media_stack (the CapabilitySelector
//     default ctor returns empty stacks when no resolver is injected) →
//     kEngineInternal.  This shouldn't happen with a well-formed
//     strategy but is caught defensively.
//
// On success, the resolved pair is stored in `impl_` and surfaced
// through the `transport_strategy_session()` accessor.
//
// v1.2.0 (remediation plan B9 / Q4): the Selector is no longer used in
// "rule-only" mode.  The engine binds the Selector's resolver hooks to
// `core::PluginRegistry::get_transport_stack(...)`, so `select()`
// returns a session with **live** `ITransportStack` instances, and the
// per-stack backend selection comes from the engine's `EngineConfig`
// (ICE / DTLS / SCTP / raw-UDP ids).  The Selector's rule engine is now
// the single source of truth for *which* stacks are built, instead of the
// engine recording the ids and then building the stacks by hand.
// ---------------------------------------------------------------------------
uint32_t NimRTCEngine::init_transport_strategy() noexcept {
    return impl_->transport_manager.init_transport_strategy(
        impl_->session_state, config_, on_error_);
}


// ---------------------------------------------------------------------------
// Phase 2 — TransportSession wiring + ICE pre-open configuration.
//
// Slice 7.6 PR3 replaces the pre-PR3 manual ICE + DTLS construction
// path with a TransportSession that owns the media_stack and
// control_stack.
//
// v1.2.0 (remediation plan B9 / Q4): the session is no longer built
// here.  `init_transport_strategy()` runs the `CapabilitySelector` with
// the registry-bound resolvers, so the Selector itself constructs the
// stacks and hands the engine a ready `TransportSession`.  This phase
// therefore only:
//
//   1. validates that the media stack exists (hard failure otherwise),
//   2. extracts the engine's handles into it (ICE + the DTLS weak_ptr),
//   3. applies the pre-open ICE configuration.
//
// Keeping the construction in the Selector is what makes the §5.3 rule
// engine authoritative: there is exactly one place that decides which
// stacks exist, and the engine does not second-guess it.
//
// The §5.3 factory ids (webrtc-classic / raw-udp-arq) are stored in
// impl_->session_state.resolved_media_factory_id / control_factory_id.
//
// Rule 2 caveat (teleop-ultra-low-latency):
//   §5.3 Rule 2 maps "no browser interop + high-freq control" to
//   media=raw-udp-arq.  That stack has no DTLS.  Audio falls back to
//   null-encoder; ICE/connectivity work via raw-UDP ARQ.
// ---------------------------------------------------------------------------
uint32_t NimRTCEngine::init_transport_session() noexcept {
    return impl_->transport_manager.init_transport_session(impl_->session_state, config_,
        on_error_, ice_t_, on_ice_restart_, on_peer_restart_,
        [this] { return current_pair(); }, [this](auto b) { on_control_bytes(b); });
}


// ---------------------------------------------------------------------------
// Phase 5 — DataChannel factory verification.
//
// Verify the IDataChannelFactory registered under
// `cfg.datachannel_name` resolves via PluginRegistry.  The engine
// does NOT auto-create any channel — callers explicitly invoke
// `create_data_channel(label)` after open() succeeds (mirrors the JS
// `peer.createDataChannel()` API).
//
// When `datachannel_name.empty()` the engine skips DataChannel
// entirely: `create_offer()` won't emit `m=application`, the answer
// side silently drops the peer's `m=application` line, and
// `create_data_channel()` returns nullptr.
//
// The factory lookup is intentionally lazy — we don't construct any
// IDataChannel at init time.  The default `SctpDataChannelFactory`
// registers at static-init time via `register_default_plugins()`,
// so by the time `init_modules_once()` runs, the factory is
// already in the registry.
//
// NOTE (v0.15.0): the WebTransport/QUIC data plane has landed.  The default
// backend is now "web_transport" (msquic-backed); the session is created lazily
// in create_data_channel() and shared by all channels of this engine.
//
// NOTE (v1.2.0): the "sctp" backend was retired from the public backend
// selector (`docs/plan/datachannel-capability-plan.md` WP-A, DEC-4 = A1).
// The SCTP factory stays registered as an in-tree **test backend** — the
// module tests drive it directly — but the engine refuses to select it,
// because it opens an in-process loopback socket that can never
// reach a peer.  The historical SCTP-over-DTLS wiring sketch below is kept
// for reference only; it was never implemented and is not planned (ADR-014).
//
// (historical note: the v0.11 plan deferred the SCTP-over-DTLS wiring.)
//
//
// The (never-implemented) full DataChannel lifecycle would have required
// plumbing the DTLS transport's outbound datagram path into the SCTP socket:
//   1. Once DTLS reaches `Connected`, derive the SRTP / DTLS-SRTP
//      keying material and feed it into the SCTP socket via the
//      `ISctpSocket::set_dtls_keys()` hook.
//   2. Hook the DTLS transport's outbound (encrypted) side to
//      the SCTP socket's `send_datagram()` -- that's where
//      SCTP-over-DTLS packets are emitted onto the wire.
//   3. Hook the DTLS transport's inbound (decrypted) datagrams
//      into `ISctpSocket::feed_inbound_datagram()` so the backend
//      can drain its receive queue.
//   Only the (void*) transport pointer placeholder
// (`Impl::datachannel_transport_cookie`) was reserved; the WebTransport path
// owns `Impl::wt_session` instead.
// Returns `core::kEngineInternal` when `cfg.datachannel_backend` holds
// an unrecognised value or the retired "sctp" value (no silent fallback);
// a missing factory only logs a warning and `create_data_channel()` will
// return `nullptr` on the caller side.
// ---------------------------------------------------------------------------
uint32_t NimRTCEngine::init_datachannel_registry() noexcept {
    return impl_->transport_manager.init_datachannel_registry(
        impl_->session_state, config_, on_error_, resolved_dc_factory_id_);
}


// ---------------------------------------------------------------------------
// Phase 6 — SRTP context creation + DTLS open + ICE callbacks.
//
// Slice 7.6 PR3 (v0.12.0): DTLS session ownership moved from the
// engine (direct `reg.get_dtls_session()` + `factory->create()`) to
// `WebRtcClassicStackFactory` inside `make_transport_instance()`.
// `impl_->dtls` is a weak_ptr into `impl_->session.media_stack`
// (see the field comment on `Impl::dtls`).
//
// v0.13.0: changed from raw pointer to weak_ptr so `.lock()` returns
// nullptr automatically after close(), eliminating the UAF class.
//
// The factory's `create()` already built a default DtlsConfig with
// role=Server / srtp_profile=Aes128CmSha1_80 — matching what the
// pre-PR3 engine set here.  The DTLS role is still a placeholder;
// `process_remote_sdp()` resolves the real role from the peer's
// `a=setup` attribute (RFC 5763 §5) and calls `dtls->set_role()`
// before the handshake.  See P0#1 (DTLS role negotiation).
//
// Rule 2 caveat (teleop-ultra-low-latency):
//   `impl_->dtls` may be expired (weak_ptr, no lock) when the media stack is
//   raw-udp-arq (no DTLS in the media plane).  In that case we
//   skip DTLS open and surface a warning earlier in this function.
//   Note: weak_ptr::lock() == nullptr for both "never set" and "already destroyed".
//
// DTLS-missing-but-required gate (regression for test_dtls_seam
//   `cfg_dtls_name_unknown_factory_yields_open_failure`):
//   When the resolved media stack REQUIRES DTLS (webrtc-classic
//   for all 4 browser-interop strategies) but the user-supplied
//   `dtls_name` doesn't resolve to a registered factory, the
//   stack's factory returns the stack with dtls_=null (defensive
//   — see webrtc_classic_stack.cpp create()'s "DTLS factory not
//   found" branch).  The engine must NOT silently proceed without
//   DTLS in that case — it must surface kDtlsOpenFailed (the same
//   error the pre-PR3 path produced when `reg.get_dtls_session()`
//   returned null).  Rule 2 (raw-udp-arq media) is the only case
//   where null DTLS is OK; the strategy id is checked here to
//   distinguish "DTLS-less by design" from "DTLS-less by
//   misconfiguration".
// ---------------------------------------------------------------------------
uint32_t NimRTCEngine::init_dtls_handshake() noexcept {
    return impl_->transport_manager.init_dtls_handshake(impl_->session_state, config_,
        on_error_, ice_t_, [this](const plugins::BufferView& bv) { on_transport_recv(bv); });
}


int NimRTCEngine::tick() noexcept {
    if (!is_open()) return 0;

    // ---- Q5: the transport gate, before anything produces media -------
    //
    // This runs first so that every send path in this tick sees an
    // up-to-date view of the transport.  If the ICE agent has given up
    // (consent expired, or the link dropped after having been up), the
    // gate closes and the media paths below stop producing packets for
    // a transport that cannot carry them.  See
    // `update_ice_send_gate()` for why this is a stop rather than a
    // retry -- RFC 7675 §5.1 requires the sender to cease transmission
    // once consent is lost.
    update_ice_send_gate();

    // ---- WebTransport session state poll (v0.15.0 product route) --------
    // ` wt_session` is created lazily by create_data_channel(); poll it
    // here and surface kConnected/kFailed transitions via on_data_state_.
    if (impl_->session_state.wt_session) {
        const auto st = impl_->session_state.wt_session->state();
        const auto cur = static_cast<std::uint8_t>(st);
        if (cur != impl_->session_state.wt_last_state) {
            impl_->session_state.wt_last_state = cur;
            // WebTransportState: 0=kConnecting 1=kConnected 2=kClosing
            // 3=kClosed 4=kFailed (see web_transport_state.hpp).
            if (cur == 1) {
                if (on_data_state_) on_data_state_("open");
            } else if (cur == 4) {
                if (on_data_state_) on_data_state_("error");
            } else if (cur == 3) {
                if (on_data_state_) on_data_state_("closed");
            }
        }

        // Drain the data plane's outbound queue (v1.2.0, WP-E2).  The
        // channels of this session register their pending sends as
        // priority sources; the session offers them to the transport in
        // priority order (lower priority value first).  A message that
        // the transport refused is retried here, and a message whose
        // per-message TTL expired is dropped (WP-D1).
        impl_->session_state.wt_session->flush_outbound();
    }

    // ---- Re-evaluate the signal policy (v1.2.0 M2, F5) -----------------
    //
    // The policy's freshness axis needs a clock, and the collector has
    // none of its own (its inputs carry their timestamps).  The engine
    // drives it from its tick, so a transport-cc path that went silent
    // is detected even when no new feedback arrives at all.
    if (net_feedback_) {
        net_feedback_->evaluate(core::SteadyClock::now());
    }

    // ---- Feed the bandwidth estimator (v1.2.0 M1, F6) -------------------
    //
    // The producer side of the loop: the collector has aggregated the
    // receiver-side network signals of every inbound RTCP compound
    // datagram, and the estimator needs them.  This runs *before* the
    // estimate is read below, so the scheduler budget reflects the
    // feedback that arrived since the last tick.
    feed_bwe_from_net_feedback();

    // ---- Push BWE estimate into the scheduler (P2/P3 wiring) -------------
    // estimate() is cheap (reads an atomic snapshot in the AIMD impl) and
    // tick is on the engine thread, so no extra locks.  We skip the push
    // when target_bps == 0 so the scheduler keeps its previous budget
    // rather than reading "0 = total sender pause" on a transient BWE
    // startup glitch.  Both pointers may be null in the "transport" profile.
    //
    // v1.2.0 (session plan X5): the budget is *also* clamped by the
    // peer's TMMBR limit.  A peer that told us "you may not send me
    // more than this" (RFC 5104 §4.2.1.2) is a constraint the engine
    // has to honour — the TMMBN it answers with is a promise that the
    // limit is in force, so the scheduler must not be allowed to spend
    // more than the peer allows.  The tightest of the two wins.
    if (bwe_ && scheduler_) {
        std::uint32_t target_bps = bwe_->estimate().target_bitrate_bps;
        const std::uint32_t peer_limit = impl_->xr.peer_tmmbr_limit_bps;
        if (peer_limit > 0 && (target_bps == 0 || target_bps > peer_limit)) {
            target_bps = peer_limit;
        }
        if (target_bps > 0) {
            scheduler_->on_bwe_update(target_bps);
        }
    }

    // ---- The per-stream bandwidth split (remote-desktop plan D5) ---------
    //
    // The session budget is divided between the reserved audio and the
    // elastic video streams, and each video stream's target is written
    // back to its own state.
    //
    // This runs *before* the pacing update and the rate-control update,
    // because both of them consume the split: the pacer needs the class
    // rates, and the rate controllers need each stream's own share.  By
    // computing the split once, in one place, the number the pacer uses
    // and the number a stream's controller is handed are one number by
    // construction rather than by coincidence.
    //
    // The split does **not** depend on the pacer: it is a property of the
    // link budget, so it is computed even when there is no scheduler (or
    // when media pacing is disabled).  That independence is what makes
    // the D5 acceptance criterion — "with two video streams and one
    // audio stream the allocation is the documented split" — true in
    // *every* configuration, not only the paced one.
    if (bwe_) {
        std::uint32_t budget = bwe_->estimate().target_bitrate_bps;
        const std::uint32_t peer_limit = impl_->xr.peer_tmmbr_limit_bps;
        if (peer_limit > 0 && (budget == 0 || budget > peer_limit)) {
            budget = peer_limit;
        }
        if (budget > 0) {
            compute_video_stream_shares(budget);
        }
    }

    // ---- Split the estimate between the traffic classes (v1.2.0 M3, P2) -
    // The aggregate budget above is the *ceiling*; the per-class buckets
    // are the *distribution*.  Without them a saturated video stream eats
    // the whole budget and the audio is dropped with it.
    update_pacing_rates();

    // ---- BWE-linked audio bitrate adaptation ----------------------------
    //
    // The audio encoder is the one outbound stream that must survive a
    // bandwidth collapse: when the estimate drops, the encoder's
    // bitrate follows it down (never below the configured floor), and
    // it climbs back towards the configured ceiling once the link
    // recovers.  The controller is rate-limited, so this is a no-op
    // between two steps (see maybe_update_audio_bitrate()).
    maybe_update_audio_bitrate();

    // ---- BWE-linked video rate control (remote-desktop plan D1 / D4) -----
    //
    // The video rate controller watches the same estimate the audio
    // path does, but it also owns the ladder: the resolution, the frame
    // rate and the bitrate the encoder is asked to produce.  The
    // controller's decision reaches the encoder through
    // `apply_video_encoder_params()`, so this call only has to hand it
    // the link's opinion.
    //
    // Remote-desktop plan D5 / H1: the controller is handed the
    // stream's **share** of the estimate, not the whole session
    // estimate — `IVideoBitrateController::on_bandwidth_estimate()`
    // says so explicitly ("the engine has already applied the
    // per-stream share rule before calling this").
    //
    // The split was computed by `compute_video_stream_shares()` earlier
    // in this tick — the *same* function the pacer uses, so the number
    // the controller sees and the number the pacer uses are one number
    // by construction.
    //
    // Until the split has a value (no estimate yet), the raw estimate
    // is used, so a session that has not heard from the network yet
    // still adapts.
    if (bwe_) {
        const std::uint32_t estimate = bwe_->estimate().target_bitrate_bps;
        if (estimate > 0) {
            const std::uint32_t peer_limit = impl_->xr.peer_tmmbr_limit_bps;
            const std::uint32_t budget =
                (peer_limit > 0 && estimate > peer_limit) ? peer_limit
                                                          : estimate;

            const std::uint32_t default_share =
                impl_->video_state.video_streams.default_share_bps;
            if (video_bitrate_controller_) {
                video_bitrate_controller_->on_bandwidth_estimate(
                    default_share > 0 ? default_share : budget);
            }
            // The extra streams each have their **own** controller, and
            // each is handed **its own** share — two streams can sit on
            // different rungs of the ladder at the same time.
            for (auto& stream : impl_->video_state.video_streams.streams) {
                if (!stream->controller) continue;
                stream->controller->on_bandwidth_estimate(
                    stream->share_bps > 0 ? stream->share_bps : budget);
            }
        }
    }

    // ---- Feed the video rate controllers their measured rate (E6) -------
    //
    // The second half of the rate-control loop.  The call above hands
    // the controller the link's *estimate*; this one hands it what the
    // encoder is *actually* putting on the wire.
    //
    // It runs unconditionally — not inside the `if (bwe_)` above —
    // because the measurement does not depend on the estimator.  A
    // session with no BWE plugin still has an encoder, and the
    // controller's own contract reads a zero measurement as "not
    // congested" (see `BitrateController::is_congested()`), so
    // feeding it is safe in every configuration.
    feed_video_measured_bitrate();

    // ---- Emit the pending DTMF events (v1.2.0, RFC 4733 §2.5) ---------
    //
    // RFC 4733 §2.5.1.2 describes the event as a *sequence*: the packet
    // is repeated while the key is held, each repeat carrying a larger
    // duration, and the last one carries the end-of-event bit.  The
    // repeats are therefore paced by the clock, and the clock here is
    // the engine's tick.
    //
    // This runs before the scheduler drain below, so the packet the
    // tick produces goes out in the same tick.
    pump_dtmf_tx();

    // ---- Pump the capture device into the encoder (plan A10) ------------
    //
    // The automatic video path: one frame is popped from the capture
    // device's bounded queue and driven through the encoder.  The pump
    // runs *here*, on the tick thread, so the codec is only ever
    // touched from one thread (RD-6) — the capture device fills its
    // queue from its own thread, and the engine only polls it.
    //
    // It runs before the scheduler drain below, so a frame the pump
    // encodes in this tick goes out in this same tick.
    //
    // `pump_video_capture()` is a no-op when there is no capture device,
    // when the host disabled the pump (`EngineConfig::
    // video_capture_pump`), or when the queue is empty — which is the
    // common case, because the capture cadence is slower than the tick.
    pump_video_capture();

    // ---- Pump the audio source device into the outbound path (plan D1) --
    //
    // The audio counterpart of the video pump above: one frame is popped
    // from the audio source device's bounded queue and run through the
    // same outbound chain the host drives with `send_audio()`.  It runs
    // here, on the tick thread, so the 3A and the codec are only ever
    // touched from one thread (RD-6) — the device fills its queue from
    // its own thread, and the engine only polls it.
    //
    // `pump_audio_capture()` is a no-op when there is no audio source
    // device or when the queue is empty.
    pump_audio_capture();

    // ---- Re-offer the held key-frame request (plan B14) -----------------
    //
    // The key-frame storm limiter *defers* a request that arrives too
    // soon after the last one: the request is **held**, not dropped, so
    // the picture still recovers even when the peer only asked once.
    //
    // The retry lives here, in the tick, because the limiter does not
    // own a clock — the engine does.  When the limiter grants the
    // held request, it publishes it through the *same* door an inbound
    // PLI uses, so there is exactly one place that arms the encoder.
    retry_pending_keyframe();


    // ---- Drain the scheduler (if enabled) ---------------------------------
    // The scheduler holds outbound packets (audio / video / control) and
    // dispatches them in priority order.  drain_with() invokes our callback
    // for each packet; we send it through ICE.
    //
    // Q5: the gate.  When the transport is dead (ICE failed, or dropped
    // after having been up), the packets in the scheduler cannot go
    // anywhere -- libjuice refuses every one of them with "Send while
    // ICE is not connected".  Draining them anyway is what produced
    // 26 627 refusals in the 24 h soak.  The drain is therefore skipped
    // entirely, and the callback keeps its own guard as a belt-and-braces
    // for the packets that were already queued when the link died.
    if (scheduler_ && !impl_->session_state.ice_send_blocked.load(
                           std::memory_order_acquire)) {
        scheduler_->drain_with(64, [this](plugins::Priority,
                                          core::ByteSpan data) noexcept -> bool {
            if (!ice_t_) return false;
            // Same gate, one level down: a packet that was queued before
            // the outage must not be pushed into a dead transport.
            if (impl_->session_state.ice_send_blocked.load(
                    std::memory_order_acquire)) return false;
            plugins::BufferView bv{data.data(), data.size()};
            ice_t_->send(bv, {});
            return true;
        });
    }

    // ---- Drive the audio receive pipeline (v1.2.0, audio pipeline WP-7) --
    //
    // The pipeline is clock-driven (spec A-1): the host's tick() is what
    // makes it play out.  Ticking it here — on the engine thread, next to
    // the other periodic work — is what makes the output cadence follow
    // the media time rather than the packet arrival (spec A-3 / A-4).
    if (audio_receiver_) {
        audio_receiver_->tick(plugins::TimestampUs{
            static_cast<std::int64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(
                    core::SteadyClock::now().time_since_epoch()).count())});
    }

    // ---- Drive the video-quality statistics (Phase 4.2 / D2) -------------
    //
    // The statistics sink needs a periodic tick for two reasons:
    //
    //   1. the bitrate window is swept and the EMA updated (a one-second
    //      window, so the figure means "the last second");
    //   2. the freeze detector notices that nothing has been rendered
    //      for longer than the threshold — a freeze that never ends
    //      (the peer stopped sending) is invisible without a tick,
    //      because there is no *gap* between two rendered frames to
    //      measure.
    //
    // The jitter-buffer drop attribution is polled here too: the
    // receiver plugin exposes *cumulative* counters, so the engine
    // compares two snapshots and feeds the difference in as
    // `kJitterBufferTimeout` drops.
    if (impl_->video_state.video_stats.active()) {
        const std::int64_t now_us = static_cast<std::int64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                core::SteadyClock::now().time_since_epoch()).count());

        // ---- Jitter-buffer drop attribution ----------------------------
        //
        // `frames_incomplete` counts the frames that never assembled
        // because their packets were lost (or arrived too late).  The
        // difference between two snapshots is the number of drops since
        // the last tick.
        if (video_receiver_) {
            const std::uint64_t incomplete_now =
                video_receiver_->stats().frames_incomplete;
            if (incomplete_now > impl_->video_state.video_jb_incomplete_frames_prev) {
                const std::uint64_t delta =
                    incomplete_now - impl_->video_state.video_jb_incomplete_frames_prev;
                for (std::uint64_t i = 0; i < delta; ++i) {
                    impl_->video_state.video_stats.on_frame_dropped(
                        detail::VideoDropReason::kJitterBufferTimeout);
                    // Plan J3: the frame never reached the viewer.
                    note_frame_dropped();
                }
            }
            impl_->video_state.video_jb_incomplete_frames_prev = incomplete_now;
        }

        impl_->video_state.video_stats.tick(now_us);
    }

    // Only drain DTLS outbound once ICE has selected a candidate pair;
    // otherwise libjuice drops the UDP datagram ("Send while ICE is not
    // connected") and the handshake never starts.
    // v1.1 Dtls2: poll ICE flap before draining so a NAT-rebinding
    // disconnected->connected (2nd) transition triggers rehandshake().
    poll_ice_flap_for_rehandshake();
    // v1.4 N3: the engine-driven reconnection policy runs as an *independent*
    // state machine on the same observation point — ICE down -> grace ->
    // backoff -> automatic restart (ADR-031).  It deliberately does not
    // touch the DTLS-rehandshake logic above.
    poll_ice_recovery();
    // v1.4 D7: the call-state machine reads the same observation point.
    // It runs *after* `poll_ice_recovery()`, so the N3-recovering gate below
    // sees the recovery machine's state on the same tick.
    poll_call_state();
    if (is_ice_connected()) {
        drain_dtls();
        maybe_send_sender_report();
        // v1.1 Q3: put the pending video feedback (NACK / PLI) on the
        // wire.  It is sent from here — not from the receiver callback —
        // so the transport's send() is never re-entered from its recv().
        flush_video_feedback();
        // v1.2.0 WP-8 (spec B-12): the RTCP receiver report for the
        // inbound audio stream.  It goes out at least once per second
        // while audio is inbound — the browser's `inbound-rtp` loss and
        // jitter figures are derived from the reports it receives, so a
        // stream that never reports shows no statistics at all.
        maybe_send_receiver_report();
        // v1.2.0 (session plan X2 / X4 / X5): the RTCP XR report, the
        // outbound TMMBR, and the TMMBN that answers an inbound TMMBR.
        //
        // The XR report and the TMMBR ride the receiver-report cadence
        // (RFC 3611 §5.2, RFC 5104 §4.2.1.3).
        //
        // The TMMBN does *not*: RFC 5104 §4.2.2.3 says "The TMMBN
        // acknowledgement SHOULD be sent as soon as allowed by the
        // applied timing rules for the session.  Immediate or early
        // feedback mode SHOULD be used for these messages."  So it is
        // immediate feedback — `flush_tmmbn()` has no time gate and
        // puts the acknowledgement on the wire on the very next tick.
        //
        // All three are sent from here — not from the receive path — so
        // the transport's send() is never re-entered from its recv().
        maybe_send_extended_report();
        maybe_send_tmmbr();
        flush_tmmbn();
    }

    // ---- The remote-desktop control channel (plan G1 / G2 / G6) ---------
    //
    // The control path is flushed *outside* the ICE-connected gate: the
    // G2 path (a separate control stack with its own ICE pair) has its
    // own connectivity, and the G1 path's DTLS session may already be
    // Connected while ICE has not yet reported it.
    //
    // The inbound messages are drained here too, so the host's callback
    // runs on the engine's thread — never on the ARQ thread, and never
    // under the channel lock.
    //
    // The G2 path's **receive** side needs a pump: the ARQ session
    // queues the datagrams it accepted and fires the receive callback
    // when that queue is drained.  Nothing else drains it (the ARQ
    // session has no consumer thread of its own), so without this the
    // control plane's inbound path never fires — the plane was
    // structurally present and behaviourally dead.
    if (impl_->session.control_stack) {
        impl_->session.control_stack->pump_control();
    }
    flush_control_channel();
    drain_control_messages();

    return ice_t_->recv();
}


// ---------------------------------------------------------------------------
// Pacing: split the estimate between the traffic classes (v1.2.0 M3, P2)
// ---------------------------------------------------------------------------

void NimRTCEngine::update_pacing_rates() noexcept {
    impl_->transport_manager.update_pacing_rates(
        config_, scheduler_, bwe_, audio_bitrate_current_bps_, impl_->xr);
}

// ---------------------------------------------------------------------------
// compute_video_stream_shares() — the D5 split
// ---------------------------------------------------------------------------
//
// The session's bandwidth estimate is divided between the reserved audio
// and the elastic video streams, and each video stream's target is
// written back to its own state (`VideoStream::share_bps`, and
// `VideoStreamSet::default_share_bps` for the default stream).
//
// ## Why this is a separate function
//
// The split used to live *inside* `update_pacing_rates()`, which meant
// it only ran when the pacer ran — and the pacer only runs when there
// is a scheduler **and** media pacing is enabled.  But the split's
// consumers are the *rate controllers* (`IVideoBitrateController`), and
// those work with or without a scheduler.
//
// So with the scheduler disabled (or with pacing off) the per-stream
// shares were never computed, every stream's controller was handed the
// *whole* session estimate, and the streams competed for the same
// budget.  The plan's D5 acceptance criterion — "with two video streams
// and one audio stream the allocation is the documented split" — was
// therefore only true for the paced configuration.
//
// Extracting the split makes it unconditional: the pacer and the rate
// controllers read the *same* numbers, because there is only one
// computation.
//
// ## The index mapping
//
// The demand list is laid out as:
//
//   [0]              the reserved audio
//   [1]              the default video stream
//   [2 + i]          the extra video streams, in the order they
//                    appear in `video_streams.streams`
//
// so the extra stream at index *i* takes `targets[2 + i]` and the
// default stream takes `targets[1]`.
//
// The write-back used to start the extra streams at `targets[1]`, which
// handed every extra stream the *default* stream's share and pushed the
// last extra stream past the end of the vector (its share silently kept
// its previous value).  With one extra stream the numbers happened to be
// interchangeable — the elastic split gives equal weights — so the bug
// was invisible; with two extra streams the first one got the default's
// target, the second got the first extra's target, and the third got
// nothing at all.

// ---------------------------------------------------------------------------
// The measured outbound rate (v1.2 plan Track E / E6)
// ---------------------------------------------------------------------------
//
// The rate controller has two inputs.  The first is the link's opinion
// — `on_bandwidth_estimate()` — and the engine feeds it from the BWE
// estimator.  The second is the *encoder's* opinion —
// `on_measured_bitrate()` — and this function is what feeds it.
//
// The gap this closes is the whole point of the E6 caveat.  The
// saturation benchmark drives the controller through exactly this
// seam, so it measures a loop that is *correct* — but the engine
// never called it, so the loop the benchmark measured was not the loop
// the product ran.  The estimator, the pacer and the resolution ladder
// under test were the shipped ones; the one missing link was the call
// that turns the encoder's byte counter into a rate.
//
// The measurement is a **one-second window**, not a per-tick
// instantaneous rate.  The reason is the controller's arithmetic: a
// measurement above the estimate triggers a *multiplicative* decrease
// (`BitrateController::budget()` scales the budget by
// `estimate / measured`).  An instantaneous rate is dominated by
// single-frame spikes — one keyframe, one IDR-sized burst — and a
// spike on a perfectly healthy link would therefore trigger a
// multiplicative decrease that the link never earned.  A one-second
// window averages the burst out and still reacts fast enough: a link
// that is genuinely overrunning stays overrunning for the whole
// window.
//
// The window is *closed*, not sliding: the rate covers the interval
// between two observations, and it is reported once that interval has
// elapsed.  The rule lives in `engine_rate_window.hpp`, next to the
// unit test that pins it.
//
// Each stream is measured on its own byte counter and fed to its own
// controller — the streams share the session budget, but they do not
// share an encoder, so they do not share a rate either.

void NimRTCEngine::feed_video_measured_bitrate() noexcept {
    impl_->transport_manager.feed_video_measured_bitrate(
        video_bitrate_controller_,
        impl_->video_state.video_streams,
        impl_->video_state.video_bytes_sent,
        impl_->video_state.video_rate_window);
}


void NimRTCEngine::compute_video_stream_shares(
    std::uint32_t estimate) noexcept {
    impl_->transport_manager.compute_video_stream_shares(
        estimate, config_, video_codec_, impl_->xr,
        impl_->video_state.video_streams);
}


void NimRTCEngine::poll_ice_flap_for_rehandshake() noexcept {
    impl_->transport_manager.poll_ice_flap_for_rehandshake(
        impl_->session_state, ice_t_);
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

void NimRTCEngine::poll_ice_recovery() noexcept {
    impl_->transport_manager.poll_ice_recovery(
        impl_->session_state, ice_t_,
        [this] { return current_pair(); },
        [this](std::string_view reason, std::string_view terminal_reason) {
            report_ice_recovery_terminal(reason, terminal_reason);
        },
        [this] { refresh_turn_credentials(); },
        [this](std::string_view reason, bool terminal,
               std::string_view terminal_reason) {
            fire_ice_recovery_report(reason, terminal, terminal_reason);
        },
        [this](NimRTCEngine::CallStateReport report) {
            fire_call_state(std::move(report));
        });
}

void NimRTCEngine::execute_ice_recovery_restart(std::int64_t now_us) noexcept {
    impl_->transport_manager.execute_ice_recovery_restart(
        impl_->session_state, ice_t_, now_us,
        [this] { return current_pair(); },
        [this](std::string_view reason, std::string_view terminal_reason) {
            report_ice_recovery_terminal(reason, terminal_reason);
        },
        [this] { refresh_turn_credentials(); },
        [this](std::string_view reason, bool terminal,
               std::string_view terminal_reason) {
            fire_ice_recovery_report(reason, terminal, terminal_reason);
        },
        [this](NimRTCEngine::CallStateReport report) {
            fire_call_state(std::move(report));
        });
}

void NimRTCEngine::fire_ice_recovery_report(
    std::string_view reason, bool terminal,
    std::string_view terminal_reason) noexcept {
    // The report construction lives in the TM helper (build_ice_recovery_report);
    // this entry stays as the engine action that hands the finished report to
    // the host callback (A3 — "处理器编排，引擎动作/回调").
    NimRTCEngine::IceRecoveryReport report;
    impl_->transport_manager.build_ice_recovery_report(
        impl_->session_state, reason, terminal, terminal_reason, report,
        [this] { return current_pair(); });
    if (on_ice_recovery_) on_ice_recovery_(report);
}

void NimRTCEngine::report_ice_recovery_terminal(
    std::string_view reason, std::string_view terminal_reason) noexcept {
    // The three-place terminal report (ADR-031 §2.4): `on_error_` + one
    // warn log line fire ONCE per terminal episode (not once per blocked
    // attempt — spec §六 21); the `set_on_ice_recovery` callback fires on
    // every terminal report, so the host also sees the specific blocked
    // reason.  The once-per-episode gate and the warn line live in the TM
    // helper (begin_terminal_episode); the engine action (on_error_) and
    // the report / call-state fire stay here (A3).
    if (impl_->transport_manager.begin_terminal_episode(
            impl_->session_state, reason)) {
        if (on_error_) {
            on_error_(core::kIceRecoveryExhausted,
                      std::string("ice recovery exhausted: reason=") +
                      std::string(reason) + ", terminal_reason=" +
                      std::string(terminal_reason));
        }
    }
    fire_ice_recovery_report(reason, true, terminal_reason);

    // v1.4 D7: N3's terminal is the call's ICE failure — the N4 reason
    // attached, so the host sees *why* (acceptance 10 / 15).  This fires
    // after any `kReconnecting` the episode produced: the ordering is the
    // N3 machine's, not D7's (spec §风险).
    fail_call_state(CallFailure::kIceFailed, current_ice_failure_reason());
}


// ---------------------------------------------------------------------------
// v1.4 D7 — the call-state machine's engine-side wiring
// ---------------------------------------------------------------------------
//
// `poll_call_state()` drives the private `CallStateMachine` from the engine's
// ICE-state observations (the same observation point as the N3 poll, running
// after it so the recovering gate sees the recovery machine's state on the
// same tick).  The N3 / N8 details each report carries are attached at
// `fire_call_state()` time from the owning collaborators, so the machine
// itself stays pure (no clock / transport — C3).

bool NimRTCEngine::ice_recovery_active() const noexcept {
    return impl_->transport_manager.ice_recovery_active(
        impl_->session_state);
}

void NimRTCEngine::poll_call_state() noexcept {
    impl_->transport_manager.poll_call_state(
        impl_->session_state, ice_t_,
        [this] { return current_ice_failure_reason(); },
        [this](NimRTCEngine::CallStateReport report) {
            fire_call_state(std::move(report));
        });
}

void NimRTCEngine::fail_call_state(CallFailure failure,
                                   std::string_view reason) noexcept {
    // The fail gate (already failed / closed — no repeat) lives in the TM
    // helper (try_fail_call_state); this entry fires the report when the
    // transition happened (A3).
    NimRTCEngine::CallStateReport report;
    if (impl_->transport_manager.try_fail_call_state(
            impl_->session_state, failure, reason, report)) {
        fire_call_state(std::move(report));
    }
}

void NimRTCEngine::fire_call_state(CallStateReport report) noexcept {
    // The N3 / N8 context attachment lives in the TM helper
    // (attach_call_state_context); this entry stays as the engine action that
    // hands the finished report to the host callback (A3).
    impl_->transport_manager.attach_call_state_context(
        impl_->session_state, report);
    if (on_call_state_) on_call_state_(report);
}

// ---------------------------------------------------------------------------
// Q5 �� stop sending once the transport is gone
// ---------------------------------------------------------------------------

void NimRTCEngine::update_ice_send_gate() noexcept {
    impl_->transport_manager.update_ice_send_gate(
        impl_->session_state, ice_t_);
}


void NimRTCEngine::on_transport_recv(const plugins::BufferView& pkt) noexcept {
    impl_->transport_manager.on_transport_recv(
        impl_->session_state, ice_t_, pkt,
        [this] { return is_open(); },
        [this] { return is_ice_connected(); },
        video_codec_, state_ == State::kOpen,
        [this](plugins::BufferView rtcp) { handle_rtcp(rtcp); },
        [this](const rtp::PacketView& packet) { handle_rtp(packet); },
        [this](NimRTCEngine::CallFailure failure, std::string_view reason) {
            fail_call_state(failure, reason);
        },
        [this](std::span<const std::uint8_t> bytes) {
            on_control_bytes(bytes);
        });
}


void NimRTCEngine::dispatch_media_inbound(plugins::BufferView view,
                                          bool tried_srtp) noexcept {
    impl_->transport_manager.dispatch_media_inbound(
        view, tried_srtp,
        [this](plugins::BufferView rtcp) { handle_rtcp(rtcp); },
        [this](const rtp::PacketView& packet) { handle_rtp(packet); });
}


void NimRTCEngine::feed_media_inbound(const std::uint8_t* pkt,
                                      std::size_t len) noexcept {
    impl_->transport_manager.feed_media_inbound(
        pkt, len, [this] { return is_open(); },
        [this](plugins::BufferView rtcp) { handle_rtcp(rtcp); },
        [this](const rtp::PacketView& packet) { handle_rtp(packet); });
}


int NimRTCEngine::drain_dtls() noexcept {
    return impl_->transport_manager.drain_dtls(
        impl_->session_state, ice_t_, video_codec_, state_ == State::kOpen,
        [this](NimRTCEngine::CallFailure failure, std::string_view reason) {
            fail_call_state(failure, reason);
        },
        [this](std::span<const std::uint8_t> bytes) {
            on_control_bytes(bytes);
        });
}


void NimRTCEngine::maybe_install_srtp_keys() noexcept {
    impl_->transport_manager.maybe_install_srtp_keys(
        impl_->session_state, video_codec_, state_ == State::kOpen);
}


uint32_t NimRTCEngine::feed_srtp_inbound(const std::uint8_t* srtp_packet, std::size_t len) noexcept {
    return impl_->transport_manager.feed_srtp_inbound(srtp_packet, len);
}

}  // namespace nimrtc::engine
