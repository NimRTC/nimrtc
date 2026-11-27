/**
 * @file src/engine/src/transport_manager.cpp
 * @brief The engine's ICE / DTLS / SRTP orchestration — currently a shell.
 *
 * A4a (v1-transport-manager-scaffold) ships the class skeleton and this
 * empty implementation so the engine target still compiles.  A4b1
 * (v1-transport-manager-facade) adds the injected constructor and the
 * five narrow accessors: the class becomes a facade over the engine's
 * transport state, holding references and owning nothing.  No transport
 * logic lives here yet (that is A4b2–A4b6).
 */
#include "transport_manager.hpp"

#include <memory>

namespace nimrtc::engine::detail {

struct TransportManager::Impl {
    // References, not ownership.  The engine's `Impl` owns the state and
    // outlives this facade; these references die with this pimpl.
    std::weak_ptr<nimrtc::dtls::IDtlsSession>& dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext>& srtp;
    nimrtc::TransportSession& session;
    detail::SecurityState& security;
    detail::FeedbackState& feedback;
};

TransportManager::TransportManager(
    std::weak_ptr<nimrtc::dtls::IDtlsSession>& dtls,
    std::unique_ptr<nimrtc::srtp::SrtpContext>& srtp,
    nimrtc::TransportSession& session,
    detail::SecurityState& security,
    detail::FeedbackState& feedback)
    : impl_(std::make_unique<Impl>(Impl{dtls, srtp, session, security, feedback})) {}

TransportManager::~TransportManager() = default;

std::weak_ptr<nimrtc::dtls::IDtlsSession>& TransportManager::dtls_session() { return impl_->dtls; }
std::unique_ptr<nimrtc::srtp::SrtpContext>& TransportManager::srtp_context() { return impl_->srtp; }
nimrtc::TransportSession& TransportManager::transport_session() { return impl_->session; }
detail::SecurityState& TransportManager::security_state() { return impl_->security; }
detail::FeedbackState& TransportManager::feedback_state() { return impl_->feedback; }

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
