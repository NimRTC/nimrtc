/**
 * @file src/engine/src/engine_media.cpp
 * @brief Engine Media plane (v1.1 R1). Audio modules + send_audio, video plugins + send path, RTCP feedback queues, stats()..
 *
 * v1.1 R1 split of engine.cpp - mechanical move,
 * behaviour unchanged. Shares engine_impl.hpp.
 */
#include "engine_impl.hpp"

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
    // ---- Audio3A --------------------------------------------------------
    (void)pal::make_plugin<&pal::resolve_audio3a>(
        config_.audio3a_name,
        audio3a_plugin_,
        /*config=*/nullptr,                // IAudio3AFactory::create()
                                           // takes no config (see
                                           // nullptr_t branch in helper)
        {.err_open_failed = core::kAudio3APluginOpenFailed,
         .open_fail_mode = pal::PluginFailureMode::Error,
         .missing_mode = pal::PluginFailureMode::Silent,  // missing → silent fallback
         .on_error = on_error_},
        /*post_create=*/[this](plugins::IAudio3A& p) {
            p.set_callbacks(
                [](bool) {}, [](float) {},
                [this](std::uint32_t err, std::string_view msg) {
                    if (on_error_) on_error_(err, msg);
                });
        });
    // Report a degraded 3A backend explicitly.
    //
    // The audio3a plugin may have fallen back to a passthrough stub when the
    // requested backend (e.g. the WebRTC APM) is not available in this
    // build.  The instance carries that state in its name, so surface it
    // here instead of letting a passthrough pass as "3A" unnoticed.
    if (audio3a_plugin_) {
        const char* pname = audio3a_plugin_->name();
        if (pname != nullptr && std::strstr(pname, "DEGRADED") != nullptr) {
            core::log::Logger::instance().error(
                std::string("3A backend is DEGRADED: ") + pname +
                " — the configured 3A implementation is not running; "
                "AEC/ANS/AGC are inactive.");
        }
    }
    if (!audio3a_plugin_) {
        impl_->audio3a_concrete = std::make_unique<audio3a::NullAudio3A>();
        audio3a::Config a3a;
        a3a.sample_rate_hz    = config_.pcm_sample_rate_hz;
        a3a.capture_channels = config_.pcm_channels;
        a3a.render_channels   = config_.pcm_channels;
        impl_->audio3a_concrete->init(a3a);
    }

    // ---- Codec ---------------------------------------------------------
    {
        const int bitrate_ceiling = resolve_audio_bitrate_ceiling();
        plugins::CodecConfig codec_cfg{};
        codec_cfg.sample_rate_hz = config_.pcm_sample_rate_hz;
        codec_cfg.channels       = config_.pcm_channels;
        // The audio encoder's target bitrate.  0 means "codec default":
        // 32 kbps for mono (the default `pcm_channels` is 1), 64 kbps
        // for stereo.  The resolved value is also the ceiling of the
        // BWE-linked adaptation (see maybe_update_audio_bitrate()).
        codec_cfg.bitrate_bps    = bitrate_ceiling;
        codec_cfg.complexity     = 10;
        codec_cfg.fec_enabled    = config_.audio_use_inband_fec;
        // The in-band redundancy (spec B-8): the encoder embeds a
        // low-bitrate copy of the previous frame in every frame, which
        // is what lets the receiver reconstruct a lost frame instead of
        // concealing it.
        codec_cfg.packet_loss_perc = config_.audio_redundancy_percent;
        // DTX is only honoured when the peer signals `usedtx=1`
        // (spec E-3); the SDP side of that negotiation lives in
        // `engine_signaling.cpp`.  The encoder is configured with the
        // host's request, and the *offer* advertises it.
        codec_cfg.dtx_enabled    = config_.audio_use_dtx;
        codec_cfg.vad_enabled    = false;
        codec_cfg.payload_type   = config_.audio_codec.payload_type;
        codec_cfg.name           = config_.codec_name;
        (void)pal::make_plugin<&pal::resolve_codec>(
            config_.codec_name,
            codec_plugin_,
            std::move(codec_cfg),
            {.open_fail_mode = pal::PluginFailureMode::Silent,
             .missing_mode = pal::PluginFailureMode::Silent,
             .on_error = on_error_});
        // The adaptation controller starts at the ceiling and only ever
        // moves down from there (unless the host lowers the ceiling).
        audio_bitrate_ceiling_bps_ = bitrate_ceiling;
        audio_bitrate_current_bps_ = bitrate_ceiling;
        // WP-7: the concrete `opus::Encoder` fallback is gone.  The
        // engine reaches the encoder through the codec seam only, so
        // `src/engine/` names no concrete module (constraint L4).  When
        // the configured codec plugin is missing, `send_audio()` reports
        // the failure (throttled) instead of silently encoding with a
        // different codec — a silent codec swap would put a bit-stream
        // on the wire that the peer did not negotiate.
    }

    // ---- Audio receive pipeline (v1.2.0, audio pipeline WP-7) ---------
    //
    // The receive side of the audio path is a plugin, not engine code
    // (spec B-11 / B-16): the engine resolves a *decoder* and a
    // *receiver* through the registry and drives the receiver alone.
    //
    // Failure policy (B-16) — there is no fallback receiver:
    //   - an empty `audio_decoder_name` / `audio_receiver_name` disables
    //     the audio track explicitly and silently (the host asked for
    //     it);
    //   - a decoder that is not registered is a hard error
    //     (`kAudioDecoderMissing`) that fires `on_error` exactly once;
    //   - a receiver that cannot be created is a hard error
    //     (`kAudioReceiverMissing`) that fires `on_error` exactly once.
    // In both error cases the audio track stays off: inbound packets are
    // counted and dropped, never decoded.
    {
        const bool want_decoder  = !config_.audio_decoder_name.empty();
        const bool want_receiver = !config_.audio_receiver_name.empty();

        if (!want_decoder || !want_receiver) {
            // Explicitly disabled by the host — no error, no pipeline.
            impl_->audio_state.audio_rx_disabled = true;
            core::log::Logger::instance().info(
                "engine[audio]: the audio receive pipeline is disabled by "
                "configuration (decoder=" +
                std::string(config_.audio_decoder_name) +
                ", receiver=" + std::string(config_.audio_receiver_name) + ")");
            return;
        }

        // ---- Step 1: the decoder -------------------------------------
        //
        // The receiver is useless without a decoder, so the decoder is
        // resolved first.  The lookup goes through the registry's
        // audio-decoder slot, so the answer reflects the plugins the
        // host really installed.
        auto& reg = core::PluginRegistry::instance();
        if (reg.get_audio_decoder(config_.audio_decoder_name) == nullptr) {
            impl_->audio_state.audio_rx_disabled = true;
            if (on_error_) {
                on_error_(core::kAudioDecoderMissing,
                          "the audio decoder plugin '" +
                          std::string(config_.audio_decoder_name) +
                          "' is not registered — the audio track is disabled");
            }
            return;
        }

        // ---- Step 2: the receiver -----------------------------------
        plugins::AudioReceiverConfig rx_cfg{};
        rx_cfg.jb_plugin_id           = std::string(config_.jb_name);
        rx_cfg.decoder_plugin_id      = std::string(config_.audio_decoder_name);
        rx_cfg.clock_rate_hz          = config_.audio_codec.clock_rate;
        rx_cfg.decoder_sample_rate_hz = config_.pcm_sample_rate_hz;
        rx_cfg.decoder_channels       = config_.audio_codec.channels;
        rx_cfg.output_channels        = config_.pcm_channels;
        rx_cfg.frame_duration_ms      = config_.audio_ptime_ms;
        // The audio stream's own target depth (spec E-3).  A host that
        // left it at the default gets the module's own default; a host
        // that configured it gets exactly that value.  The old
        // `jb_initial_delay_ms` (the *video* jitter buffer's knob) is
        // not the audio stream's knob — using it here made the audio
        // depth depend on a video setting.
        rx_cfg.target_delay_ms        = static_cast<std::uint16_t>(
            config_.audio_jitter_target_delay_ms < 0
                ? 0 : config_.audio_jitter_target_delay_ms);
        rx_cfg.min_delay_ms           = static_cast<std::uint16_t>(
            config_.jb_min_delay_ms < 0 ? 0 : config_.jb_min_delay_ms);
        rx_cfg.max_delay_ms           = static_cast<std::uint16_t>(
            config_.jb_max_delay_ms < 0 ? 0 : config_.jb_max_delay_ms);
        rx_cfg.max_concealed_frames   = static_cast<std::uint16_t>(
            config_.audio_max_concealed_frames < 0
                ? 0 : config_.audio_max_concealed_frames);
        // In-band FEC is what the SDP signals, so the decoder must be
        // told to use it as well (spec B-8) — and the host must be able
        // to turn it off (spec E-3).
        rx_cfg.enable_fec_recovery    = config_.audio_use_inband_fec;
        // The redundancy the peer is assumed to send — the decoder's
        // own hint (spec B-8).  It is the same value the encoder was
        // given, so the two ends agree on how much redundancy is in
        // flight.
        rx_cfg.packet_loss_perc       = config_.audio_redundancy_percent;
        rx_cfg.enable_downmix         = config_.audio_downmix_to_pcm_channels;
        // The peer's DTX state (D5): the negotiated `usedtx` reaches the
        // receiver, which forwards it to the decoder as
        // `AudioDecodeFormat::use_dtx`.  The receiver is created before
        // the remote description is processed, so at open time the
        // negotiated table is empty and this reads false — DTX is off by
        // default (D5-1); the value only matters for a stream opened
        // after the negotiation.
        rx_cfg.peer_dtx_enabled =
            impl_->audio_state.negotiated_opus_fmtp.usedtx.value_or(false);
        if (!config_.audio_downmix_to_pcm_channels) {
            // Without the downmix the pipeline keeps the decoder's own
            // channel count (spec B-9).
            rx_cfg.output_channels = config_.audio_codec.channels;
        }

        const bool created = pal::make_plugin<&pal::resolve_audio_receiver>(
            config_.audio_receiver_name,
            audio_receiver_,
            std::move(rx_cfg),
            {.err_open_failed = core::kAudioReceiverMissing,
             .err_missing = core::kAudioReceiverMissing,
             .open_fail_mode = pal::PluginFailureMode::Error,
             .missing_mode = pal::PluginFailureMode::Error,
             .on_error = on_error_},
            /*post_create=*/[this](plugins::IAudioReceiver& r) {
                // The callbacks are installed *after* the factory has
                // created the receiver (and opened it), so the receiver
                // cannot report a missing plugin through them — that is
                // why the factory returns a null product instead (B-16).
                r.set_callbacks(
                    [this](const plugins::AudioOutputFrame& frame) {
                        on_audio_frame_decoded(frame);
                    },
                    [this](plugins::Status status, std::string_view msg) {
                        if (on_error_) {
                            on_error_(core::kAudioDecodeFailed, msg);
                        }
                        (void)status;
                    });
            });

        if (!created || !audio_receiver_) {
            // `make_plugin` already reported the hard error exactly
            // once; the audio track stays off.
            impl_->audio_state.audio_rx_disabled = true;
            audio_receiver_.reset();
        }
    }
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
    if (frame.pcm == nullptr || frame.samples_per_channel == 0) return;

    const std::size_t samples_per_ch = frame.samples_per_channel;
    const std::uint8_t channels = frame.channels != 0 ? frame.channels : 1;
    const std::size_t total_floats = samples_per_ch * channels;

    ++impl_->audio_state.audio_frames_received;
    impl_->audio_state.audio_samples_received += samples_per_ch;
    if (frame.concealed)     ++impl_->audio_state.audio_frames_concealed;
    if (frame.fec_recovered) ++impl_->audio_state.audio_frames_fec_recovered;

    // Plan Track S / S2: the frame counts against the source it came
    // from, so a host can tell one inbound source from another.
    impl_->inbound_state.note_frame(impl_->rtcp.inbound_audio_ssrc());

    // The per-stream entry (plan Track S / S4): the engine counts what
    // it handed to the host, which is the engine's own half of the
    // receive picture (the pipeline owns the other half).
    ++impl_->audio_state.audio_streams.def.frames_received;
    impl_->audio_state.audio_streams.def.samples_received += samples_per_ch;
    if (frame.concealed)     ++impl_->audio_state.audio_streams.def.frames_concealed;
    if (frame.fec_recovered) ++impl_->audio_state.audio_streams.def.frames_fec_recovered;
    // AEC reference path.
    //
    // The remote audio we are about to hand to the host for loudspeaker
    // playback is exactly the signal the echo canceller has to subtract
    // from the microphone capture.  Feeding it to the 3A plugin *before*
    // the frame reaches the output keeps the capture and reference paths
    // aligned.  Without this the APM has no reverse stream and the echo
    // canceller cannot converge at all.
    if (audio3a_plugin_) {
        audio3a_plugin_->process_render(frame.pcm, samples_per_ch, channels);
    }

    // The host's callbacks always fire: the playback device is a
    // **parallel** path, not a replacement (D1's contract -- the
    // callbacks are `NIMRTC_API_STABLE`, so the engine may not stop
    // delivering to them).  A host that installs the callback *and* has
    // a loudspeaker connected hears the audio twice -- that is the
    // host's business (it turns the device path off with
    // `EngineConfig::audio_sink_pump`).
    if (on_audio_frame_) {
        on_audio_frame_(frame.pcm, total_floats);
    }

    // The detailed callback fires *after* the legacy one (spec E-2):
    // both receive the same buffer, and the detailed one adds the
    // metadata (RTP timestamp, playout instant, capture instant, the
    // concealment / FEC flags).
    deliver_audio_frame_info(frame);

    // ---- The playback device (v1.4 D1, ADR-040) -----------------------
    //
    // The device write is **additional** to the host's callbacks, not a
    // replacement: the host keeps receiving the PCM either way.  The
    // write happens on this thread, so the 3A / codec are only ever
    // touched from one thread (RD-6).
    //
    // There is exactly **one** write per frame: `write_audio_to_sink()`
    // is the single door into the device (it honours
    // `EngineConfig::audio_sink_pump`, counts the blocks it handed over
    // and turns a device that refuses a block into a visible counter
    // rather than into silence).
    write_audio_to_sink(frame.pcm, samples_per_ch, channels);

    // ---- The 3A's render reference --------------------------------------
    //
    // The frame has been handed over for playback -- tell the 3A plugin
    // that the reference signal reached the speaker so it can track the
    // system delay.
    //
    // With a playback device present, the reference follows the
    // device's **cumulative played-sample count** instead: "the samples
    // reached the loudspeaker" is not "the samples were handed over",
    // and the device's buffer + driver latency sit between the two.
    // Reporting *both* would double the 3A's reference count, so the
    // device path owns the report and the host path stays silent.
    //
    // The report happens **here**, on the frame path, and not only on
    // the tick: the AEC reference must not wait for the next tick to
    // learn that the loudspeaker already played the frame.  The tick's
    // `report_playback_progress_to_3a()` then reports whatever the
    // device played *since* -- both share the same baseline
    // (`audio_render_delivered_reported`), so the 3A sees the device's
    // progress exactly once, never twice.
    if (audio3a_plugin_) {
        if (impl_ && impl_->audio_state.audio_sink) {
            const std::uint64_t played =
                impl_->audio_state.audio_sink->played_samples();
            const std::uint64_t baseline =
                impl_->audio_state.audio_render_delivered_reported;
            std::size_t delivered = 0;
            if (played > baseline) {
                delivered = static_cast<std::size_t>(played - baseline);
                impl_->audio_state.audio_render_delivered_reported = played;
                impl_->audio_state.audio_playback_samples_played = played;
            } else if (played < baseline) {
                // A device that was reopened restarts its counter at
                // zero, so the reference must not follow it back.
                impl_->audio_state.audio_render_delivered_reported = played;
            }
            audio3a_plugin_->set_render_delivered(delivered);
        } else {
            // Today's behaviour, unchanged: the frame has been handed to
            // the host, so the engine assumes it reached the speaker.
            audio3a_plugin_->set_render_delivered(samples_per_ch);
        }
    }

    // ---- The audio side of the render clock (remote-desktop plan E5) ---
    //
    // The video half of the A/V sync compares the picture's capture
    // instant with the *sound* that is at the speaker now.  The sound's
    // capture instant is the peer's capture timestamp of the frame that
    // was just played out — the same ADR-017 reconstruction the
    // detailed audio callback publishes.
    //
    // It is recorded here (rather than in the detailed callback) because
    // the detailed callback is optional — a host that did not install
    // it would otherwise silently lose the audio reference and the
    // render clock would never align anything.
    {
        const std::int64_t capture_us = audio_capture_time_us(
            impl_ != nullptr ? impl_->rtcp.inbound_audio_ssrc() : 0,
            frame.rtp_timestamp);
        if (capture_us != 0) {
            impl_->render.audio_playout_capture_us = capture_us;
        }
    }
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
    if (!is_open()) return core::kEngineNotReady;

    // The error reporter is defined up front because *every* rejection
    // on this path has to be visible (spec A-8: "an invalid frame size,
    // an encoder error, or an empty buffer never disappears.  Each
    // occurrence increments a statistics counter and, at a throttled
    // rate, fires `on_error`").  A host whose PCM never reaches the
    // wire has to be able to see *why*.
    auto report_error = [&](std::uint32_t code, const char* msg) {
        ++impl_->audio_state.audio_encode_errors;
        ++impl_->audio_state.audio_streams.def.encode_errors;
        const auto now = std::chrono::steady_clock::now();
        if (impl_->audio_state.audio_last_error_report ==
                std::chrono::steady_clock::time_point{} ||
            now - impl_->audio_state.audio_last_error_report >= std::chrono::seconds(1)) {
            impl_->audio_state.audio_last_error_report = now;
            if (on_error_) on_error_(code, msg);
        }
    };

    if (!pcm_samples || num_samples == 0) {
        // An empty buffer is a host-side mistake, and it used to be
        // invisible: the call returned `kEngineInvalidParam` and the
        // host heard silence with no explanation.  The counter grows
        // and the callback fires, so the mistake is visible (A-8).
        report_error(core::kAudioEncodeFailed,
                     "send_audio: the PCM buffer is empty");
        return core::kEngineInvalidParam;
    }

    // Gate on DTLS being Connected — otherwise RTP packets would reach the
    // peer over plaintext UDP (no SRTP key), or get sent into a half-open
    // session that the peer has already torn down (e.g. after a fatal
    // DTLS alert).  Without this check, demo-p2p would continue logging
    // "audio frames sent=N rc=0x0" after the handshake has transitioned
    // to Failed.
    auto d_check = impl_->dtls.lock();
    if (!d_check || !d_check->is_connected()) {
        return core::kEngineNotReady;
    }

    // Q5: gate on the transport, not just the crypto session.
    //
    // The DTLS session stays in `Connected` after the ICE consent
    // freshness expires — the DTLS layer has no idea the 5-tuple died —
    // so the check above passes and the audio keeps being encoded,
    // SRTP-protected and queued for a transport that refuses every one
    // of them.  The 24 h soak measured that refusal 26 627 times.
    //
    // `ice_send_blocked` is set by `update_ice_send_gate()`, and is
    // *only* set for a transport that was connected and then stopped, so
    // this does not reject the audio a host feeds before the first
    // connectivity check completes.
    //
    // The gate is refreshed *here* rather than only in `tick()`: the
    // host's call thread is where the media is produced, and a gate
    // that only the engine thread can update would leave a window in
    // which the media path sees a stale "connected".  The refresh is
    // one atomic load of the transport's state plus two atomic
    // exchanges — cheap enough for the hot path, and it is the price of
    // not sending into a dead transport.
    update_ice_send_gate();
    if (impl_->session_state.ice_send_blocked.load(
            std::memory_order_acquire)) {
        return core::kEngineNotReady;
    }

    // Copy the capture PCM into an engine-owned buffer.  The 3A stage
    // processes audio in place, but the caller's buffer is declared const —
    // writing through a const_cast would be undefined behaviour and would
    // silently mutate the caller's data.  The copy is what 3A mutates below
    // and what the encoder consumes.
    const std::size_t channels =
        static_cast<std::size_t>(std::max<std::uint8_t>(1, config_.pcm_channels));
    const std::size_t total_floats = num_samples * channels;
    if (impl_->scratch.audio_pcm_buf.size() < total_floats) {
        impl_->scratch.audio_pcm_buf.resize(total_floats);
    }
    std::memcpy(impl_->scratch.audio_pcm_buf.data(), pcm_samples,
                total_floats * sizeof(float));
    float* pcm = impl_->scratch.audio_pcm_buf.data();

    // 3A — prefer plugin adapter; fall back to concrete NullAudio3A.
    if (audio3a_plugin_) {
        // Plugin API takes raw (ptr, samples, channels) — same shape we have.
        audio3a_plugin_->process_capture(
            pcm,
            num_samples,
            config_.pcm_channels);
    } else if (impl_->audio3a_concrete) {
        audio3a::Frame frame;
        frame.samples        = pcm;
        frame.num_samples    = num_samples;
        frame.num_channels   = config_.pcm_channels;
        frame.sample_rate_hz = config_.pcm_sample_rate_hz;
        impl_->audio3a_concrete->process_capture(frame);
    }

    // One RTP packet carries one Opus frame of `audio_ptime_ms`
    // milliseconds (RFC 7587 code 0 framing).  The frame length follows
    // from the configuration, so the accumulator never has to guess.
    //
    // The check comes *before* the accumulator is touched: a zero frame
    // size means the engine can never drain the accumulator, so taking
    // the PCM in first would grow it without bound.
    const std::size_t frame_samples =
        (static_cast<std::size_t>(config_.pcm_sample_rate_hz) *
         static_cast<std::uint16_t>(config_.audio_ptime_ms)) / 1000;
    if (frame_samples == 0) {
        report_error(core::kAudioEncodeFailed,
                     "send_audio: the configured audio frame size is zero");
        return core::kEngineInvalidParam;
    }

    // ---- Accumulate the processed PCM (B-6) ----------------------------
    //
    // send_audio() accepts any block size.  The processed PCM is
    // appended to a per-engine accumulator and only whole frames are
    // encoded, so the wire format does not depend on how the host
    // chunks its capture.  The residual stays in the accumulator across
    // calls; a partial frame is never encoded.
    impl_->audio_state.audio_accum.insert(impl_->audio_state.audio_accum.end(), pcm, pcm + total_floats);
    impl_->audio_state.audio_samples_in += num_samples;
    impl_->audio_state.audio_streams.def.samples_in += num_samples;

    // ---- Emit one RTP packet per frame --------------------------------
    auto emit_frame = [&](const float* frame_pcm) -> std::uint32_t {
        // Codec — the plugin seam only (v1.2.0, audio pipeline WP-7).
        //
        // The concrete `opus::Encoder` fallback is gone: the engine
        // orchestrates plugins and never names a concrete module
        // (constraint L4).  When the configured codec plugin is missing
        // the frame is reported as lost (throttled) instead of being
        // encoded with a *different* codec — a silent codec swap would
        // put a bit-stream on the wire that the peer never negotiated.
        //
        // Reuse Impl::audio_codec_pkt (P0#4) — capacity grows monotonically.
        const std::size_t needed = frame_samples * sizeof(float) + 64;
        if (impl_->scratch.audio_codec_pkt.size() < needed) {
            impl_->scratch.audio_codec_pkt.resize(needed);
        }
        std::size_t codec_len = 0;
        if (codec_plugin_) {
            codec_len = codec_plugin_->encode(frame_pcm, frame_samples,
                                             impl_->scratch.audio_codec_pkt.data(),
                                             impl_->scratch.audio_codec_pkt.size());
            if (codec_len == 0) {
                // A-8: the frame is lost, but never silently.  The counter
                // grows, the host is told (throttled), and the media clock
                // keeps running — the peer must see a *loss* (a gap in the
                // sequence number), not a hole in the timeline.
                report_error(core::kAudioEncodeFailed,
                             "send_audio: the audio encoder rejected a frame");
            }
        } else {
            // WP-7: there is no concrete fallback encoder any more — the
            // engine reaches the encoder through the codec seam only
            // (constraint L4).  A missing codec plugin means the engine
            // cannot encode at all; that is reported (throttled) instead
            // of silently producing nothing on the wire.
            report_error(core::kAudioEncodeFailed,
                         "send_audio: no audio codec plugin is available");
        }
        if (codec_len == 0) {
            // The frame is lost, but never silently: the sequence number
            // leaves a gap and the media clock keeps running, so the peer
            // sees a *loss* rather than a hole in the timeline (A-8).
            ++impl_->audio_state.audio_seq;                       // gap in the sequence
            impl_->audio_state.audio_ts += static_cast<std::uint32_t>(frame_samples);
            return 0;
        }

        // ---- RTP header (A-6: per-engine state) ----------------------
        //
        // The payload type is the *negotiated* one (B-4): RFC 3264 §6.1
        // binds both ends of the session to the payload type the answer
        // confirmed, so a peer that mapped Opus onto a different number
        // must see that number on the wire.  Before a negotiation has
        // happened the configured one is used.
        const std::uint8_t outbound_pt =
            impl_->audio_state.negotiated_audio_pt != 0
                ? impl_->audio_state.negotiated_audio_pt
                : config_.audio_codec.payload_type;

        detail::RtpPacketSpec spec;
        spec.ssrc         = impl_->audio_state.audio_ssrc;
        spec.seq          = impl_->audio_state.audio_seq++;
        spec.timestamp    = impl_->audio_state.audio_ts;
        spec.payload_type = outbound_pt;
        spec.marker       = false;

    // ---- Cross-end timeline: stamp abs-send-time (ADR-017) ---------------
    // Only when the seam is on *and* the id was negotiated. The encoded
    // value is the sender's wall-clock send instant (24 bits at 65536 Hz,
    // 256 s wrap) on the Unix timeline; the receiver resolves the wrap
    // against our Sender Report, which is why the two are gated together.
    //
    // The same reading also records the packet's send instant for the
    // Sender Report (see `Impl::audio_last_send_unix_us`): the report
    // must pair its NTP instant with the RTP timestamp of a packet that
    // was *actually sent at that instant*, or every reconstruction
    // downstream inherits the gap between the packet and the report.
    //
    // The monotonic reading is taken once and serves both purposes — the
    // abs-send-time encoder turns it into the wall-clock instant on the
    // Unix timeline, and the SR reuses the same value.
    if (config_.timeline_enabled) {
        // The encoder sums `unix_us(origin) + monotonic_us`; the origin is
        // the wall clock at monotonic zero and the term is the monotonic
        // reading, so the sum is the send instant on the Unix timeline.
        // Both are already available — no second clock read per packet.
        const std::int64_t steady_us =
            std::chrono::duration_cast<std::chrono::microseconds>(
                core::SteadyClock::now().time_since_epoch()).count();
        // `boot_epoch_offset_us` is the wall clock at monotonic zero, so
        // the sum is this packet's send instant on the Unix timeline —
        // the same basis the abs-send-time encoder uses.
        impl_->audio_state.audio_last_send_unix_us = impl_->timeline.boot_epoch_offset_us + steady_us;
        if (impl_->timeline.local_abs_send_time_id != 0) {
            spec.abs_send_time_ext_id = impl_->timeline.local_abs_send_time_id;
            spec.abs_send_time_24mhz = detail::RtpPacketizer::encode_abs_send_time_24(
                std::chrono::microseconds{steady_us},
                impl_->timeline.boot_epoch_offset_us);
        }
    }

        spec.payload = core::ByteSpan(impl_->scratch.audio_codec_pkt.data(), codec_len);

        // ---- Serialise into the reusable scratch (Phase 3 / C4) --------------
        //
        // The packetizer writes into the engine's per-session scratch
        // instead of allocating a fresh buffer for every audio packet, so
        // the steady-state send path performs no heap allocation for the
        // RTP header + payload copy.
        const std::size_t pkt_size = detail::RtpPacketizer::compute_size(spec);
        if (impl_->scratch.audio_rtp_scratch.size() < pkt_size) {
            impl_->scratch.audio_rtp_scratch.resize(pkt_size);
        }
        const std::size_t pkt_written =
            detail::RtpPacketizer::build_into(spec,
                          impl_->scratch.audio_rtp_scratch.data(),
                          impl_->scratch.audio_rtp_scratch.size());
        if (pkt_written == 0) {
            report_error(core::kAudioEncodeFailed,
                         "send_audio: the RTP packet could not be built");
            impl_->audio_state.audio_ts += static_cast<std::uint32_t>(frame_samples);
            return 0;
        }
        core::ByteSpan pkt_span(impl_->scratch.audio_rtp_scratch.data(), pkt_written);

        // Count for the Sender Report body (RFC 3550 §6.4.1 sender info). The
        // RTP timestamp is sampled *before* SRTP so the SR and the media packet
        // it anchors describe the same media position; the octet count is the
        // payload length, which is what the peer subtracts to check.
        const std::uint32_t cur_ts = impl_->audio_state.audio_ts;
        ++impl_->audio_state.audio_packet_count;
        impl_->audio_state.audio_octet_count += static_cast<std::uint32_t>(codec_len);
        impl_->audio_state.audio_rtp_timestamp = cur_ts;
        ++impl_->audio_state.audio_frames_sent;
        impl_->audio_state.audio_bytes_sent += pkt_span.size();

        // The per-stream entry (plan Track S / S4) gets the same numbers:
        // the engine is the only party that knows what it put on the wire.
        ++impl_->audio_state.audio_streams.def.packets_sent;
        impl_->audio_state.audio_streams.def.bytes_sent += pkt_span.size();

        // The media clock advances by the frame duration whether or not the
        // packet reaches the wire (A-7): a dropped frame leaves a gap in
        // the sequence number, never a gap in the timeline.
        impl_->audio_state.audio_ts += static_cast<std::uint32_t>(frame_samples);

        // SRTP protect (or pass-through when not yet keyed).
        //
        // The outbound buffer is taken from the scheduler's packet pool
        // (P1 hardening, 2026-11-09) and handed back to it with
        // `enqueue_owned()`.  The previous code moved a MEMBER vector into
        // the scheduler, which left the member in a moved-from state —
        // so every single packet allocated a fresh buffer and the
        // previous one was freed on drain.  With the pool the steady-state
        // send path performs no heap allocation.
        //
        // Phase 3: without a scheduler the engine writes straight to ICE,
        // so the packet is built in the engine's own scratch buffer
        // (`send()` writes it out synchronously — the bytes do not escape
        // the call).  Before this the no-scheduler path allocated a fresh
        // vector per packet.
        std::vector<std::uint8_t>& send_buf = scheduler_
            ? impl_->scratch.audio_pkt_pooled
            : impl_->scratch.audio_pkt_scratch;
        if (scheduler_) {
            send_buf = scheduler_->acquire_packet_buffer(
                pkt_span.size() + kSrtpAuthTagBytes);
        }
        core::ByteSpan out_payload(pkt_span.data(), pkt_span.size());
        if (impl_->security.srtp_installed && impl_->srtp) {
            auto* sess = impl_->srtp->get_session(impl_->audio_state.audio_ssrc,
                                                   /*outgoing=*/true);
            if (!sess) {
                // SRTP installed but no session for this SSRC — drop.
                return 0;
            }
            auto enc = sess->protect_rtp(out_payload, impl_->audio_state.audio_ssrc, cur_ts);
            if (!enc) return 0;
            send_buf.assign(enc.value().data(),
                            enc.value().data() + enc.value().size());
        } else {
            send_buf.assign(out_payload.data(),
                            out_payload.data() + out_payload.size());
        }

        // ---- Scheduler: enqueue for priority-drain (move, P0#3) --------------
        // The scheduler takes ownership of the buffer via enqueue_owned and
        // returns it to its pool once the packet has been dispatched.
        if (scheduler_) {
            scheduler_->enqueue_owned(plugins::Priority::kAudio,
                                      std::move(send_buf),
                                      plugins::Addr{});
            return 0;
        }

        // Fallback: no scheduler — send directly through ICE (transport profile).
        plugins::BufferView bv{send_buf.data(), send_buf.size()};
        return ice_t_->send(bv, {});
    };

    // ---- Drain the accumulator -----------------------------------------
    //
    // Every whole frame the accumulator holds becomes exactly one RTP
    // packet.  A partial frame stays behind for the next call.
    std::uint32_t rc = 0;
    std::size_t emitted_frames = 0;
    std::size_t available = impl_->audio_state.audio_accum.size() / channels;
    while (available >= frame_samples) {
        const float* frame_pcm = impl_->audio_state.audio_accum.data() +
                                 emitted_frames * frame_samples * channels;
        const std::uint32_t frame_rc = emit_frame(frame_pcm);
        emitted_frames += frame_samples;
        available -= frame_samples;
        if (frame_rc != 0) {
            // A transport failure stops the burst; the frames already
            // emitted stay emitted.
            rc = frame_rc;
            break;
        }
    }

    if (emitted_frames > 0) {
        impl_->audio_state.audio_accum.erase(
            impl_->audio_state.audio_accum.begin(),
            impl_->audio_state.audio_accum.begin() +
                static_cast<std::ptrdiff_t>(emitted_frames * channels));
    }
    impl_->audio_state.audio_accum_frames = impl_->audio_state.audio_accum.size() / channels;
    return rc;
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
    // The rule lives in one place (engine_audio_bitrate_ceiling.cpp),
    // shared with the TransportManager pacing split — the two cannot
    // drift (v1-transport-manager-pacing, A4b4).
    return detail::resolve_audio_bitrate_ceiling(config_);
}

void NimRTCEngine::maybe_update_audio_bitrate() noexcept {
    if (!codec_plugin_ || !bwe_) return;

    const int current = audio_bitrate_current_bps_;
    if (current <= 0) return;

    // ---- The peer's TMMBR limit (v1.2.0, session plan X5) -----------
    //
    // RFC 5104 §4.2.1.2: a TMMBR "indicates the maximum bitrate the
    // sender of the packet ... is willing to receive".  The TMMBN we
    // answer it with (RFC 5104 §4.2.2.2) *acknowledges* that bound, so
    // from that moment on the limit is a promise, not a suggestion.
    //
    // The scheduler budget and the pacer are already clamped by it (see
    // engine_transport.cpp), but the *encoder* is what actually decides
    // how many bits go on the wire — a pacer that drops the excess just
    // loses frames.  So the limit has to reach the encoder too, or the
    // engine would encode above the ceiling it promised in the TMMBN.
    //
    // A limit of 0 means "no limit" (the peer has not sent a TMMBR).
    const std::uint32_t peer_limit = impl_->rtcp.peer_tmmbr_limit_bps();

    // ---- Rate limit: one step per `audio_bitrate_update_interval_ms` ----
    const auto now = std::chrono::steady_clock::now();
    if (audio_bitrate_last_step_.time_since_epoch().count() != 0) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 now - audio_bitrate_last_step_).count();
        const int interval = config_.audio_bitrate_update_interval_ms > 0
                                 ? config_.audio_bitrate_update_interval_ms
                                 : 1000;
        if (elapsed < interval) return;
    }

    const std::uint32_t bwe_bps = bwe_->estimate().target_bitrate_bps;

    // ---- The peer's promise outranks the "pinned encoder" switch ----
    //
    // `Config::audio_bitrate_adaptive = false` says "do not move the
    // encoder because of the *estimate*".  It is not a licence to break
    // a promise the engine already made on the wire: the TMMBN that
    // acknowledged the TMMBR told the peer "this bound is in force".
    // RFC 5104 §4.2.2.2 makes the bounding set a commitment, so the
    // encoder is brought under the limit even when the estimate-driven
    // adaptation is off.
    if (!config_.audio_bitrate_adaptive) {
        if (peer_limit > 0 && current > static_cast<int>(peer_limit)) {
            apply_audio_bitrate(static_cast<int>(peer_limit), current,
                                bwe_bps, peer_limit);
        }
        return;
    }

    if (bwe_bps == 0 && peer_limit == 0) {
        // No estimate yet — keep the current bitrate rather than
        // reading "0" as "no bandwidth at all".
        return;
    }
    audio_bitrate_last_step_ = now;

    // The effective estimate is the tighter of the two: the link's own
    // estimate and the ceiling the peer asked for.  When only the peer
    // limit is known (no estimate yet), the peer limit is the estimate.
    std::uint32_t estimate_bps = bwe_bps;
    if (peer_limit > 0 &&
        (estimate_bps == 0 || estimate_bps > peer_limit)) {
        estimate_bps = peer_limit;
    }

    // ---- Target = the reserved share of the estimate -------------------
    //
    // The split rule itself lives in `bandwidth_allocation.hpp` (v1.2.0,
    // video plan F8): the session's estimate is divided between the
    // streams, the *reserved* ones first.  The audio is the only
    // reserved stream today; the video's elastic share of what is left
    // arrives with the rate controller (B2), which is handed a per
    // stream budget rather than the raw estimate.
    //
    // The rule clamps the floor to the ceiling (a ceiling configured
    // below the floor wins), so the two are passed through unchanged.
    //
    // ---- The peer's limit wins over the local floor -------------------
    //
    // The local floor (`Config::audio_min_bitrate_bps`) exists so that a
    // congestion collapse does not starve the audio.  The peer's TMMBR
    // limit is a *different* kind of constraint: it is a promise the
    // engine makes in its TMMBN, and exceeding it means the engine
    // breaks its own promise — the peer has told us it cannot receive
    // more, and a promise is not something a local floor may override.
    //
    // So when the peer's limit is below the local floor, the peer limit
    // wins and the floor is lowered to it.  (OD-E decision 3:
    // "peer-wins".)  A TMMBN is a commitment, and a commitment to send
    // *less* is not something the sender may quietly exceed.
    int ceiling = audio_bitrate_ceiling_bps_ > 0 ? audio_bitrate_ceiling_bps_
                                                  : current;
    int floor_bps = config_.audio_min_bitrate_bps > 0
                        ? config_.audio_min_bitrate_bps
                        : 1000;
    if (peer_limit > 0) {
        if (ceiling > static_cast<int>(peer_limit)) {
            ceiling = static_cast<int>(peer_limit);
        }
        if (floor_bps > static_cast<int>(peer_limit)) {
            floor_bps = static_cast<int>(peer_limit);
        }
    }

    detail::BandwidthDemand audio_demand = detail::reserved_audio_demand(
        config_.audio_bwe_share,
        static_cast<std::uint32_t>(floor_bps),
        static_cast<std::uint32_t>(ceiling));

    const detail::BandwidthAllocation alloc =
        detail::allocate_bandwidth(estimate_bps, {audio_demand});
    if (alloc.targets.empty() || alloc.targets[0] == 0) return;
    int target = static_cast<int>(alloc.targets[0]);
    if (target < floor_bps) target = floor_bps;
    if (target > ceiling) target = ceiling;

    if (target == current) return;

    // ---- Hysteresis + ramp limits -------------------------------------
    const int hysteresis = std::max(1, current / 10);   // 10 % of current
    if (target > current) {
        // Rise slowly: at most +10 % per step.
        if (target < current + hysteresis) return;
        target = current + hysteresis;
    } else {
        // Fall fast: at most -50 % per step.
        //
        // ...except when the peer's limit is already being violated.
        // A limit that is in force *now* is not something to "ramp down
        // to" over the next few steps — the promise is already broken,
        // and the rate-limited ramp would keep it broken for seconds.
        // So the encoder drops straight to the target (which is already
        // clamped to the limit by the ceiling above) in one step.
        if (peer_limit > 0 && current > static_cast<int>(peer_limit)) {
            target = std::min(target, static_cast<int>(peer_limit));
        } else {
            if (target > current - hysteresis) return;
            target = std::max(target, current / 2);
        }
    }
    if (target < floor_bps) target = floor_bps;
    if (target > ceiling) target = ceiling;
    if (target == current) return;

    apply_audio_bitrate(target, current, bwe_bps, peer_limit);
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
    plugins::CodecConfig cfg = codec_plugin_->config();
    cfg.bitrate_bps = target;
    if (codec_plugin_->update_config(cfg) != plugins::kOk) {
        core::log::Logger::instance().warn(
            "engine: audio bitrate update rejected by the codec plugin");
        return;
    }
    audio_bitrate_current_bps_ = target;

    core::log::Logger::instance().info(
        "engine: audio encoder bitrate " + std::to_string(current) +
        " -> " + std::to_string(target) + " bps (bwe=" +
        std::to_string(bwe_bps) + ", peer_tmmbr_limit=" +
        std::to_string(peer_limit) + ")");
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

namespace {

/** The average bitrate of a byte counter over a time window. */
std::uint32_t average_audio_bitrate_bps(std::uint64_t bytes,
                                         std::int64_t elapsed_us) noexcept {
    if (elapsed_us <= 0) return 0;
    const std::uint64_t bits = bytes * 8ull;
    const std::uint64_t bps = bits / static_cast<std::uint64_t>(elapsed_us);
    return bps > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<std::uint32_t>(bps);
}

}  // namespace

void NimRTCEngine::append_audio_stream_stats(
        std::vector<AudioStreamStats>& out) const noexcept {
    if (impl_ == nullptr) return;

    const auto& state = impl_->audio_state.audio_streams;
    const std::int64_t now_us = detail::steady_now_us();
    const std::int64_t started_us =
        state.started_us != 0 ? state.started_us : now_us;
    const std::int64_t elapsed_us = now_us - started_us;

    // ---- The engine's own stream ("default") ----------------------------
    //
    // The flat `Stats::audio_*` fields describe this same track, so the
    // entry carries the same numbers.  A host that never touches the
    // list sees exactly what it saw before.
    {
        AudioStreamStats s;
        s.stream_id   = std::string(detail::kDefaultAudioStreamId);
        s.ssrc        = impl_->audio_state.audio_ssrc;
        s.payload_type = impl_->audio_state.negotiated_audio_pt != 0
                             ? impl_->audio_state.negotiated_audio_pt
                             : config_.audio_codec.payload_type;
        s.codec_name  = config_.audio_codec.encoding;
        s.clock_rate_hz = config_.audio_codec.clock_rate;
        s.channels    = config_.audio_codec.channels;
        s.frame_duration_ms = config_.audio_ptime_ms;

        s.bitrate_bps = average_audio_bitrate_bps(
            impl_->audio_state.audio_bytes_sent, elapsed_us);
        s.encoder_bitrate_bps =
            static_cast<std::uint32_t>(audio_bitrate_current_bps_ > 0
                                           ? audio_bitrate_current_bps_
                                           : 0);

        s.packets_sent  = impl_->audio_state.audio_frames_sent;
        s.bytes_sent    = impl_->audio_state.audio_bytes_sent;
        s.encode_errors = impl_->audio_state.audio_encode_errors;
        s.samples_in    = impl_->audio_state.audio_samples_in;

        s.frames_received      = impl_->audio_state.audio_frames_received;
        s.samples_received     = impl_->audio_state.audio_samples_received;
        s.frames_concealed     = impl_->audio_state.audio_frames_concealed;
        s.frames_fec_recovered = impl_->audio_state.audio_frames_fec_recovered;

        // The inbound half: the source the receive pipeline is working
        // on.  The pipeline publishes one aggregate (there is one audio
        // receiver), so the aggregate is attributed to the source the
        // pipeline is actually handling.
        const std::uint32_t inbound_ssrc = impl_->rtcp.inbound_audio_ssrc();
        s.inbound_ssrc = inbound_ssrc;
        if (inbound_ssrc != 0) {
            const auto it = state.inbound.find(inbound_ssrc);
            if (it != state.inbound.end()) {
                s.packets_received = it->second.packets_received;
                s.bytes_received   = it->second.bytes_received;
            }
        }

        // The wire-side receive figures come from the pipeline.
        if (audio_receiver_) {
            const auto rx = audio_receiver_->stats();
            s.packets_lost     = rx.packets_lost;
            s.decode_errors    = rx.decode_errors;
            // The jitter buffer's own drop counter (v1.3 plan Q2).
            s.packets_dropped  = rx.packets_dropped;
            s.jitter_ms        = rx.jitter_ms;
            s.playout_delay_ms = rx.current_delay_ms;
        }

        out.push_back(std::move(s));
    }
}

}  // namespace nimrtc::engine
