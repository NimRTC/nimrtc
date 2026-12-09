/**
 * @file src/engine/src/audio_pipeline.cpp
 * @brief PRIVATE engine collaborator: the **audio plane's orchestration**.
 *
 * The implementation of `detail::AudioPipeline` (see `audio_pipeline.hpp`
 * for the shape and the rationale).  This TU is the **one** place the
 * engine names the audio plane's concrete fallback vocabulary:
 *
 *   - `nimrtc::audio3a::` — the concrete `NullAudio3A` / `Config` / `Frame`
 *     types the engine falls back to when no 3A plugin was registered.
 *
 * The **header** names none of them, so a change to the `audio3a` module
 * does not bind every file that includes `audio_pipeline.hpp`.
 *
 * `tools/check_engine_layering.py` enforces the concentration: the
 * `audio3a::` symbols below may be named in this file only.
 *
 * ## What moved here (spec v1-audio-pipeline-collaborator §设计 一)
 *
 * Seven `NimRTCEngine` methods kept their signatures and became
 * forwarders in `engine_media.cpp`; their bodies live here:
 *
 *   - `init_audio_modules()` — the 3A / codec / receive-pipeline creation;
 *   - `send_audio()` — the capture → 3A → accumulate → encode → RTP →
 *     SRTP → scheduler chain;
 *   - `on_audio_frame_decoded()` — the receive-side frame callback;
 *   - `resolve_audio_bitrate_ceiling()` — the A4b4 pacing split's number;
 *   - `maybe_update_audio_bitrate()` / `apply_audio_bitrate()` — the
 *     BWE-linked adaptation;
 *   - `append_audio_stream_stats()` — the per-stream statistics.
 *
 * `average_audio_bitrate_bps()` (the free helper only the statistics
 * entry uses) moved with `append_audio_stream_stats()`.
 */

#include "audio_pipeline.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include <nimrtc/core/engine_errors.hpp>
#include <nimrtc/core/log.hpp>
#include <nimrtc/core/registry.hpp>
#include <nimrtc/core/time.hpp>
#include <nimrtc/engine/pal/engine_plugin_resolver.hpp>
#include <nimrtc/engine/pal/make_plugin.hpp>
#include <nimrtc/audio3a/audio3a.hpp>

#include "bandwidth_allocation.hpp"
#include "engine_audio_bitrate_ceiling.hpp"
#include "engine_audio_state.hpp"
#include "engine_audio_stream_state.hpp"
#include "engine_scratch.hpp"
#include "engine_timeline_state.hpp"
#include "rtp_packetizer.hpp"

namespace nimrtc::engine::detail {

namespace {

/** Size of the SRTP authentication tag (RFC 3711 §3.5 — the default
 *  AES_CM_128_HMAC_SHA1_80 profile appends a 10-byte tag).
 *
 *  Used as the capacity hint when acquiring an outbound packet buffer from
 *  the scheduler's pool, so the protected packet fits without a
 *  reallocation. */
constexpr std::size_t kSrtpAuthTagBytes = 10;

/** The engine's monotonic clock, in microseconds. */
std::int64_t steady_now_us() noexcept {
    return static_cast<std::int64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            core::SteadyClock::now().time_since_epoch()).count());
}

/** The average bitrate of a byte counter over a time window. */
std::uint32_t average_audio_bitrate_bps(std::uint64_t bytes,
                                         std::int64_t elapsed_us) noexcept {
    if (elapsed_us <= 0) return 0;
    const std::uint64_t bits = bytes * 8ull;
    const std::uint64_t bps = bits / static_cast<std::uint64_t>(elapsed_us);
    return bps > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<std::uint32_t>(bps);
}

}  // anonymous namespace

AudioPipeline::AudioPipeline(detail::AudioState& state) noexcept
    : state_(state) {}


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
void AudioPipeline::init_audio_modules() noexcept {
    // ---- Audio3A --------------------------------------------------------
    (void)pal::make_plugin<&pal::resolve_audio3a>(
        config_->audio3a_name,
        *audio3a_,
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
    if (audio3a_ != nullptr && *audio3a_ != nullptr) {
        const char* pname = (*audio3a_)->name();
        if (pname != nullptr && std::strstr(pname, "DEGRADED") != nullptr) {
            core::log::Logger::instance().error(
                std::string("3A backend is DEGRADED: ") + pname +
                " — the configured 3A implementation is not running; "
                "AEC/ANS/AGC are inactive.");
        }
    }
    if (audio3a_ == nullptr || *audio3a_ == nullptr) {
        // The concrete fallback is named here and only here — the engine
        // reaches it through this collaborator (the header names no
        // `nimrtc::audio3a::` type).
        auto concrete = std::make_shared<audio3a::NullAudio3A>();
        audio3a::Config a3a;
        a3a.sample_rate_hz    = config_->pcm_sample_rate_hz;
        a3a.capture_channels = config_->pcm_channels;
        a3a.render_channels   = config_->pcm_channels;
        concrete->init(a3a);
        concrete_3a_ = concrete;
    }

    // ---- Codec ---------------------------------------------------------
    {
        const int bitrate_ceiling = resolve_audio_bitrate_ceiling();
        plugins::CodecConfig codec_cfg{};
        codec_cfg.sample_rate_hz = config_->pcm_sample_rate_hz;
        codec_cfg.channels       = config_->pcm_channels;
        // The audio encoder's target bitrate.  0 means "codec default":
        // 32 kbps for mono (the default `pcm_channels` is 1), 64 kbps
        // for stereo.  The resolved value is also the ceiling of the
        // BWE-linked adaptation (see maybe_update_audio_bitrate()).
        codec_cfg.bitrate_bps    = bitrate_ceiling;
        codec_cfg.complexity     = 10;
        codec_cfg.fec_enabled    = config_->audio_use_inband_fec;
        // The in-band redundancy (spec B-8): the encoder embeds a
        // low-bitrate copy of the previous frame in every frame, which
        // is what lets the receiver reconstruct a lost frame instead of
        // concealing it.
        codec_cfg.packet_loss_perc = config_->audio_redundancy_percent;
        // DTX is only honoured when the peer signals `usedtx=1`
        // (spec E-3); the SDP side of that negotiation lives in
        // `engine_signaling.cpp`.  The encoder is configured with the
        // host's request, and the *offer* advertises it.
        codec_cfg.dtx_enabled    = config_->audio_use_dtx;
        codec_cfg.vad_enabled    = false;
        codec_cfg.payload_type   = config_->audio_codec.payload_type;
        codec_cfg.name           = config_->codec_name;
        (void)pal::make_plugin<&pal::resolve_codec>(
            config_->codec_name,
            *codec_,
            std::move(codec_cfg),
            {.open_fail_mode = pal::PluginFailureMode::Silent,
             .missing_mode = pal::PluginFailureMode::Silent,
             .on_error = on_error_});
        // The adaptation controller starts at the ceiling and only ever
        // moves down from there (unless the host lowers the ceiling).
        *bitrate_ceiling_ = bitrate_ceiling;
        *bitrate_current_ = bitrate_ceiling;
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
        const bool want_decoder  = !config_->audio_decoder_name.empty();
        const bool want_receiver = !config_->audio_receiver_name.empty();

        if (!want_decoder || !want_receiver) {
            // Explicitly disabled by the host — no error, no pipeline.
            state_.audio_rx_disabled = true;
            core::log::Logger::instance().info(
                "engine[audio]: the audio receive pipeline is disabled by "
                "configuration (decoder=" +
                std::string(config_->audio_decoder_name) +
                ", receiver=" + std::string(config_->audio_receiver_name) + ")");
            return;
        }

        // ---- Step 1: the decoder -------------------------------------
        //
        // The receiver is useless without a decoder, so the decoder is
        // resolved first.  The lookup goes through the registry's
        // audio-decoder slot, so the answer reflects the plugins the
        // host really installed.
        auto& reg = core::PluginRegistry::instance();
        if (reg.get_audio_decoder(config_->audio_decoder_name) == nullptr) {
            state_.audio_rx_disabled = true;
            if (on_error_) {
                on_error_(core::kAudioDecoderMissing,
                          "the audio decoder plugin '" +
                          std::string(config_->audio_decoder_name) +
                          "' is not registered — the audio track is disabled");
            }
            return;
        }

        // ---- Step 2: the receiver -----------------------------------
        plugins::AudioReceiverConfig rx_cfg{};
        rx_cfg.jb_plugin_id           = std::string(config_->jb_name);
        rx_cfg.decoder_plugin_id      = std::string(config_->audio_decoder_name);
        rx_cfg.clock_rate_hz          = config_->audio_codec.clock_rate;
        rx_cfg.decoder_sample_rate_hz = config_->pcm_sample_rate_hz;
        rx_cfg.decoder_channels       = config_->audio_codec.channels;
        rx_cfg.output_channels        = config_->pcm_channels;
        rx_cfg.frame_duration_ms      = config_->audio_ptime_ms;
        // The audio stream's own target depth (spec E-3).  A host that
        // left it at the default gets the module's own default; a host
        // that configured it gets exactly that value.  The old
        // `jb_initial_delay_ms` (the *video* jitter buffer's knob) is
        // not the audio stream's knob — using it here made the audio
        // depth depend on a video setting.
        rx_cfg.target_delay_ms        = static_cast<std::uint16_t>(
            config_->audio_jitter_target_delay_ms < 0
                ? 0 : config_->audio_jitter_target_delay_ms);
        rx_cfg.min_delay_ms           = static_cast<std::uint16_t>(
            config_->jb_min_delay_ms < 0 ? 0 : config_->jb_min_delay_ms);
        rx_cfg.max_delay_ms           = static_cast<std::uint16_t>(
            config_->jb_max_delay_ms < 0 ? 0 : config_->jb_max_delay_ms);
        rx_cfg.max_concealed_frames   = static_cast<std::uint16_t>(
            config_->audio_max_concealed_frames < 0
                ? 0 : config_->audio_max_concealed_frames);
        // In-band FEC is what the SDP signals, so the decoder must be
        // told to use it as well (spec B-8) — and the host must be able
        // to turn it off (spec E-3).
        rx_cfg.enable_fec_recovery    = config_->audio_use_inband_fec;
        // The redundancy the peer is assumed to send — the decoder's
        // own hint (spec B-8).  It is the same value the encoder was
        // given, so the two ends agree on how much redundancy is in
        // flight.
        rx_cfg.packet_loss_perc       = config_->audio_redundancy_percent;
        rx_cfg.enable_downmix         = config_->audio_downmix_to_pcm_channels;
        // The peer's DTX state (D5): the negotiated `usedtx` reaches the
        // receiver, which forwards it to the decoder as
        // `AudioDecodeFormat::use_dtx`.  The receiver is created before
        // the remote description is processed, so at open time the
        // negotiated table is empty and this reads false — DTX is off by
        // default (D5-1); the value only matters for a stream opened
        // after the negotiation.
        rx_cfg.peer_dtx_enabled =
            state_.negotiated_opus_fmtp.usedtx.value_or(false);
        if (!config_->audio_downmix_to_pcm_channels) {
            // Without the downmix the pipeline keeps the decoder's own
            // channel count (spec B-9).
            rx_cfg.output_channels = config_->audio_codec.channels;
        }

        const bool created = pal::make_plugin<&pal::resolve_audio_receiver>(
            config_->audio_receiver_name,
            *audio_receiver_,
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

        if (!created || audio_receiver_ == nullptr || *audio_receiver_ == nullptr) {
            // `make_plugin` already reported the hard error exactly
            // once; the audio track stays off.
            state_.audio_rx_disabled = true;
            if (audio_receiver_ != nullptr) {
                audio_receiver_->reset();
            }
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
void AudioPipeline::on_audio_frame_decoded(
        const plugins::AudioOutputFrame& frame) noexcept {
    if (frame.pcm == nullptr || frame.samples_per_channel == 0) return;

    const std::size_t samples_per_ch = frame.samples_per_channel;
    const std::uint8_t channels = frame.channels != 0 ? frame.channels : 1;
    const std::size_t total_floats = samples_per_ch * channels;

    ++state_.audio_frames_received;
    state_.audio_samples_received += samples_per_ch;
    if (frame.concealed)     ++state_.audio_frames_concealed;
    if (frame.fec_recovered) ++state_.audio_frames_fec_recovered;

    // Plan Track S / S2: the frame counts against the source it came
    // from, so a host can tell one inbound source from another.
    if (note_inbound_frame_) note_inbound_frame_(inbound_audio_ssrc_());

    // The per-stream entry (plan Track S / S4): the engine counts what
    // it handed to the host, which is the engine's own half of the
    // receive picture (the pipeline owns the other half).
    ++state_.audio_streams.def.frames_received;
    state_.audio_streams.def.samples_received += samples_per_ch;
    if (frame.concealed)     ++state_.audio_streams.def.frames_concealed;
    if (frame.fec_recovered) ++state_.audio_streams.def.frames_fec_recovered;
    // AEC reference path.
    //
    // The remote audio we are about to hand to the host for loudspeaker
    // playback is exactly the signal the echo canceller has to subtract
    // from the microphone capture.  Feeding it to the 3A plugin *before*
    // the frame reaches the output keeps the capture and reference paths
    // aligned.  Without this the APM has no reverse stream and the echo
    // canceller cannot converge at all.
    if (audio3a_ != nullptr && *audio3a_ != nullptr) {
        (*audio3a_)->process_render(frame.pcm, samples_per_ch, channels);
    }

    // The host's callbacks always fire: the playback device is a
    // **parallel** path, not a replacement (D1's contract -- the
    // callbacks are `NIMRTC_API_STABLE`, so the engine may not stop
    // delivering to them).  A host that installs the callback *and* has
    // a loudspeaker connected hears the audio twice -- that is the
    // host's business (it turns the device path off with
    // `EngineConfig::audio_sink_pump`).
    if (notify_frame_) {
        notify_frame_(frame.pcm, total_floats);
    }

    // The detailed callback fires *after* the legacy one (spec E-2):
    // both receive the same buffer, and the detailed one adds the
    // metadata (RTP timestamp, playout instant, capture instant, the
    // concealment / FEC flags).
    if (deliver_frame_info_) {
        deliver_frame_info_(frame);
    }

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
    if (write_to_sink_) {
        write_to_sink_(frame.pcm, samples_per_ch, channels);
    }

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
    if (audio3a_ != nullptr && *audio3a_ != nullptr) {
        if (state_.audio_sink) {
            const std::uint64_t played =
                state_.audio_sink->played_samples();
            const std::uint64_t baseline =
                state_.audio_render_delivered_reported;
            std::size_t delivered = 0;
            if (played > baseline) {
                delivered = static_cast<std::size_t>(played - baseline);
                state_.audio_render_delivered_reported = played;
                state_.audio_playback_samples_played = played;
            } else if (played < baseline) {
                // A device that was reopened restarts its counter at
                // zero, so the reference must not follow it back.
                state_.audio_render_delivered_reported = played;
            }
            (*audio3a_)->set_render_delivered(delivered);
        } else {
            // Today's behaviour, unchanged: the frame has been handed to
            // the host, so the engine assumes it reached the speaker.
            (*audio3a_)->set_render_delivered(samples_per_ch);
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
        const std::int64_t capture_us = capture_time_us_
            ? capture_time_us_(inbound_audio_ssrc_(), frame.rtp_timestamp)
            : 0;
        if (capture_us != 0 && note_audio_playout_capture_) {
            note_audio_playout_capture_(capture_us);
        }
    }
}


std::uint32_t AudioPipeline::send_audio(const float* pcm_samples,
                                        std::size_t num_samples) noexcept {
    // The error reporter is defined up front because *every* rejection
    // on this path has to be visible (spec A-8: "an invalid frame size,
    // an encoder error, or an empty buffer never disappears.  Each
    // occurrence increments a statistics counter and, at a throttled
    // rate, fires `on_error`").  A host whose PCM never reaches the
    // wire has to be able to see *why*.
    auto report_error = [&](std::uint32_t code, const char* msg) {
        ++state_.audio_encode_errors;
        ++state_.audio_streams.def.encode_errors;
        const auto now = std::chrono::steady_clock::now();
        if (state_.audio_last_error_report ==
                std::chrono::steady_clock::time_point{} ||
            now - state_.audio_last_error_report >= std::chrono::seconds(1)) {
            state_.audio_last_error_report = now;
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

    // ---- Gate 1 of 2: DTLS Connected ----------------------------------
    //
    // (send_audio's five judgment criteria — criterion 1: the DTLS gate
    // is re-checked here, inside the send path, not just at open().)
    //
    // Otherwise RTP packets would reach the peer over plaintext UDP (no
    // SRTP key), or get sent into a half-open session that the peer has
    // already torn down (e.g. after a fatal DTLS alert).  Without this
    // check, demo-p2p would continue logging "audio frames sent=N rc=0x0"
    // after the handshake has transitioned to Failed.
    if (!dtls_connected_ || !dtls_connected_()) {
        return core::kEngineNotReady;
    }

    // ---- Gate 2 of 2: the ICE send gate --------------------------------
    //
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
    if (send_gate_blocked_ && send_gate_blocked_()) {
        return core::kEngineNotReady;
    }

    // Copy the capture PCM into an engine-owned buffer.  The 3A stage
    // processes audio in place, but the caller's buffer is declared const —
    // writing through a const_cast would be undefined behaviour and would
    // silently mutate the caller's data.  The copy is what 3A mutates below
    // and what the encoder consumes.
    const std::size_t channels =
        static_cast<std::size_t>(std::max<std::uint8_t>(1, config_->pcm_channels));
    const std::size_t total_floats = num_samples * channels;
    if (scratch_->audio_pcm_buf.size() < total_floats) {
        scratch_->audio_pcm_buf.resize(total_floats);
    }
    std::memcpy(scratch_->audio_pcm_buf.data(), pcm_samples,
                total_floats * sizeof(float));
    float* pcm = scratch_->audio_pcm_buf.data();

    // 3A — prefer plugin adapter; fall back to concrete NullAudio3A.
    if (audio3a_ != nullptr && *audio3a_ != nullptr) {
        // Plugin API takes raw (ptr, samples, channels) — same shape we have.
        (*audio3a_)->process_capture(
            pcm,
            num_samples,
            config_->pcm_channels);
    } else if (concrete_3a_) {
        audio3a::Frame frame;
        frame.samples        = pcm;
        frame.num_samples    = num_samples;
        frame.num_channels   = config_->pcm_channels;
        frame.sample_rate_hz = config_->pcm_sample_rate_hz;
        static_cast<audio3a::NullAudio3A*>(concrete_3a_.get())
            ->process_capture(frame);
    }

    // One RTP packet carries one Opus frame of `audio_ptime_ms`
    // milliseconds (RFC 7587 code 0 framing).  The frame length follows
    // from the configuration, so the accumulator never has to guess.
    //
    // The check comes *before* the accumulator is touched: a zero frame
    // size means the engine can never drain the accumulator, so taking
    // the PCM in first would grow it without bound.
    const std::size_t frame_samples =
        (static_cast<std::size_t>(config_->pcm_sample_rate_hz) *
         static_cast<std::uint16_t>(config_->audio_ptime_ms)) / 1000;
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
    state_.audio_accum.insert(state_.audio_accum.end(), pcm, pcm + total_floats);
    state_.audio_samples_in += num_samples;
    state_.audio_streams.def.samples_in += num_samples;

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
        // Reuse the scratch `audio_codec_pkt` (P0#4) — capacity grows
        // monotonically.
        const std::size_t needed = frame_samples * sizeof(float) + 64;
        if (scratch_->audio_codec_pkt.size() < needed) {
            scratch_->audio_codec_pkt.resize(needed);
        }
        std::size_t codec_len = 0;
        if (codec_ != nullptr && *codec_ != nullptr) {
            codec_len = (*codec_)->encode(frame_pcm, frame_samples,
                                         scratch_->audio_codec_pkt.data(),
                                         scratch_->audio_codec_pkt.size());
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
            ++state_.audio_seq;                       // gap in the sequence
            state_.audio_ts += static_cast<std::uint32_t>(frame_samples);
            return 0;
        }

        // ---- RTP header (A-6: per-engine state) ----------------------
        //
        // (send_audio's five judgment criteria — criterion 2: the
        // payload type is the *negotiated* one, not the configured
        // value.)
        //
        // RFC 3264 §6.1 binds both ends of the session to the payload
        // type the answer confirmed, so a peer that mapped Opus onto a
        // different number must see that number on the wire.  Before a
        // negotiation has happened the configured one is used.
        const std::uint8_t outbound_pt =
            state_.negotiated_audio_pt != 0
                ? state_.negotiated_audio_pt
                : config_->audio_codec.payload_type;

        detail::RtpPacketSpec spec;
        spec.ssrc         = state_.audio_ssrc;
        spec.seq          = state_.audio_seq++;
        spec.timestamp    = state_.audio_ts;
        spec.payload_type = outbound_pt;
        spec.marker       = false;

        // ---- Cross-end timeline: stamp abs-send-time (ADR-017) ---------
        //
        // (send_audio's five judgment criteria — criterion 3: the
        // monotonic clock is read **once** and serves both the
        // abs-send-time extension and the Sender Report.)
        //
        // Only when the seam is on *and* the id was negotiated. The encoded
        // value is the sender's wall-clock send instant (24 bits at 65536 Hz,
        // 256 s wrap) on the Unix timeline; the receiver resolves the wrap
        // against our Sender Report, which is why the two are gated together.
        //
        // The same reading also records the packet's send instant for the
        // Sender Report (see `audio_last_send_unix_us`): the report must
        // pair its NTP instant with the RTP timestamp of a packet that
        // was *actually sent at that instant*, or every reconstruction
        // downstream inherits the gap between the packet and the report.
        if (config_->timeline_enabled) {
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
            state_.audio_last_send_unix_us = timeline_->boot_epoch_offset_us + steady_us;
            if (timeline_->local_abs_send_time_id != 0) {
                spec.abs_send_time_ext_id = timeline_->local_abs_send_time_id;
                spec.abs_send_time_24mhz = detail::RtpPacketizer::encode_abs_send_time_24(
                    std::chrono::microseconds{steady_us},
                    timeline_->boot_epoch_offset_us);
            }
        }

        spec.payload = core::ByteSpan(scratch_->audio_codec_pkt.data(), codec_len);

        // ---- Serialise into the reusable scratch (Phase 3 / C4) --------
        //
        // (send_audio's five judgment criteria — criterion 4: the
        // packetizer writes into the engine's per-session scratch
        // instead of allocating a fresh buffer for every audio packet,
        // so the steady-state send path performs no heap allocation for
        // the RTP header + payload copy.)
        const std::size_t pkt_size = detail::RtpPacketizer::compute_size(spec);
        if (scratch_->audio_rtp_scratch.size() < pkt_size) {
            scratch_->audio_rtp_scratch.resize(pkt_size);
        }
        const std::size_t pkt_written =
            detail::RtpPacketizer::build_into(spec,
                          scratch_->audio_rtp_scratch.data(),
                          scratch_->audio_rtp_scratch.size());
        if (pkt_written == 0) {
            report_error(core::kAudioEncodeFailed,
                         "send_audio: the RTP packet could not be built");
            state_.audio_ts += static_cast<std::uint32_t>(frame_samples);
            return 0;
        }
        core::ByteSpan pkt_span(scratch_->audio_rtp_scratch.data(), pkt_written);

        // Count for the Sender Report body (RFC 3550 §6.4.1 sender info). The
        // RTP timestamp is sampled *before* SRTP so the SR and the media packet
        // it anchors describe the same media position; the octet count is the
        // payload length, which is what the peer subtracts to check.
        const std::uint32_t cur_ts = state_.audio_ts;
        ++state_.audio_packet_count;
        state_.audio_octet_count += static_cast<std::uint32_t>(codec_len);
        state_.audio_rtp_timestamp = cur_ts;
        ++state_.audio_frames_sent;
        state_.audio_bytes_sent += pkt_span.size();

        // The per-stream entry (plan Track S / S4) gets the same numbers:
        // the engine is the only party that knows what it put on the wire.
        ++state_.audio_streams.def.packets_sent;
        state_.audio_streams.def.bytes_sent += pkt_span.size();

        // The media clock advances by the frame duration whether or not the
        // packet reaches the wire (A-7): a dropped frame leaves a gap in
        // the sequence number, never a gap in the timeline.
        state_.audio_ts += static_cast<std::uint32_t>(frame_samples);

        // ---- SRTP protect (or pass-through when not yet keyed) ---------
        //
        // (send_audio's five judgment criteria — criterion 5: both the
        // scheduler path and the no-scheduler path build the same
        // protected packet.)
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
        std::vector<std::uint8_t>& send_buf = (scheduler_ != nullptr && *scheduler_ != nullptr)
            ? scratch_->audio_pkt_pooled
            : scratch_->audio_pkt_scratch;
        if (scheduler_ != nullptr && *scheduler_ != nullptr) {
            send_buf = (*scheduler_)->acquire_packet_buffer(
                pkt_span.size() + kSrtpAuthTagBytes);
        }
        core::ByteSpan out_payload(pkt_span.data(), pkt_span.size());
        if (srtp_enabled_ && srtp_enabled_()) {
            const auto enc = srtp_protect_(out_payload, state_.audio_ssrc, cur_ts);
            if (!enc) {
                // SRTP installed but no session for this SSRC, or a
                // failed protect — drop.
                return 0;
            }
            send_buf.assign(enc->data(),
                            enc->data() + enc->size());
        } else {
            send_buf.assign(out_payload.data(),
                            out_payload.data() + out_payload.size());
        }

        // ---- Scheduler: enqueue for priority-drain (move, P0#3) --------
        // The scheduler takes ownership of the buffer via enqueue_owned and
        // returns it to its pool once the packet has been dispatched.
        if (scheduler_ != nullptr && *scheduler_ != nullptr) {
            (*scheduler_)->enqueue_owned(plugins::Priority::kAudio,
                                         std::move(send_buf),
                                         plugins::Addr{});
            return 0;
        }

        // Fallback: no scheduler — send directly through ICE (transport profile).
        plugins::BufferView bv{send_buf.data(), send_buf.size()};
        return (*ice_t_)->send(bv, {});
    };

    // ---- Drain the accumulator -----------------------------------------
    //
    // Every whole frame the accumulator holds becomes exactly one RTP
    // packet.  A partial frame stays behind for the next call.
    std::uint32_t rc = 0;
    std::size_t emitted_frames = 0;
    std::size_t available = state_.audio_accum.size() / channels;
    while (available >= frame_samples) {
        // `emitted_frames` counts *samples per channel*, and the
        // accumulator holds `channels` floats per frame -- so the
        // offset is `emitted_frames * channels` floats.  Multiplying by
        // `frame_samples` as well would step past the end of the buffer
        // on the second frame of a burst (which is every burst that
        // carries more than one frame, i.e. every real capture pump).
        const float* frame_pcm = state_.audio_accum.data() +
                                 emitted_frames * channels;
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
        state_.audio_accum.erase(
            state_.audio_accum.begin(),
            state_.audio_accum.begin() +
                static_cast<std::ptrdiff_t>(emitted_frames * channels));
    }
    state_.audio_accum_frames = state_.audio_accum.size() / channels;
    return rc;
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

int AudioPipeline::resolve_audio_bitrate_ceiling() const noexcept {
    // The rule lives in one place (engine_audio_bitrate_ceiling.cpp),
    // shared with the TransportManager pacing split — the two cannot
    // drift (v1-transport-manager-pacing, A4b4).
    return detail::resolve_audio_bitrate_ceiling(*config_);
}

void AudioPipeline::maybe_update_audio_bitrate() noexcept {
    if (codec_ == nullptr || *codec_ == nullptr ||
        bwe_ == nullptr || *bwe_ == nullptr) {
        return;
    }

    const int current = *bitrate_current_;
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
    const std::uint32_t peer_limit =
        peer_tmmbr_limit_ ? peer_tmmbr_limit_() : 0;

    // ---- Rate limit: one step per `audio_bitrate_update_interval_ms` ----
    const auto now = std::chrono::steady_clock::now();
    if (bitrate_last_step_->time_since_epoch().count() != 0) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 now - *bitrate_last_step_).count();
        const int interval = config_->audio_bitrate_update_interval_ms > 0
                                 ? config_->audio_bitrate_update_interval_ms
                                 : 1000;
        if (elapsed < interval) return;
    }

    const std::uint32_t bwe_bps = (*bwe_)->estimate().target_bitrate_bps;

    // ---- The peer's promise outranks the "pinned encoder" switch ----
    //
    // `Config::audio_bitrate_adaptive = false` says "do not move the
    // encoder because of the *estimate*".  It is not a licence to break
    // a promise the engine already made on the wire: the TMMBN that
    // acknowledged the TMMBR told the peer "this bound is in force".
    // RFC 5104 §4.2.2.2 makes the bounding set a commitment, so the
    // encoder is brought under the limit even when the estimate-driven
    // adaptation is off.
    if (!config_->audio_bitrate_adaptive) {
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
    *bitrate_last_step_ = now;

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
    int ceiling = *bitrate_ceiling_ > 0 ? *bitrate_ceiling_
                                        : current;
    int floor_bps = config_->audio_min_bitrate_bps > 0
                        ? config_->audio_min_bitrate_bps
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
        config_->audio_bwe_share,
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
void AudioPipeline::apply_audio_bitrate(int target, int current,
                                        std::uint32_t bwe_bps,
                                        std::uint32_t peer_limit) noexcept {
    plugins::CodecConfig cfg = (*codec_)->config();
    cfg.bitrate_bps = target;
    if ((*codec_)->update_config(cfg) != plugins::kOk) {
        core::log::Logger::instance().warn(
            "engine: audio bitrate update rejected by the codec plugin");
        return;
    }
    *bitrate_current_ = target;

    core::log::Logger::instance().info(
        "engine: audio encoder bitrate " + std::to_string(current) +
        " -> " + std::to_string(target) + " bps (bwe=" +
        std::to_string(bwe_bps) + ", peer_tmmbr_limit=" +
        std::to_string(peer_limit) + ")");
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
void AudioPipeline::append_audio_stream_stats(
        std::vector<AudioStreamStats>& out) const noexcept {
    const auto& streams = state_.audio_streams;
    const std::int64_t now_us = steady_now_us();
    const std::int64_t started_us =
        streams.started_us != 0 ? streams.started_us : now_us;
    const std::int64_t elapsed_us = now_us - started_us;

    // ---- The engine's own stream ("default") ----------------------------
    //
    // The flat `Stats::audio_*` fields describe this same track, so the
    // entry carries the same numbers.  A host that never touches the
    // list sees exactly what it saw before.
    //
    // `config_` and `bitrate_current_` are bound at open() time
    // (`init_audio_modules()`), while `stats()` is callable from the
    // moment the engine exists.  A host that polls a never-opened
    // engine -- the callee before its offer arrives -- must read zeros,
    // not dereference an unbound pointer (0xC0000005 at offset 0x1C0).
    {
        AudioStreamStats s;
        s.stream_id   = std::string(detail::kDefaultAudioStreamId);
        s.ssrc        = state_.audio_ssrc;
        const std::uint8_t configured_pt =
            config_ != nullptr ? config_->audio_codec.payload_type : 0;
        s.payload_type = state_.negotiated_audio_pt != 0
                             ? state_.negotiated_audio_pt
                             : configured_pt;
        if (config_ != nullptr) {
            s.codec_name  = config_->audio_codec.encoding;
            s.clock_rate_hz = config_->audio_codec.clock_rate;
            s.channels    = config_->audio_codec.channels;
            s.frame_duration_ms = config_->audio_ptime_ms;
        }

        s.bitrate_bps = average_audio_bitrate_bps(
            state_.audio_bytes_sent, elapsed_us);
        s.encoder_bitrate_bps =
            static_cast<std::uint32_t>(bitrate_current_ != nullptr &&
                                               *bitrate_current_ > 0
                                           ? *bitrate_current_
                                           : 0);

        s.packets_sent  = state_.audio_frames_sent;
        s.bytes_sent    = state_.audio_bytes_sent;
        s.encode_errors = state_.audio_encode_errors;
        s.samples_in    = state_.audio_samples_in;

        s.frames_received      = state_.audio_frames_received;
        s.samples_received     = state_.audio_samples_received;
        s.frames_concealed     = state_.audio_frames_concealed;
        s.frames_fec_recovered = state_.audio_frames_fec_recovered;

        // The inbound half: the source the receive pipeline is working
        // on.  The pipeline publishes one aggregate (there is one audio
        // receiver), so the aggregate is attributed to the source the
        // pipeline is actually handling.
        const std::uint32_t inbound_ssrc =
            inbound_audio_ssrc_ ? inbound_audio_ssrc_() : 0;
        s.inbound_ssrc = inbound_ssrc;
        if (inbound_ssrc != 0) {
            const auto it = streams.inbound.find(inbound_ssrc);
            if (it != streams.inbound.end()) {
                s.packets_received = it->second.packets_received;
                s.bytes_received   = it->second.bytes_received;
            }
        }

        // The wire-side receive figures come from the pipeline.
        if (audio_receiver_ != nullptr && *audio_receiver_ != nullptr) {
            const auto rx = (*audio_receiver_)->stats();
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

// ---------------------------------------------------------------------------
// The teardown
// ---------------------------------------------------------------------------

void AudioPipeline::shutdown() noexcept {
    // The audio plane's counterpart of `VideoPipeline::shutdown()`.
    //
    // The pattern is the same one the video plane uses: close every
    // plugin this collaborator opened, then clear the slots, so a
    // re-`init_audio_modules()` starts from a clean slate.
    //
    // The slots are **borrowed** pointers to the engine's own
    // `unique_ptr`s — closing through them writes the engine's members
    // back (that is the whole point of the borrow), so the engine's
    // `close()` and this method converge on the same state.
    auto close_all = [](auto& p) {
        if (p) p->close();
        p.reset();
    };

    if (audio3a_)      close_all(*audio3a_);
    if (codec_)        close_all(*codec_);
    if (audio_receiver_) close_all(*audio_receiver_);
    if (bwe_)          close_all(*bwe_);
    if (scheduler_)    close_all(*scheduler_);

    // The **concrete 3A fallback** is released here, and this is the
    // point of the method.
    //
    // The fallback is created by `init_audio_modules()` and owned by
    // *this* collaborator.  The engine holds a second reference to the
    // same object (`Impl::audio3a_concrete`, type-erased as
    // `std::shared_ptr<void>`) — the engine's `close()` reset that
    // second reference, which dropped the engine's handle but left
    // this one.
    //
    // So the object **outlived the session that created it**: after
    // `close()`, the fallback was still alive, still `init()`-ed, and
    // still reachable from the collaborator.  A `NullAudio3A` holds no
    // OS resources, so nothing leaked visibly — but the object was
    // still a *live* piece of session state when the session was over,
    // and it is exactly the kind of state that later grows a lifetime
    // of its own (a real 3A backend would own an APM instance and a
    // filter chain).
    //
    // The next `init_audio_modules()` installs a fresh fallback either
    // way — the guard there is on the `audio3a_` slot, not on
    // `concrete_3a_` — so the defect was the *lifetime*, not a stale
    // object being reused.
    //
    // Releasing it here makes the fallback a per-session object, like
    // every other plugin on this plane.
    concrete_3a_.reset();

    // The ICE transport must not keep dangling pointers into the
    // plugins this plane just closed.
    //
    // The detachment is guarded by `*ice_t_ != nullptr`: the engine
    // clears `ice_t_` **before** it calls this method (the transport is
    // closed by `impl_->session.close()` first), so by the time the
    // audio plane is torn down there is no transport to detach from.
    // The live detachment happens earlier, in the engine's
    // `shutdown_bwe_scheduler()`, while the transport is still alive.
    //
    // The guard is kept for the case where the audio plane is torn down
    // on its own (the unit test drives the collaborator directly), and
    // it is what makes the method safe to call from either side.
    if (ice_t_ != nullptr && *ice_t_ != nullptr) {
        (*ice_t_)->set_bwe(nullptr);
        (*ice_t_)->set_scheduler(nullptr);
    }

    // The per-session state that belongs to the audio plane: a
    // re-`open()` must not report the previous session's numbers.
    state_.audio_rx_disabled = false;
}

}  // namespace nimrtc::engine::detail
