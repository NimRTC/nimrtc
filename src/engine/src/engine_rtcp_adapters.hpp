/**
 * @file src/engine/src/engine_rtcp_adapters.hpp
 * @brief PRIVATE engine collaborators: the adapters between the RTCP
 *        plane's narrow sinks and the plugin seams behind them.
 *
 * Architecture remediation plan §4.3 (D1 — engine split) and
 * `docs/plan/v1.4-plan.md` §11.4.1 **A3**.
 *
 * This header is PRIVATE: it is not installed and no public header
 * includes it (Layout Invariant 4).
 *
 * ## Why these exist
 *
 * `detail::RtcpProcessor` (see `rtcp_processor.hpp`) reaches the world
 * through four narrow things it does not own: a sink, a protector, a
 * clock and three downstream consumers.  The consumers are *plugin
 * seams* — `plugins::INetFeedback`, `plugins::IXrReport` — whose
 * interfaces the engine already owns.
 *
 * These adapters are the glue: they present a plugin instance through
 * the narrow interface the RTCP plane expects, so the plane never names
 * a plugin type and never grows a copy of a seam's vocabulary.
 *
 * The alternative — passing the plugin pointers straight into the
 * plane — would have put `plugins::INetFeedback` and `plugins::IXrReport`
 * into the plane's header, and the plane's header is included by
 * `engine_impl.hpp`, which is included by every engine translation
 * unit.  The plugin seams are allowed there (`ALWAYS_ALLOWED` in
 * `tools/check_engine_layering.py`), so that would not have been a
 * layering violation — but it would have made the plane's *interface*
 * wider than it needs to be, and the narrow interfaces are what make
 * the plane testable without a plugin registry.
 */
#pragma once

#include <cstdint>

#include <nimrtc/core/bytes.hpp>
#include <nimrtc/core/time.hpp>
#include <nimrtc/plugins/base.hpp>
#include <nimrtc/plugins/net_feedback.hpp>
#include <nimrtc/plugins/xr_report.hpp>

#include "rtcp_processor.hpp"

namespace nimrtc::engine::detail {

/**
 * @brief Presents a `plugins::INetFeedback` collector to the RTCP plane.
 *
 * The collector decides what it understands; the plane hands it the
 * payload type, the FMT and the whole sub-packet.
 */
class NetFeedbackAdapter : public NetFeedbackSink {
public:
    /** Attach a collector (nullptr detaches). */
    void attach(plugins::INetFeedback* collector) noexcept {
        collector_ = collector;
    }

    /** The attached collector. */
    [[nodiscard]] plugins::INetFeedback* collector() const noexcept {
        return collector_;
    }

    bool on_rtcp_block(std::uint8_t payload_type,
                       std::uint8_t fmt,
                       core::ByteSpan block,
                       core::TimePoint now) noexcept override {
        if (!collector_) return false;
        collector_->on_rtcp_block(payload_type, fmt, block, now);
        return true;
    }

    void on_local_sender_report(std::uint32_t lsr_mid32,
                                 core::TimePoint sent_at) noexcept override {
        if (collector_) {
            collector_->on_local_sender_report(lsr_mid32, sent_at);
        }
    }

private:
    plugins::INetFeedback* collector_ = nullptr;
};


/**
 * @brief Presents a `plugins::IXrReport` consumer to the RTCP plane.
 *
 * The consumer decodes the RFC 3611 report blocks for the host; the
 * plane only routes them.
 */
class XrReportAdapter : public XrReportSink {
public:
    /** Attach a consumer (nullptr detaches). */
    void attach(plugins::IXrReport* consumer) noexcept { consumer_ = consumer; }

    /** The attached consumer. */
    [[nodiscard]] plugins::IXrReport* consumer() const noexcept {
        return consumer_;
    }

    bool on_xr_block(std::uint8_t payload_type,
                     core::ByteSpan block,
                     core::TimePoint now) noexcept override {
        if (!consumer_) return false;
        consumer_->on_rtcp_block(payload_type, block, now);
        return true;
    }

private:
    plugins::IXrReport* consumer_ = nullptr;
};


/**
 * @brief Presents the engine's key-frame request path to the RTCP plane.
 *
 * A PLI or a FIR from the peer means "I cannot decode what you are
 * sending".  The engine's answer today is to send an IDR — the
 * `video_sender_` plugin turns the request into a forced keyframe — and
 * the rate controller's answer is to step the resolution ladder down.
 *
 * Both live in the engine, so the plane reports the request and the
 * engine acts on it.
 */
class KeyframeRequestAdapter : public VideoFeedbackSink {
public:
    /** The callback the engine installs (the key-frame request path). */
    using Handler = void (*)(void* self);

    /** Attach the engine's handler. */
    void attach(void* self, Handler handler) noexcept {
        self_ = self;
        handler_ = handler;
    }

    void on_keyframe_requested() noexcept override {
        if (handler_ != nullptr && self_ != nullptr) {
            handler_(self_);
        }
    }

private:
    void*   self_ = nullptr;
    Handler handler_ = nullptr;
};


/**
 * @brief The three adapters the RTCP plane needs, in one place.
 *
 * The plane takes three *downstream consumers* — the net-feedback
 * collector, the XR consumer and the key-frame request path — and the
 * engine owns the plugins behind the first two and the method behind
 * the third.  Keeping the three adapters together means the engine's
 * state header carries one member instead of three.
 *
 * The adapters are *attached* rather than *constructed* with a plugin:
 * the plugins are resolved later (they are optional), so the adapter
 * has to be re-attached whenever the plugin set changes.
 */
struct RtcpAdapters {
    /** The net-feedback collector (the plugin seam's adapter). */
    NetFeedbackAdapter net_feedback;

    /** The XR report consumer (the plugin seam's adapter). */
    XrReportAdapter xr_report;

    /** The key-frame request path (the engine's own method). */
    KeyframeRequestAdapter keyframe;
};

}  // namespace nimrtc::engine::detail
