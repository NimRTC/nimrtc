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
#include <nimrtc/plugins/video_codec.hpp>     // plugins::IVideoEncoder / IVideoDecoder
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

namespace nimrtc::rtp {
struct PacketView;  // receive-side parser type (ADR-025 — not concentrated)
}  // namespace nimrtc::rtp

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
    // `video_bitrate_controller_`, `video_encoder_`) are passed in as
    // parameters by the forwarding stubs in `engine_transport.cpp` (A4b2's
    // "参数传入" pattern).  The peer's TMMBR limit rides the same path:
    // it used to be read out of `detail::XrState`, but the XR / TMMBR
    // state now lives in the RTCP plane collaborator (`rtcp_processor.hpp`,
    // v1.4 plan A3), so the engine hands the limit over as a plain
    // scalar instead of passing the whole state object across.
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
        std::uint32_t peer_tmmbr_limit_bps) noexcept;
    void feed_video_measured_bitrate(
        std::unique_ptr<plugins::IVideoBitrateController>& controller,
        detail::VideoStreamSet& video_streams,
        std::uint64_t& video_bytes_sent,
        detail::RateWindow& video_rate_window) noexcept;
    void compute_video_stream_shares(
        std::uint32_t estimate,
        const EngineConfig& config,
        std::shared_ptr<plugins::IVideoEncoder>& video_encoder,
        std::uint32_t peer_tmmbr_limit_bps,
        detail::VideoStreamSet& video_streams) noexcept;

    // ---- tick() orchestration (v1-transport-manager-tick) ----------------
    // The three transport-plane steps that used to be inlined in the
    // `NimRTCEngine::tick()` body: the BWE→scheduler push, the
    // per-stream split wrapper, and the scheduler drain.  The engine
    // members they reach (`bwe_` / `scheduler_` / the peer's TMMBR limit /
    // `config_` / `video_encoder_` / `impl_->video_state.video_streams` /
    // `ice_t_`) are passed in as parameters by the tick() body (A4b2's
    // "参数传入" pattern).  The `unique_ptr` slots are references so a
    // mutation here would write back to the engine's copies; the tick()
    // delegation is the *only* caller.
    void push_bwe_estimate_to_scheduler(
        std::unique_ptr<plugins::IBwe>& bwe,
        std::unique_ptr<plugins::IScheduler>& scheduler,
        std::uint32_t peer_tmmbr_limit_bps) noexcept;
    void compute_video_stream_shares_from_bwe(
        std::unique_ptr<plugins::IBwe>& bwe,
        const EngineConfig& config,
        std::shared_ptr<plugins::IVideoEncoder>& video_encoder,
        std::uint32_t peer_tmmbr_limit_bps,
        detail::VideoStreamSet& video_streams) noexcept;
    void drain_scheduler(
        SessionState& state,
        plugins::IICETransport* ice,
        std::unique_ptr<plugins::IScheduler>& scheduler) noexcept;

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

    // ---- ICE flap → DTLS rehandshake (moved from engine_transport.cpp) ----
    // v1.1 Dtls2 NAT-rebinding recovery.  The flap detector's state lives in
    // `SessionState` (`last_ice_state` / `ice_connected_once` /
    // `ice_rehandshake_armed`); the DTLS handle is reached through
    // `dtls_session()`.
    void poll_ice_flap_for_rehandshake(SessionState& state,
                                       plugins::IICETransport* ice) noexcept;

    // ---- ICE recovery / call state (moved from engine_transport.cpp) ------
    // v1.4 N3 / D7 / N8: the engine-driven reconnection policy and the
    // call-state machine.  The host-facing report points stay in
    // `engine_transport.cpp` as engine-side callback entries (A3 — the
    // callbacks are engine actions); the moved bodies reach them through
    // std::function hooks (A4b2's "参数传入" pattern): `current_pair` /
    // `report_ice_recovery_terminal` / `refresh_turn_credentials` /
    // `fire_ice_recovery_report` / `fire_call_state` /
    // `current_ice_failure_reason`.
    void poll_ice_recovery(
        SessionState& state,
        plugins::IICETransport* ice,
        std::function<std::optional<IceCandidatePairInfo>()> current_pair,
        std::function<void(std::string_view, std::string_view)> report_terminal,
        std::function<void()> refresh_turn_credentials,
        std::function<void(std::string_view, bool, std::string_view)>
            fire_ice_recovery_report,
        std::function<void(NimRTCEngine::CallStateReport)> fire_call_state) noexcept;
    void execute_ice_recovery_restart(
        SessionState& state,
        plugins::IICETransport* ice,
        std::int64_t now_us,
        std::function<std::optional<IceCandidatePairInfo>()> current_pair,
        std::function<void(std::string_view, std::string_view)> report_terminal,
        std::function<void()> refresh_turn_credentials,
        std::function<void(std::string_view, bool, std::string_view)>
            fire_ice_recovery_report,
        std::function<void(NimRTCEngine::CallStateReport)> fire_call_state) noexcept;
    bool ice_recovery_active(const SessionState& state) const noexcept;
    void poll_call_state(
        SessionState& state,
        plugins::IICETransport* ice,
        std::function<std::string()> current_ice_failure_reason,
        std::function<void(NimRTCEngine::CallStateReport)> fire_call_state) noexcept;

    // ---- report construction (the 判定逻辑 of the engine-side callbacks) ---
    // The four host-facing report points (`fire_ice_recovery_report` /
    // `report_ice_recovery_terminal` / `fail_call_state` / `fire_call_state`)
    // stay in `engine_transport.cpp` as engine actions (A3 — "引擎动作/回
    // 调"); the report-building / once-per-episode / gate decisions they wrap
    // live here so the moved bodies and the callbacks share one
    // implementation.
    void build_ice_recovery_report(
        SessionState& state, std::string_view reason, bool terminal,
        std::string_view terminal_reason,
        NimRTCEngine::IceRecoveryReport& report,
        std::function<std::optional<IceCandidatePairInfo>()> current_pair) noexcept;
    bool begin_terminal_episode(SessionState& state,
                                std::string_view reason) noexcept;
    bool try_fail_call_state(SessionState& state,
                             NimRTCEngine::CallFailure failure,
                             std::string_view reason,
                             NimRTCEngine::CallStateReport& report) noexcept;
    void attach_call_state_context(SessionState& state,
                                   NimRTCEngine::CallStateReport& report) noexcept;

    // ---- ICE send gate (Q5, moved from engine_transport.cpp) ---------------
    void update_ice_send_gate(SessionState& state,
                              plugins::IICETransport* ice) noexcept;

    // ---- inbound demux / DTLS / SRTP (moved from engine_transport.cpp) -----
    // The receive path's engine members (`is_open()` / `is_ice_connected()` /
    // `handle_rtcp` / `handle_rtp` / `video_encoder_` / `state_` /
    // `fail_call_state` / `on_control_bytes`) are passed in as parameters by
    // the forwarding stubs (A4b2).  `rtp::PacketView` is forward-declared —
    // the receive-side parser is not concentrated to one file (ADR-025).
    void on_transport_recv(
        SessionState& state,
        plugins::IICETransport* ice,
        const plugins::BufferView& pkt,
        std::function<bool()> is_open,
        std::function<bool()> is_ice_connected,
        std::shared_ptr<plugins::IVideoEncoder>& video_encoder,
        bool is_open_state,
        std::function<void(plugins::BufferView)> handle_rtcp,
        std::function<void(const rtp::PacketView&)> handle_rtp,
        std::function<void(NimRTCEngine::CallFailure, std::string_view)>
            fail_call_state,
        std::function<void(std::span<const std::uint8_t>)> on_control_bytes) noexcept;
    void dispatch_media_inbound(
        plugins::BufferView view, bool tried_srtp,
        std::function<void(plugins::BufferView)> handle_rtcp,
        std::function<void(const rtp::PacketView&)> handle_rtp) noexcept;
    void feed_media_inbound(
        const std::uint8_t* pkt, std::size_t len,
        std::function<bool()> is_open,
        std::function<void(plugins::BufferView)> handle_rtcp,
        std::function<void(const rtp::PacketView&)> handle_rtp) noexcept;
    int drain_dtls(
        SessionState& state,
        plugins::IICETransport* ice,
        std::shared_ptr<plugins::IVideoEncoder>& video_encoder,
        bool is_open_state,
        std::function<void(NimRTCEngine::CallFailure, std::string_view)>
            fail_call_state,
        std::function<void(std::span<const std::uint8_t>)> on_control_bytes) noexcept;
    void maybe_install_srtp_keys(SessionState& state,
                                 std::shared_ptr<plugins::IVideoEncoder>& video_encoder,
                                 bool is_open_state) noexcept;
    std::uint32_t feed_srtp_inbound(const std::uint8_t* srtp_packet,
                                    std::size_t len) noexcept;

private:
    struct Impl;             // pimpl: holds references, owns nothing (A4b1)
    std::unique_ptr<Impl> impl_;
};

}  // namespace nimrtc::engine::detail
