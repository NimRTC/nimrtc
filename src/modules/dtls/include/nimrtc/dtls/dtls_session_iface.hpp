/**
 * @file nimrtc/dtls/dtls_session_iface.hpp
 * @brief IDtlsSession — DTLS session seam (PAL Slice 4).
 *
 * Per docs/plan/transport-selection.md §5.2 and §6.1, this is the
 * transport-layer plugin-replaceable seam for DTLS 1.2 handshakes.
 *
 * The seam lets a host application replace wolfSSL with another DTLS
 * backend (OpenSSL, BoringSSL, mbedTLS, custom) without touching the
 * engine.  The engine / `WebRtcClassicStackFactory` resolve the
 * backend through `core::PluginRegistry::get_dtls_session(id)` and
 * call `IDtlsSessionFactory::create()`; they never construct
 * `DtlsSessionWolfSSL` (or `DtlsSessionGmSSL`) directly.  The built-in
 * factory id is `"wolfssl"`; `"gmssl"` is the optional second backend.
 *
 * ## Thread model
 *
 * IDtlsSession is NOT thread-safe by itself.  The engine serializes all
 * DTLS calls on the engine thread; the wolfSSL implementation is
 * driven from there via feed_inbound / take_outbound / pump /
 * on_handshake_complete.
 *
 * ## Method semantics
 *
 *  - `set_role`              — install Server or Client role.  Must be
 *                              called before start(); silently ignored
 *                              once the handshake has progressed.
 *  - `set_peer_fingerprint`  — install the SDP `a=fingerprint` value
 *                              (raw 32-byte SHA-256).  May be called
 *                              before start() or before the handshake
 *                              completes (post-handshake setting is a
 *                              no-op for verification).
 *  - `start`                 — initialise the underlying DTLS context.
 *                              Equivalent to `DtlsSession::open()`.
 *                              Idempotent.
 *  - `pump`                  — drive the retransmit timer (RFC 6347
 *                              §4.2.4).  Required by wolfSSL's
 *                              non-blocking DTLS implementation: without
 *                              a periodic pump the handshake can stall
 *                              when a HelloVerifyRequest cookie is in
 *                              flight or a flight is dropped.  Engine
 *                              typically calls this at ~50 ms cadence
 *                              from its tick loop while the handshake
 *                              has not yet completed.
 *  - `on_handshake_complete` — register a one-shot (per-handshake)
 *                              callback fired when the DTLS state
 *                              transitions to Connected (or, on a
 *                              fatal failure, to Failed).  The Status
 *                              argument is kOk on Connected and a
 *                              non-zero error code on Failed.
 *  - `export_srtp_key_material` — copy the 60-byte DTLS-SRTP keying
 *                              material (RFC 5764 §4.2:
 *                              client_master_key[16] +
 *                              server_master_key[16] +
 *                              client_master_salt[14] +
 *                              server_master_salt[14]) into `out`.
 *                              Returns kOk on success,
 *                              kErrNotReady when the handshake has not
 *                              yet completed, kErrBufferTooSmall if
 *                              `out` is not exactly 60 bytes
 *                              (enforced at compile time via
 *                              std::span<uint8_t, 60>).
 *
 * ## Deviations from §5.2 (documented in the PR report)
 *
 *  - §5.2 uses `plugins::Role` for the role parameter.  That type does
 *    not exist in plugins:: yet (PAL Slice 4 does not own the plugins
 *    interface extension).  We instead use `dtls::Role`, an alias for
 *    the existing `dtls::DtlsRole` enum (Server/Client) so callers do
 *    not need a separate concept.
 *  - §5.2 uses `plugins::OnCompleteCb`.  No plugin-callback type with
 *    that name exists yet.  We define `IDtlsSession::OnCompleteCb`
 *    locally as `std::function<void(plugins::Status)>` so the seam is
 *    self-contained; future PAL Slices can promote it to plugins:: if
 *    other modules need the same shape.
 *  - §5.2 uses `span<const uint8_t>` and `span<uint8_t, 60>`.  We
 *    spell these out via `std::span` so callers don't have to know
 *    whether the plugin layer or the module layer owns `span`.
 *
 * @note P1 — interface added as part of PAL Slice 4 (v0.11.0).
 */

#ifndef NIMRTC_DTLS_SESSION_IFACE_HPP
#define NIMRTC_DTLS_SESSION_IFACE_HPP

// Stability classification: NIMRTC_API_STABLE (visual marker;
// see ADR-015 / docs/plan/v0.13-plan.md). Per-symbol sweep is
// a v0.13.x follow-up.

#include <nimrtc/core/api_version.hpp>
#include <cstdint>
#include <functional>
#include <span>
#include <string_view>

#include <nimrtc/dtls/dtls_types.hpp>   // DtlsRole, DtlsAddr, DtlsRecord,
                                        // DtlsState, Fingerprint,
                                        // SrtpKeyingMaterial — used by the
                                        // concrete IDtlsSession impls that
                                        // include this header.
#include <nimrtc/core/error.hpp>       // core::Result<void> (legacy
                                        // `open()` method return type).
#include <nimrtc/plugins/base.hpp>   // plugins::Status

namespace nimrtc::dtls {

// `Config` is defined in `dtls_types.hpp` (included above).  The
// Slice 4 DoD asked for the alias `DtlsConfig`; keep it here so the
// factory / engine call sites can spell either name.
using NIMRTC_API_STABLE DtlsConfig = Config;

/**
 * @brief DTLS role — Server (answerer) or Client (offerer).
 *
 * Defined here as an alias for `dtls::DtlsRole` (the existing module
 * enum) so the seam interface and the concrete backend share a single
 * role concept.  See the header comment deviation note above for why
 * this isn't `plugins::Role`.
 */
enum class NIMRTC_API_STABLE Role : std::uint8_t {
    Server = 0,
    Client = 1,
};

/**
 * @brief IDtlsSession — pluggable DTLS session.
 *
 * One IDtlsSession per peer connection.  Created by
 * IDtlsSessionFactory::create().
 *
 * @see docs/plan/transport-selection.md §5.2 / §6.1.
 */
class NIMRTC_API_STABLE IDtlsSession {
public:
    /**
     * @brief One-shot completion callback.
     *
     * Fired exactly once per handshake attempt:
     *   - with kOk when the DTLS state transitions to Connected;
     *   - with a non-zero status (e.g. kErrCorrupt, kErrInternal) on
     *     a fatal handshake failure that drove the state to Failed.
     *
     * Pass an empty std::function to clear the registration.
     * Not thread-safe; call only from the engine thread.
     */
    using OnCompleteCb = std::function<void(plugins::Status)>;

    virtual ~IDtlsSession() = default;

    /**
     * @brief Install the DTLS role before start().
     *
     * No-op (with a log warning) if called after start() has produced
     * any handshake traffic.  Idempotent within the Initial/Closed
     * window.
     */
    virtual void set_role(Role role) noexcept = 0;

    /**
     * @brief Install the SDP `a=fingerprint` raw 32-byte SHA-256 hash.
     *
     * The bytes are interpreted as a SHA-256 digest per RFC 8122 (NOT
     * the SPKI hash — that would be RFC 7250 / WebRTC ignores it).
     * Empty span = no pin (backends may accept fail-open or fail-closed
     * per their own policy; the wolfSSL backend currently logs a
     * warning and accepts to preserve e2e Case D).
     */
    virtual void set_peer_fingerprint(
        std::span<const std::uint8_t> raw_sha256) noexcept = 0;

    /**
     * @brief Initialise the DTLS context, certificate, and I/O callbacks.
     *
     * Idempotent.  Returns silently on a second call (the underlying
     * concrete session caches an `open_called` flag).
     */
    virtual void start() noexcept = 0;

    /**
     * @brief Drive the DTLS retransmit timer once.
     *
     * Must be called periodically (~50 ms) by the engine tick loop
     * while the handshake has not yet completed.  wolfSSL's non-blocking
     * DTLS defers retransmits to an external pump; without this call a
     * stalled handshake (lost HelloVerifyRequest, lost flight) hangs
     * forever.  Safe no-op once Connected/Failed/Closed.
     */
    virtual void pump() noexcept = 0;

    /**
     * @brief Register the handshake completion callback.
     *
     * The callback fires once, when state() transitions to either
     * Connected (kOk) or Failed (non-zero Status).  After firing, the
     * registration is cleared; re-arm by calling this again before
     * the next handshake attempt (e.g. after a teardown / restart).
     *
     * Pass an empty std::function to clear.
     */
    virtual void on_handshake_complete(OnCompleteCb cb) noexcept = 0;

    /**
     * @brief Re-drive the handshake after NAT rebinding (v1.1 Dtls2, additive).
     *
     * Non-pure-virtual with a safe default so existing backends keep
     * compiling. The wolfSSL backend overrides this to reset the handshake
     * state and re-emit the opening flight; the engine calls it on the
     * second ICE disconnected→connected transition.
     *
     * @return kOk if a new handshake was started;
     *         kErrUnsupported when the backend has no rehandshake path.
     */
    virtual plugins::Status rehandshake() noexcept {
        return plugins::kErrUnsupported;
    }

    /**
     * @brief Export the 60-byte DTLS-SRTP keying material.
     *
     * RFC 5764 §4.2 layout:
     *   client_master_key[16] | server_master_key[16]
     *   | client_master_salt[14] | server_master_salt[14]
     *
     * @return kOk on success;
     *         kErrNotReady when the handshake has not completed yet.
     */
    virtual plugins::Status export_srtp_key_material(
        std::span<std::uint8_t, 60> out) noexcept = 0;

    // -------------------------------------------------------------------
    // AppData surface (v0.14.x DataChannel wiring) — encrypted SCTP-over-
    // DTLS payload transport (RFC 8261 §5).
    //
    // Non-pure-virtual with safe defaults so existing backends keep
    // compiling while each backend lands its real implementation:
    //   - `send_app_data` default: kErrNotReady (no keying yet).
    //   - `take_app_data` default: empty (nothing decrypted yet).
    //
    // Backends override both once they can drive their TLS library's
    // record-layer write/read path (wolfSSL_write/wolfSSL_read,
    // GMSSL SSL_write/SSL_read) after state() == Connected.
    //
    // Thread model: same as the rest of IDtlsSession — NOT thread-safe,
    // engine thread only. `send_app_data` encrypts into the outbound
    // queue drained by `take_outbound()`; `take_app_data` drains the
    // inbound plaintext queue filled by `feed_inbound()`.
    // -------------------------------------------------------------------

    /**
     * @brief Encrypt `bytes` as a DTLS ApplicationData (ct=23) record
     *        and queue it for transport via `take_outbound()`.
     *
     * @return kOk if the bytes were accepted for encryption;
     *         kErrNotReady if the handshake has not reached Connected;
     *         kErrBufferTooSmall / kErrInternal on backend failure.
     */
    virtual plugins::Status send_app_data(
        std::span<const std::uint8_t> bytes) noexcept {
        (void)bytes;
        return plugins::kErrNotReady;
    }

    /**
     * @brief Drain plaintext ApplicationData payloads decrypted from
     *        inbound ct=23 records since the last call.
     *
     * Each element is one decrypted record payload (record boundaries
     * preserved). Returns empty when no app data arrived or the
     * handshake has not completed.
     */
    virtual std::vector<std::vector<std::uint8_t>> take_app_data() noexcept {
        return {};
    }

    /**
     * @brief Whether this backend can carry DTLS ApplicationData records.
     *
     * The app-data seam is the transport the control channel rides
     * (plan G1).  A backend that inherits the default `send_app_data()`
     * — which returns `kErrNotReady` and does nothing else — cannot
     * carry it, and the only way to find that out today is to send a
     * message and watch it fail.
     *
     * This is the capability query that turns that into an **explicit
     * error at open() time**, instead of a control channel that accepts
     * messages and silently drops them.
     *
     * The default is `false`: a backend that has not overridden this
     * has not overridden `send_app_data()` either, so the two agree.
     * A backend that *does* implement the app-data path must override
     * this to `true`.
     */
    virtual bool supports_app_data() const noexcept { return false; }

    // -------------------------------------------------------------------
    // Legacy engine-facing surface — preserved for `engine.cpp` and
    // other direct consumers that pre-date the Slice 4 seam refactor.
    // Concrete backends (e.g. DtlsSession) implement BOTH this legacy
    // surface and the new seam surface above; the two coexist.
    //
    // `override` is intentionally omitted from these declarations
    // (they were never abstract members of IDtlsSession) — the C++
    // compiler would reject them if they ever drifted from a pure-virtual
    // signature.  We mark them `noexcept` / returning Result<void> where
    // the concrete backend's existing signatures demand it.
    // -------------------------------------------------------------------

    /** Initialise state machine + key material.  Returns Result<void> for
     *  error reporting.  Mirrors `start()` but with an explicit Result. */
    virtual core::Result<void> open() noexcept = 0;

    /** Same as set_role(Role) but takes the original `DtlsRole` enum
     *  used by pre-Slice-4 engine code. */
    virtual void set_role(DtlsRole r) noexcept = 0;

    /** Install the SDP `a=fingerprint` as (algo, raw_bytes).  Mirrors
     *  set_peer_fingerprint(span) but with separate args. */
    virtual void set_peer_fingerprint(
        std::string algo,
        std::vector<std::uint8_t> value) noexcept = 0;

    /** Feed inbound bytes from the transport.  Returns bytes consumed. */
    virtual std::size_t feed_inbound(
        std::span<const std::uint8_t> bytes,
        const DtlsAddr& from) noexcept = 0;

    /** Drain handshake-generated outbound records. */
    virtual std::vector<DtlsRecord> take_outbound() noexcept = 0;

    /** Drive the DTLS retransmit timer once.  Mirrors `pump()`. */
    virtual void tick() noexcept = 0;

    /** Current handshake state. */
    virtual DtlsState state() const noexcept = 0;

    /** True iff state() == Connected and the handshake is usable. */
    virtual bool is_connected() const noexcept = 0;

    /** Local certificate fingerprint (advertised in SDP). */
    virtual const Fingerprint& local_fingerprint() const noexcept = 0;

    /** SRTP keying material — available once state() == Connected. */
    virtual std::optional<SrtpKeyingMaterial>
    srtp_keying_material() const noexcept = 0;
};

} // namespace nimrtc::dtls

#endif // NIMRTC_DTLS_SESSION_IFACE_HPP
