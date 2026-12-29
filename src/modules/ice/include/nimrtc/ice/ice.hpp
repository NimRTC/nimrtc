#pragma once


// Stability classification: NIMRTC_API_STABLE (visual marker;
// see ADR-015 / docs/plan/v0.13-plan.md). Per-symbol sweep is
// a v0.13.x follow-up.
#include <nimrtc/core/api_version.hpp>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nimrtc/core/time.hpp>
#include <nimrtc/plugins/base.hpp>
#include <nimrtc/plugins/transport.hpp>
#include <nimrtc/plugins/ice_transport.hpp>

// =============================================================================
// nimrtc::ice
// -----------------------------------------------------------------------------//
// ICE (Interactive Connectivity Establishment, RFC 8445) transport backed by
// libjuice (vendored under third_party/libjuice/, MPL-2.0).
//
// Architectural role (per ADR-001-plugin-system):
//   IceTransport is the production ITransport implementation that handles
//   all network I/O. It performs STUN/TURN candidate gathering, connectivity
//   checks, and selected-pair tracking internally via libjuice, then exposes
//   a simple send/recv interface to the engine.
//
// ICE-specific operations that are not part of ITransport (SDP exchange,
// candidate inspection, credential access) are provided as additional methods
// on IceTransport and on the IceTransportFactory.
//
// Thread model:
//   - libjuice is configured in MUX concurrency mode by default, so all
//     packet reception and STUN/TURN I/O happens on libjuice's internal
//     thread.
//   - RecvCallback / ErrorCallback are invoked from that thread; the engine
//     must be thread-safe with respect to those callbacks (the ITransport
//     contract already requires this for send/recv).
//   - All other IceTransport methods are expected to be called from the
//     engine thread.
// =============================================================================
namespace nimrtc::ice {

// -----------------------------------------------------------------------------
// ICE state, role, candidate type
// -----------------------------------------------------------------------------

// `IceState` IS `plugins::IceState` — same type, same underlying storage.
//
// Why an alias rather than a fresh enum? Because `ice::IceTransport` must
// override the pure-virtual `plugins::IICETransport::state()` and that
// override has to return the *exact* same C++ type as the base declaration
// (C++ does not allow return-type-only overloading). Keeping the two names
// as aliases means the concrete `IceTransport::state()` overrides the
// interface method without an explicit conversion at every call site, and
// every consumer that imports `using nimrtc::ice::IceState` keeps working
// unchanged.
//
// The numeric values mirror juice_state_t 1:1; any new state added here
// MUST also be added to `plugins::IceState`, and vice versa.
using NIMRTC_API_STABLE IceState = plugins::IceState;

enum class NIMRTC_API_STABLE Role : std::uint8_t {
    Controlling,
    Controlled,
};

enum class NIMRTC_API_STABLE CandidateType : std::uint8_t {
    Host,
    Srflx,
    Prflx,
    Relay,
};

// -----------------------------------------------------------------------------
// Candidate — parsed SDP-form candidate info.
// -----------------------------------------------------------------------------

struct NIMRTC_API_STABLE Candidate {
    CandidateType type   = CandidateType::Host;
    std::string   foundation;
    std::uint8_t  component_id = 0;
    std::string   transport;        // "UDP" / "TCP"
    std::uint32_t priority = 0;
    std::string   host;             // IP literal
    std::uint16_t port = 0;
    std::string   related_address;
    std::uint16_t related_port = 0;
    std::string   tcptype;             // "active" / "passive" / "so"; empty for UDP

    /** SDP attribute line (without leading "a="), e.g.
     *  "candidate:1 1 UDP 2113929471 192.0.2.1 5000 typ host". */
    std::string to_sdp() const;
};

/** Parse a single candidate SDP line. Accepts both "candidate:..." and the
 *  full "a=candidate:..." form. */
NIMRTC_API_STABLE std::optional<Candidate> parse_candidate(std::string_view sdp);

// -----------------------------------------------------------------------------
// TURN server config
// -----------------------------------------------------------------------------

/** The transport a TURN server is reached over.
 *
 *  RFC 8656 § 3 defines the TURN client/server transport.  The three
 *  values map onto the ones libwebrtc exposes through its
 *  `turn_transport` enum:
 *
 *  - `Udp`  — plain TURN over UDP (RFC 5766).  Works everywhere, but
 *             a firewall that blocks UDP also blocks it.
 *  - `Tcp`  — TURN over TCP (RFC 8656 § 12): the *control connection*
 *             to the server is a TCP stream, while the relayed
 *             transport address allocated by the server stays a UDP
 *             transport towards the peer.  Traverses enterprise
 *             firewalls that only let TCP through, at the cost of
 *             head-of-line blocking.
 *  - `Tls`  — TURN over TLS (RFC 6062 § 3.2, the "TURN over TLS"
 *             profile).  The only option that survives a middlebox
 *             that terminates TLS for anything but the SNI it is
 *             configured with.
 *
 *  @note TURN over TLS needs a TLS client.  NimRTC supplies one
 *        (wolfSSL, in `src/modules/ice/src/turn_tls.cpp`) and plugs it
 *        into libjuice through a narrow transport seam.  The trust
 *        anchors are configured on `IceConfig` (`turn_tls_ca_file` and
 *        friends). */
enum class NIMRTC_API_STABLE TurnTransport : std::uint8_t {
    Udp = 0,
    Tcp,
    Tls,
};

struct NIMRTC_API_STABLE TurnServer {
    std::string   host;
    std::uint16_t port = 0;
    std::string   username;
    std::string   password;

    /** Transport used to reach this server.  Defaults to `Udp`, which
     *  is what every TURN server supports. */
    TurnTransport transport = TurnTransport::Udp;

    /** SNI / certificate hostname used to verify the server's
     *  certificate when `transport == TurnTransport::Tls`.  Empty means
     *  "use `host`". */
    std::string   tls_server_name;
};

// -----------------------------------------------------------------------------
// IceConfig — what the application passes to IceTransport.
// -----------------------------------------------------------------------------

/** The TLS version a TURN-over-TLS client pins (ADR-086).
 *
 *  A pin, not a range: `Tls12` means "1.2 only" and `Tls13` means "1.3
 *  only".  There is deliberately no "1.2 or newer", because negotiation
 *  across that boundary is a wire-behaviour change a deployment must ask
 *  for, not something an upgrade should do behind its back. */
enum class NIMRTC_API_STABLE TurnTlsVersion : std::uint8_t { Tls12, Tls13 };

struct NIMRTC_API_STABLE IceConfig {
    /** Controlling = initiates nomination / sends STUN binding requests
     *  with USE-CANDIDATE. Determined by SDP offer/answer in a real
     *  WebRTC flow; the application sets this before gathering. */
    Role role = Role::Controlling;

    /** ICE-Lite: skip connectivity checks, accept incoming checks only.
     *  Maps to libjuice's `ice_controlling`/`ice_controlled` toggle. */
    bool lite_mode = false;

    /** Network interface to bind. "" = any IPv4 ("0.0.0.0"). */
    std::string bind_address;

    /** Local UDP port range libjuice will try to bind. 0 = OS picks. */
    std::uint16_t local_port_range_begin = 0;
    std::uint16_t local_port_range_end   = 0;

    /** Optional STUN server for srflx candidate gathering.
     *  Leave host empty to skip STUN gathering. */
    std::string   stun_server_host;
    std::uint16_t stun_server_port = 3478;

    /** Optional TURN servers for relay candidates. */
    std::vector<TurnServer> turn_servers;

    /** If non-empty, override auto-generated local ICE credentials. */
    std::string local_ufrag;
    std::string local_password;

    /** Concurrency model. MUX is the recommended default: one libjuice
     *  thread multiplexes all connections on a single UDP socket.
     *
     *  @warning MUX and TURN relay are mutually exclusive in libjuice:
     *          the multiplexer owns a single UDP socket and has no way
     *          to open the extra socket a TURN allocation needs, so
     *          libjuice *silently ignores* the configured TURN servers
     *          and no relay candidate is ever gathered.  When
     *          `turn_servers` is non-empty and the caller did not pick a
     *          mode explicitly, NimRTC therefore falls back to
     *          `Mode::Poll` (see `resolved_mode()` in the .cpp).  Set
     *          `mode` explicitly to override that. */
    enum class Mode : std::uint8_t { Poll, Mux, Thread };
    Mode mode = Mode::Mux;

    /** True when the caller set `mode` explicitly (i.e. it is not the
     *  implicit default).  When false, NimRTC may pick a different mode
     *  to satisfy the TURN requirement above. */
    bool mode_is_explicit = false;

    // -------------------------------------------------------------------------
    // ICE consent freshness (RFC 7675 / RFC 8445 §10)
    // -------------------------------------------------------------------------

    /** Period (ms) between STUN Binding request transmissions used to keep
     *  ICE consent fresh on the selected pair. Per RFC 7675 the actual
     *  transmission is performed by libjuice (randomized ~5s base); this
     *  field sizes NimRTC's app-level consent tracker that decides when
     *  on_consent_lost() fires, and it can be tuned independently.
     *  Default: 5000. */
    std::int64_t consent_interval_ms = 5000;

    /** Timeout (ms) without receiving any peer STUN Binding request before
     *  consent is considered lost. Default: 30000 (RFC 7675 §3). */
    std::int64_t consent_timeout_ms = 30000;

    /** Disable NimRTC's app-level consent tracker entirely.
     *  When false, set_on_consent_lost() will never fire on this transport.
     *  Default: true (full ICE implementation). ICE-Lite peers should keep
     *  this true — they still track consent per RFC 7675 §5. */
    bool enable_consent_freshness = true;

    // -------------------------------------------------------------------------
    // TURN over TLS (RFC 6062)
    // -------------------------------------------------------------------------

    /** Path to a PEM file holding the CA certificates used to verify the
     *  TURN server's certificate when a TURN server is configured with
     *  `TurnTransport::Tls`.
     *
     *  Empty means the **system trust store** is used, loaded explicitly
     *  via `wolfSSL_CTX_load_system_CA_certs`.  (wolfSSL does not
     *  populate its anchor set on its own: without that call an empty
     *  file would mean "verify_peer on, zero anchors, every certificate
     *  rejected".)  If the store cannot be loaded the TLS client is
     *  unusable and reports why through `last_error()`.
     *
     *  A PEM path is the way to trust the local test CA that
     *  `examples/turn-server/gen-certs.sh` produces. */
    std::string turn_tls_ca_file;

    /** Path to a PEM file holding a client certificate, for TURN servers
     *  that require mutual TLS.  Empty means no client certificate. */
    std::string turn_tls_client_cert_file;

    /** Path to the PEM file holding the client private key that goes
     *  with `turn_tls_client_cert_file`. */
    std::string turn_tls_client_key_file;

    /** Whether the TURN server's certificate is verified when the
     *  transport is `TurnTransport::Tls`.
     *
     *  This defaults to true and must stay true in production: it is the
     *  only thing standing between the client and a man-in-the-middle
     *  that would harvest the TURN credentials.  Set it to false only
     *  for local experiments with self-signed certificates. */
    bool turn_tls_verify_peer = true;

    /** The TLS version pinned for TURN-over-TLS (ADR-086).
     *
     *  `Tls12` (the default) is what this client has always spoken, and
     *  what the TURN servers in the field speak.  `Tls13` pins the other
     *  end: only TLS 1.3 is offered, so a relay that cannot do 1.3 fails
     *  the allocation instead of quietly downgrading.  On a wolfSSL
     *  built without `WOLFSSL_TLS13`, asking for `Tls13` makes the TLS
     *  client unusable with a reason on `last_error()` -- it does not
     *  fall back.
     *
     *  Note: this is the ICE-layer knob.  `TurnCredentials` (the engine's
     *  per-credential struct) does not expose it yet; that needs the
     *  `plugins::IICETransport::set_turn_credentials` signature to grow a
     *  parameter, which ADR-086 records as follow-up rather than bundling
     *  here. */
    TurnTlsVersion turn_tls_version = TurnTlsVersion::Tls12;
};

// -----------------------------------------------------------------------------
// IceTransport — concrete IICETransport.
//
// Inherits from `plugins::IICETransport` (which virtually inherits
// `plugins::ITransport`) so that the engine and other consumers can talk to
// it through the plugin seam without reaching past the interface with
// `dynamic_cast<ice::IceTransport*>`.
// -----------------------------------------------------------------------------

class NIMRTC_API_STABLE IceTransport : public plugins::IICETransport {
public:
    explicit IceTransport(IceConfig config);
    ~IceTransport() override;

    IceTransport(const IceTransport&)            = delete;
    IceTransport& operator=(const IceTransport&) = delete;
    IceTransport(IceTransport&&)                 noexcept;
    IceTransport& operator=(IceTransport&&)      noexcept;

    // ---- plugins::IPlugin --------------------------------------------------

    const char* name() const noexcept override;

    /** Creates the underlying juice_agent_t and starts gathering.
     *  After open(), state() will transition through Gathering -> Connecting
     *  (or Connected if remote description was set first). */
    plugins::Status open() noexcept override;

    /** Destroys the agent. After close(), open() may be called again. */
    void close() noexcept override;

    // ---- plugins::ITransport ----------------------------------------------

    void set_callbacks(plugins::RecvCallback on_recv,
                       plugins::ErrorCallback on_error) noexcept override;

    plugins::Status send(plugins::BufferView view,
                         plugins::Addr dst_addr = {}) noexcept override;

    /** Drain any packets queued by libjuice's recv thread, invoking
     *  on_recv for each. Returns number of packets dispatched. */
    int recv() noexcept override;

    /** Pop one queued inbound packet (FIFO) without invoking on_recv.
     *  v1.1 Ts2 override for stack-internal demux. */
    std::optional<std::vector<std::uint8_t>> last_recv_packet() noexcept override;

    plugins::Addr local_addr() const noexcept override;
    plugins::Addr remote_addr() const noexcept override;

    // ---- ICE consent freshness (RFC 7675 / RFC 8445 §10) ------------------

    /** Register a callback fired (on the ice consent tracker thread) when
     *  ICE consent freshness is lost — i.e. no peer STUN Binding request
     *  has been observed within `consent_timeout_ms` since candidate-pair
     *  selection (or the last Binding request).
     *
     *  The callback fires once per loss event. It fires again only after a
     *  fresh Binding request has rearmed the tracker and another full
     *  `consent_timeout_ms` elapses. Pass a null callback to clear. */
    void set_on_consent_lost(plugins::OnConsentLost cb) noexcept override;

    /** Explicitly notify the app-level consent tracker that a STUN Binding
     *  request has been received from the peer.
     *
     *  In production, authenticated peer Binding requests feed the tracker
     *  automatically through libjuice's cb_binding_request seam, while
     *  libjuice owns the RFC 7675 wire-level consent check. This method is
     *  the explicit entry point for hosts that terminate STUN externally
     *  and for tests simulating peer activity.
     *
     *  @note Thread-safe. */
    void notify_binding_received() noexcept;

    /** Returns true if a single on_consent_lost event has been fired since
     *  the last reset (or since open()), or since the last reset triggered
     *  by notify_binding_received().
     *
     *  Useful for tests that want a one-shot signal instead of a callback.
     *  Cleared by notify_binding_received() (or by close() / open()). */
    bool consent_lost_pending() const noexcept;

    /** Test-only: arm the consent-freshness tracker as if ICE has reached
     *  Connected state, without having to wait for an actual libjuice
     *  connectivity check.
     *
     *  Production code MUST NOT call this; consent tracking is normally
     *  armed only after a successful candidate-pair selection so we don't
     *  generate false-positive on_consent_lost() events during slow handshakes
     *  on lossy networks.
     *
     *  Used by `tests/test_consent_freshness.cpp` to keep the unit-test
     *  runtime well under 1 second per case; without it, each test would
     *  need ~5–10 s of loopback connectivity before the timer becomes
     *  meaningful.
     *
     *  No-op if `enable_consent_freshness` is `false` in IceConfig. */
    void force_consent_armed_for_testing() noexcept;

    // ICE-specific ------------------------------------------------------

    /** Get the local candidates gathered so far (SDP-ready, full
     *  "a=candidate:<rest>" lines).  Empty if gathering hasn't started. */
    std::vector<std::string> gathered_local_candidates() const noexcept override;

    /** The candidate gathering action's own state: "new" / "gathering" /
     *  "complete".
     *
     *  Independent of the agent's state machine: an agent can be
     *  `connected` and still be gathering (RFC 8445 §5.1.1.5). */
    std::string_view gathering_state() const noexcept override;

    /** Why the last TURN allocation failed, if it did.
     *
     *  Empty when no allocation has failed.  Otherwise one of
     *  "credentials-rejected" / "stale-nonce" / "transport-unavailable" /
     *  "allocate-refused". */
    std::string_view turn_failure_reason() const noexcept override;

    /** Wait (with timeout) until gathering completes or ICE reaches
     *  Connected/Completed state.  Returns true if finished within
     *  `timeout_ms`, false otherwise. */
    bool wait_for_gathering(int timeout_ms) noexcept override;

    plugins::IceState state() const noexcept override;
    Role               role()   const noexcept;

    /** Returns the local SDP description (a=ice-ufrag/pwd, a=candidate lines).
     *  Should be embedded in the SDP "media" section. May be called multiple
     *  times during gathering; results differ as new candidates arrive. */
    std::string local_description() const;

    /** Set the remote ICE description (SDP media block containing a=ice-ufrag,
     *  a=ice-pwd, and optionally a=candidate lines).  Can be called before
     *  open() (preferred — sets the ICE role correctly before gathering) or
     *  after open() (applied immediately via juice_set_remote_description()).
     *
     *  The SDP should contain at minimum the ICE ufrag and pwd lines, e.g.:
     *    a=ice-ufrag:xxx\n
     *    a=ice-pwd:yyy\n
     *  The full SDP media block (with candidates) is also accepted.
     *
     *  @return plugins::kOk on success;
     *          plugins::kErrCorrupt if the SDP was syntactically invalid;
     *          plugins::kErrNotReady if the agent isn't initialised and
     *          we couldn't even cache the SDP for deferred apply. */
    plugins::Status set_remote_description(std::string_view sdp) noexcept override;

    /** Add a single remote candidate (full SDP candidate line including the
     *  "candidate:" prefix is fine; "a=candidate:..." also accepted). */
    plugins::Status add_remote_candidate(std::string_view sdp) noexcept override;

    // ---- ICE restart (RFC 8445 §9.1.1.1) -----------------------------------

    /** Perform an ICE restart (RFC 8445 §9.1.1.1).
     *
     *  See `plugins::IICETransport::restart()` for the contract.  In short:
     *  a fresh local credential pair is minted, the candidates are gathered
     *  again, and the host has to publish a new offer afterwards.
     *
     *  @note The credentials the application pinned through
     *        `IceConfig::local_ufrag` / `local_password` apply to the
     *        *first* session only: a restart always mints new ones,
     *        because the peer can only detect a restart by observing
     *        changed credentials. */
    plugins::Status restart() noexcept override;

    /** Number of ICE restarts performed since open(). */
    std::uint32_t restart_count() const noexcept override;

    /** Install the callback fired when the *peer* restarts ICE.
     *
     *  @see plugins::IICETransport::set_on_ice_restart() */
    void set_on_ice_restart(plugins::OnIceRestart cb) noexcept override;

    /** Override configuration before open() (EngineConfig → IceConfig bridge). */
    void set_config(const IceConfig& cfg) noexcept;

    /** Override binding address (e.g. from EngineConfig.local_bind_address).
     *  Only effective before open() — libjuice binds at create-time. */
    void set_bind_address(std::string_view addr) noexcept override;

    /** Override STUN server. Same precondition as set_bind_address. */
    void set_stun_server(std::string_view host, std::uint16_t port) noexcept override;

    /** Override local UDP port range. Same precondition as above. */
    void set_local_port_range(std::uint16_t begin, std::uint16_t end) noexcept override;

    /** Add a TURN server for relay candidate gathering. Same precondition
     *  as set_bind_address.
     *
     *  This overload reaches the server over plain TURN/UDP.  Use the
     *  `TurnServer` overload to select TURN/TCP or TURN/TLS. */
    void add_turn_server(std::string_view host, std::uint16_t port,
                         std::string_view username,
                         std::string_view password) noexcept override;

    /** Add a TURN server with an explicit transport.
     *
     *  Same precondition as set_bind_address (before open()).
     *
     *  @note TURN over TCP (RFC 8656 § 12) *is* implemented at the
     *        libjuice level: the control connection is a TCP stream and
     *        the messages are framed per RFC 8656 § 12.4/§ 12.5.
     *        `TurnTransport::Tls` (RFC 6062) is implemented too: the
     *        TLS client lives in the ICE module and is plugged into
     *        libjuice through a transport seam.  See
     *        `turn_transport_supported()`. */
    void add_turn_server(const TurnServer& server) noexcept;

    /** @override plugins::IICETransport
     *
     *  Selects the transport the TURN server is reached over. */
    void add_turn_server_with_transport(std::string_view host,
                                        std::uint16_t port,
                                        std::string_view username,
                                        std::string_view password,
                                        plugins::TurnTransport transport) noexcept override;

    /** @override plugins::IICETransport (8-argument SNI form) */
    void add_turn_server_with_transport(std::string_view host,
                                        std::uint16_t port,
                                        std::string_view username,
                                        std::string_view password,
                                        plugins::TurnTransport transport,
                                        bool turn_tls_verify_peer,
                                        std::string_view turn_tls_ca_file,
                                        std::string_view turn_tls_server_name) noexcept override;

    // The seam declares overloads of `add_turn_server_with_transport`:
    // the 5-argument one above and the 7-argument one that carries the
    // TURN/TLS trust policy (ADR-037).  Declaring an overload with the
    // 5-argument signature in a derived class would *hide* the
    // 7-argument one, which GCC reports as -Woverloaded-virtual (an
    // error under -Werror).  This `using` brings the base's overloads
    // back into scope, so neither is hidden.
    using plugins::IICETransport::add_turn_server_with_transport;

    /** @override plugins::IICETransport */
    bool turn_transport_supported(plugins::TurnTransport transport) const noexcept override;

    /** True when the vendored libjuice build can actually speak the
     *  given TURN transport.
     *
     *  `Tls` is true: NimRTC supplies the TLS client and libjuice uses
     *  it for the control connection (RFC 6062 § 3.2). */
    static bool turn_transport_supported(TurnTransport transport) noexcept;

    /** The concurrency mode the transport will actually run with.
     *
     *  It differs from `config.mode` when TURN servers are configured
     *  and the mode was not pinned explicitly: MUX cannot carry a TURN
     *  allocation, so the transport falls back to `Mode::Poll`. */
    IceConfig::Mode resolved_mode() const noexcept;

    /** ICE credentials as generated by libjuice (or as overridden via config). */
    std::string local_ufrag()    const noexcept override;
    std::string local_password() const noexcept override;
    /** ICE credentials parsed from the remote SDP (set after set_remote_description).
     *  Empty before that. */
    std::string remote_ufrag()    const noexcept;
    std::string remote_password() const noexcept;

    /** Selected candidates after the agent reaches Connected/Completed.
     *  Empty until then. */
    std::optional<Candidate> selected_local()  const noexcept;
    std::optional<Candidate> selected_remote() const noexcept;

    /** @override plugins::IICETransport
     *
     *  The selected candidate pair, projected onto the seam's shape.
     *
     *  The pair is assembled from the *same* two sources the concrete
     *  `selected_local()` / `selected_remote()` accessors use — the
     *  candidate SDP strings libjuice reports for the nominated pair —
     *  so the two views can never disagree about which pair is live.
     *  Empty until the agent nominates one. */
    std::optional<plugins::IceCandidatePair> selected_pair() const noexcept override;

    /** @override plugins::IICETransport
     *
     *  Does the live path cross a TURN relay?
     *
     *  This is asked of the *path*, not of the pair's labels.  The pair
     *  can name two "host" ends while the bytes still cross a relay
     *  allocation -- that is exactly what happens when the peer sends
     *  its checks through its relay and the agent has not yet learned
     *  the peer's candidate list, so the relay's address becomes a
     *  peer-reflexive candidate and outranks the relay pair.
     *
     *  libjuice answers from the entry that actually carries the
     *  traffic, so this agrees with where the media goes. */
    bool selected_path_is_relayed() const noexcept override;

    /** Trigger a fresh gathering round. open() calls this automatically. */
    plugins::Status gather_candidates() noexcept;


    /** True when the host added a TURN server whose transport this build
     *  cannot speak.
     *
     *  The allocation to that server will fail; the fact is reported
     *  here (and surfaced as "transport-unsupported") so a diagnosis can
     *  name the cause instead of guessing at a failed relay. */
    bool has_unsupported_turn_transport() const noexcept;

    /** True when a configured TURN server rejected the credentials
     *  during the current gathering round (a 401/403 on the Allocate
     *  request).
     *
     *  libjuice exposes the rejection only through its log handler
     *  ("TURN authentication failed"), so the fact is captured there and
     *  cleared when a fresh gathering round starts. */
    bool turn_credentials_rejected() const noexcept;

    // ---- BWE / Scheduler injection (IICETransport override) ---------------

    /** @override plugins::IICETransport */
    void set_bwe(plugins::IBwe* bwe) noexcept override;

    /** @override plugins::IICETransport */
    void set_scheduler(plugins::IScheduler* sched) noexcept override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
// IceTransportFactory — registers an IICETransport under the id "ice".
//
// Inherits from `plugins::IICETransportFactory` (which virtually inherits
// `plugins::ITransportFactory`) so the same instance satisfies both
// `core::PluginRegistry::register_transport()` and
// `core::PluginRegistry::register_ice_transport()` — consumers can pick
// the strongest typed view that matches their needs.
// -----------------------------------------------------------------------------

class NIMRTC_API_STABLE IceTransportFactory : public plugins::IICETransportFactory {
public:
    /** Factory with a default IceConfig. Use create() to get a fresh transport
     *  per connection. */
    IceTransportFactory();

    /** Factory with a shared config (every transport starts from this base;
     *  the application can clone + customise IceConfig before creating each
     *  transport, since create() returns an unconfigured instance). */
    explicit IceTransportFactory(IceConfig default_config);

    std::string_view id() const noexcept override;
    std::string_view display_name() const noexcept override;

    /** Returns a new IceTransport with default_config. Caller owns the
     *  returned pointer; will not be the same as default_config.role/etc —
     *  call open() then configure per-connection ICE state. */
    plugins::IICETransport* create_ice() const override;

private:
    IceConfig default_config_;
};

// ---------------------------------------------------------------------------
// Public registration entry point (MSVC static-link workaround)
// ---------------------------------------------------------------------------

namespace detail {
/** Defined in ice.cpp. Forces the .obj (and its static IceRegistrar) into
 *  the consumer's link when register_default_plugins() is called. */
void do_register_default_plugins() noexcept;
} // namespace detail

/**
 * @brief Register the built-in "ice" transport factory with core::PluginRegistry.
 *
 * MUST be called once at program startup before any
 * `core::PluginRegistry::instance().get_transport(...)` lookup of the "ice"
 * factory. Idempotent (Meyer's-singleton latch inside ice.cpp).
 *
 * @note Not `inline` because the static-local latch would otherwise be
 *       emitted as a weak external symbol that the static lib doesn't
 *       carry; non-inline ensures the symbol is in `nimrtc_ice.lib`.
 */
void register_default_plugins() noexcept;

} // namespace nimrtc::ice
