/**
 * @file src/engine/src/video_pipeline.hpp
 * @brief PRIVATE engine collaborator: the **video plane's orchestration**.
 *
 * Architecture remediation plan §4.3 (D1 — engine split) and
 * `docs/plan/v1.4-plan.md` §11.4.1 **A1**: the engine's video behaviour
 * used to live in one 1329-line function (`init_video_plugins()` in
 * `engine_media.cpp`) that created and wired **at least ten** mutually
 * unrelated subsystems in one function body — the quality-statistics
 * sink, the receive-side feedback bound, the capture device, the shared
 * GPU device, the video sink, the bitrate controller, the video source,
 * the video codec, the receiver / sender / RTX stream, and the whole
 * pipeline callback wiring.
 *
 * This collaborator is the engine's **single named owner** of that
 * behaviour.  The engine class keeps its public and private method
 * signatures (they are the host-facing surface and the callback entry
 * points), but the bodies become *forwarders*.
 *
 * ## This is NOT the `nimrtc::video_pipeline` module
 *
 * The names are close and the difference is not:
 *
 *   - `src/modules/video_pipeline/` is a **module** holding *plugin
 *     implementations* — `VideoReceiver` / `VideoSender`, the RTP
 *     packetisation side, reachable through the
 *     `plugins::IVideoReceiver` / `plugins::IVideoSender` seams.
 *   - this class is the engine's **private orchestrator**: it creates
 *     and drives those plugins (and the codec, the source, the sink,
 *     the capture device, the bitrate controller).
 *
 * The engine deliberately does **not** include the `video_pipeline`
 * module's headers (Layout Invariant 4).  If an implementation ever
 * needs to, the design has gone wrong — stop and write an ADR.
 *
 * ## The header names no concrete module type
 *
 * The header below contains no `nimrtc::video_frame::`, no
 * `nimrtc::video_sdp_attributes::`, no `nimrtc::video_stats::` and no
 * concrete codec / sender / receiver / sink implementation.  The
 * collaborator speaks in the **plugin seams** (`plugins::IVideoSource`,
 * `plugins::IVideoSink`, `plugins::IVideoReceiver`, `plugins::IVideoSender`,
 * `plugins::IVideoCapture`, `plugins::IVideoEncoder`,
 * `plugins::IVideoDecoder`, `plugins::IVideoBitrateController`) and in
 * plain scalars.
 *
 * That discipline is the same one `rtp_packetizer.hpp` follows ("no
 * `rtp::` type in the header"), and it is what keeps a type's
 * information change from binding every file that includes this header.
 * The concrete types are named in `video_pipeline.cpp` only.
 *
 * ## The state is borrowed, not owned
 *
 * `detail::VideoState` (see `engine_video_state.hpp`) already owns the
 * video plane's *state*.  This class holds a **reference** to it — it
 * does not copy it and does not take ownership.  Two owners of the same
 * state would be a class of bug with a notification attached, and the
 * state header is already the right home for it.
 *
 * The plugin slots are borrowed the same way: the engine owns the
 * `unique_ptr`s (they are private members of `NimRTCEngine`, and the
 * public header cannot be changed by this slice), so this class holds
 * **references to those slots** and the create / close / reset performed
 * here writes back to the engine's copies.  This is the same "参数传入"
 * (pass-the-slot) shape the A4 `TransportManager` uses.
 *
 * ## Threading
 *
 * Not thread-safe on its own.  The engine's tick thread drives it, and
 * the callbacks it installs are the engine's own (the engine's single
 * -threaded orchestration contract, RD-6).
 */
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include <nimrtc/engine/engine.hpp>

#include <nimrtc/plugins/scheduler.hpp>
#include <nimrtc/plugins/video_bitrate_controller.hpp>
#include <nimrtc/plugins/video_capture.hpp>
#include <nimrtc/plugins/video_codec.hpp>
#include <nimrtc/plugins/video_codec_view.hpp>
#include <nimrtc/plugins/video_pipeline.hpp>
#include <nimrtc/plugins/video_sink.hpp>
#include <nimrtc/plugins/video_source.hpp>

namespace nimrtc::engine::detail {

struct VideoState;
struct ScratchBuffers;

/** The engine's error reporter (the engine's own `on_error_`). */
using VideoErrorReporter = std::function<void(std::uint32_t, std::string_view)>;

/** The engine's resolved sink configuration (the engine's own policy). */
using VideoSinkConfigResolver = std::function<plugins::VideoSinkConfig()>;

/**
 * @brief The engine's video plane.
 *
 * The class owns the video plane's **behaviour**.  The engine drives it;
 * it never drives the engine.
 */
class VideoPipeline {
public:
    VideoPipeline() = default;

    VideoPipeline(const VideoPipeline&)            = delete;
    VideoPipeline& operator=(const VideoPipeline&) = delete;

    // =====================================================================
    // The borrowed state and slots
    // =====================================================================
    //
    // The engine's public header cannot be changed by this slice, so the
    // plugin instances stay private members of `NimRTCEngine`.  The
    // collaborator therefore borrows *the slots* (references), not the
    // instances: the create / close / reset performed here writes back to
    // the engine's own copies.

    /** The video plane's state (borrowed — the engine owns it). */
    void set_state(detail::VideoState& state) noexcept { state_ = &state; }

    /** The engine's video source slot (borrowed). */
    void set_source(std::unique_ptr<plugins::IVideoSource>& slot) noexcept {
        source_ = &slot;
    }

    /** The engine's video sink slot (borrowed). */
    void set_sink(std::unique_ptr<plugins::IVideoSink>& slot) noexcept {
        sink_ = &slot;
    }

    /** The engine's video receiver slot (borrowed). */
    void set_receiver(std::unique_ptr<plugins::IVideoReceiver>& slot) noexcept {
        receiver_ = &slot;
    }

    /** The engine's video sender slot (borrowed). */
    void set_sender(std::unique_ptr<plugins::IVideoSender>& slot) noexcept {
        sender_ = &slot;
    }

    /** The engine's capture-device slot (borrowed). */
    void set_capture(std::unique_ptr<plugins::IVideoCapture>& slot) noexcept {
        capture_ = &slot;
    }

    /** The engine's video bitrate-controller slot (borrowed). */
    void set_bitrate_controller(
        std::unique_ptr<plugins::IVideoBitrateController>& slot) noexcept {
        bitrate_controller_ = &slot;
    }

    /** The engine's video encoder half (borrowed). */
    void set_encoder(std::shared_ptr<plugins::IVideoEncoder>& slot) noexcept {
        encoder_ = &slot;
    }

    /** The engine's video decoder half (borrowed). */
    void set_decoder(std::shared_ptr<plugins::IVideoDecoder>& slot) noexcept {
        decoder_ = &slot;
    }

    /** The engine's borrowed combined-codec view (borrowed). */
    void set_codec_view(
        std::unique_ptr<plugins::VideoCodecView>& slot) noexcept {
        codec_view_ = &slot;
    }

    /** The engine's negotiated sink-backend string (borrowed). */
    void set_sink_backend(std::string& slot) noexcept {
        sink_backend_ = &slot;
    }

    /** The engine's sink-degradation reason string (borrowed). */
    void set_sink_backend_reason(std::string& slot) noexcept {
        sink_backend_reason_ = &slot;
    }

    // =====================================================================
    // The injected engine-level hooks
    // =====================================================================
    //
    // These are the engine actions the moved bodies used to reach through
    // `this`.  They arrive as narrow callables so the collaborator knows
    // nothing about `NimRTCEngine` (the same pattern the A4
    // `TransportManager` uses — "参数传入").

    /** The engine's error reporter. */
    void set_error_reporter(VideoErrorReporter reporter) noexcept {
        on_error_ = std::move(reporter);
    }

    /** The engine's freeze accounting (Plan J6 / S7). */
    void set_freeze_notifier(
        std::function<void(std::int64_t)> notifier) noexcept {
        note_freeze_ = std::move(notifier);
    }

    /** The engine's ref-frame timeline registry (v1.1 T1). */
    void set_ref_frame_recorder(
        std::function<void(std::uint64_t, std::int64_t)> recorder) noexcept {
        record_ref_frame_ = std::move(recorder);
    }

    /** The engine's render clock (remote-desktop plan E5). */
    void set_render_sync(
        std::function<bool(std::int64_t, std::int64_t*)> sync) noexcept {
        apply_render_sync_ = std::move(sync);
    }

    /** The engine's displayed-frame record (remote-desktop plan E9). */
    void set_displayed_frame_recorder(
        std::function<void(std::int64_t, std::uint32_t)> recorder) noexcept {
        note_displayed_frame_ = std::move(recorder);
    }

    /** The engine's QoE presented-frame accounting (Plan J3). */
    void set_presented_frame_recorder(
        std::function<void(std::int64_t, std::uint32_t, double)> recorder)
        noexcept {
        note_frame_presented_ = std::move(recorder);
    }

    /** The engine's QoE dropped-frame accounting (Plan J3). */
    void set_dropped_frame_notifier(
        std::function<void(std::uint64_t)> notifier) noexcept {
        note_frame_dropped_ = std::move(notifier);
    }

    /** The engine's sharpness proxy (Plan J3). */
    void set_sharpness_notifier(
        std::function<double(const std::uint8_t*, std::uint32_t,
                            std::uint32_t, std::uint32_t)> notifier)
        noexcept {
        note_sharpness_ = std::move(notifier);
    }

    /** The engine's video feedback queue (the RTCP bytes' carrier). */
    void set_feedback_queuer(
        std::function<void(const plugins::VideoFeedbackReport&)> queuer)
        noexcept {
        queue_feedback_ = std::move(queuer);
    }

    /** The engine's decode-failure key-frame request (the PLI door). */
    void set_keyframe_requester(std::function<void()> requester) noexcept {
        request_keyframe_ = std::move(requester);
    }

    /** The engine's capture-device GPU callback wiring (plan B10). */
    void set_gpu_callback_wirer(std::function<void()> wirer) noexcept {
        wire_gpu_callback_ = std::move(wirer);
    }

    /** The engine's extra-stream teardown (remote-desktop plan H1/H2). */
    void set_extra_stream_closer(std::function<void()> closer) noexcept {
        shutdown_extra_streams_ = std::move(closer);
    }

    /** The engine's outbound video packet path (RTP + SRTP + scheduler). */
    void set_packet_sender(
        std::function<void(plugins::BufferView, std::uint32_t, std::uint16_t,
                           bool, std::uint8_t, std::uint32_t,
                           plugins::Priority, bool)> sender) noexcept {
        send_packet_ = std::move(sender);
    }

    /** The engine's host-facing decoded-frame callback (NAL delivery). */
    void set_frame_notifier(
        std::function<void(const std::uint8_t*, std::size_t, bool)> notifier)
        noexcept {
        notify_frame_ = std::move(notifier);
    }

    /** The engine's cross-end capture timestamp (ADR-017). */
    void set_capture_time_lookup(
        std::function<std::int64_t(std::uint32_t, std::uint32_t)> lookup)
        noexcept {
        capture_time_us_ = std::move(lookup);
    }

    /** The engine's configuration — the collaborator's policy input. */
    void set_config(const EngineConfig& config) noexcept { config_ = &config; }

    /** The engine's scratch buffers (the staging and encode buffers). */
    void set_scratch(detail::ScratchBuffers& scratch) noexcept {
        scratch_ = &scratch;
    }

    /** The engine's resolved sink configuration (the engine's own policy). */
    void set_sink_config_resolver(VideoSinkConfigResolver resolver) noexcept {
        sink_config_resolver_ = std::move(resolver);
    }

    /** The engine's inbound frame attribution (the source counter). */
    void set_inbound_frame_recorder(std::function<void(std::uint32_t)> rec) noexcept {
        note_inbound_frame_ = std::move(rec);
    }

    // =====================================================================
    // The behaviour
    // =====================================================================

    /**
     * @brief Create and wire every video subsystem.
     *
     * The one call that used to be `NimRTCEngine::init_video_plugins()`.
     * It is split into the subsystem methods below so each one owns a
     * single concern; this method is the *sequence*.
     *
     * @return 0 on success, or the engine error code that aborted the
     *         open (the same values the engine's `open()` used to see).
     */
    std::uint32_t init() noexcept;

    /** Tear every video subsystem down. */
    void shutdown() noexcept;

    /** The sink-selection ladder ("auto" resolution and its degrade). */
    void resolve_auto_sink() noexcept;

    /** Install the fallback sink and record why. */
    void degrade_sink(std::string_view fallback_id,
                      std::string_view reason) noexcept;

    /** Replace the video sink at runtime (the host-facing entry point). */
    void set_video_sink(std::unique_ptr<plugins::IVideoSink> sink) noexcept;

    /** Replace the video source at runtime (the host-facing entry point). */
    void set_video_source(
        std::unique_ptr<plugins::IVideoSource> source) noexcept;

    /** Start the video source (the host-facing entry point). */
    plugins::Status start_source() noexcept;

    /** Stop the video source (the host-facing entry point). */
    void stop_source() noexcept;

    /**
     * @brief Push the encoder's parameter set (Plan B12 / B13).
     *
     * The engine computes the parameters in one place and pushes them
     * here; the codec is the only party that ever sees them.
     */
    void apply_encoder_params(const plugins::VideoSourceFrame& frame) noexcept;

    /** Push an already-encoded frame onto the outbound path. */
    plugins::Status push_encoded_frame(
        const plugins::EncodedVideoFrame& encoded,
        std::uint32_t rtp_timestamp,
        std::uint32_t frame_seq,
        std::int64_t capture_ts_us) noexcept;

    /**
     * @brief Encode a source frame and send it (the outbound path).
     *
     * This is the whole "capture → encode → packetize" chain: the
     * parameter set is pushed, the picture is staged (or handed to the
     * hardware encoder zero-copy), and the encoded frame goes onto the
     * outbound path.
     */
    plugins::Status encode_and_send_frame(
        const plugins::VideoSourceFrame& frame) noexcept;

    /** Present a decoded GPU surface through the sink. */
    plugins::Status render_decoded_gpu_frame(
        const plugins::EncodedVideoFrame& enc,
        std::int64_t capture_ts_us,
        std::int64_t present_at_us) noexcept;

    /** Apply the negotiated RTX state to the receiver and the sender. */
    void apply_negotiated_rtx() noexcept;

    /** Wire the default stream's sender packet callback. */
    void wire_default_sender() noexcept;

    /** Wire the sender's RFC 4588 retransmission callback. */
    void wire_rtx_sender() noexcept;

    /** The negotiated codec family, resolved once at `init()` time. */
    int codec_family() const noexcept { return codec_family_; }

    /**
     * @brief The error code that aborted `init()`, or 0.
     *
     * A fatal init failure (a missing sink backend, an unusable bitrate
     * controller, an unparsable codec preference) tears the video plane
     * down and reports the code; the engine's `open()` turns it into the
     * session's failure code.
     */
    std::uint32_t fatal_error() const noexcept { return fatal_rc_; }

    // =====================================================================
    // The subsystem steps (the split of `init_video_plugins()`)
    // =====================================================================

    /** The quality-statistics sink and the receive-side feedback bound. */
    void init_quality_and_feedback() noexcept;

    /** The capture device and the shared GPU device. */
    void init_capture_device() noexcept;

    /** The video sink (the "auto" ladder and the explicit ids). */
    void init_sink() noexcept;

    /** The video bitrate controller (the ladder). */
    void init_bitrate_controller() noexcept;

    /** The video source. */
    void init_source() noexcept;

    /** The video codec (the split encoder / decoder and the fallback). */
    void init_codec() noexcept;

    /** The receiver and the sender (and the RTX wiring). */
    void init_receiver_sender() noexcept;

    /** Decide the decoded-frame delivery path (GPU surface or CPU staging). */
    void decide_render_path() noexcept;

    /** Wire the pipeline callbacks (the send and the receive paths). */
    void wire_callbacks() noexcept;

    /**
     * @brief The receive pipeline's assembled-frame callback.
     *
     * The receiver hands the engine every frame it reassembled; this
     * method decodes it, renders it, and fires the host's NAL callback.
     */
    void on_assembled_frame(const plugins::EncodedVideoFrame& enc) noexcept;

private:
    /** The video plane's state (borrowed). */
    detail::VideoState* state_ = nullptr;

    // The borrowed plugin slots.
    std::unique_ptr<plugins::IVideoSource>*         source_ = nullptr;
    std::unique_ptr<plugins::IVideoSink>*           sink_ = nullptr;
    std::unique_ptr<plugins::IVideoReceiver>*       receiver_ = nullptr;
    std::unique_ptr<plugins::IVideoSender>*         sender_ = nullptr;
    std::unique_ptr<plugins::IVideoCapture>*        capture_ = nullptr;
    std::unique_ptr<plugins::IVideoBitrateController>* bitrate_controller_ =
        nullptr;
    std::shared_ptr<plugins::IVideoEncoder>*        encoder_ = nullptr;
    std::shared_ptr<plugins::IVideoDecoder>*        decoder_ = nullptr;
    std::unique_ptr<plugins::VideoCodecView>*       codec_view_ = nullptr;

    // The borrowed negotiated-backend strings.
    std::string* sink_backend_ = nullptr;
    std::string* sink_backend_reason_ = nullptr;

    // The injected engine-level hooks.
    VideoErrorReporter on_error_{};
    std::function<void(std::int64_t)> note_freeze_{};
    std::function<void(std::uint64_t, std::int64_t)> record_ref_frame_{};
    std::function<bool(std::int64_t, std::int64_t*)> apply_render_sync_{};
    std::function<void(std::int64_t, std::uint32_t)> note_displayed_frame_{};
    std::function<void(std::int64_t, std::uint32_t, double)>
        note_frame_presented_{};
    std::function<void(std::uint64_t)> note_frame_dropped_{};
    std::function<double(const std::uint8_t*, std::uint32_t, std::uint32_t,
                         std::uint32_t)>
        note_sharpness_{};
    std::function<void(const plugins::VideoFeedbackReport&)> queue_feedback_{};
    std::function<void()> request_keyframe_{};
    std::function<void()> wire_gpu_callback_{};
    std::function<void()> shutdown_extra_streams_{};
    std::function<void(plugins::BufferView, std::uint32_t, std::uint16_t, bool,
                       std::uint8_t, std::uint32_t, plugins::Priority, bool)>
        send_packet_{};
    std::function<void(const std::uint8_t*, std::size_t, bool)> notify_frame_{};
    std::function<std::int64_t(std::uint32_t, std::uint32_t)>
        capture_time_us_{};
    std::function<void(std::uint32_t)> note_inbound_frame_{};
    VideoSinkConfigResolver sink_config_resolver_{};

    /** The engine's configuration — the collaborator's policy input. */
    const EngineConfig* config_ = nullptr;

    /** The engine's scratch buffers (the staging and encode buffers). */
    detail::ScratchBuffers* scratch_ = nullptr;

    /** The negotiated codec family, resolved once at `init()` time. */
    int codec_family_ = 0;
    /** The error code that aborted `init()`, or 0 when it succeeded. */
    std::uint32_t fatal_rc_ = 0;

    /** The codec's GPU context, carried from the capture step. */
    plugins::GpuContext capture_gpu_context_{};

    /** Report an error through the engine's reporter. */
    void report(std::uint32_t code, std::string_view message) const noexcept {
        if (on_error_) on_error_(code, message);
    }

    /** The engine's resolved sink configuration (the engine's own policy). */
    plugins::VideoSinkConfig resolve_sink_config() const noexcept;

    /** Record a fatal init failure (the first one wins). */
    void fail(std::uint32_t code) noexcept {
        if (fatal_rc_ == 0) fatal_rc_ = code;
    }

    /** The codec family resolved for this session. */
    void set_codec_family(int family) noexcept { codec_family_ = family; }
};

}  // namespace nimrtc::engine::detail
