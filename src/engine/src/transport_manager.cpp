/**
 * @file src/engine/src/transport_manager.cpp
 * @brief The engine's ICE / DTLS / SRTP orchestration — currently a shell.
 *
 * A4a (v1-transport-manager-scaffold) ships the class skeleton and this
 * empty implementation so the engine target still compiles; A4b
 * (v1-transport-manager-wireup) moves the transport-plane behaviour out of
 * `engine_transport.cpp` into these methods.  No logic lives here yet.
 */
#include "transport_manager.hpp"

namespace nimrtc::engine::detail {

struct TransportManager::Impl {
    // A4a: empty shell — A4b fills the pimpl state.
};

TransportManager::TransportManager() = default;
TransportManager::~TransportManager() = default;

// ---- BWE / pacing (A4b fills in) ----
void TransportManager::init_bwe_scheduler() {}
void TransportManager::feed_bwe_from_net_feedback() {}
void TransportManager::shutdown_bwe_scheduler() {}

// ---- transport strategy / session ----
void TransportManager::init_transport_strategy(SessionState& /*state*/) {}
void TransportManager::init_transport_session(SessionState& /*state*/) {}

// ---- DTLS ----
void TransportManager::init_dtls_handshake(SessionState& /*state*/) {}

// ---- SRTP ----
void TransportManager::drain_dtls(SessionState& /*state*/) {}
void TransportManager::maybe_install_srtp_keys(SessionState& /*state*/) {}

// ---- ICE send gate / recovery ----
void TransportManager::update_ice_send_gate(SessionState& /*state*/) {}
void TransportManager::poll_ice_recovery(SessionState& /*state*/) {}

// ---- inbound demux (skeleton) ----
void TransportManager::on_transport_recv(SessionState& /*state*/) {}

}  // namespace nimrtc::engine::detail
