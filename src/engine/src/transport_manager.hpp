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
 */
#pragma once

#include <cstdint>
#include <memory>

#include "engine_feedback_state.hpp"   // detail::FeedbackState (type only)
#include "engine_security_state.hpp"   // detail::SecurityState (type only)
#include "engine_session_state.hpp"    // detail::SessionState (type only)

#include <nimrtc/transport/transport_stack.hpp>  // nimrtc::TransportSession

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
    struct Impl;             // pimpl: holds references, owns nothing (A4b1)
    std::unique_ptr<Impl> impl_;
};

}  // namespace nimrtc::engine::detail
