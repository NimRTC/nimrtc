/**
 * @file src/engine/src/transport_manager.hpp
 * @brief PRIVATE engine collaborator: ICE / DTLS / SRTP orchestration facade.
 *
 * Contains **no** concrete backend type (no `ice::IceTransport`, no
 * `DtlsSessionWolfSSL`, no libsrtp type) — it speaks the `plugins::`
 * interfaces only, and names the DTLS / SRTP types solely as forward
 * declarations. It never includes the engine impl header and never names
 * `NimRTCEngine::Impl`.
 *
 * Since v1-transport-manager-facade (A4b1) the class is an **injected
 * facade over the engine's transport state**: the constructor receives
 * references to the five transport members the engine still owns
 * (`Impl::dtls` / `srtp` / `session` / `security` / `feedback`) and the
 * narrow accessors below hand them back as writable references.  The
 * state does not move — the class holds references, owns nothing.
 * Cross-collaborator session state is still passed as a
 * `detail::SessionState&` parameter (see v1-transport-manager-collaborator
 * §一·补).
 *
 * Since v1-transport-manager-session (A4b2) the four *behaviour* methods
 * carry the engine members they need as parameters from the forwarding
 * stubs in `engine_transport.cpp`: the engine's `EngineConfig`, its
 * error / ICE-restart / peer-restart callbacks, the `ice_t_` handle, and
 * std::function hooks for the engine-method callbacks the moved bodies
 * register (current_pair / on_control_bytes / on_transport_recv).  The
 * methods return the engine's `open()` return codes (0 = success, the
 * same `core::kEngine*` codes the stubs used to return).
 */
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>

#include "engine_feedback_state.hpp"   // detail::FeedbackState (type only)
#include "engine_rate_window.hpp"      // detail::RateWindow (type only)
#include "engine_security_state.hpp"   // detail::SecurityState (type only)
#include "engine_session_state.hpp"    // detail::SessionState (type only)
#include "engine_xr_state.hpp"         // detail::XrState (type only)
#include "video_stream_set.hpp"        // detail::VideoStreamSet (type only)
//
// ADR-080 (v1-transport-manager-pacing): every header included here — direct
// or transitive — must compile unconditionally.  `engine_video_state.hpp` is
// deliberately **not** included: it drags in `video_stats_bridge.hpp`, which
// sizes `detail::VideoState` differently under `NIMRTC_HAS_VIDEO_STATS`, and a
// `VideoState&` crossing the engine/test TU boundary would be an ODR violation.
// The pacing methods therefore take the unconditionally-compiled pieces
// (`VideoStreamSet` / `RateWindow`) instead of the whole aggregate.

#include <nimrtc/engine/engine.hpp>               // EngineConfig / EngineErrorCallback /
                                                  // EnginePeerRestartCallback / IceCandidatePairInfo
#include <nimrtc/transport/transport_stack.hpp>  // nimrtc::TransportSession

// The plugin seams the BWE / pacing methods speak (v1-transport-manager-bwe).
// Pure interfaces only — no concrete backend type (ADR-025).
#include <nimrtc/plugins/bwe.hpp>             // plugins::IBwe
#include <nimrtc/plugins/ice_transport.hpp>   // plugins::IICETransport
#include <nimrtc/plugins/net_feedback.hpp>    // plugins::INetFeedback
#include <nimrtc/plugins/scheduler.hpp>       // plugins::IScheduler
#include <nimrtc/plugins/video_bitrate_controller.hpp>  // plugins::IVideoBitrateController
#include <nimrtc/plugins/video_codec.hpp>     // plugins::IVideoCodec
#include <nimrtc/plugins/xr_report.hpp>       // plugins::IXrReport

// Forward declarations only — the header must not drag in the concrete
// backends.  `nimrtc::dtls::IDtlsSession` is an interface,
// `nimrtc::srtp::SrtpContext` a concrete backend; both appear here as
// *names* only (v1-transport-manager-facade spec §二).
namespace nimrtc::dtls {
class IDtlsSession;
}  // namespace nimrtc::dtls

namespace nimrtc::srtp {
class SrtpContext;
}  // namespace nimrtc::srtp

namespace nimrtc::engine::detail {

class TransportManager {
public:
    // Injected construction: the collaborator does **not** own the state,
    // it holds references to the engine's five transport members.
    TransportManager(
        std::weak_ptr<nimrtc::dtls::IDtlsSession>& dtls,
        std::unique_ptr<nimrtc::srtp::SrtpContext>& srtp,
        TransportSession& session,
        detail::SecurityState& security,
        detail::FeedbackState& feedback);
    ~TransportManager();

    TransportManager(const TransportManager&) = delete;
    TransportManager& operator=(const TransportManager&) = delete;

    // ---- Narrow accessors (writable references to the engine's state) ----
    std::weak_ptr<nimrtc::dtls::IDtlsSession>& dtls_session();
    std::unique_ptr<nimrtc::srtp::SrtpContext>& srtp_context();
    TransportSession& transport_session();
    detail::SecurityState& security_state();
    detail::FeedbackState& feedback_state();

    // ---- BWE / pacing (v1-transport-manager-bwe) --------------------------
    //
    // The engine members these methods used to reach (`config_`,
    // `on_error_`, `ice_t_`, `bwe_`, `net_feedback_`, `xr_report_`,
    // `scheduler_`) are passed in as parameters by the forwarding stubs in
    // `engine_transport.cpp` (A4b2's "参数传入" pattern).  The `unique_ptr`
    // slots are references so the plugin create / close / reset performed
    // here writes back to the engine's copies; `ice` is a value pointer
    // (read-only here — the engine never re-assigns `ice_t_` in this slice).
    void init_bwe_scheduler(
        const EngineConfig& config,
        const EngineErrorCallback& on_error,
        plugins::IICETransport* ice,
        std::unique_ptr<plugins::IBwe>& bwe,
        std::unique_ptr<plugins::INetFeedback>& net_feedback,
        std::unique_ptr<plugins::IXrReport>& xr_report,
        std::unique_ptr<plugins::IScheduler>& scheduler) noexcept;
    void feed_bwe_from_net_feedback(
        std::unique_ptr<plugins::INetFeedback>& net_feedback,
        std::unique_ptr<plugins::IBwe>& bwe) noexcept;
    void shutdown_bwe_scheduler(
        plugins::IICETransport* ice,
        std::unique_ptr<plugins::IBwe>& bwe,
        std::unique_ptr<plugins::INetFeedback>& net_feedback,
        std::unique_ptr<plugins::IXrReport>& xr_report,
        std::unique_ptr<plugins::IScheduler>& scheduler) noexcept;

    // ---- Pacing / bitrate allocation (v1-transport-manager-pacing) ------
    //
    // The engine members these methods used to reach (`config_`,
    // `scheduler_`, `bwe_`, `audio_bitrate_current_bps_`,
    // `video_bitrate_controller_`, `video_codec_`) are passed in as
    // parameters by the forwarding stubs in `engine_transport.cpp` (A4b2's
    // "参数传入" pattern).  `impl_->xr` rides the same path: the
    // injected-constructor contract is frozen by A4b1 (the pimpl holds
    // exactly five references), so the state stays in the engine's `Impl`
    // and is handed over per call — the spec §二's preferred fallback.
    // The `unique_ptr` slots are references so the reset performed here
    // writes back to the engine's copies.
    //
    // ADR-080 (decision 2): `feed_video_measured_bitrate` and
    // `compute_video_stream_shares` do **not** take `detail::VideoState&`.
    // The whole aggregate is conditionally compiled (`NIMRTC_HAS_VIDEO_STATS`
    // resizes `VideoStatsBridge`), so passing it across the engine/test TU
    // boundary would be an ODR violation.  The methods take the pieces they
    // actually use — `VideoStreamSet` / `video_bytes_sent` / `RateWindow`,
    // all unconditionally compiled — and the forwarding stubs unwrap the
    // aggregate into them.
    void update_pacing_rates(
        const EngineConfig& config,
        std::unique_ptr<plugins::IScheduler>& scheduler,
        std::unique_ptr<plugins::IBwe>& bwe,
        int audio_bitrate_current_bps,
        detail::XrState& xr) noexcept;
    void feed_video_measured_bitrate(
        std::unique_ptr<plugins::IVideoBitrateController>& controller,
        detail::VideoStreamSet& video_streams,
        std::uint64_t& video_bytes_sent,
        detail::RateWindow& video_rate_window) noexcept;
    void compute_video_stream_shares(
        std::uint32_t estimate,
        const EngineConfig& config,
        std::unique_ptr<plugins::IVideoCodec>& video_codec,
        detail::XrState& xr,
        detail::VideoStreamSet& video_streams) noexcept;

    // ---- transport strategy / session ----
    std::uint32_t init_transport_strategy(
        SessionState& state, const EngineConfig& config,
        const EngineErrorCallback& on_error) noexcept;
    std::uint32_t init_transport_session(
        SessionState& state, const EngineConfig& config,
        const EngineErrorCallback& on_error,
        plugins::IICETransport*& ice,
        const plugins::OnIceRestart& on_ice_restart,
        const NimRTCEngine::EnginePeerRestartCallback& on_peer_restart,
        std::function<std::optional<IceCandidatePairInfo>()> current_pair,
        std::function<void(std::span<const std::uint8_t>)> on_control_bytes) noexcept;

    // ---- DataChannel / DTLS ----
    std::uint32_t init_datachannel_registry(
        SessionState& state, const EngineConfig& config,
        const EngineErrorCallback& on_error, std::string& resolved_dc_factory_id) noexcept;
    std::uint32_t init_dtls_handshake(
        SessionState& state, const EngineConfig& config,
        const EngineErrorCallback& on_error, plugins::IICETransport* ice,
        std::function<void(const plugins::BufferView&)> on_transport_recv) noexcept;

    // ---- SRTP ----
    void drain_dtls(SessionState& state);
    void maybe_install_srtp_keys(SessionState& state);

    // ---- ICE send gate / recovery ----
    void update_ice_send_gate(SessionState& state);
    void poll_ice_recovery(SessionState& state);

    // ---- inbound demux (skeleton) ----
    void on_transport_recv(SessionState& state);

private:
    struct Impl;             // pimpl: holds references, owns nothing (A4b1)
    std::unique_ptr<Impl> impl_;
};

}  // namespace nimrtc::engine::detail
