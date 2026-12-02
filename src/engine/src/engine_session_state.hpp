/**
 * @file src/engine/src/engine_session_state.hpp
 * @brief PRIVATE engine collaborator: the session / transport-plane state.
 *
 * Architecture remediation plan §4.3 (D1 — engine split): this state used
 * to live as twenty-odd loose members inside `NimRTCEngine::Impl`, which
 * made the engine's internal header a catch-all and scattered one
 * feature's state across the file.
 *
 * This header is PRIVATE: it is not installed and no public header
 * includes it (Layout Invariant 4).
 *
 * ## What lives here
 *
 *   - the **session model** (the pluggable `plugins::ISession`) and the
 *     mids it handed out;
 *   - the **DTLS role negotiation** (RFC 5763 §5) and the offer's
 *     session id (RFC 3264 §5.1);
 *   - the **ICE flap** detector that arms a DTLS rehandshake after a
 *     NAT rebinding;
 *   - the **DataChannel / WebTransport** session ownership;
 *   - the **resolved transport strategy** (the factory ids the
 *     capability selector picked).
 *
 * The transport *stack* itself (`TransportSession`, which owns the media
 * and control `ITransportStack` instances) stays in `Impl`: it is the
 * engine's own composition, not a peer-negotiated state.
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include <nimrtc/dtls/dtls_session_iface.hpp>
#include <nimrtc/dtls/dtls_types.hpp>
#include <nimrtc/plugins/ice_transport.hpp>
#include <nimrtc/plugins/session.hpp>
#include <nimrtc/sdp/session_description.hpp>
#include <nimrtc/srtp/srtp.hpp>
#include <nimrtc/web_transport/web_transport_session_iface.hpp>

#include "engine_call_state.hpp"
#include "engine_ice_recovery.hpp"
#include "engine_path_change.hpp"
#include "engine_turn_credentials.hpp"

namespace nimrtc::engine::detail {

/** The session / transport-plane state. */
struct SessionState {
    // ---- Session model (v1.2.0, session capability plan N1 / T1) --------
    //
    // The engine drives renegotiation through a pluggable session model
    // (`plugins::ISession`), resolved from the registry's session slot
    // with `EngineConfig::session_name`.  The engine never includes
    // `src/modules/session/`'s headers (Layout Invariant 4) — it only
    // talks to the interface declared in
    // `<nimrtc/plugins/session.hpp>`.
    //
    // `session_model` is null when the session model is disabled
    // (`session_name` empty) or when the resolution failed; in that
    // case the engine keeps the pre-v1.2.0 fixed media list.
    std::unique_ptr<plugins::ISession> session_model;

    // True once the base session state (the audio / video / data
    // transceiver and the tracks that ride on them) has been created.
    // The seeding is idempotent: it runs from `create_offer()` and
    // after `open()` resolved the video / datachannel plugins, and it
    // only ever *adds* what is missing.
    bool session_seeded = false;

    // True when the session changed since the last offer / answer was
    // produced — the host's cue to renegotiate (N2).
    bool session_dirty = false;

    // The mids the engine handed out for the base m-lines.  Empty means
    // "not created yet"; the value is the mid that is actually in the
    // SDP.
    std::string base_audio_mid;
    std::string base_video_mid;
    std::string base_data_mid;

    // ---- DTLS role negotiation ------------------------------------------
    // Resolved in process_remote_sdp() from the peer's a=setup attribute.
    // Used to emit a matching a=setup on the answer SDP.  Empty until
    // process_remote_sdp() runs; defaults to "active" if unset.
    std::string dtls_local_setup;

    /** The DTLS role this engine ended up playing (RFC 5763 §5).
     *
     *  `true`  = DTLS **Client** — we send the ClientHello.
     *  `false` = DTLS **Server** — we wait for the peer's ClientHello.
     *
     *  The role decides two things:
     *
     *    1. which `a=setup` attribute we advertise in the answer, and
     *    2. which half of the DTLS-SRTP keying material is *ours*
     *       (RFC 5764 §4.2): the client uses `client_master_key` for its
     *       outbound stream, the server uses `server_master_key`.
     *
     *  It is resolved from the peer's `a=setup` attribute when we are the
     *  answerer, and from the answer's attribute when we are the offerer
     *  (see `process_remote_sdp()`). */
    bool dtls_is_client = false;

    /** The `o=` session id of the offer we produced, if any.
     *
     *  RFC 3264 §5.1: the answer carries the *offer's* session id, so the
     *  offerer can tell "this is the answer to my offer" from "this is a
     *  fresh offer" by comparing the ids.  That distinction is what lets
     *  `process_remote_sdp()` pick the right DTLS role (the answer commits
     *  the roles, an offer does not) and skip generating an answer for an
     *  answer.  Empty when we never produced an offer. */
    std::string local_session_id;

    // Local SDP (after create_offer / process_remote_sdp).
    std::optional<sdp::SessionDescription> local_sdp;

    // ---- ICE flap -> DTLS rehandshake (v1.1 Dtls2, additive) ------------
    // Tracks ICE state across tick() to detect NAT rebinding:
    // connected once -> disconnected (arm) -> connected again (trigger
    // IDtlsSession::rehandshake()). plugins::IceState mirrors
    // ice::IceState 1:1; no conversion needed.
    plugins::IceState last_ice_state = plugins::IceState::Disconnected;
    bool ice_connected_once = false;
    bool ice_rehandshake_armed = false;

    // ---- ICE recovery -> automatic restart (v1.4 N3, additive) ----------
    // The engine-driven reconnection policy (ADR-031).  The machine is
    // owned here and driven by poll_ice_recovery() on the tick thread — an
    // independent state machine that shares only the `ice_connected_once`
    // gate with the flap detector above.  `ice_recovery_last_state` is this
    // machine's own observation register, so it never disturbs
    // `last_ice_state` (the flap detector's).
    IceRecovery ice_recovery;
    IceRecoveryPolicy ice_recovery_policy = IceRecoveryPolicy::kAuto;
    plugins::IceState ice_recovery_last_state = plugins::IceState::Disconnected;
    bool ice_recovery_terminal_reported = false;

    // ---- TURN credentials -> provider seam (v1.4 N7, ADR-032) ----------
    // The bookkeeping for the host's `EngineConfig::turn_credentials`
    // provider: what the last pull produced and how the transport answered
    // it.  `has_static_turn_server` records that the host called
    // `add_turn_server()` — a static server list wins over the provider,
    // so the provider is never consulted for that engine.
    TurnCredentialsState turn_credentials;
    bool has_static_turn_server = false;

    // ---- The peer's ICE description, applied before the agent gathers ----
    //
    // RFC 8445 §6.1.2: the OFFERER is controlling, the ANSWERER is
    // controlled.  libjuice decides the role from what it knows when
    // `juice_gather_candidates()` runs: an agent that has no remote
    // description yet assumes CONTROLLING (agent.c
    // `agent_gather_candidates`), and only a remote description that is
    // installed *before* gathering puts it in CONTROLLED.
    //
    // So the answerer has to hand the offerer's credentials over BEFORE
    // its ICE agent starts gathering.  `set_remote_ice()` may be called
    // before `pre_open()` -- at that point the ICE transport does not
    // exist yet -- so the block is parked here and applied by
    // `init_transport_session()` the moment the transport becomes
    // reachable, still before `open()` triggers gathering.
    //
    // Without this, both sides gather as CONTROLLING, libjuice logs
    // "ICE role conflict (both controlling)", and each side nominates its
    // own winner.  That is not cosmetic: the two agents then disagree
    // about which path is live, and the *sending* side may report a
    // host<->host pair while the media actually crosses the relay.
    std::string pending_remote_ice;

    // ---- Path change -> report (v1.4 N8, additive) -----------------------
    // The ledger and the flat `Stats` projection for "the last time the
    // path changed".  `path_change` holds the pair the engine was on
    // **before** the current restart (recorded at each report point, reset
    // only at open()/close()); `last_path_change_*` is the flat-Stats
    // projection of the last reported change, so a host that only polls
    // `stats()` can still tell "the path changed since I last looked".
    PathChangeTracker path_change;
    std::string last_path_change_reason;
    std::optional<IceCandidatePairInfo> last_path_change_new_pair;

    // ---- Call state -> one lifecycle report (v1.4 D7, additive) ----------
    // The D7 confluence point: a host sees the whole call lifecycle in one
    // callback (`set_on_call_state`) instead of assembling it from
    // `set_on_state_change` / `set_on_error` / `Stats` polling.  The machine
    // is pure state (no clock / transport); the N3 / N8 details the reports
    // carry are read from the collaborators above at report time.
    CallStateMachine call_state;
    // ---- ICE failure -> stop sending (Q5 finding, v1.3 plan) -----------
    //
    // When ICE gives up (`Failed`), libjuice clears its selected pair and
    // every `ice_t_->send()` is refused with "Send while ICE is not
    // connected".  The Q5 soak measured that refusal **26 627 times** at
    // full media rate, for the remaining 21 minutes of a 24 h run: a
    // failed call that still costs the host a full-rate send loop.
    //
    // The engine therefore stops *producing* media once the transport is
    // gone, and says so **once** rather than once per packet.
    //
    // The condition is deliberately *not* "ICE is not connected": the
    // window between `open()` and the first successful connectivity
    // check is a normal phase in which the host may already be feeding
    // PCM, and rejecting it there would be a behaviour change the host
    // cannot see.  Only a transport that **was** connected and then
    // stopped is treated as dead.
    //
    // The two flags below are **atomic** because the gate is read from
    // the host's thread (`send_audio()`) as well as from the engine
    // thread (`tick()`).  A `bool` written by one thread and read by
    // another is a data race, and this is a flag whose whole job is to
    // be read on the hot path.
    //
    // `ice_ever_connected` is the gate's own record, deliberately
    // **separate** from `ice_connected_once` above: that field belongs
    // to the rehandshake logic, which observes the ICE state
    // *transitions* from `poll_ice_flap_for_rehandshake()`.  The gate
    // needs a simpler question -- "has this transport ever been up?" --
    // and it must be answerable at the moment the transport dies.
    std::atomic<bool> ice_send_blocked{false};
    // "The transport has been up at least once."
    std::atomic<bool> ice_ever_connected{false};
    // The latch above fires once per outage; this one counts the
    // outages, so a host (and the soak) can tell "the link flapped
    // twice" from "the link flapped once and stayed down".
    //
    // Also atomic: `stats()` may be called from the host's thread while
    // the engine thread is updating it.
    std::atomic<std::uint32_t> ice_send_blocked_events{0};

    // ---- DataChannel DTLS-transport cookie (v1.x follow-up) ------------
    //
    // Placeholder for the physical SCTP-over-DTLS wiring that lands
    // in the **v1.x WebTransport / QUIC** re-design — see
    // `docs/plan/v0.11-plan.md` §2.2 (DC-1 / DC-2 / TPAL-5 deferred)
    // and §10 (forward direction). v0.11.0 falls back to the
    // in-process `tests/test_datachannel_engine` 5/5 PASS as the §7
    // substitute, made permanent.
    //
    // Typed as `nimrtc::dtls::IDtlsSession*` (non-owning) so the field
    // is self-describing — the v1.x wiring PR that swaps to
    // WebTransport will replace this with a tagged union over
    // {IDtlsSession*, IWebTransportSession*} rather than juggling a
    // raw `void*` cast.  Lifetime (v0.13.0): weak_ptr into the
    // media_stack's DTLS session; expired automatically after
    // close() tears down the stack.
    //
    // Initialised as an empty weak_ptr in init_modules_once() — at that point
    // `impl_->dtls` is a weak_ptr into `impl_->session.media_stack`. By the
    // time this method runs, `init_modules_once()` has built the session and
    // either set `impl_->dtls` to the stack's DTLS session (browser-interop
    // strategies) or left it expired (Rule 2 / raw-udp-arq media).
    // create_data_channel() then assigns impl_->dtls into this cookie
    // so the v1.x wiring code has a single, well-known place to look
    // for the underlying transport.  See also the TODO in
    // init_modules_once().
    //
    // v0.13.0 (this change): changed from raw pointer to weak_ptr, aligned
    // with Impl::dtls.  The cookie is informational — callers must .lock()
    // before use; they get nullptr after close() automatically.
    std::weak_ptr<nimrtc::dtls::IDtlsSession> datachannel_transport_cookie;

    // ---- WebTransport session ownership (v0.14.0-rc.1 follow-up) ----
    //
    // Created lazily by create_data_channel() when
    // `resolved_dc_factory_id_ == "web_transport"`, from
    // `config_.web_transport_name` + `web_transport_peer_host/port`.
    // Shared (not unique) so every channel created by this engine sits
    // on one QUIC connection. Channels hold a non-owning pointer into
    // it — callers must destroy channels before close() (same contract
    // as the non-owning ice_t_ handle). Torn down in close().
    std::shared_ptr<nimrtc::web_transport::IWebTransportSession> wt_session;

    // Last polled WebTransport session state (v0.15.0, product route).
    // Polled in tick(); transitions to kConnected/kFailed are reported
    // via on_data_state_("open"/"error") so engine integrators get the
    // same callback shape as the reliable-stream open path.
    // `std::uint8_t` (not the enum) so the header stays free of the
    // web_transport include; the .cpp maps it back to WebTransportState.
    std::uint8_t wt_last_state = 0;  // kConnecting

    // ---- Resolved transport strategy (v0.12.0 Slice 7.6 PR3) ---------
    //
    // Filled in by `init_transport_strategy()` (called from
    // `init_modules_once()` at the very top, before any module is
    // created).  The strategy name comes from `cfg.transport_strategy_name`
    // (or "browser-call" when empty); the factory ids come from
    // `CapabilitySelector::last_trace()`.  The ids are stored as
    // `std::string` (owned) because the Selector's trace returns
    // `std::string` values that are local to the call site — string_views
    // into the trace would dangle as soon as the local goes out of scope.
    std::string      resolved_strategy_name;       // owned
    std::string      resolved_media_factory_id;     // owned
    std::string      resolved_control_factory_id;   // owned (may be empty)

    // The media-plane p99 budget the strategy resolved to, after the
    // per-instance override in `cfg.transport_media_max_p99_ms` was
    // applied (architecture remediation plan §4.2 / D2).  Empty = the
    // strategy declared no budget.
    std::optional<int> resolved_media_max_p99_ms;

    // ---- The resolved SRTP protection profile (v1-gm-srtp-profile) ------
    //
    // `EngineConfig::srtp_profile` is a wire profile name; these three
    // fields are what it resolved to:
    //
    //   - `resolved_srtp_profile` — the profile the DTLS handshake
    //     negotiates (RFC 5764 `use_srtp`),
    //   - `resolved_srtp_suite` — the suite the SRTP layer installs the
    //     keys under, and
    //   - `resolved_srtp_backend_id` — the SRTP crypto backend id the
    //     profile requires.
    //
    // The handshake's profile and the SRTP layer's suite MUST be the
    // same protection algorithm; keeping both here (rather than
    // re-resolving them separately at their two use sites) is what
    // makes that invariant checkable instead of a coincidence.
    dtls::SrtpProfile     resolved_srtp_profile = dtls::SrtpProfile::Aes128CmSha1_80;
    srtp::CryptoSuite     resolved_srtp_suite = srtp::CryptoSuite::Aes128CmSha1_80;
    std::string           resolved_srtp_backend_id;   // owned

    /** The return code of the last `open()` attempt.  0 = success.
     *
     *  `open()` reports its failure through the return value; the field
     *  keeps the *last* one so a caller that polls the engine can tell
     *  "still closed" from "closed because the handshake failed". */
    std::uint32_t last_open_rc = 0;
};

}  // namespace nimrtc::engine::detail
