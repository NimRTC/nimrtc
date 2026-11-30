/**
 * @file nimrtc/audio_rx/audio_rx.hpp
 * @brief Audio receive pipeline (v1.2.0, audio pipeline).
 *
 * The module implements `plugins::IAudioReceiver`: it owns the jitter buffer
 * instance, the decoder instance, the timeline bookkeeping, concealment and
 * FEC recovery for one inbound audio stream.
 *
 * The jitter buffer and the decoder are resolved through the plugin seams
 * (plugins::IJB, plugins::IAudioDecoder) so the module depends on
 * nimrtc::core and nimrtc::plugins only.
 *
 * The engine reaches the module through the registry's audio-receiver slot
 * (the id is "nimrtc_audio_rx"); it never includes this header, because the
 * engine may not depend on a concrete module (constraint L4).
 */
#ifndef NIMRTC_AUDIO_RX_AUDIO_RX_HPP
#define NIMRTC_AUDIO_RX_AUDIO_RX_HPP

// Stability classification: NIMRTC_API_STABLE (visual marker;
// see ADR-015 / docs/plan/v0.13-plan.md).

#include <nimrtc/core/api_version.hpp>
#include <nimrtc/plugins/audio_receiver.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>

namespace nimrtc::audio_rx {

/** Opaque handle to a receive-pipeline instance. */
class NIMRTC_API_STABLE Receiver;

/**
 * @brief Register the module's default plugins.
 *
 * Called by `core::register_all_default_plugins()` (through the registrar
 * table in `src/core/src/pal_default_registrars.cpp`).  It registers the
 * receive pipeline under the id "nimrtc_audio_rx" in the registry's
 * audio-receiver category.
 *
 * Idempotent: the registration happens once, on the first call.
 */
void NIMRTC_API_STABLE register_default_plugins() noexcept;

// ---------------------------------------------------------------------------
// Per-stream DTX control (slice v4-d5-audio-dtx, requirement D5-R3)
// ---------------------------------------------------------------------------

/**
 * @brief The DTX bookkeeping of one inbound stream.
 *
 * The negotiated `peer_dtx_enabled` is the *default*; the host can switch
 * DTX per stream (`set_stream_dtx`), which is what makes the receiver
 * count — or not count — the sender-side DTX silence frames of that
 * stream.  `dtx_silence_frames` is the "this is silence, not loss" half
 * of the D5 distinction; the loss half stays the pipeline's
 * `frames_concealed` counter (`plugins::IAudioReceiver::Stats`).
 */
struct NIMRTC_API_STABLE DtxStats {
    /** Whether DTX is in effect for the stream (override, else negotiated). */
    bool          use_dtx = false;
    /** Sender-side DTX silence frames received while DTX is in effect. */
    std::uint64_t dtx_silence_frames = 0;
};

/**
 * @brief Toggle DTX for one stream of the receiver.
 *
 * The switch is per-stream (by SSRC) and independent of the other streams
 * of the same receiver: turning one stream on leaves the others on their
 * negotiated default.  It can be called before the stream's first packet —
 * the toggle is remembered and applied when the stream is created.
 *
 * A receiver that is not this module's implementation (the downcast fails)
 * is left untouched, mirroring `connectivity_diagnostics_of()`: a foreign
 * implementation reports nothing rather than being coerced.
 */
void NIMRTC_API_STABLE set_stream_dtx(plugins::IAudioReceiver& rx,
                                      std::uint32_t ssrc,
                                      bool enabled) noexcept;

/**
 * @brief Snapshot the DTX bookkeeping of one stream.
 *
 * @return false when the stream does not exist yet.  `out` is always
 * filled: the effective `use_dtx` (the override if one was set, else the
 * negotiated default) and the silence count of the stream (0 until the
 * stream exists).
 */
bool NIMRTC_API_STABLE stream_dtx_stats(plugins::IAudioReceiver& rx,
                                        std::uint32_t ssrc,
                                        DtxStats& out) noexcept;

} // namespace nimrtc::audio_rx
#endif // NIMRTC_AUDIO_RX_AUDIO_RX_HPP
