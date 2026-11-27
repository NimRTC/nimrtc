/**
 * @file src/engine/src/transport_manager.hpp
 * @brief PRIVATE engine collaborator: ICE / DTLS / SRTP orchestration.
 *
 * Contains **no** concrete backend type (no `ice::IceTransport`, no
 * `DtlsSessionWolfSSL`, no libsrtp type) — it speaks the `plugins::`
 * interfaces only. It never includes the engine impl header and never names
 * `NimRTCEngine::Impl`; cross-collaborator state is received as a
 * `detail::SessionState&` parameter (see v1-transport-manager-collaborator
 * §一·补).
 */
#pragma once

#include <cstdint>
#include <memory>

#include "engine_session_state.hpp"   // detail::SessionState (type only); see only-read note above

namespace nimrtc::engine::detail {

class TransportManager {
public:
    TransportManager();
    ~TransportManager();

    TransportManager(const TransportManager&) = delete;
    TransportManager& operator=(const TransportManager&) = delete;

    // ---- BWE / pacing (A4b fills in) ----
    void init_bwe_scheduler();
    void feed_bwe_from_net_feedback();
    void shutdown_bwe_scheduler();

    // ---- transport strategy / session ----
    void init_transport_strategy(SessionState& state);
    void init_transport_session(SessionState& state);

    // ---- DTLS ----
    void init_dtls_handshake(SessionState& state);

    // ---- SRTP ----
    void drain_dtls(SessionState& state);
    void maybe_install_srtp_keys(SessionState& state);

    // ---- ICE send gate / recovery ----
    void update_ice_send_gate(SessionState& state);
    void poll_ice_recovery(SessionState& state);

    // ---- inbound demux (skeleton) ----
    void on_transport_recv(SessionState& state);

private:
    struct Impl;             // pimpl-ish: 本片为空壳，A4b 填
    std::unique_ptr<Impl> impl_;
};

}  // namespace nimrtc::engine::detail
