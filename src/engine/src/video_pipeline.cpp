/**
 * @file src/engine/src/video_pipeline.cpp
 * @brief PRIVATE engine collaborator: the **video plane's orchestration**.
 *
 * The implementation of `detail::VideoPipeline` (see `video_pipeline.hpp`
 * for the shape and the rationale).  This TU is the **one** place the
 * engine names the video plane's concrete vocabulary:
 *
 *   - `nimrtc::video_frame::` — the decoded frame's layout and the GPU
 *     surface types (the engine stages into them and reads them back);
 *   - `nimrtc::video_sdp_attributes::` — the codec format parameters;
 *   - `nimrtc::video_stats::` — the quality counters (through the
 *     bridge).
 *
 * The **header** names none of them, so a change to any of those modules
 * does not bind every file that includes `video_pipeline.hpp`.
 *
 * `tools/check_engine_layering.py` enforces the concentration: the
 * `video_frame::` symbols below may be named in this file only.
 */

#include "video_pipeline.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include <nimrtc/core/engine_errors.hpp>
#include <nimrtc/core/log.hpp>
#include <nimrtc/engine/pal/engine_plugin_resolver.hpp>
#include <nimrtc/engine/pal/make_plugin.hpp>
#include <nimrtc/video_frame/frame.hpp>

#include "engine_device_policy.hpp"
#include "engine_feedback_guard.hpp"
#include "engine_render_policy.hpp"
#include "engine_scratch.hpp"
#include "engine_video_params.hpp"
#include "engine_video_staging.hpp"
#include "engine_video_state.hpp"
#include "video_codec_config.hpp"
#include "video_render_path.hpp"

namespace nimrtc::engine::detail {

namespace {

/** The engine's monotonic clock, in microseconds. */
std::int64_t steady_now_us() noexcept {
    return static_cast<std::int64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            core::SteadyClock::now().time_since_epoch()).count());
}

}  // anonymous namespace

// ---------------------------------------------------------------------------
// The sink configuration — the engine's own policy, reached through a hook
// ---------------------------------------------------------------------------

plugins::VideoSinkConfig VideoPipeline::resolve_sink_config() const noexcept {
    if (sink_config_resolver_) return sink_config_resolver_();
    return plugins::VideoSinkConfig{};
}

// ---------------------------------------------------------------------------
// The sequence — the split of `init_video_plugins()`
// ---------------------------------------------------------------------------

std::uint32_t VideoPipeline::init() noexcept {
    // PHASE 1 — create all plugins (order: sink, source, receiver, sender,
    // codec).  The 5-step factory dance for each plugin is consolidated
    // into pal::make_plugin() (PAL Slice 1.5); see make_plugin.hpp.
    // PHASE 2 — wire pipeline callbacks (down below the make_plugin
    // blocks).  Splitting the function into two phases ensures that by
    // the time any callback fires, every plugin slot is already filled.

    // The latch is cleared HERE, at the entry, and not only in
    // `shutdown()`.
    //
    // `fail()` is a **sticky** latch: it records the first fatal error
    // and nothing else clears it.  That is right within one `init()`
    // (the first failure wins and the rest of the sequence is skipped),
    // but it was wrong across `init()` calls: the engine's `open()` may
    // be retried after a failed attempt — `open()` leaves `state_` at
    // `kConstructed` when it fails, so the retry is allowed — and the
    // stale code from the previous attempt was then read as if it were
    // this attempt's verdict.
    //
    // The symptom was a permanently unopenable instance: the second
    // `open()` rebuilt the capture device (the `shutdown()` in the
    // failing path had reset the slot, so `init_capture_device()`'s
    // `!*capture_` guard let it through) and *then* returned the stale
    // code — leaking the device it had just opened, because the early
    // return is not a `fail()` path and so does not run `shutdown()`.
    //
    // Clearing the latch here makes each `init()` attempt independent:
    // a failed attempt leaves nothing behind for the next one.
    fatal_rc_ = 0;

    init_quality_and_feedback();

    // The capture device and the shared GPU context.  The capture device
    // cannot be created earlier than the codec: the zero-copy seam needs
    // the device's GPU context to open the encoder's session on the *same*
    // device.
    init_capture_device();

    init_sink();
    if (fatal_rc_ != 0) return fatal_rc_;

    init_bitrate_controller();
    if (fatal_rc_ != 0) return fatal_rc_;

    init_source();

    // The codec is created FIRST (before the receiver and the sender),
    // because the receiver and the sender need to know *which* codec
    // family the session uses: their configs carry a `VideoCodecKind`
    // that selects the packetizer / depacketizer, and their payload
    // type has to match the codec's own.
    init_codec();
    if (fatal_rc_ != 0) return fatal_rc_;

    init_receiver_sender();
    if (fatal_rc_ != 0) return fatal_rc_;

    decide_render_path();

    // PHASE 2 — wire all pipeline callbacks (all plugins now exist).
    wire_callbacks();

    return plugins::kOk;
}

// ---------------------------------------------------------------------------
// The quality sink and the receive-side feedback bound
// ---------------------------------------------------------------------------

void VideoPipeline::init_quality_and_feedback() noexcept {
    // ---- Video quality statistics sink (Phase 4.2 / D2) ------------------
    //
    // The sink is the *single* owner of the per-stream quality counters
    // (frames, bytes, bitrate EMA, freeze detection, QP accumulation,
    // drop attribution).  Before this wiring the module was a complete,
    // tested implementation that no engine ever loaded — the worst state
    // a module can be in ("the feature exists, so it must work").
    //
    // The sink is created here (not in the constructor) so a session
    // that never touches video does not pay for it, and so a re-open()
    // starts from a clean slate.
    state_->video_stats.ensure_created();

    // ---- The receive-side feedback bound (v1.3 plan Q4 / video plan T2) ---
    //
    // The guard's bounds come from the host's configuration, so a host
    // that knows its peer is on a fast link can tighten the key-frame
    // rate, and a host debugging the receive path can lift it.  The
    // defaults are the ones the acceptance test pins.
    {
        detail::FeedbackGuard::Config fb{};
        fb.min_pli_interval_us = config_->video_feedback_min_pli_interval_us;
        fb.max_nack_seqs       = config_->video_feedback_max_nack_seqs;
        fb.max_report_age_us   = config_->video_feedback_max_report_age_us;
        state_->feedback_guard.set_config(fb);
    }

    // Plan J6 / S7: the freeze *finding* and the freeze *accounting* live
    // in two different modules -- the `video_stats` sink owns the
    // definition of a freeze (the threshold and the idle detection),
    // and the `rd_qoe` collector owns the metric a host reads in
    // `Stats::qoe`.  The engine is the only party that sees both, so it
    // is the courier between them.
    //
    // Without this wiring the sink counted the freezes and the QoE
    // snapshot's `freeze_count` / `freeze_total_ms` / `freeze_ratio`
    // stayed at zero -- a metric that is measured and then never
    // published.
    state_->video_stats.set_freeze_callback(
        [this](std::int64_t duration_ms) {
            if (note_freeze_) note_freeze_(duration_ms);
        });

    // Remote-desktop plan H1: the video stream set's clock starts with
    // the session, so the per-stream rates (H4) are measured against a
    // well-defined origin from the first frame on.
    state_->video_streams.mark_started(steady_now_us());

    // Remote-desktop plan D5: the profile may declare the *default*
    // stream's share.  The declaration is applied here — at open(), when
    // the default stream becomes real — and `set_video_stream_weight()`
    // overrides it afterwards.
    //
    // A weight of 0 for the default stream is refused for the same
    // reason `set_video_stream_weight()` refuses it: the default stream
    // is the session's primary video path, and a host that wants it to
    // sit out must remove the video path, not mute it.
    {
        const auto declared = config_->video_stream_weights.find(
            std::string(detail::kDefaultVideoStreamId));
        if (declared != config_->video_stream_weights.end() &&
            declared->second > 0) {
            state_->video_streams.default_weight = declared->second;
        }
    }

    // ---- Our RTCP feedback SSRC (v1.1 Q3) ---------------------------------
    //
    // RFC 3550 §6.1 identifies the sender of an RTCP packet by its SSRC.
    // The feedback we emit (NACK / PLI) is sent by *us* as the receiver of
    // the media, so it needs an SSRC of its own — distinct from the media
    // SSRCs, which identify the streams rather than the reporter.
    if (state_->video_feedback_ssrc_ == 0) {
        std::random_device rd;
        std::mt19937_64 mt(rd());
        state_->video_feedback_ssrc_ =
            static_cast<std::uint32_t>(mt() & 0xFFFFFFFFu);
        if (state_->video_feedback_ssrc_ == 0) state_->video_feedback_ssrc_ = 1;
    }
}

// ---------------------------------------------------------------------------
// The capture device and the shared GPU device
// ---------------------------------------------------------------------------

void VideoPipeline::init_capture_device() noexcept {
    // The capture *device* is created here, with the rest of the video
    // plugins (remote-desktop plan A10).  It cannot be created earlier
    // than the codec: the zero-copy seam needs the device's GPU context
    // to open the encoder's session on the *same* device.
    //
    // The capture seam is *optional*: an empty video_capture_name means
    // "the host feeds frames itself", which is the normal case.  A
    // non-empty name is a hard promise — the user asked for a specific
    // capture device — so an unknown id or a device that refuses to open
    // is reported as an error rather than silently downgraded to "no
    // capture device".  Silently ignoring it would turn a typo into a
    // session that quietly never produces a frame.
    //
    // Note that the capture device is NOT wired into the encoder here.
    // The engine hands the device to the host through video_capture();
    // turning a device into a frame stream is an adapter's job, and the
    // automatic capture → encoder pump is remote-desktop plan item A10.
    if (!config_->video_capture_name.empty() && !*capture_) {
        // The capture request comes from the host (`EngineConfig::
        // video_capture_config`).  It is handed to the device verbatim:
        // the device owns the negotiation, and the engine must not
        // second-guess which display or which size the host meant.
        //
        // One exception: `EngineConfig::video_zero_copy` asks the *send*
        // path to avoid a host copy, which only makes sense if the
        // capture side can deliver a GPU surface too.  When the host
        // left the format's `zero_copy` flag alone and asked for
        // zero-copy, the request says so — and a device that cannot do
        // it is reported at `open()` time, which is exactly what the
        // check below is for.
        plugins::CaptureConfig capture_cfg = config_->video_capture_config;
        if (capture_cfg.format.zero_copy == false &&
            config_->video_zero_copy) {
            capture_cfg.format.zero_copy = true;
        }

        // "auto" (v1-device-policy D3) resolves through the platform's
        // default policy instead of naming one id.  D3-1: kText -> screen
        // backend, every other hint (incl. kUnspecified) -> camera.  A
        // policy backend that this build does not register is NOT an
        // error — it degrades to "no capture device" (warn), unlike an
        // unknown *explicit* id below, which fires
        // kVideoCapturePluginMissing.
        std::string resolved = config_->video_capture_name;
        if (resolved == "auto") {
            const detail::DevicePolicy policy = detail::default_device_policy();
            const bool want_camera =
                config_->video_content_hint != plugins::ContentHint::kText;
            resolved = detail::resolve_auto_capture_backend(
                policy, want_camera,
                [](std::string_view id) noexcept {
                    return pal::resolve_video_capture(id) != nullptr;
                });
            if (resolved.empty()) {
                core::log::Logger::instance().warn(
                    "engine: video_capture_name=\"auto\" did not resolve "
                    "to a registered capture backend on this platform; "
                    "continuing without a capture device");
            }
        }
        if (!resolved.empty()) {
            (void)pal::make_plugin<&pal::resolve_video_capture>(
                resolved,
                *capture_,
                std::move(capture_cfg),
                {.err_open_failed = core::kVideoCaptureOpenFailed,
                 .err_missing = core::kVideoCapturePluginMissing,
                 .open_fail_mode = pal::PluginFailureMode::Error,
                 .missing_mode = pal::PluginFailureMode::Error,
                 .on_error = on_error_,
                 // The capture device knows *why* it refused -- another
                 // program holds the desktop-duplication slot, the display
                 // does not support duplication, the consent prompt was
                 // declined -- and that reason is what the operator can act
                 // on.  It is read while the device is still alive.
                 .open_failure_detail =
                     [](const void* plugin) -> std::string {
                         if (plugin == nullptr) return {};
                         return static_cast<const plugins::IVideoCapture*>(plugin)
                             ->last_error_message();
                     }});
        }
    }

    // ---- The capture request vs. the device's capabilities ---------------
    //
    // The frozen `CaptureCapabilities` / `CaptureFormat` semantics
    // (remote-desktop plan A1) are checked HERE, at `open()` time.  An
    // unsupported combination — a zero-copy format on a device that
    // cannot do zero-copy, dirty-rect metadata the device does not
    // produce, a size above the device's maximum — is a *configuration*
    // condition, and reporting it up front is the whole point: the
    // alternative is a session that opens cleanly and never produces a
    // frame, which is indistinguishable from a broken peer.
    if (*capture_) {
        const plugins::CaptureCapabilities caps = (*capture_)->capabilities();
        // The *request* is what is checked — not the negotiated result.
        // The negotiated format is by construction within the device's
        // capabilities (the device would have refused otherwise); the
        // request is what can be wrong.
        const plugins::CaptureConfig& requested = config_->video_capture_config;

        std::vector<plugins::CaptureFormat> offered;
        if (!requested.device_id.empty()) {
            offered = (*capture_)->supported_formats(requested.device_id);
        }

        // The zero-copy request derived from `EngineConfig::video_zero_copy`
        // has to be part of what is checked, so the check sees the same
        // request the device was given.
        plugins::CaptureConfig effective = requested;
        if (!effective.format.zero_copy && config_->video_zero_copy) {
            effective.format.zero_copy = true;
        }

        const detail::CaptureCapabilityCheck check =
            detail::check_capture_capabilities(caps, effective, offered);
        if (!check.ok()) {
            const std::string msg =
                std::string{"engine: the capture device '"} +
                config_->video_capture_name +
                "' does not support the requested configuration (" +
                std::string{detail::capture_violation_name(check.violation)} +
                "); the request is refused before the first frame.";
            core::log::Logger::instance().error(msg);
            report(core::kVideoCaptureUnsupported, msg);
        }
    }

    // ---- The shared GPU device (remote-desktop plan B10) ----------------
    //
    // The zero-copy capture seam has two halves, and they are established
    // at two different moments — because the codec's own capability is
    // only known once the codec exists.
    //
    //   1. **Before** the codec is created: the capture device publishes
    //      the D3D11 device its surfaces live on (`gpu_context()`).  The
    //      codec has to open its encode session on **that** device:
    //      NVENC registers the input surface per session and the driver
    //      refuses a texture that was created on a different
    //      `ID3D11Device` — even on the same physical adapter — with
    //      `NV_ENC_ERR_RESOURCE_REGISTER_FAILED` (status 9).  So the
    //      context is put into the codec's config *before* the codec is
    //      created, and the codec adopts it.
    //
    //   2. **After** the codec is created: the capture device's GPU
    //      callback is attached to the mailbox (see
    //      `wire_capture_gpu_callback()` below).  The callback runs on
    //      the **capture device's own thread**; the codec may only be
    //      touched on the **tick thread** (RD-6).  The mailbox is the
    //      boundary between the two (see `engine_gpu_mailbox.hpp`).
    //
    // A capture device that publishes no context (the CPU-only devices)
    // simply does not get the seam: the codec opens its own device and
    // the pump falls back to the CPU path.  That is the pre-B10
    // behaviour, and it is honest.
    state_->capture_gpu_wired = false;
    if (*capture_ && (*capture_)->supports_gpu_frames()) {
        capture_gpu_context_ = (*capture_)->gpu_context();
    }
}

// ---------------------------------------------------------------------------
// The video sink
// ---------------------------------------------------------------------------

void VideoPipeline::init_sink() noexcept {
    // The value table (v1-video-render-engine D2):
    //   ""       → "headless" (today's behaviour, verbatim).
    //   "auto"   → the platform renderer; on any failure it degrades to
    //              "headless" with a warn, and open() never fails.  A
    //              sink is an *output* device, and a missing output
    //              device must not fail the session (ADR-030 decision
    //              two — the audio side degrades the same way).
    //   "none"   → explicit opt-out: no sink instance at all.
    //   "<id>"   → an explicit backend.  Explicit ids are promises: an
    //              unknown id fails with kVideoSinkPluginMissing, an
    //              open() failure with kVideoSinkOpenFailed (the same
    //              hard-error rule the capture side applies).
    if (*sink_) return;

    const std::string_view configured = config_->video_sink_name;
    if (configured == "none") {
        // Explicit opt-out.  No sink instance is created; the render
        // path below reports kVideoSinkIncompatible, and
        // `set_on_video_frame` keeps firing (it is the host's
        // decoded-frame callback, unrelated to the sink).
        *sink_backend_ = "";
        *sink_backend_reason_ = "";
    } else if (configured.empty() || configured == "headless") {
        // "" is today's behaviour, verbatim; "headless" is the
        // explicit spelling of the same sink.
        (void)pal::make_plugin<&pal::resolve_video_sink>(
            "headless",
            *sink_,
            resolve_sink_config(),
            {.err_open_failed = core::kVideoSinkOpenFailed,
             .err_missing = core::kVideoSinkPluginMissing,
             .open_fail_mode = pal::PluginFailureMode::Error,
             .missing_mode = pal::PluginFailureMode::Error,
             .on_error = on_error_});
        *sink_backend_ = *sink_ ? "headless" : "";
        *sink_backend_reason_ = "";
    } else if (configured == "auto") {
        resolve_auto_sink();
    } else {
        // An explicit id is a promise.  A factory that is missing or
        // a sink that refuses to open is a hard error that fails the
        // session — never a silent degrade.
        const bool opened = pal::make_plugin<&pal::resolve_video_sink>(
            configured,
            *sink_,
            resolve_sink_config(),
            {.err_open_failed = core::kVideoSinkOpenFailed,
             .err_missing = core::kVideoSinkPluginMissing,
             .open_fail_mode = pal::PluginFailureMode::Error,
             .missing_mode = pal::PluginFailureMode::Error,
             .on_error = on_error_});
        if (opened) {
            *sink_backend_ = std::string(configured);
            *sink_backend_reason_ = "";
        } else {
            const bool missing =
                pal::resolve_video_sink(configured) == nullptr;
            const uint32_t rc = missing
                ? core::kVideoSinkPluginMissing
                : core::kVideoSinkOpenFailed;
            *sink_backend_ = "";
            *sink_backend_reason_ = "";
            // The caller (the engine's `open()`) turns this into the
            // session's failure code; the collaborator reports it
            // through the error reporter and shuts the video plugins
            // down, exactly as the engine's own code used to.
            report(rc, "engine: the video sink could not be created");
            fail(rc);
            shutdown();
        }
    }
}

// ---------------------------------------------------------------------------
// The "auto" sink resolution and its degrade ladder
// ---------------------------------------------------------------------------

void VideoPipeline::resolve_auto_sink() noexcept {
    const detail::RenderPolicy policy = detail::default_render_policy();
    if (policy.preferred_backend.empty()) {
        // No platform default on this build (a non-desktop target):
        // "auto" cannot resolve, so it degrades.  This is the D2
        // "no-platform-backend" case.
        degrade_sink("headless", "no-platform-backend");
        return;
    }

    const std::string id = detail::resolve_auto_sink_backend(
        policy,
        [](std::string_view candidate) noexcept {
            return pal::resolve_video_sink(candidate) != nullptr;
        });
    if (id.empty()) {
        // The policy named a backend this build does not register.
        // "auto" is a recommendation, not a requirement — degrade.
        degrade_sink("headless", "backend-not-registered");
        return;
    }

    // "auto" opens in Fallback mode: a sink that cannot open is a
    // *normal* machine (no display in CI, a driver that refuses), so the
    // engine warns and degrades instead of failing the session.  The
    // enum spells this Warn — it logs the warning and lets the caller
    // fall back; it is deliberately NOT the Error mode the explicit-id
    // path uses below.
    const bool opened = pal::make_plugin<&pal::resolve_video_sink>(
        id,
        *sink_,
        resolve_sink_config(),
        {.err_open_failed = core::kVideoSinkOpenFailed,
         .err_missing = core::kVideoSinkPluginMissing,
         .open_fail_mode = pal::PluginFailureMode::Warn,
         .missing_mode = pal::PluginFailureMode::Warn,
         .on_error = on_error_});
    if (opened) {
        *sink_backend_ = id;
        *sink_backend_reason_ = "";
    } else {
        degrade_sink("headless", "backend-open-failed");
    }
}

void VideoPipeline::degrade_sink(std::string_view fallback_id,
                                std::string_view reason) noexcept {
    core::log::Logger::instance().warn(
        std::string{"engine: video_sink_name=\"auto\" could not use the "
                    "platform renderer ("} + std::string{reason} +
        "); degrading to '" + std::string{fallback_id} + "'");
    // The fallback is the last rung of the ladder ("headless"), so a
    // sink always exists after "auto".  It is opened with the Error
    // modes: if even the fallback is missing that is a registration
    // failure worth reporting loudly rather than another silent degrade.
    (void)pal::make_plugin<&pal::resolve_video_sink>(
        fallback_id,
        *sink_,
        resolve_sink_config(),
        {.err_open_failed = core::kVideoSinkOpenFailed,
         .err_missing = core::kVideoSinkPluginMissing,
         .open_fail_mode = pal::PluginFailureMode::Error,
         .missing_mode = pal::PluginFailureMode::Error,
         .on_error = on_error_});
    if (*sink_) {
        *sink_backend_ = std::string(fallback_id);
        *sink_backend_reason_ = std::string(reason);
    } else {
        // Even the fallback could not be installed: no sink at all.
        sink_backend_->clear();
        *sink_backend_reason_ = std::string(reason);
    }
}

// ---------------------------------------------------------------------------
// The video bitrate controller
// ---------------------------------------------------------------------------

void VideoPipeline::init_bitrate_controller() noexcept {
    // The ladder is resolved through the registry's
    // video-bitrate-controller slot, never by naming a concrete module
    // (Layout Invariant 4).  An empty id means "no controller": the
    // encoder then keeps the bitrate it was configured with, which is
    // the pre-D4 behaviour.
    if (*bitrate_controller_ || config_->video_bitrate_controller_name.empty()) {
        return;
    }

    plugins::VideoBitrateControllerConfig bcfg{};
    bcfg.mode               = config_->video_ladder_mode;
    bcfg.source_width       = config_->video_width;
    bcfg.source_height      = config_->video_height;
    bcfg.source_fps         = config_->video_fps;
    bcfg.min_height         = config_->video_resolution_floor_height;
    if (config_->video_start_bitrate_bps > 0) {
        bcfg.source_bitrate_bps = config_->video_start_bitrate_bps;
    }

    const auto* factory =
        pal::resolve_video_bitrate_controller(
            config_->video_bitrate_controller_name);
    if (factory == nullptr) {
        report(core::kEngineInvalidParam,
               "engine: no video bitrate controller plugin named '" +
                   config_->video_bitrate_controller_name + "'");
        fail(core::kEngineInvalidParam);
        shutdown();
        return;
    }

    std::unique_ptr<plugins::IVideoBitrateController> owned(
        factory->create(bcfg));
    if (!owned) {
        report(core::kEngineInvalidParam,
               "engine: the video bitrate controller plugin "
               "failed to create a controller");
        fail(core::kEngineInvalidParam);
        shutdown();
        return;
    }
    if (owned->open() != plugins::kOk) {
        report(core::kEngineInvalidParam,
               "engine: the video bitrate controller plugin "
               "failed to open");
        fail(core::kEngineInvalidParam);
        shutdown();
        return;
    }
    *bitrate_controller_ = std::move(owned);
}

// ---------------------------------------------------------------------------
// The video source
// ---------------------------------------------------------------------------

void VideoPipeline::init_source() noexcept {
    if (*source_) return;

    plugins::VideoSourceConfig cfg{};
    cfg.width  = config_->video_width;
    cfg.height = config_->video_height;
    cfg.fps    = config_->video_fps;
    cfg.ssrc   = config_->video_sender_tuning.ssrc;
    (void)pal::make_plugin<&pal::resolve_video_source>(
        config_->video_source_name,
        *source_,
        std::move(cfg),
        {.err_open_failed = core::kVideoSourceOpenFailed,
         .err_missing = core::kVideoSourcePluginMissing,
         .open_fail_mode = pal::PluginFailureMode::Error,
         .missing_mode = pal::PluginFailureMode::Error,
         .on_error = on_error_});
}

// ---------------------------------------------------------------------------
// The video codec
// ---------------------------------------------------------------------------

void VideoPipeline::init_codec() noexcept {
    // The family is derived from the plugin id (`EngineConfig::
    // video_codec_name`) and cross-checked against the instantiated
    // codec's `kind()`.  The plugin id is the user's instruction; the
    // `kind()` is the plugin's own claim.  When they disagree the
    // plugin's claim wins — the *wire* format follows what the codec
    // actually produces, and the SDP is derived from the same value so
    // the two cannot drift apart.
    detail::VideoCodecFamily codec_family =
        detail::codec_family_from_plugin_id(config_->video_codec_name);

    // The values the capability check (B1) compares against.  They are
    // captured before the config object is moved into the factory,
    // because after the move the config is in a moved-from state.
    //
    // `video_bitrate_bps` (ADR-083) is both the B1 probe and the value
    // handed to the encoder plugin.  0 keeps the legacy 1 Mbps default,
    // so hosts that never set the field see unchanged behaviour.
    const std::uint32_t want_bitrate_bps =
        config_->video_bitrate_bps != 0 ? config_->video_bitrate_bps
                                        : 1'000'000;
    const plugins::VideoPixelFormat want_pixel_format =
        plugins::VideoPixelFormat::kI420;

    // ---- The backend preference (remote-desktop plan B2) ------------------
    //
    // `EngineConfig::video_codec_backend` says which *class* of backend
    // to use: hardware only, software only, or (the default) "hardware
    // first, software as the fallback".
    //
    // An unrecognised spelling is an error rather than a silent
    // fallback: a host that wrote "hardwre" and got software would have
    // a 1080p30 budget it cannot meet, and would not know why.
    //
    // It is parsed *here*, before the codec is created, because the
    // "hardware only could not be honoured" diagnosis below needs the
    // answer even when there is no codec to ask.
    plugins::VideoCodecBackendPreference backend_pref =
        plugins::VideoCodecBackendPreference::kAuto;
    if (!plugins::parse_video_codec_backend_preference(
            config_->video_codec_backend, backend_pref)) {
        const std::string msg =
            std::string{"engine: the video codec backend preference '"} +
            config_->video_codec_backend +
            "' is not one of 'auto', 'hardware', 'software'";
        core::log::Logger::instance().error(msg);
        report(core::kEngineInvalidParam, msg);
        fail(core::kEngineInvalidParam);
        shutdown();
        return;
    }

    if (!config_->video_codec_name.empty() && !*encoder_ && !*decoder_) {
        plugins::VideoCodecConfig cfg{};
        cfg.width = config_->video_width;
        cfg.height = config_->video_height;
        cfg.fps = config_->video_fps;
        cfg.bitrate_bps = want_bitrate_bps;
        cfg.keyframe_interval = 60;
        cfg.pixel_format = want_pixel_format;
        cfg.codec = detail::codec_kind_of(codec_family);
        cfg.payload_type = config_->video_receiver_tuning.payload_type;
        cfg.name = config_->video_codec_name;

        // Plan B10: the codec opens its session on the *capture's* device
        // when the capture device publishes one.  This has to happen
        // before the codec is created — the session is opened in
        // `open()`, and the device is fixed for the session's lifetime.
        cfg.gpu_context = capture_gpu_context_;

        cfg.backend_preference = backend_pref;
        state_->video_codec_backend_preference = backend_pref;

        // The backend policy (plan B2) travels with the config because
        // the *selection* happens inside the codec module, which owns
        // the backend table.  The engine is the one that knows the
        // host's intent.
        //
        // The two spellings of the same intent are filled from the one
        // answer: the seam keeps `VideoCodecBackendPreference` (the
        // longer name) and the module reads `CodecBackend`; they are
        // filled in step here so the two can never disagree.
        cfg.backend_policy = static_cast<plugins::CodecBackend>(backend_pref);
        // The content hint and the colour description (plan B7 / C5)
        // ride along so the encoder can be tuned for screen content
        // from the very first frame — a screen encoder that starts with
        // camera tuning and switches later wastes the first seconds of
        // the session.
        cfg.content_hint = config_->video_content_hint;
        cfg.color_range  = config_->video_color_range;
        cfg.color_matrix = config_->video_color_matrix;
        // The codec seam is split (remote-desktop plan B1): the engine
        // resolves an *encoder* and a *decoder* separately, from the two
        // split registry slots.  The two halves are independent — a
        // deployment that only sends only needs the encoder, and one
        // that only receives only needs the decoder.
        //
        // **The combined fallback.**  The split slots are *additional*,
        // not replacements: a host that registered only the deprecated
        // combined factory (which the seam still promises to support)
        // has no split slot to resolve.  For that host the engine
        // creates **one** combined instance and presents it as both
        // halves — `IVideoCodec` derives from `IVideoEncoder` *and*
        // `IVideoDecoder`, so the two `shared_ptr`s below share one
        // control block over one instance, and it is destroyed exactly
        // once.  The combined instance is opened once, too: the encoder
        // half opens it, and the decoder half recognises that it is
        // already open (see `IVideoCodec::open()`'s idempotence).
        const auto* encoder_factory =
            pal::resolve_video_encoder(config_->video_codec_name);
        const auto* decoder_factory =
            pal::resolve_video_decoder(config_->video_codec_name);

        // The combined factory is the fallback source.  It is only
        // consulted when a split slot is empty.
        const auto* combined_factory =
            pal::resolve_video_codec(config_->video_codec_name);

        bool encoder_created = false;
        bool decoder_created = false;

        if (encoder_factory != nullptr) {
            encoder_created =
                pal::make_plugin<plugins::IVideoEncoder, plugins::VideoCodecConfig&,
                                 plugins::IVideoEncoderFactory,
                                 std::nullptr_t,
                                 &plugins::IVideoEncoderFactory::create_encoder,
                                 std::shared_ptr<plugins::IVideoEncoder>>(
                    encoder_factory,
                    config_->video_codec_name,
                    *encoder_,
                    cfg,
                    {.err_open_failed = core::kVideoCodecOpenFailed,
                     .err_missing = core::kVideoCodecPluginMissing,
                     .open_fail_mode = pal::PluginFailureMode::Error,
                     .missing_mode = pal::PluginFailureMode::Error,
                     .on_error = on_error_});
        }

        if (decoder_factory != nullptr) {
            decoder_created =
                pal::make_plugin<plugins::IVideoDecoder, plugins::VideoCodecConfig&,
                                 plugins::IVideoDecoderFactory,
                                 std::nullptr_t,
                                 &plugins::IVideoDecoderFactory::create_decoder,
                                 std::shared_ptr<plugins::IVideoDecoder>>(
                    decoder_factory,
                    config_->video_codec_name,
                    *decoder_,
                    cfg,
                    {.err_open_failed = core::kVideoCodecOpenFailed,
                     .err_missing = core::kVideoCodecPluginMissing,
                     .open_fail_mode = pal::PluginFailureMode::Error,
                     .missing_mode = pal::PluginFailureMode::Error,
                     .on_error = on_error_});
        }

        // ---- The combined fallback --------------------------------------
        //
        // A host that registered only the deprecated combined factory
        // still has to work — that is the whole point of keeping the
        // shim.  The combined instance serves both directions, so it
        // is created once and shared.
        if ((!encoder_created || !decoder_created) && combined_factory != nullptr) {
            std::shared_ptr<plugins::IVideoCodec> combined{
                combined_factory->create(cfg)};
            if (combined) {
                if (!encoder_created) {
                    *encoder_ = combined;   // the upcast keeps the
                    encoder_created = true;  // one control block
                }
                if (!decoder_created) {
                    *decoder_ = combined;
                    decoder_created = true;
                }
                // The combined instance is opened once — by the encoder
                // half, which is the one that owns the outbound stream.
                // `IVideoCodec::open()` is idempotent, so the second
                // half's `open()` is a no-op.
                if (combined->open() != plugins::kOk) {
                    core::log::Logger::instance().error(
                        std::string{"engine: the video codec plugin '"} +
                        config_->video_codec_name + "' could not be opened");
                    report(core::kVideoCodecOpenFailed,
                           "the video codec plugin could not be opened");
                    encoder_->reset();
                    decoder_->reset();
                    encoder_created = false;
                    decoder_created = false;
                }
            }
        }

        const bool codec_created = encoder_created || decoder_created;

        // The borrowed combined view over the two halves — it is what the
        // deprecated `video_codec()` accessor hands out.
        *codec_view_ = std::make_unique<plugins::VideoCodecView>(
            encoder_->get(), decoder_->get(), cfg);

        // Plan B2: the codec could not be created.  When the host pinned
        // a backend class, the reason is almost always "no backend of
        // that class exists here" — and that deserves its own message,
        // because the generic "plugin missing" wording sends the reader
        // looking for a *registration* problem that does not exist.
        if (!codec_created && !*encoder_ && !*decoder_ &&
            backend_pref != plugins::VideoCodecBackendPreference::kAuto) {
            const std::string msg =
                std::string{"engine: the video codec backend class '"} +
                std::string{plugins::video_codec_backend_preference_name(
                    backend_pref)} +
                "' is not available on this machine (the codec plugin '" +
                config_->video_codec_name +
                "' could not satisfy it). Use 'auto' to fall back to "
                "software automatically.";
            core::log::Logger::instance().error(msg);
            report(core::kVideoCodecPluginMissing, msg);
            fail(core::kVideoCodecPluginMissing);
            shutdown();
            return;
        }
    }

    // ---- The capability check (remote-desktop plan B1) ----------------------
    //
    // B1's acceptance criterion says it in one sentence:
    //
    //   > "the engine rejects an unsupported resolution at `open()` with a
    //   >  clear error instead of failing at the first frame"
    //
    // The capability query is what makes that possible.  Without it the
    // engine had no idea what the codec could do, so an impossible
    // request (4096x2160 on a codec that tops out at 1920x1080) was
    // accepted at `open()` and only failed on the *first frame* — which
    // reads, to the host, like a network problem.
    //
    // The check runs after the codec is open (an unopened codec cannot
    // be asked about its limits) and before the codec family is
    // resolved, so the failure is reported at the right place in the
    // sequence: the session does not start with a codec that cannot
    // deliver what was asked for.
    if (*encoder_ || *decoder_) {
        const plugins::VideoCodecCapabilities caps =
            *encoder_ ? (*encoder_)->capabilities()
                      : (*decoder_)->capabilities();
        const std::uint32_t want_w = config_->video_width;
        const std::uint32_t want_h = config_->video_height;
        const std::uint32_t want_fps = config_->video_fps;

        const bool bad_size = want_w != 0 && want_h != 0 &&
                              !caps.accepts_size(want_w, want_h);
        const bool bad_fps  = !caps.accepts_fps(want_fps);
        const bool bad_rate = !caps.accepts_bitrate(want_bitrate_bps);
        const bool bad_fmt  = !caps.accepts_pixel_format(want_pixel_format);

        if (bad_size || bad_fps || bad_rate || bad_fmt) {
            std::string why;
            if (bad_size) {
                why = std::string{"the requested resolution "} +
                      std::to_string(want_w) + "x" + std::to_string(want_h) +
                      " is outside the codec's supported range";
                if (caps.max_width != 0 || caps.max_height != 0) {
                    why += std::string{" (maximum "} +
                           std::to_string(caps.max_width) + "x" +
                           std::to_string(caps.max_height) + ")";
                }
            } else if (bad_fps) {
                why = std::string{"the requested frame rate "} +
                      std::to_string(want_fps) +
                      " fps exceeds the codec's maximum";
                if (caps.max_fps != 0) {
                    why += std::string{" (maximum "} + std::to_string(caps.max_fps) +
                           " fps)";
                }
            } else if (bad_rate) {
                why = std::string{"the requested bitrate "} +
                      std::to_string(want_bitrate_bps) +
                      " bps exceeds the codec's maximum";
                if (caps.max_bitrate_bps != 0) {
                    why += std::string{" (maximum "} +
                           std::to_string(caps.max_bitrate_bps) + " bps)";
                }
            } else {
                why = "the requested pixel format is not accepted by the codec";
            }

            const std::string msg =
                std::string{"engine: the video codec '"} +
                config_->video_codec_name + "' cannot deliver the requested "
                "stream: " + why +
                ". The request is rejected at open() rather than failing at "
                "the first frame.";
            core::log::Logger::instance().error(msg);
            report(core::kVideoCodecUnsupported, msg);
            fail(core::kVideoCodecUnsupported);
            shutdown();
            return;
        }
    }

    // A `hardware` policy that could not be honoured is a *hard* error
    // (plan B2): the host said "hardware only", and a silent software
    // fallback would show up much later as a CPU saturation the host
    // never asked for.
    //
    // It is diagnosed *outside* the capability check: the capability
    // check only runs when there *is* a codec, and this is precisely
    // the case where there is none.
    if (*encoder_ == nullptr && *decoder_ == nullptr &&
        backend_pref == plugins::VideoCodecBackendPreference::kHardware) {
        const std::string msg =
            std::string{"engine: the video codec policy is 'hardware', "
                        "but no hardware encoder is available for '"}
            + config_->video_codec_name
            + "' (the software path was NOT used)";
        core::log::Logger::instance().error(msg);
        report(core::kVideoCodecOpenFailed, msg);
    }

    // The instantiated codec is the authority on the codec family.  A
    // composite codec (NVENC + NVDEC) reports the family of the
    // sub-codecs it wraps, so this works for the hardware path too.
    //
    // v1.2.0 (remediation plan B6): the resolution order is now
    // *explicit* — `kind()` first, the plugin id only as a fallback,
    // and when neither yields a family the engine says so instead of
    // continuing with `kUnknown`.
    if (*encoder_ || *decoder_) {
        const plugins::VideoCodecKind kind =
            *encoder_ ? (*encoder_)->kind() : (*decoder_)->kind();
        const detail::VideoCodecFamily from_plugin =
            detail::codec_family_from_plugin_id(config_->video_codec_name);
        detail::VideoCodecFamily from_kind =
            detail::codec_family_from_codec_kind(kind);
        if (from_kind != detail::VideoCodecFamily::kUnknown) {
            codec_family = from_kind;
        } else if (from_plugin != detail::VideoCodecFamily::kUnknown) {
            codec_family = from_plugin;
        } else {
            // Neither the codec nor its id names a family the engine
            // knows.  Continuing would put an empty `a=rtpmap:`
            // encoding on the wire — a malformed offer that no peer can
            // parse.  This is a plugin-contract violation (see
            // `IVideoCodec::kind()`), so it is reported loudly.
            const std::string msg =
                std::string{"engine: video codec '"} +
                config_->video_codec_name +
                "' does not identify a codec family: kind() returned "
                "kUnknown and the plugin id does not name one either "
                "(expected h264 / h265 / hevc / av1). The SDP encoding "
                "name cannot be derived.";
            core::log::Logger::instance().error(msg);
            report(core::kEngineInvalidParam, msg);
            // Leave the video plugins down: the engine cannot describe
            // this codec, so advertising a video m-line would be a lie.
            fail(core::kEngineInvalidParam);
            shutdown();
            return;
        }
    }

    // The effective payload type: the host's explicit choice, or the
    // family's conventional default (see `resolve_payload_type`).
    const std::uint8_t video_pt = detail::resolve_payload_type(
        codec_family, config_->video_sender_tuning.payload_type);

    state_->video_codec_family = codec_family;
    state_->video_payload_type  = video_pt;

    // ---- The GPU callback → the mailbox (remote-desktop plan B10) ----
    //
    // This is the second half of the seam, and it happens **here**,
    // after the codec exists — because the decision depends on the
    // codec's own capability, and that is only known once the codec
    // is open.
    //
    // The rule is simple and it is not negotiable: **the callback is
    // attached only when the codec can actually consume a surface.**
    //
    // Attaching it unconditionally would be a trap.  The plug-in
    // contract says that *with* a GPU callback attached the device
    // delivers the surface inside the callback and does **not** push the
    // frame through the CPU copy queue — the pixels are not available
    // anywhere else.  So a codec that cannot take a surface (a software
    // encoder, say) would leave the session with **no picture at all**:
    // the frames would be delivered, dropped by the pump, and there
    // would be no CPU mirror to fall back to.
    //
    // Leaving the callback unattached is the honest alternative: the
    // device stages to the host and fills its ordinary queue, the
    // pump takes the CPU path, and the picture still arrives.
    if (wire_gpu_callback_) wire_gpu_callback_();
}

// ---------------------------------------------------------------------------
// The receiver and the sender
// ---------------------------------------------------------------------------

void VideoPipeline::init_receiver_sender() noexcept {
    const detail::VideoCodecFamily family = state_->video_codec_family;
    const std::uint8_t video_pt = state_->video_payload_type;

    // ---- Video Receiver ----------------------------------------------------
    if (!*receiver_) {
        plugins::VideoReceiverConfig cfg{};
        cfg.codec        = detail::codec_kind_of(family);
        cfg.ssrc         = config_->video_receiver_tuning.ssrc;
        cfg.payload_type = video_pt;
        cfg.expect_fu_a  = config_->video_receiver_tuning.expect_fu_a;
        cfg.max_inflight_frames =
            config_->video_receiver_tuning.max_inflight_frames;
        cfg.max_jitter_buffer_ms =
            config_->video_receiver_tuning.max_jitter_buffer_ms;
        cfg.initial_jitter_buffer_ms =
            config_->video_receiver_tuning.initial_jitter_buffer_ms;
        cfg.emit_nacks  = config_->video_receiver_tuning.emit_nacks;
        cfg.adaptive_playout = config_->video_receiver_tuning.adaptive_playout;
        cfg.h264_bare_nalus = config_->video_receiver_tuning.h264_bare_nalus;
        (void)pal::make_plugin<&pal::resolve_video_receiver>(
            config_->video_receiver_name,
            *receiver_,
            std::move(cfg),
            {.err_open_failed = core::kVideoReceiverOpenFailed,
             .err_missing = core::kVideoReceiverPluginMissing,
             .open_fail_mode = pal::PluginFailureMode::Error,
             .missing_mode = pal::PluginFailureMode::Error,
             .on_error = on_error_});
    }

    // ---- Video Sender ------------------------------------------------------
    if (!*sender_) {
        plugins::VideoSenderConfig cfg{};
        cfg.codec        = detail::codec_kind_of(family);
        cfg.ssrc         = config_->video_sender_tuning.ssrc;
        cfg.payload_type = video_pt;
        cfg.mtu          = config_->video_sender_tuning.mtu;
        cfg.initial_seq  = config_->video_sender_tuning.initial_seq;
        cfg.packetization_mode =
            plugins::VideoPacketizationMode::kNonInterleaved;
        (void)pal::make_plugin<&pal::resolve_video_sender>(
            config_->video_sender_name,
            *sender_,
            std::move(cfg),
            {.err_open_failed = core::kVideoSenderOpenFailed,
             .err_missing = core::kVideoSenderPluginMissing,
             .open_fail_mode = pal::PluginFailureMode::Error,
             .missing_mode = pal::PluginFailureMode::Error,
             .on_error = on_error_});

        // ---- The key-frame storm limiter (remote-desktop plan B14) ------
        //
        // The limiter is configured here, once, because the policy is a
        // property of the *session* (how much of the link a key frame
        // may cost), not of a particular PLI.  The sender arbitrates;
        // the engine only owns the policy.
        if (*sender_) {
            (*sender_)->set_keyframe_limiter_config(
                config_->video_keyframe_limiter);
        }

        // ---- The incremental (dirty-rect) encode mechanism (plan B9) -----
        //
        // The content type and the opt-in flag are handed to the sender,
        // which hosts the arbiter (it sits next to the encoder and needs
        // the codec's capability).  The engine pushes the dirty
        // rectangles to it from the capture pump.
        if (*sender_) {
            (*sender_)->set_content_type(config_->video_content_type);
            (*sender_)->set_incremental_encode_enabled(
                config_->video_incremental_encode);
            // The sender's arbiter pushes the incremental request to the
            // encoder, so it needs the encoder's pointer.  The codec
            // plugin was created earlier in this function, so it exists.
            (*sender_)->set_incremental_encoder(encoder_->get());
        }
    }
}

// ---------------------------------------------------------------------------
// The decoded-frame delivery path
// ---------------------------------------------------------------------------

void VideoPipeline::decide_render_path() noexcept {
    // The sink may implement the CPU path, the GPU path, or both.  The
    // engine decides **once**, here at `open()` time, which route a
    // decoded frame takes:
    //
    //   GPU path  — the decoder produces a native surface and the sink
    //               presents it (no host copy).  Requires *both* the
    //               decoder's `supports_zero_copy_decode()` and the
    //               sink's `supports_gpu_render()`.
    //   CPU path  — the decoder writes host pixels.  The universal
    //               fallback; requires the sink's
    //               `supports_cpu_render()`.
    //
    // The rule itself lives in `video_render_path.hpp` as a pure
    // function, so every combination is unit-tested without an engine.
    //
    // An *incompatible* pair — a sink that can take neither — is
    // reported here, at `open()` time, as `kVideoSinkIncompatible`.
    // Reporting it later (on the first frame) would mean a session that
    // looks healthy and displays nothing at all.
    //
    // This block sits *after* the codec was created: the decoder's
    // capability is one of the three inputs.
    detail::VideoRenderPathInputs inputs;
    inputs.decoder_zero_copy =
        *decoder_ && (*decoder_)->supports_zero_copy_decode();
    inputs.sink_gpu_render = *sink_ && (*sink_)->supports_gpu_render();
    inputs.sink_cpu_render = *sink_ && (*sink_)->supports_cpu_render();

    const detail::VideoRenderPath path =
        detail::decide_video_render_path(inputs);
    state_->video_render_path = path;

    if (path == detail::VideoRenderPath::kIncompatible) {
        const std::string msg =
            std::string{"engine: the video sink '"} +
            config_->video_sink_name +
            "' cannot accept the decoded frames this session produces: "
            "it accepts neither host-memory frames "
            "(supports_cpu_render() == false) nor GPU surfaces "
            "(supports_gpu_render() == false), and the codec "
            "'" + config_->video_codec_name +
            "' does not report zero-copy decode support.";
        core::log::Logger::instance().error(msg);
        report(core::kVideoSinkIncompatible, msg);
    } else if (path == detail::VideoRenderPath::kGpuSurface) {
        // The GPU path needs a surface to decode into.  The codec
        // owns that pool (`output_pool()`), and the contract says it
        // is pre-allocated in the steady state.  A codec that
        // claims zero-copy decode support but publishes no pool
        // cannot actually deliver a surface — the path is
        // downgraded to the CPU staging path rather than failing
        // on every frame.
        state_->video_decode_pool = (*decoder_)->output_pool();
        if (state_->video_decode_pool) {
            core::log::Logger::instance().info(
                "engine: the decoded-frame delivery path is the GPU "
                "surface path (no host copy)");
        } else {
            state_->video_render_path = detail::VideoRenderPath::kCpuStaging;
            core::log::Logger::instance().warn(
                "engine: the codec reports zero-copy decode support but "
                "publishes no output pool — the decoded-frame delivery "
                "path falls back to the CPU staging path");
        }
    } else {
        core::log::Logger::instance().info(
            "engine: the decoded-frame delivery path is the CPU "
            "staging path");
    }
}

// ---------------------------------------------------------------------------
// The pipeline callbacks
// ---------------------------------------------------------------------------

void VideoPipeline::wire_callbacks() noexcept {
    // ---- Video send pipeline: source → codec → sender → RTP+SRTP → scheduler
    //
    // Tracking state: the codec's force_keyframe() causes the NEXT encoded
    // frame to be a keyframe. We track it in the video state
    // (`video_keyframe_pending_`, an atomic bool) so it survives across
    // send_video() calls.
    //
    // The video_source frame callback is NOT wired to the encode path
    // here (IVideoCodec / IVideoSender are NOT thread-safe; the source
    // cadence thread would race with any concurrent user thread).
    // Users drive video through send_video() — see engine.hpp.
    if (*sender_) {
        wire_default_sender();
    }

    // ---- Video receive pipeline: receiver → codec → sink
    //
    // On each assembled frame from the receiver:
    //   1. Decode via the decoder half
    //   2. Render via the sink
    //   3. Fire the host's decoded-frame callback (NAL delivery)
    if (!*receiver_) return;

    // ---- Receiver feedback bridge (v1.1 Q3) ---------------------------
    //
    // The receiver detects the loss and produces the RTCP bytes; the
    // engine owns the transport, so it protects them (SRTCP) and puts
    // them on the wire.  The receiver plugin is asked for the bytes
    // rather than handed an RTCP encoder — the engine must not know the
    // RTCP wire format (L4: no concrete module headers in the engine).
    (*receiver_)->set_feedback_callback(
        [this](const plugins::VideoFeedbackReport& report) {
            if (queue_feedback_) queue_feedback_(report);
        });

    (*receiver_)->set_frame_callback(
        [this](const plugins::EncodedVideoFrame& enc,
               plugins::TimestampUs /*now_us*/) {
            on_assembled_frame(enc);
        });
}

// ---------------------------------------------------------------------------
// The assembled-frame path (the receive pipeline)
// ---------------------------------------------------------------------------

void VideoPipeline::on_assembled_frame(
    const plugins::EncodedVideoFrame& enc) noexcept {
    // v1.1 V1: one assembled receiver frame (pre-decode).
    ++state_->video_frames_received;
    // Plan Track S / S2: the frame counts against the source it came
    // from.  The receiver plugin does not carry the SSRC on the
    // assembled frame (the engine tracks the peer's video SSRC), so the
    // attribution is made here.
    if (note_inbound_frame_) {
        note_inbound_frame_(state_->remote_video_ssrc_);
    }
    // Phase 4.2 / D2: the video-quality statistics sink.  The frame has
    // arrived but not been decoded yet, so this is the "received" event:
    // it carries the frame's size (for the bitrate window), the keyframe
    // flag (for the inter-keyframe EMA) and the QP (for the quality sum).
    state_->video_stats.on_frame_received(
        static_cast<std::int64_t>(enc.info.capture_ts_us),
        static_cast<std::uint32_t>(enc.payload.size()),
        enc.is_keyframe,
        static_cast<int>(enc.qp));
    // v1.1 T1: record the inbound ref_frame mapping too, so a
    // host holding a frame_seq from either direction resolves.
    if (record_ref_frame_) {
        record_ref_frame_(
            static_cast<std::uint64_t>(enc.info.frame_seq),
            static_cast<std::int64_t>(enc.info.capture_ts_us));
    }
    // Fire the NAL-level callback (existing behaviour).
    if (notify_frame_) {
        notify_frame_(enc.payload.data(), enc.payload.size(), enc.is_keyframe);
    }

    // Decode + render if the codec and sink are available.
    if (!*decoder_ || !*sink_) return;

    // ---- The render clock (remote-desktop plan E5) --------------------
    //
    // The clock decides *before* the frame is decoded: a frame that has
    // to be dropped is dropped without paying for the decode, and a
    // frame that has to be held is held before the decode so the hold
    // does not add to the decode's latency.
    //
    // The decision is taken **once**, here, and not once per delivery
    // path: the GPU path can fall through to the CPU path, and a clock
    // consulted twice for one frame would double-count every decision.
    //
    // The hold is *not* taken here: it is turned into a presentation
    // deadline (`present_at_us`) that travels with the frame to the
    // sink, and the sink's presenter waits for it.  Waiting on the
    // engine's thread would block the whole receive path — the picture
    // has to be held by the *presenter*, which is the thread that owns
    // the display.
    //
    // The clock needs the picture's capture instant on the *peer's*
    // timeline -- the same one the audio reference lives on -- so that
    // the difference between the two is a real skew.  The frame's own
    // `capture_ts_us` is a *local monotonic arrival* stamp (the jitter
    // buffer stamps it on arrival), and subtracting it from the peer's
    // Unix-timeline audio reference would compare two unrelated clocks.
    //
    // `video_capture_time_us()` is the video half of the very
    // reconstruction the audio half uses (`audio_capture_time_us()`),
    // so both sides of the comparison now come from one seam.
    const std::int64_t peer_capture_us =
        capture_time_us_ ? capture_time_us_(
            state_->remote_video_ssrc_, enc.info.rtp_timestamp)
                          : 0;

    std::int64_t hold_us = 0;
    if (!apply_render_sync_ || !apply_render_sync_(peer_capture_us, &hold_us)) {
        state_->video_stats.on_frame_dropped(
            detail::VideoDropReason::kDecoderError);
        // Plan J3: the frame never reached the viewer.
        if (note_frame_dropped_) note_frame_dropped_(1);
        return;
    }
    const std::int64_t present_at_us =
        hold_us > 0 ? (steady_now_us() + hold_us) : 0;

    // ---- The delivery path (remote-desktop plan E1) --------------------
    //
    // Two routes, decided at `open()` time (see
    // `video_render_path.hpp`):
    //
    //   GPU path — the decoder fills a native surface and the sink
    //             presents it.  No host copy.
    //   CPU path — the decoder writes host pixels.
    //
    // The GPU branch is attempted first; when it cannot run (no pool, no
    // surface, the decoder refuses) the frame falls back to the CPU
    // path, which is the universal fallback every codec implements.
    if (state_->video_render_path == detail::VideoRenderPath::kGpuSurface) {
        const plugins::Status gpu_rc = render_decoded_gpu_frame(
            enc, static_cast<std::int64_t>(enc.info.capture_ts_us),
            present_at_us);
        if (gpu_rc == plugins::kOk) {
            ++state_->video_rx_gpu_frames;
            state_->video_stats.on_frame_decoded(
                static_cast<std::int64_t>(enc.info.capture_ts_us));
            state_->video_stats.on_frame_rendered(
                static_cast<std::int64_t>(enc.info.capture_ts_us));
            // Plan E9: the frame reached the sink — record what the
            // operator is now looking at.
            if (note_displayed_frame_) {
                note_displayed_frame_(
                    static_cast<std::int64_t>(enc.info.capture_ts_us),
                    enc.info.frame_seq);
            }
            // Plan J3: the frame reached the viewer — feed the QoE
            // collector's end-to-end latency and the presented frame
            // rate.
            if (note_frame_presented_) {
                note_frame_presented_(
                    static_cast<std::int64_t>(enc.info.capture_ts_us),
                    enc.info.frame_seq,
                    static_cast<double>(config_->video_fps));
            }
            return;
        }
        // The GPU path could not deliver this frame.  Fall through to
        // the CPU path, which is exactly what the fallback is for — but
        // count the miss so the host can see that the GPU path is not
        // working.
        ++state_->video_zero_copy_fallbacks;
    }

    // ---- Resolve the decoded geometry ------------------------------
    //
    // The decode buffers must match the *actual* geometry of the
    // incoming frame, not a hard-coded 640×480.  Two sources are
    // available:
    //
    //   1. The codec's own report.  `IVideoCodec::decode()` publishes
    //      the decoded geometry through the `VideoFrame`'s buffer layout
    //      (the codec allocates a `VideoFrameBuffer` with the native
    //      layout when the caller does not supply buffers).  The engine
    //      therefore asks the codec to own the allocation and reads the
    //      geometry back from the frame it produced.
    //   2. The configured geometry.  The stub codecs do not parse the
    //      SPS, so their decoded geometry falls back to
    //      `VideoCodecConfig::width` / `height` — which the engine now
    //      forwards from `EngineConfig::video_width` / `video_height`.
    //
    // The engine used to hard-code 640×480 here, which silently
    // mis-sized the decode buffers for every other resolution (and could
    // write past the end of the buffer).
    //
    // Strategy: decode into codec-owned buffers (the codec knows the
    // native geometry), then hand the *codec's* planes to the sink.
    // This removes the engine's geometry guess entirely.
    plugins::VideoFrame raw_out{};
    raw_out.info.capture_ts_us = enc.info.capture_ts_us;
    raw_out.info.frame_seq     = enc.info.frame_seq;
    raw_out.info.rtp_timestamp = enc.info.rtp_timestamp;

    // Decode with no caller-supplied buffers: the codec allocates (and
    // knows) the native geometry.
    //
    // Plan J1: the decode stage's own cost.
    const auto decode_start = std::chrono::steady_clock::now();
    const auto decode_rc = (*decoder_)->decode(enc, raw_out, nullptr);
    const auto decode_end = std::chrono::steady_clock::now();
    state_->stage_timings.record(
        Stage::kDecode,
        static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                decode_end - decode_start).count()));
    if (decode_rc != plugins::kOk) {
        // `kErrNotReady` is not a decoder failure.
        //
        // Every decoder backend in this tree documents `kErrNotReady` as
        // "not an error": NVDEC has not seen the parameter sets or the
        // reference frame yet, VideoToolbox is waiting for the SPS/PPS,
        // and OpenH264 is waiting for a reference picture.  It is the
        // *normal* answer for the first frames of a stream.
        //
        // Counting it as a decoder error was wrong twice over: it
        // inflated `video_frames_dropped_decoder` with frames that were
        // never really lost, and it asked the peer for a new IDR on
        // every single frame — a PLI storm that the peer answered with
        // yet more keyframes, each of which the decoder then rejected
        // again because the parameter sets had still not arrived.
        //
        // So `kErrNotReady` is reported as what it is: the decoder is
        // not ready *yet*.  The frame is neither decoded nor dropped;
        // the jitter buffer's own accounting is untouched.
        if (decode_rc == plugins::kErrNotReady) {
            return;
        }

        // The decoder refused the frame.  That is a decoder-side drop
        // (Phase 4.2 / D2), and it is counted as such so a host can see
        // a stream that arrives but never decodes.
        state_->video_stats.on_frame_dropped(
            detail::VideoDropReason::kDecoderError);
        // A frame the decoder refuses is the receiver's signal that it
        // needs a new IDR: the picture's reference frame never arrived,
        // or the decoder never saw the parameter sets at all.  The
        // jitter buffer cannot see this (the frame assembled perfectly),
        // so the request has to be raised here.
        if (request_keyframe_) request_keyframe_();
        return;
    }

    // Phase 4.2 / D2: the frame decoded successfully.
    state_->video_stats.on_frame_decoded(
        static_cast<std::int64_t>(enc.info.capture_ts_us));

    const std::shared_ptr<video_frame::VideoFrameBuffer> cpu_buf =
        raw_out.cpu_buffer();
    if (!cpu_buf) return;

    const video_frame::VideoFrameLayout& layout = cpu_buf->layout();
    const std::uint32_t w = layout.width;
    const std::uint32_t h = layout.height;
    if (w == 0 || h == 0) return;

    const std::uint32_t stride_y =
        static_cast<std::uint32_t>(layout.strides[0]);
    const std::uint32_t stride_uv =
        static_cast<std::uint32_t>(layout.strides[1]);

    // The engine's ping-pong buffers are no longer used for decoding:
    // the codec owns the pixel memory (that is the only party that
    // knows the true geometry).  The engine keeps its own buffers for
    // the *HW* path, where the zero-copy decoder hands back a GPU
    // surface instead of CPU planes.
    std::uint8_t* planes[3] = {
        cpu_buf->plane(0),
        cpu_buf->plane(1),
        cpu_buf->plane(2),
    };

    // Render to sink.
    plugins::VideoSourceFrame sink_frame{};
    sink_frame.width   = w;
    sink_frame.height  = h;
    // The format follows the codec's actual output layout, not a
    // hard-coded I420: an NV12 decoder produces an NV12 frame, and
    // telling the sink "I420" would make it mis-interpret the chroma
    // planes.
    sink_frame.format  = layout.format;
    sink_frame.stride_y = static_cast<std::int32_t>(stride_y);
    sink_frame.stride_u = static_cast<std::int32_t>(stride_uv);
    sink_frame.stride_v = static_cast<std::int32_t>(layout.strides[2]);
    sink_frame.plane_y  = planes[0];
    sink_frame.plane_u  = planes[1];
    sink_frame.plane_v  = planes[2];
    sink_frame.buffer_size = layout.buffer_size;
    sink_frame.capture_ts_us = enc.info.capture_ts_us;
    sink_frame.frame_seq     = enc.info.frame_seq;
    sink_frame.rtp_timestamp = enc.info.rtp_timestamp;
    // The A/V-sync hold (v1.3 Q6): the presentation deadline travels
    // with the frame, so the sink's presenter waits for it before it
    // puts the picture on the screen.
    sink_frame.present_at_us = present_at_us;

    // Plan J1: the render stage's timer starts here.
    const auto render_start = std::chrono::steady_clock::now();

    const plugins::Status render_rc = (*sink_)->render(sink_frame);
    // Plan J1: the render stage — the sink's own cost, which on the GPU
    // path is the present and on the CPU path is the pixel copy into the
    // window.
    state_->stage_timings.record(
        Stage::kRender,
        static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - render_start).count()));
    // Phase 4.2 / D2: the frame reached the sink.  This is the
    // "rendered" event — the freeze detector in the stats sink measures
    // the gap between two of these.
    if (render_rc == plugins::kOk) {
        state_->video_stats.on_frame_rendered(
            static_cast<std::int64_t>(enc.info.capture_ts_us));
        // Plan E9: the frame reached the sink — record what the operator
        // is now looking at, so a host can answer "the user clicked on
        // what they were looking at".
        if (note_displayed_frame_) {
            note_displayed_frame_(
                static_cast<std::int64_t>(enc.info.capture_ts_us),
                enc.info.frame_seq);
        }
        // Plan J3: the frame reached the viewer — feed the QoE
        // collector's end-to-end latency and the presented frame rate.
        if (note_frame_presented_) {
            note_frame_presented_(
                static_cast<std::int64_t>(enc.info.capture_ts_us),
                enc.info.frame_seq,
                static_cast<double>(config_->video_fps));
        }
        // Plan J3: the sharpness proxy.  The luma plane is right here —
        // the decoded frame's own pixels — and the collector is the only
        // party that knows how to turn a picture into a sharpness number,
        // so the engine carries the pixels over.
        //
        // Only the **planar YUV** layouts have a luma plane the
        // collector can read (it computes a 3x3 Laplacian over the
        // luma).  A BGRA frame has no luma at all, and converting one
        // would cost more than the metric is worth — so the proxy simply
        // is not measured for those frames, and the snapshot says so by
        // staying at zero.
        if (video_frame::is_planar_yuv_420(layout.format) &&
            planes[0] != nullptr && note_sharpness_) {
            note_sharpness_(planes[0], stride_y, w, h);
        }
    } else {
        state_->video_stats.on_frame_dropped(
            detail::VideoDropReason::kDecoderError);
    }
    ++state_->video_rx_cpu_frames;
}

// ---------------------------------------------------------------------------
// The GPU presentation path
// ---------------------------------------------------------------------------

plugins::Status VideoPipeline::render_decoded_gpu_frame(
    const plugins::EncodedVideoFrame& enc,
    std::int64_t capture_ts_us,
    std::int64_t present_at_us) noexcept {
    if (!*decoder_ || !*sink_) return plugins::kErrNotReady;

    // The surface comes from the codec's own output pool — the codec
    // knows the native geometry and the backend-specific allocation
    // (D3D11 texture, VA surface, ...).  Without a pool there is nowhere
    // to decode into.
    const std::shared_ptr<plugins::GpuBufferPool>& pool =
        state_->video_decode_pool;
    if (!pool) return plugins::kErrUnsupported;

    const plugins::VideoCodecConfig codec_cfg =
        *decoder_ ? (*decoder_)->config() : plugins::VideoCodecConfig{};
    const std::uint32_t w = codec_cfg.width;
    const std::uint32_t h = codec_cfg.height;
    if (w == 0 || h == 0) return plugins::kErrUnsupported;

    plugins::GpuBuffer* surface = pool->acquire(w, h, codec_cfg.pixel_format);
    if (!surface) return plugins::kErrHardwareError;

    // The decoder acquires one reference on the surface it fills (see
    // `IVideoCodec::decode_zero_copy()`), and the engine needs one of
    // its own to hold the surface across the `render()` call.  So the
    // count goes: 1 (the pool's) → 2 (the decoder's) → 3 (the engine's).
    // The engine releases its own reference when the frame is done.
    surface->acquire_ref();

    // Plan J1: the GPU decode's own cost.
    const auto gpu_decode_start = std::chrono::steady_clock::now();
    const plugins::Status decode_rc =
        (*decoder_)->decode_zero_copy(enc, *surface);
    state_->stage_timings.record(
        Stage::kDecode,
        static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - gpu_decode_start).count()));
    if (decode_rc != plugins::kOk) {
        surface->release_ref();   // the engine's reference
        surface->release_ref();   // the pool's reference
        // `kErrNotReady` is not a decoder failure — see the long note on
        // the CPU path's `decode_rc` check.  It means the decoder is
        // still waiting for the parameter sets or the reference frame,
        // which is the *normal* state for the first frames of a
        // stream.  It is neither a dropped frame nor a reason to ask the
        // peer for a new IDR (asking would start a PLI storm that the
        // decoder would reject again for the very same reason).
        if (decode_rc == plugins::kErrNotReady) {
            return decode_rc;
        }
        // Same signal as on the CPU path: the decoder refused the
        // picture, so the peer has to send a new IDR.
        if (request_keyframe_) request_keyframe_();
        return decode_rc;
    }

    // The timeline metadata travels with the frame so a sink that paces
    // or timestamps its output has what it needs.
    plugins::VideoFrameInfo info{};
    info.capture_ts_us = capture_ts_us;
    info.frame_seq     = enc.info.frame_seq;
    info.rtp_timestamp = enc.info.rtp_timestamp;
    // The A/V-sync hold (v1.3 Q6): the presentation deadline travels
    // with the frame, so the sink's presenter waits for it before it
    // puts the picture on the screen.
    info.present_at_us = present_at_us;

    // Plan J1: the GPU path's decode + render costs.
    const auto gpu_start = std::chrono::steady_clock::now();
    const plugins::Status render_rc = (*sink_)->render(*surface, info);
    state_->stage_timings.record(
        Stage::kRender,
        static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - gpu_start).count()));

    // The engine's reference goes away; the decoder's stays until the
    // next decode (that is the documented contract).
    surface->release_ref();

    return render_rc;
}

// ---------------------------------------------------------------------------
// The outbound paths
// ---------------------------------------------------------------------------

plugins::Status VideoPipeline::encode_and_send_frame(
    const plugins::VideoSourceFrame& frame) noexcept {
    if (!*encoder_ || !*sender_) return plugins::kErrNotReady;

    // ---- The parameter set (remote-desktop plan B12 / B13) ---------------
    //
    // The engine computes the encoder's parameters in ONE place and
    // pushes them here, before the frame is encoded.  Two things can
    // make the parameters change:
    //
    //   1. the host changed the configuration (rare — the ladder and
    //      the bitrate controller both go through this path);
    //   2. the *geometry* of the frame changed (the ladder stepped
    //      down, or the capture device renegotiated).
    //
    // Case 2 is the one that matters for correctness (B13): a geometry
    // change is a parameter-set change, so the encoder must restart and
    // emit the new SPS / PPS with this frame.  Without it the peer's
    // decoder is looking at a frame whose size its parameter sets do
    // not describe, and the picture breaks until the next PLI.
    //
    // The check is cheap (two integer compares) and happens on the tick
    // thread, so it costs nothing in the steady state.
    apply_encoder_params(frame);

    // ---- The GPU surface the frame carries -------------------------------
    //
    // Two producers can hand the engine a picture that lives in GPU
    // memory, and they spell it differently:
    //
    //   - the *capture seam* (remote-desktop plan B10) hands the engine
    //     a `GpuHandle` -- the picture is in GPU memory and there is no
    //     CPU copy of it to fall back to.  That is a *promise*, and the
    //     frame says so with `capture_surface_contract`.
    //
    //   - a Phase-3 / C3 source fills in the flat `gpu_backend` /
    //     `gpu_handle` / `gpu_pitch_bytes` fields.  Those are an
    //     *opt-in* optimisation, and the host turns them on with
    //     `EngineConfig::video_zero_copy`.
    //
    // The engine normalises both into one `GpuHandle` so the rest of
    // the path has a single shape, but keeps the two *contracts* distinct.
    video_frame::GpuHandle surface{};
    if (frame.has_gpu_handle()) {
        surface = frame.gpu_surface();
    }

    const bool frame_has_gpu =
        surface.backend != video_frame::GpuBackend::kNone &&
        surface.handle != nullptr;
    // The capture contract only counts when there *is* a surface: a
    // promise about a picture that is not there promises nothing.
    const bool surface_is_capture_contract =
        frame.capture_surface_contract && frame_has_gpu;
    const bool has_cpu_pixels  = frame.plane_y != nullptr;
    const bool zero_copy_capable =
        (*encoder_) && (*encoder_)->supports_zero_copy_encode();

    // Translate plugins::VideoSourceFrame -> plugins::VideoFrame for the codec.
    //
    // The source frame is a *view* into the producer's own storage, valid
    // only for this call; the codec seam wants a refcounted buffer that
    // stays alive across `encode()`.  So the engine stages its own copy
    // (see `stage_source_frame`).  A software codec may ignore the
    // pixels, but a hardware encoder (NVENC) *must* have them -- with a
    // null buffer it rejects the frame with kErrInvalidParam.
    plugins::VideoFrame raw{};
    raw.info.capture_ts_us = frame.capture_ts_us;
    raw.info.frame_seq     = frame.frame_seq;
    raw.info.rtp_timestamp = frame.rtp_timestamp;
    // The colour description travels with the picture (plan C5): the
    // encoder and the renderer both have to agree on how the luma and
    // the chroma are scaled, or the picture looks broken.
    raw.info.color = frame.color;

    plugins::EncodedVideoFrame encoded{};
    bool encoded_ok = false;

    // Plan J1: the zero-copy path's own encode cost.  It is measured at
    // the call site below and recorded with the rest of the stage budget
    // once the branch is known.  Zero means "the zero-copy path did not
    // run" (the CPU path measured its own cost instead).
    std::uint64_t zero_copy_encode_ns = 0;

    // ---- The GPU zero-copy path ------------------------------------------
    //
    // A frame whose picture lives in GPU memory can go straight to the
    // hardware encoder: no readback, no colour conversion, no copy.  That
    // is the path that makes a 4K screen capture fit inside the CPU
    // budget (plan B.6): the expensive part (a CPU->GPU->CPU round trip
    // per frame) disappears entirely.
    //
    // The handle is *borrowed* from the producer: it is valid for the
    // duration of this call, which is exactly the lifetime the codec
    // seam documents for `encode_zero_copy`.
    if (frame_has_gpu) {
        // The capture seam's own contract is unconditional: the device
        // negotiated a zero-copy surface, so the engine must not quietly
        // stage the frame through the CPU behind the host's back.  The
        // flat Phase-3 handle, on the other hand, is an *opt-in*
        // optimisation the host turns on with
        // `EngineConfig::video_zero_copy`.
        const bool want_zero_copy =
            surface_is_capture_contract ? true : config_->video_zero_copy;

        if (want_zero_copy && zero_copy_capable) {
            // Wrap the borrowed handle in a `GpuBuffer` so the codec seam
            // can take it.  The wrapper does NOT own the surface -- the
            // source keeps it alive for the duration of this call, which
            // is exactly the lifetime contract `encode_zero_copy()`
            // documents ("the caller keeps the GpuBuffer alive until the
            // encoder returns").
            video_frame::GpuBuffer gpu(surface,
                                       frame.width,
                                       frame.height,
                                       frame.format);

            // Plan J1: the encode stage's own cost, measured on this path
            // too.  The CPU path brackets its own `encode()` call; the
            // zero-copy path must bracket its own, or the hardware path
            // would look artificially free in the stage budget (the
            // comment below used to claim exactly that measurement while
            // recording a hardcoded 0).
            const auto zc_enc_start = std::chrono::steady_clock::now();
            const plugins::Status zc_rc =
                (*encoder_)->encode_zero_copy(gpu, encoded);
            zero_copy_encode_ns = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - zc_enc_start).count());
            if (zc_rc == plugins::kOk) {
                encoded_ok = true;
                ++state_->video_zero_copy_frames;
            } else {
                // The codec refused the handle (wrong backend, surface
                // busy, driver error, ...).
                ++state_->video_codec_errors;
                if (surface_is_capture_contract && !has_cpu_pixels) {
                    // There is nothing to fall back *to*: the picture is
                    // in GPU memory and the encoder cannot consume it.
                    // The honest answer is a clear error.
                    ++state_->video_zero_copy_rejected;
                    core::log::Logger::instance().warn(
                        "send_video: the zero-copy encode failed and the "
                        "frame carries no CPU pixels -- the frame is dropped");
                    return zc_rc;
                }
                ++state_->video_zero_copy_fallbacks;
                core::log::Logger::instance().warn(
                    "send_video: the zero-copy encode failed -- falling back "
                    "to the CPU staging path");
            }
        } else if (want_zero_copy && !zero_copy_capable) {
            // The host asked for zero-copy but the codec cannot consume a
            // handle.  Count the missed opportunity so the host can see
            // that the flag alone does not buy anything with this codec.
            if (surface_is_capture_contract && !has_cpu_pixels) {
                // The capture device promised a zero-copy surface and the
                // encoder cannot take it: there is no CPU picture to
                // fall back to, so the frame is dropped -- loudly.
                ++state_->video_zero_copy_rejected;
                core::log::Logger::instance().warn(
                    "send_video: the frame carries a GPU surface but the "
                    "selected encoder does not support zero-copy -- the "
                    "frame is dropped (use a CPU capture or a hardware "
                    "encoder)");
                return plugins::kErrUnsupported;
            }
            ++state_->video_zero_copy_fallbacks;
            core::log::Logger::instance().warn(
                "engine: the zero-copy encode failed — falling back "
                "to the CPU staging path");
        }
    }

    if (!encoded_ok) {
        // Codec-facing pixel format comes from the codec's own config
        // (I420 for every backend today).
        const auto codec_fmt = (*encoder_)->config().pixel_format;
        // Plan J1: the conversion stage — the colour transform and the
        // copy the engine does to get the source's pixels into a
        // codec-facing buffer.  On the zero-copy path this stage does
        // not exist, which is exactly what the budget wants to see: a
        // zero sample count.
        const auto convert_start = std::chrono::steady_clock::now();
        ConversionKind conv_kind = ConversionKind::kNone;
        raw.buffer = stage_source_frame(frame, codec_fmt,
                                        scratch_->video_frame_pool,
                                        &conv_kind);
        const auto convert_end = std::chrono::steady_clock::now();
        state_->stage_timings.record(
            Stage::kConvert,
            static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    convert_end - convert_start).count()));
        // Plan C3: report the format work that was done, so a host can
        // see whether the conversion is costing anything — and see it
        // stay at zero on the zero-copy path.
        if (conv_kind == ConversionKind::kConvert) {
            ++state_->video_format_conversions;
        } else if (conv_kind == ConversionKind::kCopy) {
            ++state_->video_format_copies;
        }
        state_->video_format_canonical = codec_fmt;
        state_->video_format_source    = frame.format;
        if (!raw.buffer) {
            // The frame cannot be staged (no planes, zero dimensions, or a
            // packed source format).  Software codecs can still encode a
            // synthetic frame without pixels, so we only *warn* here and let
            // the codec decide -- a hardware codec will report the failure
            // through its own error path.
            core::log::Logger::instance().warn(
                "engine: the source frame could not be staged into a "
                "codec-facing pixel buffer (the encoder receives no pixels)");
        }

        // Encode -- reuse the engine's encode buffer (P0#4).  Reserve a
        // typical IDR size on first use; subsequent calls within the same
        // capacity reuse the storage and only pay the per-byte conversion
        // cost inside the codec.  H.264 frames can spike above 64 KiB
        // (high-bitrate 1080p60) -- when that happens we resize and pay
        // one reallocation.
        constexpr std::size_t kInitialVideoEncCap = 64 * 1024;
        if (scratch_->video_enc_buf.capacity() < kInitialVideoEncCap) {
            scratch_->video_enc_buf.reserve(kInitialVideoEncCap);
        }
        // Plan J1: the encode stage's own cost.  The codec is the stage
        // the plan's budget is really about ("capture → encode →
        // packetize"), and the codec already reports its own latency in
        // `VideoCodecStats::encode_latency_us_total` — but that number
        // is the codec's *self-report*, measured from inside the codec.
        // The engine's measurement brackets the whole call, so a codec
        // that lies about its own latency cannot hide from the budget.
        std::uint64_t encode_ns = 0;
        {
            const auto enc_start = std::chrono::steady_clock::now();
            const auto enc_rc = (*encoder_)->encode(raw,
                                                     scratch_->video_enc_buf.data(),
                                                     scratch_->video_enc_buf.capacity(),
                                                     encoded);
            const auto enc_end = std::chrono::steady_clock::now();
            encode_ns = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    enc_end - enc_start).count());
            if (enc_rc == plugins::kErrTryAgain) {
                // Asynchronous encoder still filling its pipeline (AMF):
                // no packet yet is normal flow control, not a failure and
                // certainly not a buffer-size problem -- do not resize/retry,
                // do not log an error, just drop this call.
                state_->stage_timings.record(Stage::kEncode, encode_ns);
                return plugins::kErrTryAgain;
            }
            if (enc_rc != plugins::kOk) {
                // Codec may need a larger buffer than reserved (e.g. very high
                // bitrate IDR).  Resize to the codec's expected capacity and retry
                // exactly once to avoid an unbounded loop on a misbehaving codec.
                const std::size_t needed = encoded.payload.size();
                if (needed == 0 || needed > scratch_->video_enc_buf.capacity() * 4) {
                    state_->stage_timings.record(Stage::kEncode, encode_ns);
                    return plugins::kErrInternal;  // give up on pathological sizes
                }
                scratch_->video_enc_buf.reserve(needed);
                const auto retry_start = std::chrono::steady_clock::now();
                const auto retry_rc = (*encoder_)->encode(raw,
                                                          scratch_->video_enc_buf.data(),
                                                          scratch_->video_enc_buf.capacity(),
                                                          encoded);
                const auto retry_end = std::chrono::steady_clock::now();
                encode_ns += static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        retry_end - retry_start).count());
                state_->stage_timings.record(Stage::kEncode, encode_ns);
                if (retry_rc != plugins::kOk) {
                    return plugins::kErrInternal;
                }
            } else {
                state_->stage_timings.record(Stage::kEncode, encode_ns);
                // The frame was staged through the CPU and encoded: the
                // counterpart of `video_zero_copy_frames`, so a host can
                // see the split between the two paths.
                ++state_->video_staged_frames;
            }
        }
    } else {
        // The zero-copy path: the codec consumed a native GPU handle, so
        // there was no staging copy — but the *encode* still costs time,
        // and the budget is about the whole stage.  Measure it here too,
        // or the hardware path would look artificially free.
        //
        // The measurement was taken at the `encode_zero_copy()` call site
        // above; it is recorded here because this is where the path is
        // known to be the zero-copy one.
        state_->stage_timings.record(Stage::kEncode, zero_copy_encode_ns);
        // Plan C3: no format work happened at all on this path — the
        // picture reached the encoder as the native surface the device
        // produced.
        ++state_->video_format_zero_copy;
        state_->video_format_source = frame.format;
    }

    // The tail of this function is shared with the zero-copy pump (plan
    // B10): the GPU path encodes on its own and then needs exactly the
    // same push.  Sharing the tail is what keeps the two paths from
    // drifting apart.
    return push_encoded_frame(encoded, frame.rtp_timestamp,
                               frame.frame_seq, frame.capture_ts_us);
}

void VideoPipeline::apply_encoder_params(
    const plugins::VideoSourceFrame& frame) noexcept {
    if (!*encoder_) return;

    auto& vstate = *state_;

    // ---- The inputs -------------------------------------------------------
    //
    // The *configured* geometry is the starting point.  But the frame in
    // hand is the authority on what is actually being sent: the ladder
    // may have stepped the resolution down, or the capture device may
    // have renegotiated.  When the frame disagrees with the
    // configuration, the frame wins — it is what the peer will receive.
    detail::VideoEncoderParamInputs in;
    in.width  = config_->video_width;
    in.height = config_->video_height;
    in.fps    = config_->video_fps;
    // The bitrate comes from the codec's own configuration: the engine
    // does not run a video rate controller yet (the ladder / BWE work is
    // plan item D1–D4, in M3), so the codec's current value *is* the
    // value in force.  Reading it back keeps this function from
    // clobbering a bitrate the host set on the codec directly.
    in.bitrate_bps = (*encoder_)->config().bitrate_bps;
    in.keyframe_interval = 60;
    in.pixel_format = (*encoder_)->config().pixel_format;
    in.content_hint = config_->video_content_hint;
    // The colour description comes from the *frame*: the picture's own
    // colour description is what the encoder has to code (plan C5).
    in.color = frame.color;

    // The ROI (plan C4): the host's rectangle is in *capture* pixels.
    // The capture resolution is the frame's own size — the frame knows
    // what it is — and the scaling into the output resolution happens in
    // `compute_video_encoder_params()`, so the ROI survives a ladder
    // resolution change.
    in.roi = config_->video_roi;
    in.capture_width = frame.width;
    in.capture_height = frame.height;

    if (frame.width != 0 && frame.height != 0) {
        in.width  = frame.width;
        in.height = frame.height;
    }

    // ---- The rate controller's level (remote-desktop plan D4) -----------
    //
    // The controller owns the ladder; the engine turns its level into
    // the encoder's parameter set.  The controller's *target bitrate*
    // is what reaches the encoder — the bitrate the codec is asked to
    // produce, not only the pacer rate (plan D4's acceptance).
    //
    // The geometry comes from the controller too, but only when the
    // controller actually moved it: the frame in hand is still the
    // authority on what is being sent (a capture device may renegotiate
    // at any time, and the frame knows).
    if (*bitrate_controller_) {
        const plugins::VideoLadderLevel level =
            (*bitrate_controller_)->current_level();
        if (level.bitrate_bps > 0) {
            in.bitrate_bps = level.bitrate_bps;
        }
        if (level.fps > 0) {
            in.fps = level.fps;
        }
        // The controller only overrides the geometry when the *ladder*
        // says so.  A controller that has not moved keeps the frame's
        // geometry.
        if (vstate.video_encoder_params_set &&
            (level.width != vstate.video_encoder_params.width ||
             level.height != vstate.video_encoder_params.height)) {
            in.width  = level.width;
            in.height = level.height;
        }
    }

    const plugins::VideoEncoderParams wanted =
        detail::compute_video_encoder_params(in);

    // ---- Has anything changed? --------------------------------------------
    //
    // Before the first push there is nothing to compare against, so the
    // parameters are pushed unconditionally.  The codec was already
    // configured with the same geometry at `open()` time, so this is a
    // no-op for the codec — but it establishes the baseline the
    // comparison uses.
    if (vstate.video_encoder_params_set &&
        vstate.video_encoder_params.width  == wanted.width  &&
        vstate.video_encoder_params.height == wanted.height &&
        vstate.video_encoder_params.fps == wanted.fps &&
        vstate.video_encoder_params.bitrate_bps == wanted.bitrate_bps &&
        vstate.video_encoder_params.keyframe_interval == wanted.keyframe_interval &&
        vstate.video_encoder_params.pixel_format == wanted.pixel_format &&
        vstate.video_encoder_params.content_hint == wanted.content_hint &&
        vstate.video_encoder_params.qp == wanted.qp &&
        vstate.video_encoder_params.color.range == wanted.color.range &&
        vstate.video_encoder_params.color.matrix == wanted.color.matrix) {
        return;
    }

    // ---- A geometry change is a parameter-set change (B13) --------------
    //
    // The peer cannot decode a frame whose geometry its parameter sets
    // do not describe.  The encoder must therefore restart and emit the
    // new parameter set with the next frame — no PLI round-trip.
    const bool restart =
        vstate.video_encoder_params_set &&
        detail::video_params_need_restart(vstate.video_encoder_params, wanted);

    const plugins::Status rc = (*encoder_)->set_params(wanted);
    if (rc != plugins::kOk) {
        core::log::Logger::instance().warn(
            "engine: the video codec rejected the parameter set "
            "(the encoder keeps its previous parameters)");
        return;
    }

    vstate.video_encoder_params     = wanted;
    vstate.video_encoder_params_set = true;

    if (restart) {
        ++vstate.video_encoder_restarts;
        core::log::Logger::instance().info(
            "engine: the video geometry changed to " +
            std::to_string(wanted.width) + "x" +
            std::to_string(wanted.height) +
            " — the encoder restarted and the new parameter set travels "
            "with the next frame");
    }
}

plugins::Status VideoPipeline::push_encoded_frame(
    const plugins::EncodedVideoFrame& encoded,
    std::uint32_t rtp_timestamp,
    std::uint32_t frame_seq,
    std::int64_t capture_ts_us) noexcept {
    if (!*sender_) return plugins::kErrNotReady;

    // Mark keyframe so the sender packet callback gives it kVideoKeyframe
    // priority (consumed on the marker=true packet).
    if (encoded.is_keyframe) {
        state_->video_keyframe_pending_.store(true, std::memory_order_release);
    }

    // Phase 4.2 / D2: record the encoded frame in the *outbound* quality
    // statistics.  The QP is the encoder's own quality signal — it says
    // how much detail the encoder had to drop to hit the bitrate — so it
    // belongs to the outbound stream, not to the inbound one.
    state_->video_stats.on_frame_encoded(
        static_cast<std::int64_t>(capture_ts_us),
        static_cast<std::uint32_t>(encoded.payload.size()),
        encoded.is_keyframe,
        static_cast<int>(encoded.qp));

    // Packetize (the sender's packet callback handles RTP header assembly
    // + SRTP protect + scheduler enqueue).
    //
    // Plan J1: the packetize stage is the third term of the plan's
    // budget ("capture → encode → packetize").  It is measured around
    // the whole `push_frame` call, so it covers the RTP header assembly,
    // the STAP-A / FU-A fragmentation and the SRTP protection.
    const auto packetize_start = std::chrono::steady_clock::now();
    const plugins::Status push_rc = (*sender_)->push_frame(encoded, rtp_timestamp);
    const auto packetize_end = std::chrono::steady_clock::now();
    state_->stage_timings.record(
        Stage::kPacketize,
        static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                packetize_end - packetize_start).count()));
    if (push_rc == plugins::kOk) {
        // v1.1 V1: one encoded frame accepted by the sender pipeline.
        ++state_->video_frames_sent;
        // v1.1 T1: record the outbound ref_frame mapping (id == frame_seq).
        if (record_ref_frame_) {
            record_ref_frame_(static_cast<std::uint64_t>(frame_seq),
                              static_cast<std::int64_t>(capture_ts_us));
        }
    }
    return push_rc;
}

// ---------------------------------------------------------------------------
// The sender wiring
// ---------------------------------------------------------------------------

void VideoPipeline::wire_default_sender() noexcept {
    if (!*sender_) return;

    (*sender_)->set_packet_callback(
        [this](plugins::BufferView payload,
               std::uint32_t rtp_ts,
               std::uint16_t seq,
               bool marker) {
            // The payload type is the *negotiated* one (C9 / C11): it is
            // the number the description exchange settled on, so the peer
            // recognises the stream.  Before a negotiation happened the
            // locally configured number is the fallback, which keeps a
            // host that drives the engine without SDP working.
            const std::uint8_t negotiated_pt =
                state_->negotiated_video_pt.load(std::memory_order_relaxed);
            const std::uint8_t local_pt =
                state_->video_payload_type != 0
                    ? state_->video_payload_type
                    : config_->video_sender_tuning.payload_type;
            const std::uint8_t pt = negotiated_pt != 0 ? negotiated_pt : local_pt;

            // The priority: a key frame is worth more than a delta frame,
            // so it takes the scheduler's higher-priority slot.
            plugins::Priority prio = plugins::Priority::kVideo;
            if (marker &&
                state_->video_keyframe_pending_.load(std::memory_order_acquire)) {
                prio = plugins::Priority::kVideoKeyframe;
                state_->video_keyframe_pending_.store(false,
                                                       std::memory_order_release);
            }

            if (send_packet_) {
                send_packet_(payload, rtp_ts, seq, marker, pt,
                             config_->video_sender_tuning.ssrc, prio,
                             /*count_bytes=*/true);
            }
        });
}

void VideoPipeline::wire_rtx_sender() noexcept {
    if (!*sender_) return;

    (*sender_)->set_rtx_packet_callback(
        [this](const plugins::VideoSenderRtxPacket& p) {
            const std::uint8_t rtx_pt = state_->rtx_payload_type;
            if (rtx_pt == 0) return;   // not negotiated — nothing to send on

            const std::uint32_t rtx_ssrc = state_->rtx_ssrc;
            if (rtx_ssrc == 0) return;

            ++state_->rtx_packets_sent;

            if (send_packet_) {
                send_packet_(p.payload, p.rtp_timestamp, p.rtx_seq,
                             p.marker, rtx_pt, rtx_ssrc,
                             plugins::Priority::kVideo,
                             /*count_bytes=*/false);
            }
        });

    // The sender only takes the RFC 4588 path when the engine says the
    // retransmission stream was negotiated — otherwise it re-sends the
    // original packet (the pre-RTX behaviour).
    (*sender_)->set_rtx_enabled(state_->rtx_negotiated);
}

void VideoPipeline::apply_negotiated_rtx() noexcept {
    // ---- The receiver: which payload type carries retransmissions ------
    //
    // The receiver unwraps the OSN header and restores the original's
    // sequence number.  It must not do that for a payload type that is
    // not the negotiated retransmission one — the OSN of an ordinary
    // packet would be garbage, and the restored sequence number would be
    // nonsense.
    if (*receiver_) {
        (*receiver_)->set_rtx_payload_type(
            state_->rtx_negotiated ? state_->rtx_payload_type : 0);
    }

    // ---- The sender: the RFC 4588 path and its outbound callback -------
    //
    // The callback is wired unconditionally (so a *later* negotiation
    // can turn the feature on without rebuilding the sender), but the
    // sender only *takes* the RFC 4588 path when it is enabled.
    if (*sender_) {
        wire_rtx_sender();
    }
}

// ---------------------------------------------------------------------------
// The host-facing entry points
// ---------------------------------------------------------------------------

void VideoPipeline::set_video_sink(
    std::unique_ptr<plugins::IVideoSink> sink) noexcept {
    if (*sink_) {
        (*sink_)->close();
        sink_->reset();
    }
    *sink_ = std::move(sink);
    if (*sink_) {
        if ((*sink_)->open() != plugins::kOk) {
            report(core::kVideoSinkOpenFailed, "video_sink open failed");
            sink_->reset();
        }
    }
}

void VideoPipeline::set_video_source(
    std::unique_ptr<plugins::IVideoSource> source) noexcept {
    if (*source_) {
        (*source_)->close();
        source_->reset();
    }
    *source_ = std::move(source);
    if (*source_) {
        if ((*source_)->open() != plugins::kOk) {
            report(core::kVideoSourceOpenFailed, "video_source open failed");
            source_->reset();
        }
    }
}

plugins::Status VideoPipeline::start_source() noexcept {
    // Remote-desktop plan A10: the capture device is opened with the
    // rest of the video plugins (at open() time), so there is nothing
    // to start here — the pump drives it from the tick thread.
    if (*source_) {
        (*source_)->start();
        return plugins::kOk;
    }
    // A capture device needs no start: it was opened with the rest of
    // the video plugins, and the pump drives it from the tick thread.
    if (*capture_) {
        return plugins::kOk;
    }
    return plugins::kErrNotReady;
}

void VideoPipeline::stop_source() noexcept {
    if (*source_) {
        (*source_)->stop();
    }
    // The capture device stays open: stopping the source does not mean
    // "stop the screen capture".  The device is closed when the engine
    // shuts its video plugins down (see shutdown()).
}

// ---------------------------------------------------------------------------
// The teardown
// ---------------------------------------------------------------------------

void VideoPipeline::shutdown() noexcept {
    auto close_all = [](auto& p) {
        if (p) p->close();
        p.reset();
    };

    stop_source();   // stop video source if running

    if (source_)  close_all(*source_);
    if (sink_)    close_all(*sink_);
    if (receiver_) close_all(*receiver_);
    if (sender_)  close_all(*sender_);
    if (encoder_) close_all(*encoder_);
    if (decoder_) close_all(*decoder_);
    if (codec_view_) codec_view_->reset();

    // v1-video-render-engine D2: the negotiated sink backend and its
    // degradation reason are per-session, so a re-open() starts from a
    // clean slate (an old "backend-open-failed" must not leak into the
    // next session's stats).
    if (sink_backend_) sink_backend_->clear();
    if (sink_backend_reason_) sink_backend_reason_->clear();

    // Remote-desktop plan D1: the rate controller closes with the rest
    // of the video plugins.
    if (bitrate_controller_) close_all(*bitrate_controller_);

    // The video-quality statistics sink (Phase 4.2 / D2) is *not* a
    // plugin -- it has no open()/close().  Resetting it here clears the
    // per-session counters so a re-open() does not report the previous
    // session's freezes and drops.
    if (state_) state_->video_stats.reset();

    // The capture device (remote-desktop plan A1) is a *device*: it may
    // own an OS handle (a DXGI duplication, a PipeWire stream), so it
    // has to be closed explicitly rather than merely dropped.
    //
    // It is closed **last**, after the GPU mailbox has been cleared: the
    // device's producer thread pushes into that mailbox, and a pending
    // frame would hold a `GpuBuffer` whose texture belongs to the
    // device that is about to be torn down.  Clearing it first drops
    // that reference while the device is still alive.
    if (state_) {
        state_->gpu_mailbox.clear();
        state_->capture_gpu_wired = false;
    }
    if (capture_) close_all(*capture_);

    // Remote-desktop plan H1 / H2: the *extra* video streams own their
    // own plugin instances, so they are closed with the rest of the
    // video plugins.  (The default stream's instances are the members
    // closed above.)
    if (shutdown_extra_streams_) shutdown_extra_streams_();
}

}  // namespace nimrtc::engine::detail
