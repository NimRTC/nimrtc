/**
 * @file src/engine/src/engine_media.cpp
 * @brief Engine Media plane (v1.1 R1). Audio modules + send_audio, video plugins + send path, RTCP feedback queues, stats()..
 *
 * v1.1 R1 split of engine.cpp - mechanical move,
 * behaviour unchanged. Shares engine_impl.hpp.
 */
#include "engine_impl.hpp"

// v1.4 R2 — the FEC state (the sender's budget and the receiver's group
// buffer).  The video send path observes the *plaintext* media here, so
// the group the repair protects is the group the peer can reconstruct.
#include "engine_fec_state.hpp"

// v1-device-policy D3: the default device policy ("auto" resolution).
#include "engine_device_policy.hpp"

// v1-video-render-engine D2: the default render policy ("auto" sink
// resolution and its degrade ladder).
#include "engine_render_policy.hpp"

// v1.2.0 (video plan F8): the per-stream share rule of the session
// bandwidth budget.  The audio path is the first consumer — the audio
// is the session's *reserved* stream.
#include "bandwidth_allocation.hpp"

// v1-transport-manager-pacing (A4b4): the audio bitrate ceiling rule,
// now shared by the audio adaptation and the TransportManager pacing
// split — one implementation, the two cannot drift.
#include "engine_audio_bitrate_ceiling.hpp"

// Remote-desktop plan B12 / B13: the ONE place the engine computes the
// encoder's parameter set.
#include "engine_video_params.hpp"

// Remote-desktop plan H1 / H2: the staging step is shared by every
// video send path (the default stream's and each extra stream's), so
// the colour-space rule lives in one header rather than in this
// translation unit's anonymous namespace.
#include "engine_video_staging.hpp"

// ADR-025 Decision 4: the outbound RTP packet building is concentrated in
// the `detail::RtpPacketizer` collaborator, and the RTCP wire handling is
// concentrated in `detail::RtcpProcessor` (v1-rtcp-processor-collaborator).
// This file names exactly one concrete `rtp::` type — the read-only
// `rtp::SenderReport` it rebuilds to feed the timeline tracker; the
// processing itself lives in the processor.
#include "rtp_packetizer.hpp"

// The RTCP behaviour collaborator (v1-rtcp-processor-collaborator): the
// `rtp::` RTCP types are concentrated in its .cpp; this file only sees
// the plain-scalar `detail::RtcpProcessor` API.
#include "rtcp_processor.hpp"

// The video behaviour collaborator (A1, v1-video-pipeline-collaborator):
// the video source / codec / sender / receiver / sink orchestration lives
// in `detail::VideoPipeline`; this file keeps only the engine-level glue.
#include "video_pipeline.hpp"

// The QoE collector's sharpness proxy reads a **luma plane**, so the
// engine has to know which decoded layouts actually have one (the
// planar YUV 4:2:0 family does; BGRA / RGB24 do not).
#include <nimrtc/video_frame/frame.hpp>

namespace nimrtc::engine {

namespace {

/** Size of the SRTP authentication tag (RFC 3711 §3.5 — the default
 *  AES_CM_128_HMAC_SHA1_80 profile appends a 10-byte tag).
 *
 *  Used as the capacity hint when acquiring an outbound packet buffer from
 *  the scheduler's pool, so the protected packet fits without a
 *  reallocation. */
constexpr std::size_t kSrtpAuthTagBytes = 10;

} // anonymous namespace


// ---------------------------------------------------------------------------
// Phase 4 — audio3a + codec plugin creation.
//
// Original order: set_callbacks() BEFORE open().  We preserve that
// ordering via make_plugin's post_create hook.  The audio3a plugin's
// on_error callback bridges into the engine's on_error_ via a
// captured-this lambda.
//
// Failure policy:
//   - audio3a — silent on missing (concrete NullAudio3A fallback below
//     covers the gap), Error on open fail (callers want to know the
//     configured plugin misbehaved even though we fall back).
//   - codec — Silent on missing / open fail / create returns null.  The
//     engine falls back to the statically-linked opus module
//     (NIMRTC_HAS_OPUS).  Callers do not need an error notification
//     because the fallback is "the same codec from a different path".
//     This matches the pre-Slice-1.5 behaviour.
//
// Returns void — failures surface through `on_error_` and the
// `unique_ptr` slot is reset to `nullptr` so the fallback path runs.
// ---------------------------------------------------------------------------
void NimRTCEngine::init_audio_modules() noexcept {
    // A2 (v1-audio-pipeline-collaborator): the audio plane's orchestration
    // lives in `detail::AudioPipeline` (audio_pipeline.cpp); the engine
    // keeps this forwarder and the wiring of the collaborator's *borrowed*
    // state and slots (the D1 "参数传入" shape, same as A1's VideoPipeline).
    //
    // The binding happens here rather than once at construction because the
    // plugin slots are resolved during open() and the audio path does not
    // run before open().  Assigning the slot pointers is idempotent, so a
    // repeated open() re-wires the same members.
    impl_->audio_pipeline.set_config(config_);
    impl_->audio_pipeline.set_scratch(impl_->scratch);
    impl_->audio_pipeline.set_timeline(impl_->timeline);
    impl_->audio_pipeline.set_audio3a(audio3a_plugin_);
    impl_->audio_pipeline.set_codec(codec_plugin_);
    impl_->audio_pipeline.set_audio_receiver(audio_receiver_);
    impl_->audio_pipeline.set_bwe(bwe_);
    impl_->audio_pipeline.set_scheduler(scheduler_);
    impl_->audio_pipeline.set_ice(ice_t_);
    impl_->audio_pipeline.set_bitrate_state(
        audio_bitrate_current_bps_,
        audio_bitrate_ceiling_bps_,
        audio_bitrate_last_step_);
    // The engine's on_error_ is settable after open(), so read it live at
    // call time (same pattern as the video pipeline's error reporter) —
    // a value copy taken here would never see a later set_on_error().
    impl_->audio_pipeline.set_error_reporter(
        [this](std::uint32_t code, std::string_view message) {
            if (on_error_) on_error_(code, message);
        });
    impl_->audio_pipeline.set_dtls_connected_checker(
        [this]() {
            auto d = impl_->dtls.lock();
            return d && d->is_connected();
        });
    impl_->audio_pipeline.set_send_gate_blocked_checker(
        [this]() {
            update_ice_send_gate();
            return impl_->session_state.ice_send_blocked.load(
                std::memory_order_acquire);
        });
    impl_->audio_pipeline.set_srtp_enabled_checker(
        [this]() {
            return impl_->security.srtp_installed && impl_->srtp != nullptr;
        });
    impl_->audio_pipeline.set_srtp_protector(
        [this](core::ByteSpan payload, std::uint32_t ssrc,
               std::uint32_t rtp_ts) {
            auto* sess = impl_->srtp->get_session(ssrc, /*outgoing=*/true);
            if (!sess) return std::optional<core::ByteSpan>{};
            auto enc = sess->protect_rtp(payload, ssrc, rtp_ts);
            return enc ? std::optional<core::ByteSpan>{enc.value()}
                       : std::optional<core::ByteSpan>{};
        });
    impl_->audio_pipeline.set_frame_notifier(
        [this](const float* pcm, std::size_t n) {
            if (on_audio_frame_) on_audio_frame_(pcm, n);
        });
    impl_->audio_pipeline.set_frame_info_deliverer(
        [this](const plugins::AudioOutputFrame& frame) {
            deliver_audio_frame_info(frame);
        });
    impl_->audio_pipeline.set_sink_writer(
        [this](const float* pcm, std::size_t samples, std::uint8_t ch) {
            write_audio_to_sink(pcm, samples, ch);
        });
    impl_->audio_pipeline.set_capture_time_lookup(
        [this](std::uint32_t ssrc, std::uint32_t rtp_ts) {
            return audio_capture_time_us(ssrc, rtp_ts);
        });
    impl_->audio_pipeline.set_inbound_audio_ssrc_lookup(
        [this]() { return impl_->rtcp.inbound_audio_ssrc(); });
    impl_->audio_pipeline.set_inbound_frame_recorder(
        [this](std::uint32_t ssrc) {
            impl_->inbound_state.note_frame(ssrc);
        });
    impl_->audio_pipeline.set_peer_tmmbr_limit_lookup(
        [this]() { return impl_->rtcp.peer_tmmbr_limit_bps(); });
    impl_->audio_pipeline.set_audio_playout_capture_recorder(
        [this](std::int64_t capture_us) {
            impl_->render.audio_playout_capture_us = capture_us;
        });

    // The engine's close() resets the concrete 3A fallback through
    // `impl_->audio3a_concrete`; the collaborator owns the object, so the
    // handle is copied back after creation (engine.cpp stays untouched).
    //
    // The copy is a **second reference** to the same object, not a second
    // owner: `AudioPipeline::shutdown()` releases the collaborator's
    // reference on close(), so both handles die together.
    impl_->audio_pipeline.init_audio_modules();
    impl_->audio3a_concrete = impl_->audio_pipeline.concrete_3a_handle();
}


// ---------------------------------------------------------------------------
// Audio receive callback (v1.2.0, audio pipeline WP-7)
// ---------------------------------------------------------------------------
//
// The receive pipeline hands the *decoded* frame over.  The engine's job
// here is small but not trivial:
//
//   * The 3A render reference must be the **decoded** signal, not the
//     inbound bit-stream (spec A-10).  The echo canceller subtracts the
//     loudspeaker signal from the microphone capture; feeding it the
//     compressed payload would make it converge on noise — and the old
//     code path did exactly that (it reinterpreted the RTP payload as
//     float PCM, defect F-1).
//   * The legacy PCM tap keeps its historical meaning: the `size_t`
//     argument is the number of **interleaved** floats (spec O-2), i.e.
//     `samples_per_channel * channels`.
//
// The frame's PCM belongs to the receiver and is only valid for the
// duration of this call (the seam's contract).
void NimRTCEngine::on_audio_frame_decoded(const plugins::AudioOutputFrame& frame) noexcept {
    // A2 (v1-audio-pipeline-collaborator): the receive-frame orchestration
    // lives in `detail::AudioPipeline`; the engine keeps the forwarder.
    impl_->audio_pipeline.on_audio_frame_decoded(frame);
}


void NimRTCEngine::set_video_sink(std::unique_ptr<plugins::IVideoSink> sink) noexcept {
    impl_->video_pipeline.set_video_sink(std::move(sink));
}


// ---------------------------------------------------------------------------
// "auto" sink resolution and its degrade ladder (v1-video-render-engine D2)
// ---------------------------------------------------------------------------

void NimRTCEngine::resolve_auto_sink() noexcept {
    impl_->video_pipeline.resolve_auto_sink();
}

void NimRTCEngine::degrade_sink(std::string_view fallback_id,
                                std::string_view reason) noexcept {
    impl_->video_pipeline.degrade_sink(fallback_id, reason);
}


void NimRTCEngine::set_video_source(
    std::unique_ptr<plugins::IVideoSource> source) noexcept {
    impl_->video_pipeline.set_video_source(std::move(source));
}


uint32_t NimRTCEngine::init_video_plugins() noexcept {
    // The video plane's *behaviour* lives in `detail::VideoPipeline`
    // (v1.4 plan A1).  What is left here is the wiring.
    //
    // The public header cannot be changed by this slice, so the plugin
    // instances stay private members of `NimRTCEngine` and the
    // collaborator borrows *the slots* (references), not the instances.
    // That is the same "参数传入" (pass-the-slot) shape the A4
    // `TransportManager` uses.
    //
    // The **slots** are bound in the engine's constructor (see
    // `engine.cpp`): the host may call `set_video_sink()` *before*
    // `open()`, so the collaborator must already have its slots by
    // then.  What is bound **here** is the engine-level *hooks* — the
    // actions the moved bodies used to reach through `this` — because
    // those need the engine's own state and are only meaningful once
    // the session opens.

    auto& vp = impl_->video_pipeline;

    // ---- The injected engine-level hooks --------------------------------
    vp.set_error_reporter(
        [this](std::uint32_t code, std::string_view message) {
            if (on_error_) on_error_(code, message);
        });
    vp.set_freeze_notifier(
        [this](std::int64_t duration_ms) { note_freeze(duration_ms); });
    vp.set_ref_frame_recorder(
        [this](std::uint64_t id, std::int64_t capture_ts_us) {
            record_video_ref_frame(id, capture_ts_us);
        });
    vp.set_render_sync(
        [this](std::int64_t peer_capture_us, std::int64_t* hold_us) {
            return apply_render_sync(peer_capture_us, hold_us);
        });
    vp.set_displayed_frame_recorder(
        [this](std::int64_t capture_ts_us, std::uint32_t ssrc) {
            note_displayed_frame(capture_ts_us, ssrc);
        });
    vp.set_presented_frame_recorder(
        [this](std::int64_t capture_ts_us, std::uint32_t ssrc, double qp) {
            note_frame_presented(capture_ts_us, ssrc, qp);
        });
    vp.set_dropped_frame_notifier(
        [this](std::uint64_t count) { note_frame_dropped(count); });
    vp.set_sharpness_notifier(
        [this](const std::uint8_t* luma, std::uint32_t stride,
               std::uint32_t width, std::uint32_t height) {
            return note_sharpness(luma, stride, width, height);
        });
    vp.set_feedback_queuer(
        [this](const plugins::VideoFeedbackReport& report) {
            queue_video_feedback(report);
        });
    vp.set_keyframe_requester(
        [this]() { request_keyframe_on_decode_failure(); });
    vp.set_gpu_callback_wirer(
        [this]() { wire_capture_gpu_callback(); });
    vp.set_extra_stream_closer(
        [this]() { shutdown_extra_video_streams(); });
    vp.set_packet_sender(
        [this](plugins::BufferView payload, std::uint32_t rtp_ts,
               std::uint16_t seq, bool marker, std::uint8_t pt,
               std::uint32_t ssrc, plugins::Priority prio, bool count_bytes) {
            send_video_rtp_packet(payload, rtp_ts, seq, marker, pt, ssrc,
                                   prio, count_bytes);
        });
    vp.set_frame_notifier(
        [this](const std::uint8_t* data, std::size_t size, bool is_keyframe) {
            if (on_video_frame_) on_video_frame_(data, size, is_keyframe);
        });
    vp.set_capture_time_lookup(
        [this](std::uint32_t ssrc, std::uint32_t rtp_timestamp) {
            return video_capture_time_us(ssrc, rtp_timestamp);
        });
    vp.set_sink_config_resolver(
        [this]() { return resolve_sink_config(); });
    vp.set_inbound_frame_recorder(
        [this](std::uint32_t ssrc) {
            impl_->inbound_state.note_frame(ssrc);
        });

    // Plan Track S / S4: the *audio* stream's clock starts with the
    // session too, so the per-stream bitrate is measured against a
    // well-defined origin from the first frame on.
    //
    // The audio clock is deliberately **not** moved into the video
    // collaborator: the audio plane's own collaborator (A2) owns it.
    impl_->audio_state.audio_streams.mark_started(detail::steady_now_us());

    const uint32_t rc = vp.init();
    if (rc != plugins::kOk) {
        impl_->session_state.last_open_rc = rc;
        return rc;
    }

    return plugins::kOk;
}


plugins::Status NimRTCEngine::render_decoded_gpu_frame(
        const plugins::EncodedVideoFrame& enc,
        std::int64_t capture_ts_us,
        std::int64_t present_at_us) noexcept {
    return impl_->video_pipeline.render_decoded_gpu_frame(
        enc, capture_ts_us, present_at_us);
}


void NimRTCEngine::shutdown_video_plugins() noexcept {
    impl_->video_pipeline.shutdown();
}


uint32_t NimRTCEngine::send_audio(const float* pcm_samples, std::size_t num_samples) noexcept {
    // The is_open() gate stays engine-side: a closed engine must refuse
    // media before the collaborator sees it (the collaborator's own five
    // judgment criteria — the DTLS gate, the negotiated payload type, the
    // single clock read, the scratch serialisation, the scheduler / no
    // scheduler paths — live in `audio_pipeline.cpp`).
    if (!is_open()) return core::kEngineNotReady;
    return impl_->audio_pipeline.send_audio(pcm_samples, num_samples);
}


plugins::Status NimRTCEngine::start_video() noexcept {
    if (!is_open()) return plugins::kErrNotReady;
    return impl_->video_pipeline.start_source();
}


void NimRTCEngine::stop_video() noexcept {
    impl_->video_pipeline.stop_source();
}


plugins::Status NimRTCEngine::send_video(
    const plugins::VideoSourceFrame& frame) noexcept {
    if (!is_open()) return plugins::kErrNotReady;
    return encode_and_send_video_frame(frame);
}


// ---------------------------------------------------------------------------
// The encoder's parameter set (remote-desktop plan B12 / B13)
// ---------------------------------------------------------------------------
//
// The engine computes the parameters in one place (see
// `engine_video_params.hpp`) and pushes them to the codec here.  This
// function is the *only* place the engine talks to the codec about
// "what should you be producing" — the bitrate controller, the ladder
// and the capture pump all reach the codec through it.
//
// The push is skipped in the steady state: the parameters are recomputed
// and compared with the ones in force, and only a real difference
// triggers a `set_params()` call.  That keeps the per-frame cost at two
// integer compares.

void NimRTCEngine::apply_video_encoder_params(
    const plugins::VideoSourceFrame& frame) noexcept {
    impl_->video_pipeline.apply_encoder_params(frame);
}


plugins::Status NimRTCEngine::encode_and_send_video_frame(
    const plugins::VideoSourceFrame& frame) noexcept {
    return impl_->video_pipeline.encode_and_send_frame(frame);
}

plugins::Status NimRTCEngine::push_encoded_video_frame(
    const plugins::EncodedVideoFrame& encoded,
    std::uint32_t rtp_timestamp,
    std::uint32_t frame_seq,
    std::int64_t capture_ts_us) noexcept {
    return impl_->video_pipeline.push_encoded_frame(
        encoded, rtp_timestamp, frame_seq, capture_ts_us);
}


void NimRTCEngine::handle_rtcp(plugins::BufferView view) noexcept {
    // ---- Video feedback (NACK / PLI / FIR) --------------------------------
    //
    // This runs *before* the RTCP plane's own demultiplex: the feedback
    // loop is a media quality feature, not a timeline feature, and it
    // must work with `timeline_enabled = false` (which only disables
    // the SR / abs-send-time seam).
    //
    // The sender plugin knows how to answer a NACK (retransmit) and how
    // to answer a PLI / FIR (arm the key-frame marker).  The engine owns
    // the encoder, so a key-frame request has to be forwarded there too:
    // the packetizer cannot produce an IDR by itself.
    if (video_sender_) {
        const int actions = video_sender_->apply_feedback_rtcp(view);
        // v1.1 V1: inbound feedback actions (retransmissions + keyframe reqs).
        if (actions > 0) {
            impl_->video_state.video_feedback_applied += static_cast<std::uint64_t>(actions);
        }
        const std::uint32_t keyframe_requests =
            video_sender_->take_keyframe_requests();
        if (keyframe_requests > 0) {
            impl_->video_state.video_keyframes_applied += keyframe_requests;
            if (video_encoder_) {
                (void)video_encoder_->force_keyframe();
            }
        }
    }

    // The RTCP plane itself (v1.4 plan A3): the compound datagram is
    // demultiplexed and every sub-packet is routed to its consumer —
    // the Sender Report to the cross-end timeline, the receiver-side
    // network feedback (RR / REMB / transport-cc) to the net-feedback
    // collector, the XR to the XR consumer, and the video feedback
    // (NACK / PLI / FIR / REMB) to the video counters.
    //
    // The peer's Sender Report is parsed whether or not the cross-end
    // timeline is enabled: the report's *LSR* field (the middle 32 bits
    // of the peer's NTP timestamp) is a fact about the wire that our
    // receiver report has to carry (RFC 3550 §6.4.1), and the peer sends
    // its Sender Reports whether we track the timeline or not.  Only the
    // *tracker* feed is gated — with the timeline off the engine MUST
    // NOT maintain an anchor (ADR-017 §"Decision 5").
    detail::VideoFeedbackObservation observed;

    impl_->rtcp.on_rtcp_datagram(
        core::ByteSpan(view.data(), view.size()),
        impl_->rtcp.inbound_audio_ssrc(),
        config_.timeline_enabled,
        // The Sender Report the timeline seam anchors on.  The report is
        // handed over as an opaque pointer so the collaborator's header
        // stays free of the concrete `rtp::` types; the callback is the
        // only place that names them.
        [this](const void* sr, std::int64_t recv_us) noexcept {
            // The tracker wants our *monotonic* clock reading at
            // receipt: it combines it with the monotonic origin to
            // place our own clock on the peer's wall-clock timeline
            // (ADR-017 §"Decision 4").  Passing a wall-clock reading
            // here would double-count the epoch and make the skew
            // meaningless.
            if (sr != nullptr) {
                impl_->timeline.sr_tracker.on_sender_report(
                    *static_cast<const rtp::SenderReport*>(sr), recv_us);
            }
        },
        // The Receiver Reference Time block our next DLRR answers
        // (RFC 3611 §4.5) is handled by the plane itself — it owns the
        // DLRR it has to build.
        observed);

    // The video feedback the plane observed is recorded on the *outbound*
    // sink: the feedback describes the stream **we** sent, so an inbound
    // counter would say the *peer's* receive quality is bad, which is
    // not what a NACK / PLI / FIR tells us.
    if (observed.nack > 0) {
        impl_->video_state.video_stats.on_rtcp_feedback_tx(
            detail::VideoFeedbackKind::kNACK);
        // Plan Track S / S4: the per-type breakdown.  A NACK is the peer
        // saying "some of your packets arrived damaged" — a *packet*-
        // level complaint about our outbound stream, not a frame-level
        // one.
        impl_->video_state.video_feedback_rx_nack += observed.nack;
    }
    if (observed.pli > 0) {
        impl_->video_state.video_stats.on_rtcp_feedback_tx(
            detail::VideoFeedbackKind::kPLI);
        // Plan Track S / S4: a PLI is the strongest signal a peer can
        // send about our stream — it could not decode a *reference*
        // frame, so everything after it is undecodable until the next
        // IDR.
        impl_->video_state.video_feedback_rx_pli += observed.pli;
    }
    if (observed.fir > 0) {
        impl_->video_state.video_stats.on_rtcp_feedback_tx(
            detail::VideoFeedbackKind::kFIR);
        impl_->video_state.video_feedback_rx_fir += observed.fir;
    }
    if (observed.remb > 0) {
        // A REMB (draft-alvestrand-rmcat-remb-03) is the peer's
        // *bandwidth estimate*, not a complaint about a frame: it says
        // how much it thinks the path can carry.  It is counted
        // separately so a host can tell "the peer needs less bandwidth"
        // from "the peer lost a frame" — the two call for different
        // fixes.
        impl_->video_state.video_feedback_rx_remb += observed.remb;
    }
    if (observed.transport_cc > 0) {
        impl_->video_state.video_feedback_rx_transport_cc +=
            observed.transport_cc;
    }
    if (observed.net_feedback_blocks > 0) {
        impl_->feedback.net_feedback_blocks += observed.net_feedback_blocks;
    }
    if (observed.xr_report_blocks > 0) {
        impl_->feedback.xr_report_blocks += observed.xr_report_blocks;
    }
}


// ---------------------------------------------------------------------------
// The key-frame storm limiter (remote-desktop plan B14)
// ---------------------------------------------------------------------------

void NimRTCEngine::retry_pending_keyframe() noexcept {
    if (!video_sender_ || !video_encoder_) return;

    // The limiter *defers* a request that arrives too soon after the
    // last one, and it **holds** it rather than dropping it: the peer
    // may only ask once, and the picture still has to recover.
    //
    // The retry happens here, in the tick, because the limiter owns no
    // clock — the engine does.  When the limiter grants the held
    // request, it publishes it through the same door an inbound PLI
    // uses, so there is exactly one place that arms the encoder.
    if (!video_sender_->keyframe_request_pending()) return;

    const auto now_us = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();

    const std::uint32_t granted = video_sender_->retry_pending_keyframe(now_us);
    if (granted == 0) return;

    // The grant is now in the sender's request counter; drain it through
    // the same path the inbound-feedback path uses.
    const std::uint32_t keyframe_requests =
        video_sender_->take_keyframe_requests();
    if (keyframe_requests > 0) {
        impl_->video_state.video_keyframes_applied += keyframe_requests;
        (void)video_encoder_->force_keyframe();
    }
}


// ---------------------------------------------------------------------------
// The decoder-driven key-frame request
// ---------------------------------------------------------------------------
//
// A frame the decoder refuses is the receiver's own statement that it
// needs a new IDR: the picture's reference frame never arrived, or — the
// case that bites hardest — the decoder never saw the codec's parameter
// sets (SPS / PPS) and therefore has no decoder context to work with.
//
// The jitter buffer cannot raise this request: the frame assembled
// *perfectly* as far as the RTP layer is concerned (every packet
// arrived, the access unit is complete), and only the codec knows that
// the bitstream is undecodable.  Without this path a stream that
// arrives but never decodes stays undecoded until the sender's periodic
// IDR comes around — GOP frames later, which on a static desktop is
// tens of seconds.
//
// The request is throttled by the engine: the failure repeats on
// *every* subsequent P-frame, so an unthrottled request would be a PLI
// storm.  The peer's own key-frame storm limiter (remote-desktop plan
// B14) bounds the other side of the loop; this bounds ours.
void NimRTCEngine::request_keyframe_on_decode_failure() noexcept {
    if (!video_receiver_) return;

    auto& vstate = impl_->video_state;

    // ---- The door's own throttle -----------------------------------------
    //
    // The interval matches the key-frame limiter's own default (250 ms —
    // RFC 5104 §4.3.1.1's "about 4 Hz"), so the two ends of the loop agree
    // on the rate: the request is sent at most four times a second, and
    // the peer produces at most four IDRs a second in answer.
    //
    // v1.3 Q4: this is the *door's* throttle, not the only one.  The
    // feedback guard holds the **global** limit, which covers the loss
    // door as well — before Q4 the loss door had no limit of its own,
    // so a stream that both lost packets and failed to decode asked for
    // key frames at twice the rate.  This throttle still earns its
    // keep: it keeps the log quiet, because the failure repeats on
    // every P-frame.
    constexpr std::int64_t kMinRequestIntervalUs = 250'000;

    const std::int64_t now_us = static_cast<std::int64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());

    if (vstate.video_last_decode_keyframe_us != 0 &&
        now_us - vstate.video_last_decode_keyframe_us < kMinRequestIntervalUs) {
        return;
    }
    vstate.video_last_decode_keyframe_us = now_us;

    // ---- The report --------------------------------------------------------
    //
    // The report goes through the *same* door the jitter buffer's own
    // loss report uses (`queue_video_feedback()`), so the RTCP bytes
    // are produced by the receiver plugin and the engine only carries
    // them.  The engine never builds an RTCP packet itself.
    //
    // The *source* is what tells the two doors apart in the statistics:
    // this is the decode-failure door (the bitstream is undecodable),
    // not the loss door (the picture never arrived).
    plugins::VideoFeedbackReport report{};
    report.want_keyframe = true;

    core::log::Logger::instance().info(
        "engine[video]: the decoder refused a frame — requesting a key "
        "frame from the peer");

    queue_video_feedback_from_decode_failure(report);
}


// ---------------------------------------------------------------------------
// The peer's key-frame request reaches the rate controller (v1.2 plan E6)
// ---------------------------------------------------------------------------
//
// A PLI or a FIR from the peer means "I cannot decode what you are
// sending".  The engine's answer today is to send an IDR — the
// `video_sender_` plugin turns the request into a forced keyframe
// (see the `take_keyframe_requests()` drain in `tick()`).
//
// That answer is the *symptom* fix.  The *cause* is usually that the
// picture is too big for the peer to decode at the rate it is
// arriving, or that a geometry change's parameter sets did not travel
// with the frame.  The rate controller's answer to it is to step the
// resolution ladder down (video plan B7): a smaller picture is
// cheaper to send *and* cheaper to decode.
//
// This function is the bridge between the two.  It is the third of the
// controller's three inputs:
//
//   - `on_bandwidth_estimate()`  — the link's opinion (the engine's
//                                  tick, from the BWE estimator);
//   - `on_measured_bitrate()`    — the encoder's opinion (the engine's
//                                  tick, from the byte counter);
//   - `on_keyframe_requested()`   — the *peer's* opinion (here).
//
// The peer can only have an opinion if it received something, so this
// is the one input that arrives on the RTCP path rather than on the
// tick.
//
// Each stream has its own controller, and a PLI names the media source
// it is about (RFC 4585 §6.2.1: the sender SSRC of the feedback is
// the media source).  The engine's demux does not currently surface
// that SSRC for the feedback kinds it routes, so the request is
// delivered to *every* controller: a multi-stream session is rare, the
// step is downward and idempotent (the controller refuses a step that
// would cross the resolution floor), and delivering it to the wrong
// stream costs one rung while *not* delivering it costs the peer a
// picture it cannot decode.

void NimRTCEngine::notify_video_keyframe_requested() noexcept {
    if (video_bitrate_controller_) {
        video_bitrate_controller_->on_keyframe_requested();
    }
    for (auto& stream : impl_->video_state.video_streams.streams) {
        if (!stream->controller) continue;
        stream->controller->on_keyframe_requested();
    }
}


void NimRTCEngine::queue_video_feedback(
    const plugins::VideoFeedbackReport& report) noexcept {
    queue_video_feedback_impl(report, detail::FeedbackSource::kLoss);
}


void NimRTCEngine::queue_video_feedback_from_decode_failure(
    const plugins::VideoFeedbackReport& report) noexcept {
    queue_video_feedback_impl(report, detail::FeedbackSource::kDecodeFailure);
}


void NimRTCEngine::queue_video_feedback_impl(
    const plugins::VideoFeedbackReport& report,
    detail::FeedbackSource source) noexcept {
    if (report.missing_seqs.empty() && !report.want_keyframe) return;

    auto& vstate = impl_->video_state;

    // ---- The bound (v1.3 plan Q4 / video plan T2) -----------------------
    //
    // The guard is the *single* authority on what may go out: it caps
    // the NACK list, applies the global key-frame rate limit, and ages
    // the pending report out.  The engine only carries the result.
    const detail::FeedbackGuard::QueueResult qr =
        vstate.feedback_guard.queue(report, source);

    // ---- The counters ----------------------------------------------------
    //
    // `video_keyframes_q` counts the key-frame requests the receiver
    // *raised* (the demand), and `video_feedback_tx_pli` counts the
    // ones that actually went on the wire.  Before Q4 the two were the
    // same number, because every request went out; now the rate limit
    // can hold one back, so they are two different facts.
    if (report.want_keyframe) ++vstate.video_keyframes_q;
    if (qr.pli_allowed) ++vstate.video_feedback_tx_pli;

    // v1.1 V1: outbound feedback queued (NACK seqs + keyframe requests).
    //
    // Only the sequence numbers that actually made it into the report
    // are counted as queued — the dropped ones did not enter the queue.
    vstate.video_nack_seqs_queued += qr.nack_seqs_added;

    // Plan Track S / S2: the retransmission requests count against the
    // source they are about — the peer's video stream.
    impl_->inbound_state.note_nacks(
        vstate.remote_video_ssrc_, qr.nack_seqs_added);

    // Phase 4.2 / D2: record the feedback we are about to send.  A NACK
    // means the *peer* lost picture data on the **inbound** stream (the
    // one it receives from us) — so it is recorded on the inbound sink,
    // where the freeze / drop counters live: the peer's loss is a loss
    // *in the stream we sent*, which is our inbound direction.
    //
    // A key-frame request means the peer is already resynchronising
    // because a reference frame never arrived.
    if (qr.nack_seqs_added > 0) {
        vstate.video_stats.on_rtcp_feedback(
            detail::VideoFeedbackKind::kNACK);
        // Plan Track S / S4: the per-type breakdown, outbound direction.
        // This NACK describes *our* inbound stream — packets arriving at
        // the peer damaged — so it is the mirror image of the
        // `video_feedback_rx_nack` counter above.
        ++vstate.video_feedback_tx_nack;
    }
    if (qr.pli_allowed) {
        vstate.video_stats.on_rtcp_feedback(
            detail::VideoFeedbackKind::kPLI);
    }
}


void NimRTCEngine::flush_video_feedback() noexcept {
    auto& vstate = impl_->video_state;

    // Take the report out of the queue *before* sending: a send failure
    // must not make the engine retry the same report forever.
    //
    // The guard also *ages* the report out: a report that sat in the
    // queue while the link was down says nothing about the picture any
    // more, so it is dropped rather than sent (and counted).
    plugins::VideoFeedbackReport report{};
    if (!vstate.feedback_guard.take(report)) {
        // Nothing to send — either there was never a pending report, or
        // the one there was had expired.
        return;
    }

    if (!video_receiver_) return;
    if (!ice_t_ || !is_ice_connected()) return;

    // The receiver plugin owns the RTCP wire format; the engine only
    // carries the bytes.  (L4 — the engine must not include a concrete
    // module header, so it cannot build a NACK itself.)
    const std::size_t needed = video_receiver_->feedback_rtcp_size(report);
    if (needed == 0) return;

    std::vector<std::uint8_t> buf(needed);
    const std::size_t written = video_receiver_->build_feedback_rtcp(
        report,
        impl_->video_state.video_feedback_ssrc_,   // we are the feedback sender
        impl_->video_state.remote_video_ssrc_,     // the peer's video stream is the media source
        core::MutableByteSpan{buf.data(), buf.size()});
    if (written == 0 || written > buf.size()) return;

    // RTCP leaves the engine as SRTCP (RFC 3711 §3.4) once SRTP is keyed
    // — a different crypto context from SRTP, so protect_rtp would
    // produce a packet the peer's unprotect_rtcp rejects.
    core::ByteSpan out(buf.data(), written);
    std::vector<std::uint8_t> enc;
    if (impl_->security.srtp_installed && impl_->srtp) {
        auto* sess = impl_->srtp->get_session(
            config_.video_sender_tuning.ssrc, /*outgoing=*/true);
        if (!sess) return;   // SRTP installed but no keying yet — skip.
        auto r = sess->protect_rtcp(out);
        if (!r) {
            core::log::Logger::instance().warn(
                "engine[feedback]: protect_rtcp failed; feedback dropped");
            return;
        }
        enc.assign(r.value().data(), r.value().data() + r.value().size());
        out = core::ByteSpan(enc.data(), enc.size());
    }

    plugins::BufferView bv{out.data(), out.size()};
    if (ice_t_->send(bv, {}) != plugins::kOk) {
        core::log::Logger::instance().warn(
            "engine[feedback]: RTCP feedback send failed");
    }
}


// ---------------------------------------------------------------------------
// Adaptive audio bitrate (BWE-linked)
// ---------------------------------------------------------------------------
//
// The engine keeps the audio encoder's bitrate inside the band the
// bandwidth estimate allows:
//
//   budget = estimate.target_bitrate_bps * Config::audio_bwe_share
//   target = clamp(budget, floor = audio_min_bitrate_bps,
//                          ceiling = audio_bitrate_bps)
//
// The step towards the target is rate-limited so the encoder never
// oscillates: a drop is applied immediately (at most -50 % per step,
// so a congestion collapse is answered within a couple of intervals)
// while a rise is at most +10 % per step (so a flickering estimate
// cannot pump the encoder up and down).  A deviation of less than 10 %
// is ignored altogether (hysteresis).
//
// The bitrate is pushed to the codec through `ICodec::update_config()`,
// which reconfigures the running encoder in place — the codec state and
// its statistics survive the step.

int NimRTCEngine::resolve_audio_bitrate_ceiling() const noexcept {
    // A2 (v1-audio-pipeline-collaborator): the engine keeps the forwarder.
    return impl_->audio_pipeline.resolve_audio_bitrate_ceiling();
}

void NimRTCEngine::maybe_update_audio_bitrate() noexcept {
    // A2 (v1-audio-pipeline-collaborator): the engine keeps the forwarder.
    impl_->audio_pipeline.maybe_update_audio_bitrate();
}

/** Push a new bitrate into the running encoder (in-place reconfigure).
 *
 *  The codec state and its statistics survive the step — only the
 *  target rate changes.  A codec plugin that refuses the new rate is
 *  left alone (and the engine keeps the old rate), because a rejected
 *  reconfigure must not leave the engine believing it is sending at a
 *  rate it is not. */
void NimRTCEngine::apply_audio_bitrate(int target, int current,
                                        std::uint32_t bwe_bps,
                                        std::uint32_t peer_limit) noexcept {
    // A2 (v1-audio-pipeline-collaborator): the engine keeps the forwarder.
    impl_->audio_pipeline.apply_audio_bitrate(target, current, bwe_bps,
                                              peer_limit);
}

NimRTCEngine::Stats NimRTCEngine::stats() const noexcept {

    Stats out;
    out.srtp_drops = impl_->security.srtp_stats_drop;
    // v1.1 V1: cumulative video counters (additive; zero when unused).
    out.video_frames_sent       = impl_->video_state.video_frames_sent;
    out.video_packets_sent      = impl_->video_state.video_packets_sent;
    out.video_bytes_sent        = impl_->video_state.video_bytes_sent;
    out.video_frames_received   = impl_->video_state.video_frames_received;
    out.video_nack_seqs_queued  = impl_->video_state.video_nack_seqs_queued;
    out.video_keyframes_q       = impl_->video_state.video_keyframes_q;
    out.video_feedback_applied  = impl_->video_state.video_feedback_applied;
    out.video_keyframes_applied = impl_->video_state.video_keyframes_applied;

    // The RFC 4588 retransmission counters (v1.3 plan Q3).  They are
    // separate from the media counters because a retransmission is *not*
    // new media: it is a re-send of a packet that was already counted,
    // and a session whose media bitrate looked inflated by its own
    // retransmissions would misreport its own load.
    out.video_rtx_packets_sent     = impl_->video_state.rtx_packets_sent;
    out.video_rtx_packets_received = impl_->video_state.rtx_packets_received;

    // Plan Track S / S4: the same feedback, broken down by type, so a
    // host can tell *what the peer is asking for* rather than only that
    // something arrived.  `video_feedback_applied` stays as the total.
    out.video_feedback_rx_pli  = impl_->video_state.video_feedback_rx_pli;
    out.video_feedback_rx_fir  = impl_->video_state.video_feedback_rx_fir;
    out.video_feedback_rx_nack = impl_->video_state.video_feedback_rx_nack;
    out.video_feedback_rx_remb = impl_->video_state.video_feedback_rx_remb;
    out.video_feedback_rx_transport_cc =
        impl_->video_state.video_feedback_rx_transport_cc;
    out.video_feedback_tx_pli  = impl_->video_state.video_feedback_tx_pli;
    out.video_feedback_tx_nack = impl_->video_state.video_feedback_tx_nack;

    // v1.3 plan Q4 / video plan T2: the receive-side feedback bound.
    // The guard is the single authority on these numbers, so they are
    // read from it rather than counted a second time here.
    {
        const auto& c = impl_->video_state.feedback_guard.counters();
        out.video_feedback_pli_requests            = c.pli_requests;
        out.video_feedback_pli_allowed             = c.pli_allowed;
        out.video_feedback_pli_suppressed          = c.pli_suppressed;
        out.video_feedback_pli_from_loss           = c.pli_from_loss;
        out.video_feedback_pli_from_decode_failure = c.pli_from_decode_failure;
        out.video_feedback_nack_seqs_dropped       = c.nack_seqs_dropped;
        out.video_feedback_reports_expired        = c.reports_expired;
    }

    // Remote-desktop plan H4: the per-stream statistics list.  The flat
    // `video_*` fields above describe the **default** stream; the list
    // carries one entry per *active* stream (the default one included),
    // each with its own bitrate, ladder level, keyframe rate and backend
    // id.
    append_video_stream_stats(out.video_streams);
    // Plan Track S / S2: the per-source inbound entries — the
    // receive-side counterpart of the list above.
    append_inbound_rtp_stats(out.inbound_rtp_streams);
    // Phase 3 / C3: the zero-copy path counters.
    out.video_zero_copy_frames    = impl_->video_state.video_zero_copy_frames;
    out.video_zero_copy_fallbacks = impl_->video_state.video_zero_copy_fallbacks;
    // Remote-desktop plan E1: the receive-side delivery-path counters.
    out.video_rx_gpu_frames       = impl_->video_state.video_rx_gpu_frames;
    out.video_rx_cpu_frames       = impl_->video_state.video_rx_cpu_frames;

    // ---- Video quality statistics (Phase 4.2 / D2) ----------------------
    //
    // The numbers come from the `nimrtc::video_stats` sinks -- the module
    // that owns the freeze detection, the QP accumulation, the bitrate
    // window and the drop attribution.  The engine does not re-derive
    // them: the module is the single authority, exactly as the SDP
    // attributes module became the single authority for `a=fmtp:`.
    //
    // The two directions are kept apart (Chrome's `inbound-rtp` /
    // `outbound-rtp` split): the freeze count and the drop attribution
    // describe what the *peer* sent us, the QP describes what *we* sent.
    if (impl_->video_state.video_stats.active()) {
        const auto rx = impl_->video_state.video_stats.snapshot_rx();
        out.video_freeze_count    = rx.freeze_count;
        out.video_freeze_total_ms = rx.freeze_total_ms;
        out.video_last_freeze_ms  = rx.last_freeze_ms;
        out.video_keyframe_interval_avg_ms = rx.keyframe_interval_avg_ms;
        out.video_frames_dropped_jb = rx.frames_dropped_jb;
        out.video_frames_dropped_decoder = rx.frames_dropped_decoder;
        out.video_frames_dropped_dependency = rx.frames_dropped_dependency;
        out.video_current_bitrate_bps = rx.current_bitrate_bps;
        out.video_avg_bitrate_bps    = rx.avg_bitrate_bps;
        out.video_bytes_received   = rx.bytes_received;
        out.video_frames_decoded   = rx.frames_decoded;
        out.video_frames_rendered  = rx.frames_rendered;

        const auto tx = impl_->video_state.video_stats.snapshot_tx();
        out.video_qp_sum           = tx.qp_sum;
        out.video_qp_count         = tx.qp_count;
        out.video_tx_frames_encoded = tx.frames_received;
        out.video_tx_bytes_encoded  = tx.bytes_received;
        // The dependency losses the *peer* reported about our stream
        // (a PLI / FIR it sent us): our transmit side lost a reference
        // frame, so the peer could not decode what followed.
        out.video_tx_frames_dropped_dependency = tx.frames_dropped_dependency;
    }

    // Remote-desktop plan A11: the capture counters.  They are zero
    // when no capture device is configured, so a host that never
    // configured one sees no change in its telemetry.
    out.video_capture_frames         = impl_->video_state.video_capture_frames;
    out.video_capture_frames_pumped  = impl_->video_state.video_capture_frames_pumped;
    out.video_capture_dropped        = impl_->video_state.video_capture_dropped;
    out.video_capture_device_errors  = impl_->video_state.video_capture_device_errors;
    out.video_capture_restarts       = impl_->video_state.video_capture_restarts;
    out.video_capture_format_changes = impl_->video_state.video_capture_format_changes;
    out.video_capture_bytes_copied   = impl_->video_state.video_capture_bytes_copied;
    // v1-device-policy D4: device-list changes, cumulative.
    out.video_capture_device_changes = impl_->video_state.video_capture_device_changes;

    // ---- Codec telemetry (remote-desktop plan B15) ------------------------
    //
    // The codec owns the detailed bookkeeping; the engine republishes
    // the snapshot rather than keeping a second copy that could drift.
    //
    // The *engine-side* numbers (how many frames went through the
    // zero-copy path, how many were staged through the CPU) are the
    // engine's own, because only the engine knows which path a frame
    // took.
    if (video_encoder_) {
        const plugins::VideoCodecStats cs = video_encoder_->stats();
        out.video_codec_backend_id     = cs.backend_id;
        out.video_codec_hardware       = cs.hardware;
        out.video_codec_bitrate_bps    = cs.configured_bitrate_bps;
        out.video_codec_actual_bps     = cs.actual_bitrate_bps;
        out.video_codec_encode_latency_us = cs.avg_encode_latency_us;
        out.video_codec_frames_encoded = cs.frames_encoded;
        out.video_codec_bytes_encoded  = cs.bytes_encoded;
        out.video_codec_encode_errors  = cs.encode_errors + impl_->video_state.video_codec_errors;
    } else {
        out.video_codec_encode_errors  = impl_->video_state.video_codec_errors;
    }
    // The zero-copy flag says what the *last* frame did; the counters
    // say how many of each kind there were.
    out.video_codec_zero_copy        = impl_->video_state.video_zero_copy_frames > 0 &&
                                        (impl_->video_state.video_zero_copy_frames >=
                                         impl_->video_state.video_staged_frames);
    out.video_codec_zero_copy_frames = impl_->video_state.video_zero_copy_frames;
    out.video_codec_staged_frames    = impl_->video_state.video_staged_frames;

    // v1.2.0 M1: the feedback loop's own counters.  `bwe_feedback_samples`
    // staying at zero means the loop is not closed — the estimator is
    // never fed, so the bandwidth target never moves.
    out.net_feedback_blocks   = impl_->feedback.net_feedback_blocks;
    out.bwe_feedback_samples  = impl_->feedback.bwe_feedback_samples;
    // v1.2.0 (session plan X1): the XR routing counter.
    out.xr_report_blocks      = impl_->feedback.xr_report_blocks;
    if (bwe_) {
        out.bandwidth_estimate_bps = bwe_->estimate().target_bitrate_bps;
    }
    // WP-5: the audio send counters.  `audio_encode_errors` is the one
    // that matters to a host: it counts the PCM that was accepted and
    // then could not be encoded, which used to disappear silently.
    out.audio_frames_sent     = impl_->audio_state.audio_frames_sent;
    out.audio_bytes_sent      = impl_->audio_state.audio_bytes_sent;
    out.audio_encode_errors   = impl_->audio_state.audio_encode_errors;
    out.audio_samples_in      = impl_->audio_state.audio_samples_in;
    out.audio_samples_pending = impl_->audio_state.audio_accum_frames;

    // ---- Audio receive counters (v1.2.0, audio pipeline WP-8) ---------
    //
    // The split follows the ownership: the *engine* counts what it
    // handed to the host (frames, samples, concealed frames, FEC
    // recoveries), and the *receive pipeline* counts what happened on
    // the wire (packets lost, decode errors, jitter, playout delay).
    // The pipeline owns the detailed bookkeeping — it is the only
    // party that knows which slots were concealed and how deep the
    // jitter buffer was — so the numbers come from there and are not
    // re-derived here (spec B-13).
    out.audio_packets_sent         = impl_->audio_state.audio_packet_count;
    out.audio_frames_received      = impl_->audio_state.audio_frames_received;
    out.audio_samples_received     = impl_->audio_state.audio_samples_received;
    out.audio_concealed_frames     = impl_->audio_state.audio_frames_concealed;
    out.audio_fec_recovered_frames = impl_->audio_state.audio_frames_fec_recovered;

    if (audio_receiver_) {
        const auto rx = audio_receiver_->stats();
        out.audio_packets_lost     = rx.packets_lost;
        out.audio_decode_errors    = rx.decode_errors;
        // The jitter buffer's own drop counter (v1.3 plan Q2 / video plan
        // R4) — republished unchanged, so there is no second copy of the
        // bookkeeping that could drift from what the buffer really did.
        out.audio_packets_dropped  = rx.packets_dropped;
        out.audio_jitter_ms        = rx.jitter_ms;
        out.audio_playout_delay_ms = rx.current_delay_ms;
    }

    // ---- DTMF counters (v1.2.0, session capability plan D1–D4) ---------
    //
    // The telephone-event plane has counters of its own because a
    // telephone-event payload never reaches the audio pipeline: the
    // audio counters above say nothing about it.  `dtmf_payload_type`
    // is the negotiated payload type (RFC 4733 §2.3.2); zero means the
    // peer never negotiated one — the state in which a received
    // telephone-event payload counts as an unknown audio payload type
    // (decision D4).
    out.dtmf_packets_sent      = impl_->audio_state.dtmf_packets_sent;
    out.dtmf_packets_received  = impl_->audio_state.dtmf_packets_received;
    out.dtmf_packets_malformed = impl_->audio_state.dtmf_packets_malformed;
    out.dtmf_events_delivered  = impl_->audio_state.dtmf_events_delivered;
    out.dtmf_payload_type      = negotiated_dtmf_pt_;

    // The bitrate the outbound audio encoder currently runs at — the
    // value the BWE-linked adaptation last applied (it starts at the
    // configured ceiling).
    out.audio_encoder_bitrate_bps =
        static_cast<std::uint32_t>(audio_bitrate_current_bps_ > 0
                                       ? audio_bitrate_current_bps_
                                       : 0);

    // The transport gate's outage count (Q5 finding).  See the field's
    // declaration for why this counts outages and not packets.
    out.ice_send_blocked_events =
        impl_->session_state.ice_send_blocked_events.load(
            std::memory_order_acquire);

    // ---- The per-stream audio entries (plan Track S / S4) -------------
    //
    // The audio plane's counterpart of the per-stream video list.  The
    // flat `audio_*` fields above describe the same (single) stream, so
    // the existing call sites keep working — the list is additive.
    append_audio_stream_stats(out.audio_streams);

    // ---- Capture statistics (remote-desktop plan A11) --------------------
    //
    // The capture device's own counters, reported verbatim.  The device
    // is the only party that knows how many frames it produced and how
    // many its bounded queue had to drop, so the engine does not
    // re-derive them — it asks.
    if (video_capture_) {
        const plugins::CaptureStats cs = video_capture_->stats();
        out.video_capture_device_frames_captured  = cs.frames_captured;
        out.video_capture_device_frames_dropped   = cs.frames_dropped;
        out.video_capture_device_error_count      = cs.device_errors;
        out.video_capture_device_restarts         = cs.device_restarts;
        out.video_capture_device_format_changes   = cs.format_changes;
        out.video_capture_device_bytes_copied     = cs.bytes_copied;
        out.video_capture_device_frames_zero_copy = cs.frames_zero_copy;
        out.video_capture_device_frames_cpu_staged = cs.frames_cpu_staged;
    }

    // ---- The capture → engine pump (remote-desktop plan A10) ------------
    out.video_capture_pumped_frames   = impl_->video_state.video_capture_pumped_frames;
    out.video_capture_pump_errors     = impl_->video_state.video_capture_pump_errors;
    out.video_capture_pumped_metadata = impl_->video_state.video_capture_pumped_metadata;

    // ---- The audio device layer (remote-desktop plan D1) ----------------
    //
    // The device ids are the *actually negotiated* ones (read back from
    // the plugin's `config()` at open() time), not the ids the host
    // requested — a device may fall back to a different device or
    // format.  Empty strings mean no device (the host feeds / plays PCM
    // itself, or the "auto" device could not be opened and degraded).
    out.audio_source_device_id  = impl_->audio_state.audio_source_device_id;
    out.audio_source_backend    = impl_->audio_state.audio_source_backend;
    out.audio_sink_device_id    = impl_->audio_state.audio_sink_device_id;
    out.audio_sink_backend      = impl_->audio_state.audio_sink_backend;
    out.audio_device_pumped_frames = impl_->audio_state.audio_device_pumped_frames;
    out.audio_device_pump_errors   = impl_->audio_state.audio_device_pump_errors;

    // ---- The zero-copy seam (remote-desktop plan B10) ------------------
    //
    // `video_capture_gpu_wired` says whether the engine attached the
    // capture device's GPU callback at all; the two counters say what
    // happened afterwards.  Together they are the observable proof of
    // the seam: `gpu_frames` moving while `bytes_copied` stays at zero.
    out.video_capture_gpu_wired  = impl_->video_state.capture_gpu_wired;
    out.video_capture_gpu_frames = impl_->video_state.video_capture_gpu_frames;
    out.video_capture_gpu_errors = impl_->video_state.video_capture_gpu_errors;

    // ---- Format normalisation (remote-desktop plan C3) ------------------
    //
    // The conversion count is the number a host reads to decide whether
    // the pipeline is doing colour work it does not need to.  On the
    // zero-copy path it stays at zero.
    out.video_format_conversions = impl_->video_state.video_format_conversions;
    out.video_format_copies      = impl_->video_state.video_format_copies;
    out.video_format_zero_copy   = impl_->video_state.video_format_zero_copy;
    out.video_format_canonical   =
        std::string{plugins::pixel_format_name(
            impl_->video_state.video_format_canonical)};
    out.video_format_source =
        std::string{plugins::pixel_format_name(
            impl_->video_state.video_format_source)};

    // ---- The audio devices (v1.4 D1, ADR-040) --------------------------
    //
    // The device's own counters are republished the way the video
    // capture device's are: the device owns the detailed bookkeeping
    // and the engine republishes the numbers a host watching a live
    // session needs.
    out.audio_capture_frames        = impl_->audio_state.audio_capture_frames;
    out.audio_capture_frames_sent   = impl_->audio_state.audio_capture_frames_sent;
    out.audio_capture_dropped       = impl_->audio_state.audio_capture_dropped;
    out.audio_capture_device_errors = impl_->audio_state.audio_capture_device_errors;
    out.audio_capture_restarts      = impl_->audio_state.audio_capture_restarts;
    out.audio_playback_frames_written =
        impl_->audio_state.audio_playback_frames_written;
    out.audio_playback_frames_dropped =
        impl_->audio_state.audio_playback_frames_dropped;
    out.audio_playback_samples_played =
        impl_->audio_state.audio_playback_samples_played;
    // The two *identity* fields are what say "which devices" — the
    // counters only say "how much".
    out.audio_source_device_id = impl_->audio_state.audio_source_device_id;
    out.audio_sink_device_id   = impl_->audio_state.audio_sink_device_id;
    if (impl_->audio_state.audio_source) {
        const plugins::AudioDeviceStats ds =
            impl_->audio_state.audio_source->stats();
        if (ds.frames_dropped > impl_->audio_state.audio_capture_dropped) {
            out.audio_capture_dropped = ds.frames_dropped;
        }
    }
    if (impl_->audio_state.audio_sink) {
        const plugins::AudioDeviceStats ds =
            impl_->audio_state.audio_sink->stats();
        out.audio_playback_frames_dropped = ds.frames_dropped;
        out.audio_playback_samples_played =
            impl_->audio_state.audio_sink->played_samples();
    }

    // ---- Codec telemetry (remote-desktop plan B15) ------------------------
    //
    // The codec knows which backend it is, whether that backend is
    // hardware, and how long its encodes take.  The engine reports the
    // answers rather than guessing them from the plugin id.
    if (video_encoder_ || video_decoder_) {
        out.video_codec_backend =
            std::string{video_encoder_ ? video_encoder_->backend_id()
                                   : video_decoder_->backend_id()};
        out.video_codec_hardware_accelerated =
            video_encoder_ ? video_encoder_->is_hardware_accelerated()
                          : video_decoder_->is_hardware_accelerated();
        out.video_codec_backend_preference =
            std::string{plugins::video_codec_backend_preference_name(
                impl_->video_state.video_codec_backend_preference)};

        const plugins::VideoCodecStats cs =
            video_encoder_ ? video_encoder_->stats() : video_decoder_->stats();
        out.video_codec_frames_zero_copy = cs.frames_encoded_zero_copy;
        out.video_codec_frames_staged   = cs.frames_encoded_staged;
        out.video_codec_keyframes       = cs.keyframes_encoded;
        out.video_codec_bytes_copied    = cs.bytes_copied;
        out.video_codec_encode_latency_max_us = cs.encode_latency_us_max;
        if (cs.frames_encoded > 0 && cs.encode_latency_us_total > 0) {
            out.video_codec_encode_latency_avg_us =
                cs.encode_latency_us_total / cs.frames_encoded;
        }
    }

    // ---- Sink statistics (remote-desktop plan A11 / E8) ------------------
    //
    // The sink's counters are the renderer's own: how many frames it
    // drew, how many it had to drop under back-pressure, and the rate
    // the presentation clock actually achieved.
    if (video_sink_) {
        const plugins::VideoSinkStats ss = video_sink_->stats();
        out.video_sink_frames_rendered        = ss.frames_rendered;
        out.video_sink_frames_dropped         = ss.frames_dropped;
        out.video_sink_frames_dropped_present = ss.frames_dropped_present;
        out.video_sink_frames_presented        = ss.frames_presented;
        out.video_sink_render_errors          = ss.render_errors;
        out.video_sink_present_fps             = ss.present_fps;
    }

    // ---- The negotiated sink backend (v1-video-render-engine D2) ------
    //
    // The backend id and the degradation reason are engine-owned (they
    // are strings, not counters), so they are read from the private
    // members set at open() time rather than from the sink plugin.
    out.video_sink_backend       = video_sink_backend_;
    out.video_sink_backend_reason = video_sink_backend_reason_;

    // ---- The key-frame storm limiter (remote-desktop plan B14) -----------
    //
    // The sender owns the limiter, so the engine asks it for the
    // counters rather than keeping its own copy.  The counters are what
    // make the limiter observable: a host sees the requests the peer
    // made, how many were granted, how many were held back, and how
    // many bypassed the limiter because they carried the parameter sets.
    if (video_sender_) {
        const plugins::VideoSenderStats ss = video_sender_->stats();
        out.video_keyframes_limiter_requests = ss.keyframe_requests;
        out.video_keyframes_granted          = ss.keyframes_granted;
        out.video_keyframes_deferred         = ss.keyframes_deferred;
        out.video_keyframes_rejected         = ss.keyframes_rejected;
        out.video_keyframes_forced           = ss.keyframes_forced;

        // ---- The incremental (dirty-rect) encode (plan B9) --------------
        const plugins::VideoIncrementalStats is = video_sender_->incremental_stats();
        out.video_incremental_frames_seen = is.frames_seen;
        out.video_incremental_unchanged   = is.frames_unchanged;
        out.video_incremental_encoded     = is.frames_incremental;
        out.video_incremental_full        = is.frames_full;
        out.video_incremental_fallbacks   = is.fallback_keyframes;
        out.video_incremental_skipped     = is.skipped_not_screen;
    }
    out.video_region_refreshes_sent =
        impl_->video_state.video_region_refreshes_sent;

    // The outbound video bitrate: the encoded bytes over the last
    // second, as measured by the video-quality sink's bitrate window.
    if (impl_->video_state.video_stats.active()) {
        out.video_tx_bitrate_bps =
            impl_->video_state.video_stats.snapshot_tx().current_bitrate_bps;
    }

    // ---- The per-stage CPU-time instrumentation (plan J1) ---------------
    //
    // The engine's own measurement of each pipeline stage, reported
    // verbatim.  This is the number §B.6's budget is written against —
    // without it the budget is a sentence in a document rather than
    // something the code checks.
    {
        const auto& t = impl_->video_state.stage_timings;

        const auto fill = [&t](Stage stage, Stats::StageTiming& dst) {
            dst.samples = t.samples(stage);
            dst.mean_us = t.mean_us(stage);
            dst.p95_us  = t.percentile_us(stage, 95);
            dst.max_us  = t.max_us(stage);
            dst.total_us = t.total_us(stage);
            // The exact (nanosecond) view, so a sub-microsecond stage is
            // not reported as "free".
            dst.mean_ns  = t.mean_ns(stage);
            dst.max_ns   = t.max_ns(stage);
            dst.total_ns = t.total_ns(stage);
        };

        fill(Stage::kCapture,   out.video_stage_capture);
        fill(Stage::kConvert,   out.video_stage_convert);
        fill(Stage::kEncode,    out.video_stage_encode);
        fill(Stage::kPacketize, out.video_stage_packetize);
        fill(Stage::kDecode,    out.video_stage_decode);
        fill(Stage::kRender,    out.video_stage_render);

        // The budget is written against the *outbound* chain
        // (capture → encode → packetize), so that is what the total
        // sums: the convert stage is in the middle because the plan's
        // chain has it there, and on the zero-copy path it is zero —
        // which is the point.
        out.video_stage_total_us =
            out.video_stage_capture.mean_us + out.video_stage_convert.mean_us +
            out.video_stage_encode.mean_us + out.video_stage_packetize.mean_us;
        out.video_stage_total_p95_us =
            out.video_stage_capture.p95_us + out.video_stage_convert.p95_us +
            out.video_stage_encode.p95_us + out.video_stage_packetize.p95_us;

        // ---- The remote-desktop breakdown (plan S7) ----------------------
        //
        // Derived from the same table, in the units a human reasons
        // about (milliseconds, frames per second).  Nothing here is a
        // second measurement: every number is `value / 1e6` (the mean
        // and the percentile read in the **same** nanosecond unit, so a
        // p95 can never read below the mean through a rounding
        // artefact), a sample count, or a rate over the stage's own
        // wall-clock span.
        auto& rd = out.remote_desktop;
        const auto ms_from_ns = [](double ns) { return ns / 1'000'000.0; };

        rd.capture.ms    = ms_from_ns(static_cast<double>(t.mean_ns(Stage::kCapture)));
        rd.capture.fps   = impl_->video_state.capture_fps();
        rd.capture.frames = impl_->video_state.capture_frames_produced();

        rd.encode.ms     = ms_from_ns(static_cast<double>(t.mean_ns(Stage::kEncode)));
        rd.encode.p95_ms = ms_from_ns(static_cast<double>(t.percentile_ns(Stage::kEncode, 95)));
        rd.encode.fps    = t.rate_hz(Stage::kEncode);
        rd.encode.frames = t.samples(Stage::kEncode);

        rd.decode.ms     = ms_from_ns(static_cast<double>(t.mean_ns(Stage::kDecode)));
        rd.decode.p95_ms = ms_from_ns(static_cast<double>(t.percentile_ns(Stage::kDecode, 95)));
        rd.decode.fps    = t.rate_hz(Stage::kDecode);
        rd.decode.frames = t.samples(Stage::kDecode);

        // The drops: frames the device produced that the encoder never
        // saw.  Only meaningful once both stages have run; a session
        // that has captured but not yet encoded has "dropped" nothing
        // yet, so the difference is clamped at 0 rather than wrapping.
        rd.frames_dropped_before_encode =
            rd.capture.frames > rd.encode.frames
                ? rd.capture.frames - rd.encode.frames
                : 0;
        rd.frames_decoded_without_local_encode =
            rd.decode.frames > rd.encode.frames
                ? rd.decode.frames - rd.encode.frames
                : 0;
    }

    // ---- The render clock (remote-desktop plan E5) -----------------------
    //
    // The counters the render clock keeps: how many frames it presented,
    // dropped for sync and held back, and how much hold time it
    // promised.  They come from the controller — the engine does not
    // re-derive them.
    out.video_sync = video_sync_stats();

    // ---- The QoE metrics (remote-desktop plan J3 / J6) -------------------
    //
    // The snapshot comes from the collector the engine resolved through
    // the `plugins::IQoeCollector` seam.  When no collector is configured
    // the snapshot carries the frame counters (which the engine keeps
    // anyway) and zeroes for the metrics — the honest answer to "what was
    // the latency percentile?" when it was not measured.
    if (impl_ != nullptr) {
        out.qoe = impl_->qoe.snapshot();
    }

    // ---- The transport plane (plan Track S / S5) -------------------------
    //
    // The ICE / DTLS / SRTP path the session runs over.  The projection
    // reads each plane from its owner -- the ICE transport through the
    // plugin seam, the DTLS session through the weak handle, the SRTP
    // context through its own counters, and the round-trip time from the
    // feedback collector -- so every number here is the number its owner
    // reports, not a second measurement of it.
    append_transport_stats(out.transport);

    // ---- The reconnection policy (v1.4 N3, ADR-031) --------------------
    //
    // Three fields on the **flat** `Stats`: `ice_recovery_state` /
    // `ice_recovery_restarts` / `ice_recovery_terminal_reason`.  They
    // are policy facts rather than transport-plane measurements, so they
    // do not ride along on `out.transport` (ADR-031 §3.2).
    append_ice_recovery_stats(out);

    // ---- The data-channel plane (plan Track S / S6) ---------------------
    //
    // One entry per channel the host opened.  The **inbound** half is
    // the engine's own account (the proxy counts the messages as they
    // arrive); the **outbound** half is the backend's account, asked
    // for through the additive `plugins::IDataChannel::stats()` seam.
    //
    // The list is empty when the host never opened a channel, so a
    // host that does not use the data plane sees no change.
    if (impl_ != nullptr) {
        std::lock_guard<std::mutex> lock(impl_->data_channels.mutex);
        out.data_channels.reserve(impl_->data_channels.channels.size());
        for (const auto& entry : impl_->data_channels.channels) {
            if (!entry.shared) continue;
            DataChannelStats cs;
            cs.channel_id  = entry.shared->channel_id;
            cs.label       = entry.shared->label;
            cs.reliability =
                detail::datachannel_reliability_name(entry.shared->reliability);
            cs.messages_received =
                entry.shared->messages_received.load(std::memory_order_relaxed);
            cs.bytes_received =
                entry.shared->bytes_received.load(std::memory_order_relaxed);
            cs.state = entry.shared->get_state();
            if (entry.backend) {
                const plugins::DataChannelStats bs = entry.backend->stats();
                cs.messages_sent         = bs.messages_sent;
                cs.bytes_sent           = bs.bytes_sent;
                cs.messages_dropped     = bs.messages_dropped;
                cs.messages_retransmitted = bs.messages_retransmitted;
                cs.messages_pending     = bs.messages_pending;
            }
            out.data_channels.push_back(std::move(cs));
        }
    }

    // ---- The reading's identity (plan Track S / S1) ---------------------
    //
    // The two fields say *when* the counters above were measured.  The
    // timestamp is on the engine's monotonic clock — the same origin
    // `tick()`'s `now_us` uses — so it is directly comparable with the
    // engine's other timing surfaces and it never jumps the way a wall
    // clock does.
    //
    // The sequence number increases by one per reading.  It orders two
    // readings even when their timestamps are identical, which is what
    // makes "the interval between these two readings" a well-defined
    // thing.
    //
    // The registry is published here, at the *end* of the projection,
    // so the snapshot the registry holds is exactly this struct's
    // values — there is no second copy of the bookkeeping that could
    // drift.  The publication is what advances the sequence number,
    // so `stats_snapshot()` (which publishes its own copy of the flat
    // struct) continues the same sequence.
    if (impl_ != nullptr) {
        const std::int64_t now_us = detail::steady_now_us();
        out.snapshot_time_us = now_us;
        out.snapshot_seq     = impl_->stats_state.publish(out, now_us);
    }

    return out;
}

core::StatSnapshot NimRTCEngine::stats_snapshot() const noexcept {
    if (impl_ == nullptr) return core::StatSnapshot{};

    // The flat struct is the authority; the registry is its
    // projection.  `stats()` publishes the flat struct into the
    // registry and advances the sequence number, so the reading taken
    // here carries *that* number — the flat struct and the snapshot
    // describe one instant, not two.
    //
    // The publication is not repeated: taking a reading does not
    // advance the sequence a second time.
    const Stats flat = stats();
    return impl_->stats_state.snapshot_at(flat.snapshot_seq,
                                          flat.snapshot_time_us);
}

core::StatsDelta NimRTCEngine::stats_delta_since(
    const core::StatSnapshot& previous) const noexcept {
    if (impl_ == nullptr) return core::StatsDelta{};

    // The `stats()` call publishes the flat struct into the registry,
    // so the registry now holds the *end* of the interval; the diff
    // reads the end from there and the start from `previous`.
    (void)stats();
    core::StatLookup from = [&previous](std::string_view group,
                                        std::string_view name,
                                        std::int64_t& out) {
        return previous.value_of(group, name, out);
    };
    return impl_->stats_state.diff_since(previous, from);
}

// ---------------------------------------------------------------------------
// The default stream's RTP send path
// ---------------------------------------------------------------------------
//
// The default stream is the legacy single-stream path, so its packet
// callback carries the pre-H1 behaviour verbatim.  It lives in its own
// method (rather than inline in init_video_plugins()) because a codec
// swap rebuilds the sender, and the rebuilt sender needs the very same
// callback -- see set_video_codec(stream_id, name).
void NimRTCEngine::wire_default_sender() noexcept {
    impl_->video_pipeline.wire_default_sender();
}

// ---------------------------------------------------------------------------
// The shared outbound video packet path
// ---------------------------------------------------------------------------
//
// The default stream's packet callback and the RFC 4588 retransmission
// callback both end up here: build the RTP header, protect it with
// SRTP, hand it to the scheduler.
//
// They *must* end up in the same place.  A retransmission that differs
// from the original in any way the peer does not expect — a different
// extension, a different sequence space, a different SSRC handling —
// is a retransmission the peer drops, and the loss the retransmission
// was meant to repair stays unrepaired.
void NimRTCEngine::send_video_rtp_packet(plugins::BufferView payload,
                                          std::uint32_t rtp_ts,
                                          std::uint16_t seq,
                                          bool marker,
                                          std::uint8_t payload_type,
                                          std::uint32_t ssrc,
                                          plugins::Priority prio,
                                          bool count_bytes) noexcept {
    if (impl_ == nullptr) return;

    // ---- The DTLS gate --------------------------------------------------
    //
    // The audio path has always refused to send media before the DTLS
    // handshake completed (`send_audio()` — see the `d_check` gate
    // there).  The video path did not, and that was a real leak: ICE
    // completes *before* DTLS, so in the window between the two the
    // capture pump kept encoding frames and handed them to this
    // function, which shipped them as **plaintext RTP** (no SRTP key
    // was installed yet).
    //
    // The peer, also pre-DTLS and therefore unkeyed, parsed those
    // plaintext packets as ordinary RTP, pushed them into the jitter
    // buffer and asked the decoder to decode frames whose SPS/PPS/IDR
    // had not arrived yet.  Two things followed from that:
    //
    //   1. the peer's sequence-number space was polluted with frames
    //      it would never be able to render, and
    //   2. every one of those decode attempts returned `kErrNotReady`
    //      — which this engine used to mis-count as a *decoder error*,
    //      i.e. as a dropped frame.
    //
    // That is exactly the "2 frames dropped" the remote-desktop run
    // reported: the two drops were not a network loss, they were the
    // first two plaintext frames of the session being counted as
    // decoder failures.
    //
    // The gate mirrors the audio path's, and it is deliberately
    // permissive about a *missing* DTLS session: a stack that has no
    // DTLS at all (the raw-udp-arq profile, the shell) sends plaintext
    // media on purpose, and the gate must not silence it.  Only a
    // DTLS session that exists and has *not* reached `Connected` blocks
    // the send.
    auto d_gate = impl_->dtls.lock();
    if (d_gate && !d_gate->is_connected()) {
        return;
    }

    // Q5: the transport gate.
    //
    // Same reason as the audio path: the DTLS session stays `Connected`
    // after the ICE consent expires, so without this the video keeps
    // being encoded and SRTP-protected for a transport that refuses
    // every packet.  The gate is only set for a transport that *was*
    // connected and then stopped, so a stream that starts before the
    // first connectivity check is unaffected.
    //
    // The gate is refreshed here as well as in `tick()`: this callback
    // runs on the encoder's thread, and a gate only the engine thread
    // could update would leave a window in which the video path sees a
    // stale "connected".
    update_ice_send_gate();
    if (impl_->session_state.ice_send_blocked.load(
            std::memory_order_acquire)) {
        return;
    }

    detail::RtpPacketSpec spec;
    spec.ssrc         = ssrc;
    spec.seq          = seq;
    spec.timestamp    = rtp_ts;
    spec.payload_type = payload_type;
    spec.marker       = marker;

    // ---- Cross-end timeline: stamp abs-send-time (ADR-017) ------------
    // Same contract as the audio path: only when the seam is on *and*
    // the extension id was negotiated (the id is set by create_offer() /
    // set_remote_description()).  The monotonic reading is taken once and
    // serves both the abs-send-time encoder and the Sender Report's
    // instant-vs-timestamp pairing.
    if (config_.timeline_enabled) {
        const std::int64_t steady_us =
            std::chrono::duration_cast<std::chrono::microseconds>(
                core::SteadyClock::now().time_since_epoch()).count();
        impl_->video_state.video_last_send_unix_us =
            impl_->timeline.boot_epoch_offset_us + steady_us;
        if (impl_->timeline.local_abs_send_time_id != 0) {
            spec.abs_send_time_ext_id = impl_->timeline.local_abs_send_time_id;
            spec.abs_send_time_24mhz = detail::RtpPacketizer::encode_abs_send_time_24(
                std::chrono::microseconds{steady_us},
                impl_->timeline.boot_epoch_offset_us);
        }
    }

    spec.payload = core::ByteSpan(payload.data(), payload.size());

    // ---- Serialise into the reusable scratch (Phase 3 / C4) ----------
    //
    // Same reasoning as the audio path: `pb.build()` would allocate a
    // fresh buffer per video packet.  The scratch is read immediately
    // below — the bytes are copied into the scheduler's pooled outbound
    // buffer — so it never escapes this call.
    const std::size_t built_size = detail::RtpPacketizer::compute_size(spec);
    if (impl_->scratch.video_rtp_scratch.size() < built_size) {
        impl_->scratch.video_rtp_scratch.resize(built_size);
    }
    const std::size_t built_written =
        detail::RtpPacketizer::build_into(spec,
            impl_->scratch.video_rtp_scratch.data(),
            impl_->scratch.video_rtp_scratch.size());
    if (built_written == 0) {
        if (on_error_) {
            on_error_(core::kVideoEncodeFailed,
                      "video send: the RTP packet could not be built");
        }
        return;
    }

    // ---- Assemble full RTP packet --------------------------------------
    // The buffer comes from the scheduler's packet pool (P1 hardening,
    // 2026-11-09): it is handed back to the pool once the packet has
    // been drained and dispatched, so the steady-state send path
    // performs no heap allocation.
    //
    // Phase 3: when there is NO scheduler (the "transport" profile,
    // where the engine writes straight to ICE) the packet used to be
    // built in a fresh local vector — one heap allocation per packet,
    // forever.  The transport `send()` is a synchronous write (the bytes
    // do not escape the call), so the engine's own scratch buffer can
    // hold it.
    std::vector<std::uint8_t>& rtp_pkt = scheduler_
        ? impl_->scratch.video_pkt_pooled
        : impl_->scratch.video_pkt_scratch;
    if (scheduler_) {
        rtp_pkt = scheduler_->acquire_packet_buffer(
            built_written + kSrtpAuthTagBytes);
    }
    rtp_pkt.assign(impl_->scratch.video_rtp_scratch.begin(),
                   impl_->scratch.video_rtp_scratch.begin() +
                       static_cast<std::ptrdiff_t>(built_written));

    // ---- FEC: observe the plaintext media (v1.4 R2) ---------------------
    //
    // This is where the FEC sender's group is formed, and it has to be
    // *here* — before the SRTP protect below — because FEC protects the
    // **plaintext** media.  A repair packet carries the XOR of the
    // members' bytes; the peer reconstructs a lost member by XORing the
    // repair with the members it received.  If the group were built
    // from ciphertext, the peer would XOR ciphertext and get garbage.
    //
    // (The group used to be formed in the scheduler drain, where the
    // packets were already encrypted under SRTP.  That is why the whole
    // feature was gated off under SRTP: the only way to observe
    // plaintext was to observe it before the encryption, and the drain
    // is downstream of it.)
    //
    // The packet observed here is the *complete* RTP packet — header
    // and payload — because the FEC header recovers the sequence
    // number, the timestamp and the marker bit from the members
    // (RFC 5109 §7.3), and the repair's XOR covers everything after the
    // 12-byte fixed header.
    if (fec_ != nullptr && fec_->active()) {
        fec_->observe_media(core::ByteSpan{rtp_pkt.data(), rtp_pkt.size()});
    }

    // ---- SRTP protect (if DTLS is connected) ---------------------------
    //
    // The session is the one for *this* packet's SSRC.  The SRTP context
    // installs its sessions with the wildcard policy (RFC 3711 §3.1:
    // the context is per-(SSRC, direction)), so the retransmission
    // stream's own SSRC gets its own session on the first packet — no
    // key derivation change is needed for the second SSRC.
    if (impl_->security.srtp_installed && impl_->srtp) {
        auto* sess = impl_->srtp->get_session(ssrc, /*outgoing=*/true);
        if (!sess) {
            // SRTP not ready — drop this packet silently.
            return;
        }
        core::ByteSpan span(rtp_pkt.data(), rtp_pkt.size());
        auto enc = sess->protect_rtp(span, ssrc, rtp_ts);
        if (!enc) return;
        rtp_pkt.assign(enc.value().data(),
                       enc.value().data() + enc.value().size());
    }

    // ---- Enqueue to scheduler (move, P0#3) or send directly ------------
    if (count_bytes) {
        // v1.1 V1: count emitted RTP packets/bytes (post-protect size).
        ++impl_->video_state.video_packets_sent;
        impl_->video_state.video_bytes_sent += rtp_pkt.size();
    }

    if (scheduler_) {
        scheduler_->enqueue_owned(prio, std::move(rtp_pkt), plugins::Addr{});
    } else if (ice_t_) {
        plugins::BufferView bv{rtp_pkt.data(), rtp_pkt.size()};
        ice_t_->send(bv, {});
    }
}

// ---------------------------------------------------------------------------
// The RFC 4588 retransmission path (v1.3 plan Q3)
// ---------------------------------------------------------------------------
//
// With RTX negotiated, a NACK is answered by sending the original
// packet's payload on the *retransmission* payload type, behind the
// two-octet OSN header (RFC 4588 §4.1).
//
// The sender plugin does the framing — it owns the retransmission
// cache and knows the original's payload — and hands the framed payload
// here.  This side owns the RTP header, and RFC 4588 §4.1 is explicit
// about what it must carry:
//
//   * the **timestamp** is the original's (a retransmission belongs to
//     the frame it came from);
//   * the **marker bit** is the original's;
//   * the **sequence number** is the retransmission stream's *own*
//     number — the original's number is inside the OSN header, not in
//     the RTP header (RFC 4588 §4: the retransmission stream has its
//     own sequence number space);
//   * the **payload type** is the retransmission payload type;
//   * the **SSRC** is the retransmission stream's own SSRC (RFC 4588
//     §5.2).
void NimRTCEngine::wire_rtx_sender() noexcept {
    impl_->video_pipeline.wire_rtx_sender();
}

// ---------------------------------------------------------------------------
// Applying the negotiated retransmission stream
// ---------------------------------------------------------------------------
//
// RTX is negotiated, so the plugins have to be told about it *after*
// every description exchange — and told again when the negotiation
// changes, including when it changes to "no RTX at all".
void NimRTCEngine::apply_negotiated_video_rtx() noexcept {
    impl_->video_pipeline.apply_negotiated_rtx();
}

// ---------------------------------------------------------------------------
// The per-stream audio entries (plan Track S / S4)
// ---------------------------------------------------------------------------
//
// The audio plane's counterpart of the per-stream video list.
//
// The audio plane is single-stream today, so the list normally holds
// exactly one entry ("default") — the engine's own stream.  The
// *shape* is a list anyway: the moment a second source appears the list
// grows, and no caller has to be redrawn then.
//
// The send side is the engine's own counters; the receive side comes
// from the receive pipeline, which is the only party that sees the
// source's sequence space (spec B-13).  The pipeline publishes a single
// aggregate — there is one audio receiver — so the figure is attributed
// to the source the pipeline is actually working on.

void NimRTCEngine::append_audio_stream_stats(
        std::vector<AudioStreamStats>& out) const noexcept {
    // A2 (v1-audio-pipeline-collaborator): the per-stream audio entries
    // live in `detail::AudioPipeline` (audio_pipeline.cpp); the engine
    // keeps the forwarder.
    impl_->audio_pipeline.append_audio_stream_stats(out);
}

}  // namespace nimrtc::engine
