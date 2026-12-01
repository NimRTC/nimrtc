/**
 * @file src/engine/src/audio_pipeline.hpp
 * @brief PRIVATE engine collaborator: the **audio plane's orchestration**.
 *
 * Architecture remediation plan §4.3 (D1 — engine split) and
 * `docs/plan/v1.4-plan.md` §11.4.1 **A2**: the engine's audio behaviour
 * used to live in six engine member functions spread across
 * `engine_media.cpp` — `init_audio_modules()` (the 3A / codec / receiver
 * creation and wiring), `send_audio()` (the 357-line outbound chain),
 * `on_audio_frame_decoded()` (the receive-side hand-off), the
 * bitrate-adaptation trio (`resolve_audio_bitrate_ceiling()` /
 * `maybe_update_audio_bitrate()` / `apply_audio_bitrate()`) and
 * `append_audio_stream_stats()`.
 *
 * This collaborator is the engine's **single named owner** of that
 * behaviour.  The engine class keeps its public and private method
 * signatures (they are the host-facing surface and the callback entry
 * points), but the bodies become *forwarders*.
 *
 * ## This is NOT the `nimrtc::audio3a` module
 *
 * The names are close and the difference is not:
 *
 *   - `src/modules/audio3a/` is a **module** holding *plugin
 *     implementations* — the echo canceller, the noise suppressor, the
 *     automatic gain control — reachable through the `plugins::IAudio3A`
 *     seam;
 *   - this class is the engine's **private orchestrator**: it creates
 *     and drives those plugins (and the codec, the receive pipeline,
 *     the bitrate adaptation).
 *
 * The engine deliberately does **not** include the `audio3a` module's
 * headers outside `audio_pipeline.cpp` (Layout Invariant 4 /
 * ADR-025).  If another engine file ever needs to, the design has gone
 * wrong — stop and write an ADR.
 *
 * ## The header names no concrete module type
 *
 * The header below contains no `nimrtc::audio3a::`, and no concrete
 * codec / receiver / 3A implementation.  The collaborator speaks in the
 * **plugin seams** (`plugins::IAudio3A`, `plugins::ICodec`,
 * `plugins::IAudioReceiver`) and in plain scalars.
 *
 * That discipline is the same one `rtp_packetizer.hpp` follows ("no
 * `rtp::` type in the header"), the same one `video_pipeline.hpp`
 * follows (A1's sibling), and it is what keeps a type's information
 * change from binding every file that includes this header.  The
 * concrete types are named in `audio_pipeline.cpp` only.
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
 * **references to those slots** and the create / close / reset performed
 * here writes back to the engine's copies.  This is the same
 * "参数传入" (pass-the-slot) shape the A1 `VideoPipeline` and the A4
 * `TransportManager` use.
 *
 * The adaptive-bitrate state is borrowed a third way: the three members
 * live in the engine's own private header, so this class holds
 * **pointers to them** rather than a second copy of the numbers.  Two
 * owners of one bitrate is exactly the class of bug the borrowed-state
 * discipline exists to prevent.
 *
 * ## Threading
 *
 * Not thread-safe on its own.  The engine's tick thread drives it, and
 * the callbacks it installs are the engine's own (the engine's
 * single-threaded orchestration contract, RD-6).
 */
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>
#include <vector>

#include <nimrtc/core/bytes.hpp>
#include <nimrtc/engine/engine.hpp>

#include <nimrtc/plugins/audio3a.hpp>
#include <nimrtc/plugins/audio_receiver.hpp>
#include <nimrtc/plugins/codec.hpp>
#include <nimrtc/plugins/scheduler.hpp>

namespace nimrtc::engine::detail {

struct AudioState;
struct ScratchBuffers;

/** The engine's error reporter (the engine's own `on_error_`). */
using AudioErrorReporter =
    std::function<void(std::uint32_t, std::string_view)>;

/**
 * @brief The engine's audio plane.
 *
 * The class owns the audio plane's **behaviour**.  The engine drives it;
 * it never drives the engine.
 */
class AudioPipeline {
public:
    AudioPipeline() = default;

    AudioPipeline(const AudioPipeline&)            = delete;
    AudioPipeline& operator=(const AudioPipeline&) = delete;

    // =====================================================================
    // The borrowed state and slots
    // =====================================================================
    //
    // The engine's public header cannot be changed by this slice, so the
    // plugin instances stay private members of `NimRTCEngine`.  The
    // collaborator therefore borrows *the slots* (references), not the
    // instances: the create / close / reset performed here writes back to
    // the engine's own copies.

    /** The audio plane's state (borrowed — the engine owns it). */
    void set_state(detail::AudioState& state) noexcept { state_ = &state; }

    /** The engine's 3A slot (borrowed). */
    void set_3a(std::unique_ptr<plugins::IAudio3A>& slot) noexcept {
        audio3a_ = &slot;
    }

    /** The engine's codec slot (borrowed). */
    void set_codec(std::unique_ptr<plugins::ICodec>& slot) noexcept {
        codec_ = &slot;
    }

    /** The engine's audio receiver slot (borrowed). */
    void set_receiver(std::unique_ptr<plugins::IAudioReceiver>& slot) noexcept {
        receiver_ = &slot;
    }

    /** The engine's configuration — the collaborator's policy input. */
    void set_config(const EngineConfig& config) noexcept { config_ = &config; }

    /** The engine's scratch buffers (the PCM / codec / RTP scratch). */
    void set_scratch(detail::ScratchBuffers& scratch) noexcept {
        scratch_ = &scratch;
    }

    /**
     * @brief Borrow the engine's adaptive-bitrate state.
     *
     * The three members live in the engine's own private header (the
     * public header cannot change in this slice), so the collaborator
     * drives them *in place* rather than keeping a second copy.  The
     * pointers are null until the engine binds them; every access is
     * guarded.
     */
    void set_bitrate_state(
        int* current_bps,
        int* ceiling_bps,
        std::chrono::steady_clock::time_point* last_step) noexcept {
        bitrate_current_bps_ = current_bps;
        bitrate_ceiling_bps_ = ceiling_bps;
        bitrate_last_step_ = last_step;
    }

    // =====================================================================
    // The injected engine-level hooks
    // =====================================================================
    //
    // These are the engine actions the moved bodies used to reach through
    // `this`.  They arrive as narrow callables so the collaborator knows
    // nothing about `NimRTCEngine` (the same pattern the A1
    // `VideoPipeline` uses — "参数传入").

    /** The engine's error reporter. */
    void set_error_reporter(AudioErrorReporter reporter) noexcept {
        on_error_ = std::move(reporter);
    }

    /** The engine's "the engine is open" check. */
    void set_open_check(std::function<bool()> check) noexcept {
        is_open_ = std::move(check);
    }

    /**
     * @brief The engine's DTLS-connected gate.
     *
     * The gate answers "is the crypto session Connected *and* alive".
     * The engine's hook owns the weak-pointer lock, so the collaborator
     * never sees the session handle.
     */
    void set_dtls_connected_check(std::function<bool()> check) noexcept {
        dtls_connected_ = std::move(check);
    }

    /** The engine's ICE send-gate refresh (the transport's liveness). */
    void set_ice_send_gate(std::function<void()> refresher) noexcept {
        refresh_ice_send_gate_ = std::move(refresher);
    }

    /** The engine's ICE send-blocked flag (the transport's refusal). */
    void set_ice_send_blocked(std::function<bool()> blocked) noexcept {
        ice_send_blocked_ = std::move(blocked);
    }

    /** The engine's "the SRTP context is keyed" check. */
    void set_srtp_installed_check(std::function<bool()> installed) noexcept {
        srtp_installed_ = std::move(installed);
    }

    /**
     * @brief The engine's outbound SRTP protection (one packet).
     *
     * The hook receives the plaintext packet, the SSRC and the RTP
     * timestamp, and writes the **protected** bytes into @p out (which
     * is the engine's outbound packet buffer, so the protection costs
     * no extra copy).  It answers `false` when the packet must be
     * **dropped** — there is no SRTP session for the SSRC, or the
     * protection failed.
     *
     * The hook is only consulted when the SRTP context is keyed; an
     * unkeyed context passes the plaintext through unchanged.
     */
    void set_srtp_protect(
        std::function<bool(core::ByteSpan, std::uint32_t, std::uint32_t,
                           std::vector<std::uint8_t>&)> protect) noexcept {
        protect_rtp_ = std::move(protect);
    }

    /**
     * @brief The engine's cross-end timeline origin.
     *
     * The wall clock (µs since the Unix epoch) that corresponds to a
     * monotonic reading of zero.  The abs-send-time encoder adds the
     * monotonic reading to it, and the Sender Report's NTP instant is
     * the same sum.
     */
    void set_timeline_origin(std::function<std::int64_t()> origin_us) noexcept {
        timeline_origin_us_ = std::move(origin_us);
    }

    /**
     * @brief The engine's negotiated outbound abs-send-time extension id.
     *
     * RFC 5285 §6 negotiates the id per direction, so the value is the
     * engine's, not a constant.  0 means "emit no abs-send-time".
     */
    void set_abs_send_time_ext_id(
        std::function<std::uint16_t()> ext_id) noexcept {
        abs_send_time_ext_id_ = std::move(ext_id);
    }

    /** The engine's outbound transport (the direct, scheduler-less path). */
    void set_packet_sender(
        std::function<std::uint32_t(plugins::BufferView)> sender) noexcept {
        send_packet_ = std::move(sender);
    }

    /**
     * @brief The engine's scheduler (the priority-drain path).
     *
     * The provider is a *lookup* rather than a pointer because the
     * scheduler is created during `open()`, after the collaborator has
     * been wired.  The lookup is evaluated per packet.
     */
    void set_scheduler_provider(
        std::function<plugins::IScheduler*()> provider) noexcept {
        scheduler_provider_ = std::move(provider);
    }

    /** The engine's host-facing legacy PCM tap. */
    void set_frame_notifier(
        std::function<void(const float*, std::size_t)> notifier) noexcept {
        notify_frame_ = std::move(notifier);
    }

    /** The engine's host-facing detailed frame callback. */
    void set_frame_info_notifier(
        std::function<void(const plugins::AudioOutputFrame&)> notifier) noexcept {
        notify_frame_info_ = std::move(notifier);
    }

    /** The engine's playback-device write (the D1 device path). */
    void set_sink_writer(
        std::function<void(const float*, std::size_t, std::uint16_t)> writer)
        noexcept {
        write_to_sink_ = std::move(writer);
    }

    /**
     * @brief The engine's inbound frame attribution (the source counter).
     *
     * The hook receives the SSRC the frame came from, so the engine's
     * inbound bookkeeping stays the engine's business.
     */
    void set_inbound_frame_recorder(
        std::function<void(std::uint32_t)> rec) noexcept {
        note_inbound_frame_ = std::move(rec);
    }

    /** The inbound audio SSRC the engine is currently receiving on. */
    void set_inbound_ssrc_lookup(
        std::function<std::uint32_t()> lookup) noexcept {
        inbound_ssrc_ = std::move(lookup);
    }

    /**
     * @brief The engine's cross-end capture-instant reconstruction.
     *
     * The hook answers "when was the peer's frame captured?" for a given
     * (SSRC, RTP timestamp) pair, or 0 when the timeline has not
     * reconstructed it yet.
     */
    void set_capture_time_lookup(
        std::function<std::int64_t(std::uint32_t, std::uint32_t)> lookup)
        noexcept {
        capture_time_lookup_ = std::move(lookup);
    }

    /** The engine's playout capture-instant recorder (the render clock). */
    void set_playout_capture_recorder(
        std::function<void(std::int64_t)> recorder) noexcept {
        playout_capture_us_ = std::move(recorder);
    }

    /** The engine's BWE estimate (the bitrate adaptation's input). */
    void set_bwe_estimate(std::function<std::uint32_t()> estimate) noexcept {
        bwe_estimate_ = std::move(estimate);
    }

    /** The engine's peer's TMMBR limit (RFC 5104 §4.2.1.2). */
    void set_peer_tmmbr_limit(
        std::function<std::uint32_t()> limit) noexcept {
        peer_tmmbr_limit_ = std::move(limit);
    }

    // =====================================================================
    // The behaviour
    // =====================================================================

    /**
     * @brief Create and wire every audio subsystem.
     *
     * The one call that used to be `NimRTCEngine::init_audio_modules()`.
     * It is split into the subsystem methods below so each one owns a
     * single concern; this method is the *sequence*.
     */
    void init() noexcept;

    /**
     * @brief Release the resources the collaborator owns outright.
     *
     * The *plugin slots* are the engine's, so the engine closes and
     * resets them; the only thing the collaborator owns is the concrete
     * 3A fallback it created when no 3A plugin was registered.
     */
    void release_fallback() noexcept;

    /**
     * @brief The outbound path: PCM → 3A → encode → RTP → transport.
     *
     * The whole chain, including the DTLS gate, the ICE send gate, the
     * frame accumulator and the Sender-Report accounting.
     *
     * @return 0 on success, or the engine error code that rejected the
     *         block.
     */
    std::uint32_t send(const float* pcm_samples,
                       std::size_t num_samples) noexcept;

    /**
     * @brief The receive-side hand-off (the decoded frame).
     *
     * The 3A render reference, the host's legacy tap, the detailed
     * frame callback and the playback-device write all happen here, in
     * that order — the order is load-bearing (the render reference must
     * reach the 3A before the frame is played).
     */
    void on_frame_decoded(const plugins::AudioOutputFrame& frame) noexcept;

    /** The configured bitrate ceiling (the codec's starting rate). */
    int resolve_bitrate_ceiling() const noexcept;

    /** The bitrate adaptation step (the BWE-driven reconfigure). */
    void maybe_update_bitrate() noexcept;

    /** Push a new bitrate into the running encoder (in-place). */
    void apply_bitrate(int target, int current, std::uint32_t bwe_bps,
                       std::uint32_t peer_limit) noexcept;

    /** The audio stream's per-stream statistics (plan Track S / S4). */
    void append_stream_stats(std::vector<AudioStreamStats>& out) const noexcept;

    // =====================================================================
    // The subsystem steps (the split of `init_audio_modules()`)
    // =====================================================================

    /** The 3A plugin (and the null fallback when it is missing). */
    void init_3a() noexcept;

    /** The codec plugin (and the encoder's starting bitrate). */
    void init_codec() noexcept;

    /** The receive pipeline (the decoder lookup and the receiver). */
    void init_receiver() noexcept;

    // =====================================================================
    // The outbound chain's steps (the split of `send_audio()`)
    // =====================================================================

    /**
     * @brief The gate the outbound path must pass.
     *
     * Both gates are checked **here**, on the media path, and not only
     * in the engine's tick:
     *
     *   - the DTLS session must be `Connected` — otherwise RTP would
     *     reach the peer over plaintext UDP (no SRTP key), or into a
     *     half-open session the peer already tore down;
     *   - the transport must not be blocked — the DTLS session stays
     *     `Connected` after the ICE consent freshness expires, so the
     *     crypto check alone would let the audio keep being encoded for
     *     a transport that refuses every packet.
     *
     * The ICE gate is **refreshed** here rather than only in `tick()`:
     * the host's call thread is where the media is produced, and a gate
     * that only the engine thread can update would leave a window in
     * which the media path sees a stale "connected".
     *
     * @return true when the packet may go out.
     */
    bool outbound_gate_open() noexcept;

    /** The 3A's capture stage (the in-place PCM processing). */
    void process_capture(float* pcm, std::size_t num_samples) noexcept;

    /**
     * @brief Encode and emit one RTP packet.
     *
     * @return 0 on success, or the transport's error code.
     */
    std::uint32_t emit_frame(const float* frame_pcm,
                             std::size_t frame_samples) noexcept;

    /**
     * @brief The SRTP protection and the hand-off to the transport.
     *
     * Two paths, both present: with a scheduler the packet is queued
     * for the priority drain, without one it goes straight to the
     * transport.  The outbound buffer comes from the scheduler's packet
     * pool, so the steady-state send path performs no heap allocation.
     */
    std::uint32_t protect_and_send(core::ByteSpan payload,
                                    std::uint32_t ssrc,
                                    std::uint32_t timestamp) noexcept;

private:
    /** The audio plane's state (borrowed). */
    detail::AudioState* state_ = nullptr;

    // The borrowed plugin slots.
    std::unique_ptr<plugins::IAudio3A>*       audio3a_ = nullptr;
    std::unique_ptr<plugins::ICodec>*         codec_ = nullptr;
    std::unique_ptr<plugins::IAudioReceiver>* receiver_ = nullptr;

    /**
     * The concrete 3A fallback, held **type-erased**.
     *
     * The header may not name a concrete `nimrtc::audio3a::` type, so
     * the fallback travels as a `std::shared_ptr<void>` — the concrete
     * deleter is preserved by the conversion, so the object is destroyed
     * exactly once.  The concrete type is named in `audio_pipeline.cpp`.
     */
    std::shared_ptr<void> audio3a_fallback_;

    // The borrowed adaptive-bitrate state (the engine's own members).
    int* bitrate_current_bps_ = nullptr;
    int* bitrate_ceiling_bps_ = nullptr;
    std::chrono::steady_clock::time_point* bitrate_last_step_ = nullptr;

    // The injected engine-level hooks.
    AudioErrorReporter on_error_{};
    std::function<bool()> is_open_{};
    std::function<bool()> dtls_connected_{};
    std::function<void()> refresh_ice_send_gate_{};
    std::function<bool()> ice_send_blocked_{};
    std::function<bool()> srtp_installed_{};
    std::function<bool(core::ByteSpan, std::uint32_t, std::uint32_t,
                       std::vector<std::uint8_t>&)>
        protect_rtp_{};
    std::function<std::int64_t()> timeline_origin_us_{};
    std::function<std::uint16_t()> abs_send_time_ext_id_{};
    std::function<std::uint32_t(plugins::BufferView)> send_packet_{};
    std::function<plugins::IScheduler*()> scheduler_provider_{};
    std::function<void(const float*, std::size_t)> notify_frame_{};
    std::function<void(const plugins::AudioOutputFrame&)> notify_frame_info_{};
    std::function<void(const float*, std::size_t, std::uint16_t)> write_to_sink_{};
    std::function<void(std::uint32_t)> note_inbound_frame_{};
    std::function<std::uint32_t()> inbound_ssrc_{};
    std::function<std::int64_t(std::uint32_t, std::uint32_t)> capture_time_lookup_{};
    std::function<void(std::int64_t)> playout_capture_us_{};
    std::function<std::uint32_t()> bwe_estimate_{};
    std::function<std::uint32_t()> peer_tmmbr_limit_{};

    /** The engine's configuration — the collaborator's policy input. */
    const EngineConfig* config_ = nullptr;

    /** The engine's scratch buffers (the PCM / codec / RTP scratch). */
    detail::ScratchBuffers* scratch_ = nullptr;

    /** Report an error through the engine's reporter. */
    void report(std::uint32_t code, std::string_view message) const noexcept {
        if (on_error_) on_error_(code, message);
    }

    /** The encoder's current bitrate (the adaptation's "current"). */
    int current_bitrate() const noexcept {
        return bitrate_current_bps_ ? *bitrate_current_bps_ : 0;
    }

    /** The encoder's configured ceiling (the adaptation's "ceiling"). */
    int ceiling_bitrate() const noexcept {
        return bitrate_ceiling_bps_ ? *bitrate_ceiling_bps_ : 0;
    }
};

}  // namespace nimrtc::engine::detail
