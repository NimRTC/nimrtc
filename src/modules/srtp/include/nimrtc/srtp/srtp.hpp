#pragma once


// Stability classification: NIMRTC_API_STABLE (visual marker;
// see ADR-015 / docs/plan/v0.13-plan.md). Per-symbol sweep is
// a v0.13.x follow-up.
#include <nimrtc/core/api_version.hpp>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <nimrtc/core/bytes.hpp>
#include <nimrtc/core/error.hpp>
#include <nimrtc/plugins/srtp_backend.hpp>

// =============================================================================
// nimrtc::srtp
// -----------------------------------------------------------------------------
// SRTP (Secure Real-time Transport Protocol) — RFC 3711 implementation.
//
// P1 delivers:
//   - libsrtp2 integration (when vendor library is available)
//   - Session creation with crypto suite configuration
//   - Encrypt/decrypt RTP and RTCP packets
//   - Key derivation and rollover
//
// ## Crypto Suites
//
// Supported profiles (RFC 4568):
//   - AES-CM-128-HMAC-SRTP-80  (SRTP_AES128_CM_SHA1_80)
//   - AES-CM-128-HMAC-SRTP-32  (SRTP_AES128_CM_SHA1_32)
//   - AES-GCM-128-SRTP-64       (SRTP_AES128_GCM_128BIT_AUTH)
//   - AES-GCM-256-SRTP-64       (SRTP_AES256_CM_SHA1_80)
//
// ## Thread Safety
//
// SrtpSession is NOT thread-safe. Caller must serialize encrypt/decrypt calls.
// Multiple sessions (one per SSRC) can exist concurrently.
// =============================================================================
namespace nimrtc::srtp {

// -----------------------------------------------------------------------------
// Constants
// -----------------------------------------------------------------------------

// SRTP MKI (Master Key Identifier) length
NIMRTC_API_STABLE constexpr std::size_t kMkiLength = 4;

// Maximum ROC (Roll Over Counter) value before wrap
NIMRTC_API_STABLE constexpr std::uint32_t kMaxRoc = 0x7FFFFFFF;

// -----------------------------------------------------------------------------
// Types
// -----------------------------------------------------------------------------

// Crypto suite (SRTP protection profile)
enum class NIMRTC_API_STABLE CryptoSuite {
    Aes128CmSha1_80,   // AES-128-CM, HMAC-SHA1-80 auth (default)
    Aes128CmSha1_32,   // AES-128-CM, HMAC-SHA1-32 auth
    Aes128Gcm_128,     // AES-128-GCM, no auth tag (AEAD)
    Aes256CmSha1_80,   // AES-256-CM, HMAC-SHA1-80 auth
    Sm4Gcm,            // SM4-GCM, AEAD (national-crypto); backend in v1-gm-srtp-backend
};

/**
 * @brief The reserved value `to_libsrtp_profile()` returns for a suite
 *        that libsrtp **cannot** provide.
 *
 * v1.4.0 (ADR-081 §6, option 3): `to_libsrtp_profile()` returns a plain
 * `std::uint32_t` with no failure channel.  Rather than change its
 * signature (which would be a `MAJOR` break), a suite with no libsrtp
 * profile returns this reserved value, and the caller checks for it.
 *
 * The alternative — returning some real libsrtp profile id for a suite
 * libsrtp does not implement — is a **fail-open**: the caller believes
 * it negotiated SM4-GCM while the stream is actually protected with
 * AES-128-CM.  A silently wrong crypto profile is worse than a refused
 * session.
 *
 * @note `SM4-GCM` is the only suite that currently hits this.  It is
 *       provided by the `"gmssl-sm4"` backend, not by libsrtp.
 */
NIMRTC_API_STABLE constexpr std::uint32_t kLibsrtpProfileUnsupported = 0xFFFFFFFFu;

// Convert suite to libsrtp profile id
//
// Returns `kLibsrtpProfileUnsupported` for suites that have no libsrtp
// profile (currently `CryptoSuite::Sm4Gcm`).  Callers MUST check for
// that value rather than using the result as a libsrtp profile id.
NIMRTC_API_STABLE std::uint32_t to_libsrtp_profile(CryptoSuite suite);

// -----------------------------------------------------------------------------
// Keying Material
// -----------------------------------------------------------------------------

struct NIMRTC_API_STABLE KeyingMaterial {
    std::vector<std::uint8_t> master_salt;   // 14 bytes for AES-CM
    std::vector<std::uint8_t> master_key;    // 16 or 32 bytes
    std::vector<std::uint8_t> mki;            // optional MKI
    std::vector<std::uint8_t> auth_key;       // for HMAC suites

    bool is_valid() const {
        return !master_key.empty() &&
               !master_salt.empty() &&
               master_key.size() >= 16;
    }
};

// -----------------------------------------------------------------------------
// Session Config
// -----------------------------------------------------------------------------

struct NIMRTC_API_STABLE Config {
    // Crypto suite to use
    CryptoSuite suite = CryptoSuite::Aes128CmSha1_80;

    // Session keys (will be derived from master key)
    std::vector<std::uint8_t> session_key_rtp;
    std::vector<std::uint8_t> session_salt_rtp;
    std::vector<std::uint8_t> session_key_rtcp;
    std::vector<std::uint8_t> session_salt_rtcp;

    // Authentication
    bool enable_auth = true;
    std::size_t auth_tag_length = 10;  // bytes (80 bits for SHA1-80)

    // Encryption
    bool enable_encryption = true;

    // ROC (Roll Over Counter) — for processing buffered packets
    std::uint32_t initial_roc = 0;

    // Window size for replay detection (packets)
    std::uint64_t replay_window_size = 64;
};

// -----------------------------------------------------------------------------
// SrtpSession
// -----------------------------------------------------------------------------

/**
 * @brief One SRTP session — the per-SSRC, per-direction crypto context.
 *
 * ## Backend routing (v1.2.0, remediation plan B7 / Q3)
 *
 * The session **no longer talks to libsrtp directly**.  It owns a
 * `plugins::ISrtpSessionBackend` (the pluggable crypto-backend seam) and
 * forwards every protect / unprotect to it.  The built-in backend is
 * `LibsrtpSessionBackend`, which owns a `SrtpSession` of its own — so
 * the libsrtp-specific code moved down one level and the *seam* became
 * the path the engine actually uses.
 *
 * This is what makes the SRTP family replaceable: a third-party backend
 * (e.g. an SM4-GCM national-crypto backend) implements
 * `plugins::ISrtpSessionBackend`, registers under its own id, and the
 * engine selects it through `EngineConfig::srtp_backend_name`.
 *
 * ## Thread safety
 *
 * NOT thread-safe — the caller must serialise encrypt / decrypt calls.
 */
class NIMRTC_API_STABLE SrtpSession {
public:
    SrtpSession();
    ~SrtpSession();

    SrtpSession(const SrtpSession&)            = delete;
    SrtpSession& operator=(const SrtpSession&) = delete;
    SrtpSession(SrtpSession&&)                 noexcept;
    SrtpSession& operator=(SrtpSession&&)      noexcept;

    /** Construct a session backed by a specific crypto backend.
     *
     *  The factory is consulted through `core::PluginRegistry`; an
     *  unknown id makes every subsequent operation fail with
     *  `ErrorCode::NotFound`.  The default constructor uses the
     *  built-in "libsrtp" backend. */
    explicit SrtpSession(std::string backend_id);

    /** Construct a session backed by an already-created backend instance.
     *  The session takes ownership.  A null backend yields a session
     *  whose operations fail with `ErrorCode::InvalidState`. */
    explicit SrtpSession(
        std::unique_ptr<plugins::ISrtpSessionBackend> backend);

    /** The id of the crypto backend this session uses. */
    [[nodiscard]] std::string_view backend_id() const noexcept;

    // Create session from crypto suite and master key material.
    // Returns error if keys are invalid for the chosen suite.
    // Configured as OUTBOUND by default (sender side).
    core::Result<void> init_from_master_key(const Config& config,
                                            std::span<const std::uint8_t> master_key,
                                            std::span<const std::uint8_t> master_salt);

    /** Same as init_from_master_key but configures the session as INBOUND
     *  (receiver side).  Use this for the peer that consumes SRTP packets. */
    core::Result<void> init_from_master_key_inbound(const Config& config,
                                                    std::span<const std::uint8_t> master_key,
                                                    std::span<const std::uint8_t> master_salt);

    // Create session from pre-derived session keys (used in DTLS-SRTP).
    core::Result<void> init_from_session_keys(const Config& config);

    // Encrypt RTP packet in-place.
    // Returns encrypted packet data, or error on failure.
    // Updates internal ROC on success.
    core::Result<core::ByteSpan>
    protect_rtp(core::ByteSpan header_and_plaintext,
               std::uint32_t ssrc,
               std::uint32_t rtp_timestamp);

    // Decrypt SRTP packet in-place.
    // Returns decrypted payload, or error on failure (e.g. auth failure, replay).
    core::Result<core::ByteSpan>
    unprotect_rtp(core::ByteSpan srtp_packet,
                  std::uint32_t* out_ssrc,
                  std::uint32_t* out_timestamp);

    // Encrypt RTCP packet in-place.
    core::Result<core::ByteSpan>
    protect_rtcp(core::ByteSpan rtcp_packet);

    // Decrypt RTCP packet in-place.
    core::Result<core::ByteSpan>
    unprotect_rtcp(core::ByteSpan srtcp_packet);

    // Get current ROC (for sending in RTCP SRESC report).
    std::uint32_t current_roc() const;

    // Get stats
    struct Stats {
        std::uint64_t rtp_packets_encrypted = 0;
        std::uint64_t rtp_packets_decrypted = 0;
        std::uint64_t rtcp_packets_encrypted = 0;
        std::uint64_t rtcp_packets_decrypted = 0;
        std::uint64_t decryption_failures = 0;
        std::uint64_t replay_attacks_dropped = 0;
    };
    Stats stats() const;

    // Reset session state
    void reset();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// -----------------------------------------------------------------------------
// SrtpContext
// -----------------------------------------------------------------------------

// Top-level SRTP context managing multiple SSRC sessions.
// Used by the transport layer to handle multiple streams.
class NIMRTC_API_STABLE SrtpContext {
public:
    SrtpContext();
    ~SrtpContext();

    /** Construct a context whose sessions use the given crypto backend.
     *
     *  The id is resolved through `core::PluginRegistry` when the first
     *  session is created.  An unknown id makes every `get_session()`
     *  return nullptr (and every operation on the context fail) — the
     *  engine surfaces this as a hard `open()` error rather than
     *  silently falling back to libsrtp.
     *
     *  The default constructor uses the built-in "libsrtp" backend. */
    explicit SrtpContext(std::string backend_id);

    /** The id of the crypto backend this context's sessions use. */
    [[nodiscard]] std::string_view backend_id() const noexcept;

    // Derive keys for the REMOTE participant (DTLS-SRTP key derivation).
    // Stores the peer's master key/salt for INBOUND session creation.
    void derive_keys_for_remote(std::span<const std::uint8_t> srtp_master_key,
                               std::span<const std::uint8_t> srtp_master_salt,
                               CryptoSuite suite);

    // Derive keys for the LOCAL side — the server master key/salt from the
    // DTLS-SRTP handshake is NimRTC's OWN key for OUTBOUND SRTP.
    // Must be called IN ADDITION TO derive_keys_for_remote to fully install
    // a bidirectional SRTP context.
    void derive_keys_for_local(std::span<const std::uint8_t> srtp_master_key,
                               std::span<const std::uint8_t> srtp_master_salt,
                               CryptoSuite suite);

    // Get or create a session for given SSRC and direction.
    // direction=true  → OUTBOUND: uses our own (local) master key.
    // direction=false → INBOUND : uses the remote peer's master key.
    // Creates session with ROC=0 if not exists.
    SrtpSession* get_session(std::uint32_t ssrc, bool outgoing);

    // Remove session for given SSRC (e.g., on BYE).
    void remove_session(std::uint32_t ssrc);

    // Get combined stats from all sessions.
    SrtpSession::Stats total_stats() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace nimrtc::srtp
