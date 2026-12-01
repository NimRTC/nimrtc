/**
 * @file src/engine/src/audio_pipeline.cpp
 * @brief PRIVATE engine collaborator: the **audio plane's orchestration**.
 *
 * The counterpart of `video_pipeline.cpp` (A1).  See `audio_pipeline.hpp`
 * for the shape and the rationale; this file is the *behaviour*.
 *
 * ## What moved here
 *
 *   - `init_audio_modules()` — the 3A / codec / receive-pipeline
 *     creation and wiring (was ~222 lines in `engine_media.cpp`);
 *   - `send_audio()` — the outbound chain (was ~357 lines);
 *   - `on_audio_frame_decoded()` — the receive-side hand-off;
 *   - the bitrate-adaptation trio;
 *   - `append_audio_stream_stats()` — the per-stream statistics.
 *
 * ## The five judgements in the outbound chain
 *
 * These are the places where a careless move changes behaviour without
 * changing anything visible at the call site.  They are spelled out here
 * (and not only in the slice spec) because the next person to read this
 * code needs to know:
 *
 *   1. **The DTLS gate is checked again here**, not only in the engine's
 *      tick.  The tick's check is the *periodic* one; the media path
 *      needs its own because the host's call thread is where the media
 *      is produced.
 *   2. **The RTP payload type is the *negotiated* one**, not the
 *      configured one.  Before a negotiation has happened the
 *      configured one is used.
 *   3. **The clock is read *once* per packet** — the reading serves
 *      both the abs-send-time element and the Sender Report.  Reading it
 *      twice would make the SR's NTP instant and the media packet's
 *      timestamp describe two different moments.
 *   4. **The packet is serialised into the reused scratch**, so the
 *      steady-state send path performs no heap allocation (Phase 3
 *      §3.5's zero-allocation contract).
 *   5. **Both transport paths are present**: with a scheduler the packet
 *      is queued for the priority drain; without one it goes straight to
 *      the transport.
 */
#include "audio_pipeline.hpp"

#include "bandwidth_allocation.hpp"
#include "engine_audio_state.hpp"
#include "engine_audio_stream_state.hpp"
#include "engine_scratch.hpp"
#include "rtp_packetizer.hpp"

#include <nimrtc/audio3a/audio3a.hpp>
#include <nimrtc/core/engine_errors.hpp>
#include <nimrtc/core/log.hpp>
#include <nimrtc/core/time.hpp>
#include <nimrtc/engine/pal/engine_plugin_resolver.hpp>
#include <nimrtc/engine/pal/make_plugin.hpp>

#include <algorithm>
#include <cstring>

namespace nimrtc::engine::detail {

namespace {

/** Default audio encoder bitrate for a mono stream, in bits per second.
 *
 *  The engine is the policy layer for the audio path, so it owns the
 *  default bitrate the codec plugin is configured with.  32 kbps is the
 *  mono number every browser negotiates; 64 kbps is the stereo one. */
constexpr int kDefaultAudioBitrateMonoBps   = 32000;
constexpr int kDefaultAudioBitrateStereoBps = 64000;

/** Size of the SRTP authentication tag (RFC 3711 §3.5 — the default
 *  AES_CM_128_HMAC_SHA1_80 profile appends a 10-byte tag).
 *
 *  Used as the capacity hint when acquiring an outbound packet buffer from
 *  the scheduler's pool, so the protected packet fits without a
 *  reallocation. */
constexpr std::size_t kSrtpAuthTagBytes = 10;

/** The average bitrate of a byte counter over a time window. */
std::uint32_t average_audio_bitrate_bps(std::uint64_t bytes,
                                         std::int64_t elapsed_us) noexcept {
    if (elapsed_us <= 0) return 0;
    const std::uint64_t bits = bytes * 8ull;
    const std::uint64_t bps = bits / static_cast<std::uint64_t>(elapsed_us);
    return bps > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<std::uint32_t>(bps);
}

/** The local monotonic clock, in microseconds.
 *
 *  The same measure `detail::steady_now_us()` provides in the engine's
 *  own header — it is repeated here so the collaborator's TU does not
 *  have to pull the engine's whole internal header in. */
std::int64_t steady_now_us() noexcept {
    return static_cast<std::int64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            core::SteadyClock::now().time_since_epoch()).count());
}

}  // anonymous namespace

// ---------------------------------------------------------------------------
// The subsystem steps
// ---------------------------------------------------------------------------

/**
 * @brief The 3A plugin (and the null fallback when it is missing).
 *
 * Original order: `set_callbacks()` BEFORE `open()`.  We preserve that
 * ordering via make_plugin's post_create hook.  The audio3a plugin's
 * on_error callback bridges into the engine's `on_error_` via a
 * captured reference.
 *
 * Failure policy:
 *   - audio3a — silent on missing (the concrete NullAudio3A fallback
 *     below covers the gap), Error on open fail (callers want to know the
 *     configured plugin misbehaved even though we fall back).
 *   - codec — Silent on missing / open fail / create returns null.  The
 *     engine falls back to the statically-linked opus module
 *     (NIMRTC_HAS_OPUS).  Callers do not need an error notification
 *     because the fallback is "the same codec from a different path".
 *     This matches the pre-Slice-1.5 behaviour.
 *
 * Returns void — failures surface through `on_error_` and the
 * `unique_ptr` slot is reset to `nullptr` so the fallback path runs.
 */
void AudioPipeline::init_3a() noexcept {
    if (!audio3a_ || !config_) return;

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
                    report(err, msg);
                });
        });

    // Report a degraded 3A backend explicitly.
    //
    // The audio3a plugin may have fallen back to a passthrough stub when
    // the requested backend (e.g. the WebRTC APM) is not available in
    // this build.  The instance carries that state in its name, so
    // surface it here instead of letting a passthrough pass as "3A"
    // unnoticed.
    if (*audio3a_) {
        const char* pname = (*audio3a_)->name();
        if (pname != nullptr && std::strstr(pname, "DEGRADED") != nullptr) {
            core::log::Logger::instance().error(
                std::string("3A backend is DEGRADED: ") + pname +
                " — the configured 3A implementation is not running; "
                "AEC/ANS/AGC are inactive.");
        }
    }

    // The concrete fallback.
    //
    // When no 3A plugin could be created, the engine still needs *a*
    // capture stage: the PCM has to be measured and (possibly) gained
    // before it reaches the encoder.  The fallback is the concrete
    // `audio3a::NullAudio3A` — the module's own passthrough stub.
    //
    // It is held **type-erased** (`std::shared_ptr<void>`) so that the
    // header above names no concrete module type: the concrete type
    // appears in this file only, which is what the layering guard's
    // audio-concentration rule checks.
    if (!*audio3a_) {
        auto concrete = std::make_unique<audio3a::NullAudio3A>();
        audio3a::Config a3a;
        a3a.sample_rate_hz    = config_->pcm_sample_rate_hz;
        a3a.capture_channels = config_->pcm_channels;
        a3a.render_channels   = config_->pcm_channels;
        concrete->init(a3a);
        audio3a_fallback_ = std::shared_ptr<void>(
            concrete.release(),
            [](void* p) { delete static_cast<audio3a::IAudio3A*>(p); });
    }
}

/**
 * @brief The codec plugin (and the encoder's starting bitrate).
 *
 * The concrete `opus::Encoder` fallback is gone (WP-7).  The engine
 * reaches the encoder through the codec seam only, so `src/engine/`
 * names no concrete module (constraint L4).  When the configured codec
 * plugin is missing, `send()` reports the failure (throttled) instead of
 * silently encoding with a *different* codec — a silent codec swap
 * would put a bit-stream on the wire that the peer never negotiated.
 */
void AudioPipeline::init_codec() noexcept {
    if (!codec_ || !config_) return;

    const int bitrate_ceiling = resolve_bitrate_ceiling();
    plugins::CodecConfig codec_cfg{};
    codec_cfg.sample_rate_hz = config_->pcm_sample_rate_hz;
    codec_cfg.channels       = config_->pcm_channels;
    // The audio encoder's target bitrate.  0 means "codec default":
    // 32 kbps for mono (the default `pcm_channels` is 1), 64 kbps
    // for stereo.  The resolved value is also the ceiling of the
    // BWE-linked adaptation (see maybe_update_bitrate()).
    codec_cfg.bitrate_bps    = bitrate_ceiling;
    codec_cfg.complexity     = 10;
    codec_cfg.fec_enabled    = config_->audio_use_inband_fec;
    // The in-band redundancy (spec B-8): the encoder embeds a
    // low-bitrate copy of the previous frame in every frame, which is
    // what lets the receiver reconstruct a lost frame instead of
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
    if (bitrate_ceiling_bps_) *bitrate_ceiling_bps_ = bitrate_ceiling;
    if (bitrate_current_bps_) *bitrate_current_bps_ = bitrate_ceiling;
}

/**
 * @brief The receive pipeline (the decoder lookup and the receiver).
 *
 * The receive side of the audio path is a plugin, not engine code
 * (spec B-11 / B-16): the engine resolves a *decoder* and a
 * *receiver* through the registry and drives the receiver alone.
 *
 * Failure policy (B-16) — there is no fallback receiver:
 *   - an empty `audio_decoder_name` / `audio_receiver_name` disables
 *     the audio track explicitly and silently (the host asked for it);
 *   - a decoder that is not registered is a hard error
 *     (`kAudioDecoderMissing`) that fires `on_error` exactly once;
 *   - a receiver that cannot be created is a hard error
 *     (`kAudioReceiverMissing`) that fires `on_error` exactly once.
 * In both error cases the audio track stays off: inbound packets are
 * counted and dropped, never decoded.
 */
void AudioPipeline::init_receiver() noexcept {
    if (!receiver_ || !config_ || !state_) return;

    auto& astate = *state_;
    const bool want_decoder  = !config_->audio_decoder_name.empty();
    const bool want_receiver = !config_->audio_receiver_name.empty();

    if (!want_decoder || !want_receiver) {
        // Explicitly disabled by the host — no error, no pipeline.
        astate.audio_rx_disabled = true;
        core::log::Logger::instance().info(
            "engine[audio]: the audio receive pipeline is disabled by "
            "configuration (decoder=" +
            std::string(config_->audio_decoder_name) +
            ", receiver=" + std::string(config_->audio_receiver_name) + ")");
        return;
    }

    // ---- Step 1: the decoder ------------------------------------------
    //
    // The receiver is useless without a decoder, so the decoder is
    // resolved first.  The lookup goes through the registry's
    // audio-decoder slot, so the answer reflects the plugins the
    // host really installed.
    auto& reg = core::PluginRegistry::instance();
    if (reg.get_audio_decoder(config_->audio_decoder_name) == nullptr) {
        astate.audio_rx_disabled = true;
        if (on_error_) {
            on_error_(core::kAudioDecoderMissing,
                      "the audio decoder plugin '" +
                      std::string(config_->audio_decoder_name) +
                      "' is not registered — the audio track is disabled");
        }
        return;
    }

    // ---- Step 2: the receiver -----------------------------------------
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
        astate.negotiated_opus_fmtp.usedtx.value_or(false);
    if (!config_->audio_downmix_to_pcm_channels) {
        // Without the downmix the pipeline keeps the decoder's own
        // channel count (spec B-9).
        rx_cfg.output_channels = config_->audio_codec.channels;
    }

    const bool created = pal::make_plugin<&pal::resolve_audio_receiver>(
        config_->audio_receiver_name,
        *receiver_,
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
                    on_frame_decoded(frame);
                },
                [this](plugins::Status status, std::string_view msg) {
                    report(core::kAudioDecodeFailed, msg);
                    (void)status;
                });
        });

    if (!created || !*receiver_) {
        // `make_plugin` already reported the hard error exactly
        // once; the audio track stays off.
        astate.audio_rx_disabled = true;
        receiver_->reset();
    }
}

/**
 * @brief Create and wire every audio subsystem.
 *
 * The sequence that used to be `NimRTCEngine::init_audio_modules()`.
 */
void AudioPipeline::init() noexcept {
    init_3a();
    init_codec();
    init_receiver();
}

/**
 * @brief Release the resources the collaborator owns outright.
 *
 * The plugin *slots* belong to the engine (they are its private
 * members), so the engine closes and resets them in `close()`.  The
 * only thing the collaborator owns is the concrete 3A fallback it
 * created when no 3A plugin was registered — and that one is released
 * here so the collaborator's destructor is not the only owner.
 */
void AudioPipeline::release_fallback() noexcept {
    audio3a_fallback_.reset();
}

// ---------------------------------------------------------------------------
// The outbound chain
// ---------------------------------------------------------------------------

/**
 * @brief The gate the outbound path must pass.
 *
 * See the header for why the DTLS check is repeated here and why the ICE
 * gate is *refreshed* on the media path.
 */
bool AudioPipeline::outbound_gate_open() noexcept {
    // Gate on DTLS being Connected — otherwise RTP packets would reach the
    // peer over plaintext UDP (no SRTP key), or get sent into a half-open
    // session that the peer has already torn down (e.g. after a fatal
    // DTLS alert).  Without this check, demo-p2p would continue logging
    // "audio frames sent=N rc=0x0" after the handshake has transitioned
    // to Failed.
    //
    // **This check is repeated on the media path**, not only in the
    // engine's tick: the host's call thread is where the media is
    // produced, and a gate that only the engine thread can update would
    // leave a window in which the media path sees a stale "connected".
    if (dtls_connected_ && !dtls_connected_()) {
        return false;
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
    if (refresh_ice_send_gate_) refresh_ice_send_gate_();
    if (ice_send_blocked_ && ice_send_blocked_()) {
        return false;
    }
    return true;
}

/** The 3A's capture stage (the in-place PCM processing). */
void AudioPipeline::process_capture(float* pcm, std::size_t num_samples) noexcept {
    if (!config_) return;

    // 3A — prefer the plugin adapter; fall back to the concrete
    // NullAudio3A the collaborator owns.
    if (audio3a_ && *audio3a_) {
        // Plugin API takes raw (ptr, samples, channels) — same shape we have.
        (*audio3a_)->process_capture(
            pcm,
            num_samples,
            config_->pcm_channels);
    } else if (audio3a_fallback_) {
        // The concrete fallback, reached through the type-erased handle.
        // The cast is safe: the handle was created from an
        // `audio3a::NullAudio3A*` and nothing else can put a different
        // type into it.
        auto* concrete = static_cast<audio3a::IAudio3A*>(audio3a_fallback_.get());
        audio3a::Frame frame;
        frame.samples        = pcm;
        frame.num_samples    = num_samples;
        frame.num_channels   = config_->pcm_channels;
        frame.sample_rate_hz = config_->pcm_sample_rate_hz;
        concrete->process_capture(frame);
    }
}

/**
 * @brief Encode and emit one RTP packet.
 *
 * @return 0 on success, or the transport's error code.
 */
std::uint32_t AudioPipeline::emit_frame(const float* frame_pcm,
                                         std::size_t frame_samples) noexcept {
    if (!state_ || !scratch_ || !config_) return 0;
    auto& astate = *state_;

    // The error reporter is defined up front because *every* rejection
    // on this path has to be visible (spec A-8: "an invalid frame size,
    // an encoder error, or an empty buffer never disappears.  Each
    // occurrence increments a statistics counter and, at a throttled
    // rate, fires `on_error`").  A host whose PCM never reaches the
    // wire has to be able to see *why*.
    auto report_error = [&](std::uint32_t code, const char* msg) {
        ++astate.audio_encode_errors;
        ++astate.audio_streams.def.encode_errors;
        const auto now = std::chrono::steady_clock::now();
        if (astate.audio_last_error_report ==
                std::chrono::steady_clock::time_point{} ||
            now - astate.audio_last_error_report >= std::chrono::seconds(1)) {
            astate.audio_last_error_report = now;
            if (on_error_) on_error_(code, msg);
        }
    };

    // Codec — the plugin seam only (v1.2.0, audio pipeline WP-7).
    //
    // The concrete `opus::Encoder` fallback is gone: the engine
    // orchestrates plugins and never names a concrete module
    // (constraint L4).  When the configured codec plugin is missing
    // the frame is reported as lost (throttled) instead of being
    // encoded with a *different* codec — a silent codec swap would
    // put a bit-stream on the wire that the peer never negotiated.
    //
    // Reuse the scratch buffer (P0#4) — capacity grows monotonically.
    const std::size_t needed = frame_samples * sizeof(float) + 64;
    if (scratch_->audio_codec_pkt.size() < needed) {
        scratch_->audio_codec_pkt.resize(needed);
    }
    std::size_t codec_len = 0;
    if (codec_ && *codec_) {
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
        ++astate.audio_seq;                       // gap in the sequence
        astate.audio_ts += static_cast<std::uint32_t>(frame_samples);
        return 0;
    }

    // ---- RTP header (A-6: per-engine state) --------------------------
    //
    // The payload type is the *negotiated* one (B-4): RFC 3264 §6.1
    // binds both ends of the session to the payload type the answer
    // confirmed, so a peer that mapped Opus onto a different number
    // must see that number on the wire.  Before a negotiation has
    // happened the configured one is used.
    const std::uint8_t outbound_pt =
        astate.negotiated_audio_pt != 0
            ? astate.negotiated_audio_pt
            : config_->audio_codec.payload_type;

    RtpPacketSpec spec;
    spec.ssrc         = astate.audio_ssrc;
    spec.seq          = astate.audio_seq++;
    spec.timestamp    = astate.audio_ts;
    spec.payload_type = outbound_pt;
    spec.marker       = false;

    // ---- Cross-end timeline: stamp abs-send-time (ADR-017) -------------
    //
    // Only when the seam is on *and* the id was negotiated. The encoded
    // value is the sender's wall-clock send instant (24 bits at 65536 Hz,
    // 256 s wrap) on the Unix timeline; the receiver resolves the wrap
    // against our Sender Report, which is why the two are gated together.
    //
    // The same reading also records the packet's send instant for the
    // Sender Report (see `audio_last_send_unix_us`): the report must
    // pair its NTP instant with the RTP timestamp of a packet that was
    // *actually sent at that instant*, or every reconstruction
    // downstream inherits the gap between the packet and the report.
    //
    // The monotonic reading is taken once and serves both purposes — the
    // abs-send-time encoder turns it into the wall-clock instant on the
    // Unix timeline, and the SR reuses the same value.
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
        const std::int64_t origin_us =
            timeline_origin_us_ ? timeline_origin_us_() : 0;
        astate.audio_last_send_unix_us = origin_us + steady_us;
        const std::uint16_t ext_id =
            abs_send_time_ext_id_ ? abs_send_time_ext_id_() : 0;
        if (ext_id != 0) {
            spec.abs_send_time_ext_id = ext_id;
            spec.abs_send_time_24mhz = RtpPacketizer::encode_abs_send_time_24(
                std::chrono::microseconds{steady_us},
                origin_us);
        }
    }

    spec.payload = core::ByteSpan(scratch_->audio_codec_pkt.data(), codec_len);

    // ---- Serialise into the reusable scratch (Phase 3 / C4) ------------
    //
    // The packetizer writes into the engine's per-session scratch
    // instead of allocating a fresh buffer for every audio packet, so
    // the steady-state send path performs no heap allocation for the
    // RTP header + payload copy.
    const std::size_t pkt_size = RtpPacketizer::compute_size(spec);
    if (scratch_->audio_rtp_scratch.size() < pkt_size) {
        scratch_->audio_rtp_scratch.resize(pkt_size);
    }
    const std::size_t pkt_written =
        RtpPacketizer::build_into(spec,
                                   scratch_->audio_rtp_scratch.data(),
                                   scratch_->audio_rtp_scratch.size());
    if (pkt_written == 0) {
        report_error(core::kAudioEncodeFailed,
                     "send_audio: the RTP packet could not be built");
        astate.audio_ts += static_cast<std::uint32_t>(frame_samples);
        return 0;
    }
    core::ByteSpan pkt_span(scratch_->audio_rtp_scratch.data(), pkt_written);

    // Count for the Sender Report body (RFC 3550 §6.4.1 sender info). The
    // RTP timestamp is sampled *before* SRTP so the SR and the media packet
    // it anchors describe the same media position; the octet count is the
    // payload length, which is what the peer subtracts to check.
    const std::uint32_t cur_ts = astate.audio_ts;
    ++astate.audio_packet_count;
    astate.audio_octet_count += static_cast<std::uint32_t>(codec_len);
    astate.audio_rtp_timestamp = cur_ts;
    ++astate.audio_frames_sent;
    astate.audio_bytes_sent += pkt_span.size();

    // The per-stream entry (plan Track S / S4) gets the same numbers:
    // the engine is the only party that knows what it put on the wire.
    ++astate.audio_streams.def.packets_sent;
    astate.audio_streams.def.bytes_sent += pkt_span.size();

    // The media clock advances by the frame duration whether or not the
    // packet reaches the wire (A-7): a dropped frame leaves a gap in
    // the sequence number, never a gap in the timeline.
    astate.audio_ts += static_cast<std::uint32_t>(frame_samples);

    return protect_and_send(pkt_span, astate.audio_ssrc, cur_ts);
}

/**
 * @brief The SRTP protection and the hand-off to the transport.
 *
 * Two paths, both present: with a scheduler the packet is queued for the
 * priority drain, without one it goes straight to the transport.
 */
std::uint32_t AudioPipeline::protect_and_send(core::ByteSpan payload,
                                               std::uint32_t ssrc,
                                               std::uint32_t timestamp) noexcept {
    if (!scratch_) return 0;

    plugins::IScheduler* scheduler =
        scheduler_provider_ ? scheduler_provider_() : nullptr;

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
    std::vector<std::uint8_t>& send_buf = scheduler
        ? scratch_->audio_pkt_pooled
        : scratch_->audio_pkt_scratch;
    if (scheduler) {
        send_buf = scheduler->acquire_packet_buffer(
            payload.size() + kSrtpAuthTagBytes);
    }

    const bool keyed = srtp_installed_ && srtp_installed_();
    if (keyed && protect_rtp_) {
        // The hook writes the protected bytes straight into the outbound
        // buffer, so the protection costs no extra copy.
        if (!protect_rtp_(payload, ssrc, timestamp, send_buf)) {
            // SRTP installed but no session for this SSRC — drop.
            return 0;
        }
    } else {
        send_buf.assign(payload.data(), payload.data() + payload.size());
    }

    // ---- Scheduler: enqueue for priority-drain (move, P0#3) --------------
    // The scheduler takes ownership of the buffer via enqueue_owned and
    // returns it to its pool once the packet has been dispatched.
    if (scheduler) {
        scheduler->enqueue_owned(plugins::Priority::kAudio,
                                  std::move(send_buf),
                                  plugins::Addr{});
        return 0;
    }

    // Fallback: no scheduler — send directly through ICE (transport profile).
    if (!send_packet_) return 0;
    plugins::BufferView bv{send_buf.data(), send_buf.size()};
    return send_packet_(bv);
}

/**
 * @brief The outbound path: PCM → 3A → encode → RTP → transport.
 *
 * The whole chain, including the DTLS gate, the ICE send gate, the
 * frame accumulator and the Sender-Report accounting.
 */
std::uint32_t AudioPipeline::send(const float* pcm_samples,
                                  std::size_t num_samples) noexcept {
    if (!state_ || !scratch_ || !config_) return core::kEngineNotReady;
    if (is_open_ && !is_open_()) return core::kEngineNotReady;
    auto& astate = *state_;

    // The error reporter is defined up front because *every* rejection
    // on this path has to be visible (spec A-8).  A host whose PCM never
    // reaches the wire has to be able to see *why*.
    auto report_error = [&](std::uint32_t code, const char* msg) {
        ++astate.audio_encode_errors;
        ++astate.audio_streams.def.encode_errors;
        const auto now = std::chrono::steady_clock::now();
        if (astate.audio_last_error_report ==
                std::chrono::steady_clock::time_point{} ||
            now - astate.audio_last_error_report >= std::chrono::seconds(1)) {
            astate.audio_last_error_report = now;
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

    // The DTLS gate and the ICE send gate (see outbound_gate_open()).
    if (!outbound_gate_open()) {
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

    // 3A — the capture stage.
    process_capture(pcm, num_samples);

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
    astate.audio_accum.insert(astate.audio_accum.end(), pcm, pcm + total_floats);
    astate.audio_samples_in += num_samples;
    astate.audio_streams.def.samples_in += num_samples;

    // ---- Emit one RTP packet per frame --------------------------------
    //
    // Every whole frame the accumulator holds becomes exactly one RTP
    // packet.  A partial frame stays behind for the next call.
    std::uint32_t rc = 0;
    std::size_t emitted_frames = 0;
    std::size_t available = astate.audio_accum.size() / channels;
    while (available >= frame_samples) {
        const float* frame_pcm = astate.audio_accum.data() +
                                 emitted_frames * frame_samples * channels;
        const std::uint32_t frame_rc = emit_frame(frame_pcm, frame_samples);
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
        astate.audio_accum.erase(
            astate.audio_accum.begin(),
            astate.audio_accum.begin() +
                static_cast<std::ptrdiff_t>(emitted_frames * channels));
    }
    astate.audio_accum_frames = astate.audio_accum.size() / channels;
    return rc;
}

// ---------------------------------------------------------------------------
// The receive side
// ---------------------------------------------------------------------------

/**
 * @brief The receive-side hand-off (the decoded frame).
 *
 * The engine's job here is small but not trivial:
 *
 *   * The 3A render reference must be the **decoded** signal, not the
 *     inbound bit-stream (spec A-10).  The echo canceller subtracts the
 *     loudspeaker signal from the microphone capture; feeding it the
 *     compressed payload would make it converge on noise — and the old
 *     code path did exactly that (it reinterpreted the RTP payload as
 *     float PCM, defect F-1).
 *   * The legacy PCM tap keeps its historical meaning: the `size_t`
 *     argument is the number of **interleaved** floats (spec O-2), i.e.
 *     `samples_per_channel * channels`.
 *
 * The frame's PCM belongs to the receiver and is only valid for the
 * duration of this call (the seam's contract).
 */
void AudioPipeline::on_frame_decoded(const plugins::AudioOutputFrame& frame) noexcept {
    if (!state_) return;
    auto& astate = *state_;

    if (frame.pcm == nullptr || frame.samples_per_channel == 0) return;

    const std::size_t samples_per_ch = frame.samples_per_channel;
    const std::uint8_t channels = frame.channels != 0 ? frame.channels : 1;
    const std::size_t total_floats = samples_per_ch * channels;

    ++astate.audio_frames_received;
    astate.audio_samples_received += samples_per_ch;
    if (frame.concealed)     ++astate.audio_frames_concealed;
    if (frame.fec_recovered) ++astate.audio_frames_fec_recovered;

    // Plan Track S / S2: the frame counts against the source it came
    // from, so a host can tell one inbound source from another.
    if (note_inbound_frame_) {
        note_inbound_frame_(inbound_ssrc_ ? inbound_ssrc_() : 0);
    }

    // The per-stream entry (plan Track S / S4): the engine counts what
    // it handed to the host, which is the engine's own half of the
    // receive picture (the pipeline owns the other half).
    ++astate.audio_streams.def.frames_received;
    astate.audio_streams.def.samples_received += samples_per_ch;
    if (frame.concealed)     ++astate.audio_streams.def.frames_concealed;
    if (frame.fec_recovered) ++astate.audio_streams.def.frames_fec_recovered;

    // AEC reference path.
    //
    // The remote audio we are about to hand to the host for loudspeaker
    // playback is exactly the signal the echo canceller has to subtract
    // from the microphone capture.  Feeding it to the 3A plugin *before*
    // the frame reaches the output keeps the capture and reference paths
    // aligned.  Without this the APM has no reverse stream and the echo
    // canceller cannot converge at all.
    if (audio3a_ && *audio3a_) {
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
    if (notify_frame_info_) {
        notify_frame_info_(frame);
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
    if (audio3a_ && *audio3a_) {
        if (state_->audio_sink) {
            const std::uint64_t played =
                state_->audio_sink->played_samples();
            const std::uint64_t baseline =
                astate.audio_render_delivered_reported;
            std::size_t delivered = 0;
            if (played > baseline) {
                delivered = static_cast<std::size_t>(played - baseline);
                astate.audio_render_delivered_reported = played;
                astate.audio_playback_samples_played = played;
            } else if (played < baseline) {
                // A device that was reopened restarts its counter at
                // zero, so the reference must not follow it back.
                astate.audio_render_delivered_reported = played;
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
    if (capture_time_lookup_ && playout_capture_us_) {
        const std::uint32_t ssrc = inbound_ssrc_ ? inbound_ssrc_() : 0;
        const std::int64_t capture_us = capture_time_lookup_(ssrc, frame.rtp_timestamp);
        if (capture_us != 0) {
            playout_capture_us_(capture_us);
        }
    }
}

// ---------------------------------------------------------------------------
// The bitrate adaptation
// ---------------------------------------------------------------------------

/** The configured bitrate ceiling (the codec's starting rate). */
int AudioPipeline::resolve_bitrate_ceiling() const noexcept {
    if (!config_) return kDefaultAudioBitrateMonoBps;
    if (config_->audio_bitrate_bps > 0) return config_->audio_bitrate_bps;
    // The codec default: 32 kbps for mono, 64 kbps for stereo.
    return config_->pcm_channels >= 2 ? kDefaultAudioBitrateStereoBps
                                      : kDefaultAudioBitrateMonoBps;
}

/**
 * @brief The bitrate adaptation step (the BWE-driven reconfigure).
 *
 * The bitrate is pushed to the codec through `ICodec::update_config()`,
 * which reconfigures the running encoder in place — the codec state and
 * its statistics survive the step.
 */
void AudioPipeline::maybe_update_bitrate() noexcept {
    if (!codec_ || !*codec_ || !config_) return;
    if (!bwe_estimate_) return;

    const int current = current_bitrate();
    if (current <= 0) return;

    // ---- The peer's TMMBR limit (v1.2.0, session plan X5) -----------
    //
    // RFC 5104 §4.2.1.2: a TMMBR "indicates the maximum bitrate the
    // sender of the packet ... is willing to receive".  The TMMBN we
    // answer it with (RFC 5104 §4.2.2.2) *acknowledges* that bound, so
    // from that moment on the limit is a promise, not a suggestion.
    //
    // The scheduler budget and the pacer are already clamped by it, but
    // the *encoder* is what actually decides how many bits go on the
    // wire — a pacer that drops the excess just loses frames.  So the
    // limit has to reach the encoder too, or the engine would encode
    // above the ceiling it promised in the TMMBN.
    //
    // A limit of 0 means "no limit" (the peer has not sent a TMMBR).
    const std::uint32_t peer_limit =
        peer_tmmbr_limit_ ? peer_tmmbr_limit_() : 0;

    // ---- Rate limit: one step per `audio_bitrate_update_interval_ms` ----
    const auto now = std::chrono::steady_clock::now();
    if (bitrate_last_step_ && bitrate_last_step_->time_since_epoch().count() != 0) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 now - *bitrate_last_step_).count();
        const int interval = config_->audio_bitrate_update_interval_ms > 0
                                 ? config_->audio_bitrate_update_interval_ms
                                 : 1000;
        if (elapsed < interval) return;
    }

    const std::uint32_t bwe_bps = bwe_estimate_();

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
            apply_bitrate(static_cast<int>(peer_limit), current,
                          bwe_bps, peer_limit);
        }
        return;
    }

    if (bwe_bps == 0 && peer_limit == 0) {
        // No estimate yet — keep the current bitrate rather than
        // reading "0" as "no bandwidth at all".
        return;
    }
    if (bitrate_last_step_) *bitrate_last_step_ = now;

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
    int ceiling = ceiling_bitrate() > 0 ? ceiling_bitrate() : current;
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

    BandwidthDemand audio_demand = reserved_audio_demand(
        config_->audio_bwe_share,
        static_cast<std::uint32_t>(floor_bps),
        static_cast<std::uint32_t>(ceiling));

    const BandwidthAllocation alloc =
        allocate_bandwidth(estimate_bps, {audio_demand});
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

    apply_bitrate(target, current, bwe_bps, peer_limit);
}

/**
 * @brief Push a new bitrate into the running encoder (in-place reconfigure).
 *
 * The codec state and its statistics survive the step — only the
 * target rate changes.  A codec plugin that refuses the new rate is
 * left alone (and the engine keeps the old rate), because a rejected
 * reconfigure must not leave the engine believing it is sending at a
 * rate it is not.
 */
void AudioPipeline::apply_bitrate(int target, int current,
                                  std::uint32_t bwe_bps,
                                  std::uint32_t peer_limit) noexcept {
    if (!codec_ || !*codec_) return;

    plugins::CodecConfig cfg = (*codec_)->config();
    cfg.bitrate_bps = target;
    if ((*codec_)->update_config(cfg) != plugins::kOk) {
        core::log::Logger::instance().warn(
            "engine: audio bitrate update rejected by the codec plugin");
        return;
    }
    if (bitrate_current_bps_) *bitrate_current_bps_ = target;

    core::log::Logger::instance().info(
        "engine: audio encoder bitrate " + std::to_string(current) +
        " -> " + std::to_string(target) + " bps (bwe=" +
        std::to_string(bwe_bps) + ", peer_tmmbr_limit=" +
        std::to_string(peer_limit) + ")");
}

// ---------------------------------------------------------------------------
// The statistics
// ---------------------------------------------------------------------------

/** The audio stream's per-stream statistics (plan Track S / S4). */
void AudioPipeline::append_stream_stats(
        std::vector<AudioStreamStats>& out) const noexcept {
    if (!state_ || !config_) return;

    const auto& state = state_->audio_streams;
    const std::int64_t now_us = steady_now_us();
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
        s.stream_id   = std::string(kDefaultAudioStreamId);
        s.ssrc        = state_->audio_ssrc;
        s.payload_type = state_->negotiated_audio_pt != 0
                             ? state_->negotiated_audio_pt
                             : config_->audio_codec.payload_type;
        s.codec_name  = config_->audio_codec.encoding;
        s.clock_rate_hz = config_->audio_codec.clock_rate;
        s.channels    = config_->audio_codec.channels;
        s.frame_duration_ms = config_->audio_ptime_ms;

        s.bitrate_bps = average_audio_bitrate_bps(
            state_->audio_bytes_sent, elapsed_us);
        s.encoder_bitrate_bps =
            static_cast<std::uint32_t>(current_bitrate() > 0
                                           ? current_bitrate()
                                           : 0);

        s.packets_sent  = state_->audio_frames_sent;
        s.bytes_sent    = state_->audio_bytes_sent;
        s.encode_errors = state_->audio_encode_errors;
        s.samples_in    = state_->audio_samples_in;

        s.frames_received      = state_->audio_frames_received;
        s.samples_received     = state_->audio_samples_received;
        s.frames_concealed     = state_->audio_frames_concealed;
        s.frames_fec_recovered = state_->audio_frames_fec_recovered;

        // The inbound half: the source the receive pipeline is working
        // on.  The pipeline publishes one aggregate (there is one audio
        // receiver), so the aggregate is attributed to the source the
        // pipeline is actually handling.
        //
        // The inbound SSRC comes from the RTCP plane (the engine's
        // single owner of that fact), so it arrives through the
        // collaborator's inbound-ssrc lookup.
        const std::uint32_t inbound_ssrc =
            inbound_ssrc_ ? inbound_ssrc_() : 0;
        s.inbound_ssrc = inbound_ssrc;
        if (inbound_ssrc != 0) {
            const auto it = state.inbound.find(inbound_ssrc);
            if (it != state.inbound.end()) {
                s.packets_received = it->second.packets_received;
                s.bytes_received   = it->second.bytes_received;
            }
        }

        // The wire-side receive figures come from the pipeline.
        if (receiver_ && *receiver_) {
            const auto rx = (*receiver_)->stats();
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

}  // namespace nimrtc::engine::detail
