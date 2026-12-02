/**
 * @file src/engine/src/audio_pipeline.hpp
 * @brief PRIVATE engine collaborator: the **audio plane's orchestration**.
 *
 * Architecture remediation plan §4.3 (D1 — engine split) and
 * `docs/plan/v1.4-plan.md` §11.4.1 **A2**: the engine's audio behaviour
 * used to live in `engine_media.cpp` — `init_audio_modules()` created and
 * wired the 3A / codec / receive pipeline, `send_audio()` (356 lines)
 * carried the whole capture → encode → RTP → SRTP → scheduler chain, and
 * the BWE-linked bitrate adaptation and the per-stream statistics sat
 * beside them.
 *
 * This collaborator is the engine's **single named owner** of that
 * behaviour.  The engine class keeps its public and private method
 * signatures (they are the host-facing surface and the callback entry
 * points), but the bodies become *forwarders*.
 *
 * ## This is NOT the `nimrtc::audio3a` module and NOT the
 * `plugins::IAudio3A` seam
 *
 * The names are close and the difference is not:
 *
 *   - `src/modules/audio3a/` is a **module** holding *plugin
 *     implementations* — the DSP chain (AEC / ANS / AGC), reachable
 *     through the `plugins::IAudio3A` seam; and
 *   - `src/modules/audio_rx/` is the **receive pipeline** (the jitter
 *     buffer, the decoder, concealment, FEC recovery), reachable through
 *     the `plugins::IAudioReceiver` seam.
 *   - this class is the engine's **private orchestrator**: it creates
 *     and drives those plugins (and the codec, and the receive
 *     pipeline).
 *
 * The engine deliberately does **not** include the `audio3a` module's
 * headers except in `audio_pipeline.cpp` (the concrete fallback types
 * are named there and only there).  If an implementation ever needs to
 * be named anywhere else, the design has gone wrong — stop and write an
 * ADR.
 *
 * ## The header names no concrete module type
 *
 * The header below contains no `nimrtc::audio3a::`, no concrete
 * `plugins::IAudio3A` / `IAudioDecoder` / `IAudioEncoder`
 * implementation.  The collaborator speaks in the **plugin seams**
 * (`plugins::IAudio3A`, `plugins::ICodec`, `plugins::IAudioReceiver`,
 * `plugins::IBwe`, `plugins::IScheduler`, `plugins::IICETransport`) and
 * in plain scalars.
 *
 * That discipline is the same one `video_pipeline.hpp` follows, and it
 * is what keeps a type's information change from binding every file
 * that includes this header.  The concrete types are named in
 * `audio_pipeline.cpp` only.
 *
 * ## The state is borrowed, not owned
 *
 * `detail::AudioState` (see `engine_audio_state.hpp`) already owns the
 * audio plane's *state*.  This class holds a **reference** to it — it
 * does not copy it and does not take ownership.  Two owners of the same
 * state would be a class of bug with a notification attached, and the
 * state header is already the right home for it.
 *
 * The plugin slots are borrowed the same way: the engine owns the
 * `unique_ptr`s (they are private members of `NimRTCEngine`, and the
 * public header cannot be changed by this slice), so this class holds
 * **references to those slots** and the create / close / reset
 * performed here writes back to the engine's copies.  This is the same
 * "参数传入" (pass-the-slot) shape the A1 `VideoPipeline` and the A4
 * `TransportManager` use.
 *
 * ## Threading
 *
 * Not thread-safe on its own.  The engine's contract is that the send
 * path, the receive path and the tick loop are serialised by the caller
 * (RD-6).
 */
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include <nimrtc/engine/engine.hpp>

#include <nimrtc/core/bytes.hpp>
#include <nimrtc/plugins/audio3a.hpp>
#include <nimrtc/plugins/audio_receiver.hpp>
#include <nimrtc/plugins/bwe.hpp>
#include <nimrtc/plugins/codec.hpp>
#include <nimrtc/plugins/scheduler.hpp>
#include <nimrtc/plugins/transport.hpp>

namespace nimrtc::engine::detail {

struct AudioState;
struct ScratchBuffers;
struct TimelineState;

/** The engine's error reporter (the engine's own `on_error_`). */
using AudioErrorReporter = std::function<void(std::uint32_t, std::string_view)>;

/** The engine's SRTP protector: (payload, ssrc, rtp_ts) → protected
 *  payload, or nullopt when the packet must be dropped (SRTP installed
 *  but no session for this SSRC, or a failed protect). */
using SrtpProtector = std::function<std::optional<core::ByteSpan>(
    core::ByteSpan, std::uint32_t, std::uint32_t)>;

/**
 * @brief The engine's audio plane.
 *
 * The class owns the audio plane's **behaviour**.  The engine drives it;
 * it never drives the engine.
 */
class AudioPipeline {
public:
    /** The audio plane's state (borrowed — the engine owns it). */
    explicit AudioPipeline(detail::AudioState& state) noexcept;

    AudioPipeline(const AudioPipeline&)            = delete;
    AudioPipeline& operator=(const AudioPipeline&) = delete;

    // =====================================================================
    // The borrowed state and slots
    // =====================================================================

    /** The engine's configuration — the collaborator's policy input. */
    void set_config(const EngineConfig& config) noexcept { config_ = &config; }

    /** The engine's scratch buffers (the PCM / codec / RTP / SRTP buffers). */
    void set_scratch(detail::ScratchBuffers& scratch) noexcept {
        scratch_ = &scratch;
    }

    /** The cross-end timeline state (ADR-017 — abs-send-time, the SR). */
    void set_timeline(detail::TimelineState& timeline) noexcept {
        timeline_ = &timeline;
    }

    /** The engine's audio3a plugin slot (borrowed). */
    void set_audio3a(std::unique_ptr<plugins::IAudio3A>& slot) noexcept {
        audio3a_ = &slot;
    }

    /** The engine's codec plugin slot (borrowed). */
    void set_codec(std::unique_ptr<plugins::ICodec>& slot) noexcept {
        codec_ = &slot;
    }

    /** The engine's audio-receiver slot (borrowed). */
    void set_audio_receiver(
        std::unique_ptr<plugins::IAudioReceiver>& slot) noexcept {
        audio_receiver_ = &slot;
    }

    /** The engine's bandwidth-estimate slot (borrowed). */
    void set_bwe(std::unique_ptr<plugins::IBwe>& slot) noexcept {
        bwe_ = &slot;
    }

    /** The engine's scheduler slot (borrowed). */
    void set_scheduler(std::unique_ptr<plugins::IScheduler>& slot) noexcept {
        scheduler_ = &slot;
    }

    /** The engine's resolved transport handle (borrowed). */
    void set_ice(plugins::IICETransport*& slot) noexcept {
        ice_t_ = &slot;
    }

    /** The engine's audio bitrate state (borrowed — three scalars). */
    void set_bitrate_state(
        int& current_bps,
        int& ceiling_bps,
        std::chrono::steady_clock::time_point& last_step) noexcept {
        bitrate_current_   = &current_bps;
        bitrate_ceiling_   = &ceiling_bps;
        bitrate_last_step_ = &last_step;
    }

    // =====================================================================
    // The injected engine-level hooks
    // =====================================================================
    //
    // These are the engine actions the moved bodies used to reach through
    // `this`.  They arrive as narrow callables so the collaborator knows
    // nothing about `NimRTCEngine` (the same pattern the A1
    // `VideoPipeline` and the A4 `TransportManager` use — "参数传入").

    /** The engine's error reporter. */
    void set_error_reporter(AudioErrorReporter reporter) noexcept {
        on_error_ = std::move(reporter);
    }

    /** The engine's DTLS-connected gate (the `impl_->dtls` lock + check). */
    void set_dtls_connected_checker(std::function<bool()> checker) noexcept {
        dtls_connected_ = std::move(checker);
    }

    /** The engine's ICE send gate (refresh + the `ice_send_blocked` load). */
    void set_send_gate_blocked_checker(std::function<bool()> checker) noexcept {
        send_gate_blocked_ = std::move(checker);
    }

    /** The engine's SRTP-installed gate (the `security` + `srtp` state). */
    void set_srtp_enabled_checker(std::function<bool()> checker) noexcept {
        srtp_enabled_ = std::move(checker);
    }

    /** The engine's SRTP protector (get_session + protect_rtp). */
    void set_srtp_protector(SrtpProtector protector) noexcept {
        srtp_protect_ = std::move(protector);
    }

    /** The engine's host-facing PCM callback (the legacy `on_audio_frame_`). */
    void set_frame_notifier(
        std::function<void(const float*, std::size_t)> notifier) noexcept {
        notify_frame_ = std::move(notifier);
    }

    /** The engine's detailed frame-info callback (the deliver_audio_frame_info door). */
    void set_frame_info_deliverer(
        std::function<void(const plugins::AudioOutputFrame&)> deliverer)
        noexcept {
        deliver_frame_info_ = std::move(deliverer);
    }

    /** The engine's playback-device writer (`write_audio_to_sink`). */
    void set_sink_writer(
        std::function<void(const float*, std::size_t, std::uint8_t)> writer)
        noexcept {
        write_to_sink_ = std::move(writer);
    }

    /** The engine's cross-end capture timestamp lookup (ADR-017). */
    void set_capture_time_lookup(
        std::function<std::int64_t(std::uint32_t, std::uint32_t)> lookup)
        noexcept {
        capture_time_us_ = std::move(lookup);
    }

    /** The engine's inbound audio SSRC lookup (the RtcpProcessor door). */
    void set_inbound_audio_ssrc_lookup(
        std::function<std::uint32_t()> lookup) noexcept {
        inbound_audio_ssrc_ = std::move(lookup);
    }

    /** The engine's inbound frame attribution (the source counter). */
    void set_inbound_frame_recorder(std::function<void(std::uint32_t)> rec) noexcept {
        note_inbound_frame_ = std::move(rec);
    }

    /** The engine's peer TMMBR limit lookup (the RtcpProcessor door). */
    void set_peer_tmmbr_limit_lookup(
        std::function<std::uint32_t()> lookup) noexcept {
        peer_tmmbr_limit_ = std::move(lookup);
    }

    /** The engine's audio playout-capture recorder (the render clock). */
    void set_audio_playout_capture_recorder(
        std::function<void(std::int64_t)> recorder) noexcept {
        note_audio_playout_capture_ = std::move(recorder);
    }

    // =====================================================================
    // The behaviour
    // =====================================================================

    /**
     * @brief Create and wire every audio subsystem.
     *
     * The one call that used to be `NimRTCEngine::init_audio_modules()`.
     * Resolves the 3A / codec / receive pipeline through the plugin
     * seams and, when no 3A plugin was registered, installs the concrete
     * `audio3a::NullAudio3A` fallback (named here and only here).
     */
    void init_audio_modules() noexcept;

    /**
     * @brief Tear the audio plane down.
     *
     * The counterpart of `init_audio_modules()`, and the audio side's
     * answer to `VideoPipeline::shutdown()`.
     *
     * ## Why it exists
     *
     * The video plane has always had a `shutdown()`: it closes every
     * plugin it opened and clears the per-session strings, so a
     * re-`open()` starts from a clean slate.  The audio plane had **no**
     * counterpart — the engine's `close()` released the audio plugins
     * one by one, from the engine's own members, and the audio
     * collaborator was left holding its slots.
     *
     * Two things went wrong because of that:
     *
     *   1. The **concrete 3A fallback** (`audio3a::NullAudio3A`) is
     *      created by `init_audio_modules()` and owned by *this*
     *      collaborator, but the engine holds a second reference to it
     *      (`Impl::audio3a_concrete`, type-erased as
     *      `std::shared_ptr<void>`).  The engine's `close()` reset that
     *      second reference, which dropped the engine's handle but left
     *      the collaborator's — so the object **outlived the session
     *      that created it**: after `close()`, the fallback was still
     *      alive and still `init()`-ed.
     *   2. The audio plugins the collaborator opened were closed by the
     *      engine, not by the collaborator, so the two halves of the
     *      teardown lived in different places and could drift.
     *
     * This method is the single owner of the audio plane's teardown:
     * it closes the plugins the collaborator opened and releases the
     * concrete fallback, so the next `init_audio_modules()` starts
     * from a clean slate.
     *
     * It is idempotent: closing twice is harmless (the slots are
     * cleared on the first pass).
     */
    void shutdown() noexcept;

    /**
     * @brief Feed one block of captured PCM onto the outbound audio path.
     *
     * The whole capture → 3A → accumulate → encode → RTP → SRTP →
     * scheduler chain that used to be `NimRTCEngine::send_audio()`.
     *
     * @return 0 on success, or the engine error code that rejected the
     *         block (`kEngineNotReady` on the gates, `kEngineInvalidParam`
     *         on a bad block, `kAudioEncodeFailed` on a codec / packet
     *         failure, or the transport's error code from the final send).
     */
    std::uint32_t send_audio(const float* pcm_samples,
                             std::size_t num_samples) noexcept;

    /** The receive pipeline's decoded-frame callback. */
    void on_audio_frame_decoded(
        const plugins::AudioOutputFrame& frame) noexcept;

    /** The audio encoder ceiling (the A4b4 pacing split's number). */
    int resolve_audio_bitrate_ceiling() const noexcept;

    /** The BWE-linked adaptive bitrate step (one step per interval). */
    void maybe_update_audio_bitrate() noexcept;

    /** Push a new bitrate into the running encoder (in-place reconfigure). */
    void apply_audio_bitrate(int target, int current,
                             std::uint32_t bwe_bps,
                             std::uint32_t peer_limit) noexcept;

    /** Append the audio plane's per-stream statistics (plan Track S / S4). */
    void append_audio_stream_stats(
        std::vector<AudioStreamStats>& out) const noexcept;

    /** The concrete 3A fallback the engine's `close()` resets. */
    const std::shared_ptr<void>& concrete_3a_handle() const noexcept {
        return concrete_3a_;
    }

private:
    /** The audio plane's state (borrowed — the engine owns it). */
    detail::AudioState& state_;

    // The borrowed plugin slots.
    std::unique_ptr<plugins::IAudio3A>*       audio3a_ = nullptr;
    std::unique_ptr<plugins::ICodec>*         codec_ = nullptr;
    std::unique_ptr<plugins::IAudioReceiver>* audio_receiver_ = nullptr;
    std::unique_ptr<plugins::IBwe>*           bwe_ = nullptr;
    std::unique_ptr<plugins::IScheduler>*     scheduler_ = nullptr;
    plugins::IICETransport**                  ice_t_ = nullptr;

    // The borrowed audio bitrate scalars.
    int*                               bitrate_current_ = nullptr;
    int*                               bitrate_ceiling_ = nullptr;
    std::chrono::steady_clock::time_point* bitrate_last_step_ = nullptr;

    // The injected engine-level hooks.
    AudioErrorReporter on_error_{};
    std::function<bool()> dtls_connected_{};
    std::function<bool()> send_gate_blocked_{};
    std::function<bool()> srtp_enabled_{};
    SrtpProtector srtp_protect_{};
    std::function<void(const float*, std::size_t)> notify_frame_{};
    std::function<void(const plugins::AudioOutputFrame&)> deliver_frame_info_{};
    std::function<void(const float*, std::size_t, std::uint8_t)>
        write_to_sink_{};
    std::function<std::int64_t(std::uint32_t, std::uint32_t)>
        capture_time_us_{};
    std::function<std::uint32_t()> inbound_audio_ssrc_{};
    std::function<void(std::uint32_t)> note_inbound_frame_{};
    std::function<std::uint32_t()> peer_tmmbr_limit_{};
    std::function<void(std::int64_t)> note_audio_playout_capture_{};

    /** The engine's configuration — the collaborator's policy input. */
    const EngineConfig* config_ = nullptr;

    /** The engine's scratch buffers (the PCM / codec / RTP / SRTP buffers). */
    detail::ScratchBuffers* scratch_ = nullptr;

    /** The cross-end timeline state (ADR-017). */
    detail::TimelineState* timeline_ = nullptr;

    /** The concrete 3A fallback object (named in the .cpp only). */
    std::shared_ptr<void> concrete_3a_;
};

}  // namespace nimrtc::engine::detail
