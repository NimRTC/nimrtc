/**
 * @file nimrtc/dtls/dtls_types.hpp
 * @brief Common DTLS types — shared between the concrete dtls module
 *        and the PAL Slice 4 seam header.
 *
 * PAL Slice 4 / TPAL-4 (v0.11.0) engine integration requires the
 * `IDtlsSession` interface to expose the engine-facing surface
 * (`open()` / `state()` / `local_fingerprint()` /
 * `srtp_keying_material()` / `feed_inbound()` / `take_outbound()` /
 * `tick()` / `set_role(DtlsRole)` / `set_peer_fingerprint(...)` /
 * `is_connected()`).  These methods reference the concrete types
 * (`DtlsRole`, `DtlsState`, `DtlsAddr`, `DtlsRecord`,
 * `SrtpKeyingMaterial`, `Fingerprint`, `Config`) which historically
 * lived in `nimrtc/dtls/dtls.hpp`.
 *
 * To break the new circular include
 *   dtls.hpp            ←→  dtls_session_iface.hpp
 *   (concrete module)        (PAL Slice 4 seam)
 * both files now include this header instead of each other.  The
 * concrete module owns the `DtlsSession` / `DtlsSessionWolfSSL`
 * classes; the seam owns the `IDtlsSession` /
 * `IDtlsSessionFactory` interface + `Role` enum.
 *
 * No new types are introduced — every declaration here was already in
 * `dtls.hpp`; we just moved them to a header that's safe for both
 * consumers to include.
 *
 * @note P1 — types hoisted as part of PAL Slice 4 (v0.11.0).
 */

#ifndef NIMRTC_DTLS_TYPES_HPP
#define NIMRTC_DTLS_TYPES_HPP

// Stability classification: NIMRTC_API_STABLE (visual marker;
// see ADR-015 / docs/plan/v0.13-plan.md). Per-symbol sweep is
// a v0.13.x follow-up.

#include <nimrtc/core/api_version.hpp>   // NIMRTC_API_STABLE / NIMRTC_API_UNSTABLE

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace nimrtc::dtls {

// -----------------------------------------------------------------------------
// Constants
// -----------------------------------------------------------------------------

NIMRTC_API_STABLE constexpr std::size_t kFingerprintHashLen = 32;        // SHA-256 = 32 bytes
NIMRTC_API_STABLE constexpr std::size_t kSrtpKeyLen         = 16;        // AES-CM-128
NIMRTC_API_STABLE constexpr std::size_t kSrtpSaltLen        = 14;
NIMRTC_API_STABLE constexpr std::size_t kSrtpMasterKeyLen   = 16;
NIMRTC_API_STABLE constexpr std::size_t kSrtpMasterSaltLen  = 14;

// DTLS record types (RFC 6347 §4.1)
NIMRTC_API_STABLE constexpr std::uint8_t kDtlsHandshakeContentType = 22;
NIMRTC_API_STABLE constexpr std::uint8_t kDtlsAlertContentType     = 21;
NIMRTC_API_STABLE constexpr std::uint8_t kDtlsChangeCipherSpec     = 20;
NIMRTC_API_STABLE constexpr std::uint8_t kDtlsAppData              = 23;

// DTLS handshake message types (subset we care about)
NIMRTC_API_STABLE constexpr std::uint8_t kHsClientHello  = 1;
NIMRTC_API_STABLE constexpr std::uint8_t kHsServerHello  = 2;
NIMRTC_API_STABLE constexpr std::uint8_t kHsHelloVerify  = 3;
NIMRTC_API_STABLE constexpr std::uint8_t kHsCertificate  = 11;
NIMRTC_API_STABLE constexpr std::uint8_t kHsServerKeyExchange = 12;
NIMRTC_API_STABLE constexpr std::uint8_t kHsCertificateRequest = 13;
NIMRTC_API_STABLE constexpr std::uint8_t kHsServerHelloDone = 14;
NIMRTC_API_STABLE constexpr std::uint8_t kHsCertificateVerify = 15;
NIMRTC_API_STABLE constexpr std::uint8_t kHsClientKeyExchange = 16;
NIMRTC_API_STABLE constexpr std::uint8_t kHsFinished = 20;

// -----------------------------------------------------------------------------
// Enums
// -----------------------------------------------------------------------------

enum class NIMRTC_API_STABLE DtlsRole : std::uint8_t {
    Server,    // answering offer
    Client,    // initiating offer
};

enum class NIMRTC_API_STABLE DtlsState : std::uint8_t {
    Closed,
    Initial,
    HelloVerify,
    HelloSent,
    HelloReceived,
    CertificateReceived,
    KeyExchange,
    ChangeCipherSpec,
    Finished,
    Connected,
    Failed,
};

// The SRTP protection profile (RFC 5764 §4.1.2 `SRTPProtectionProfile`).
//
// The four IANA-registered values keep their IANA integer ids, because
// those ids are what goes on the wire in the `use_srtp` extension.
// `Sm4Gcm` is NOT an IANA-allocated id -- SM4-GCM has no entry in the
// IANA SRTP Protection Profile registry.  `0xFF01` is a NimRTC-private
// id in the unassigned `0xFFxx` range; it is negotiated only between
// two NimRTC endpoints that both run the NimRTC `use_srtp` negotiation
// layer, and it is NOT interoperable with wolfSSL / Chrome / Firefox
// (wolfSSL's receiver requires the profile id to be < 16).
enum class NIMRTC_API_STABLE SrtpProfile : std::uint16_t {
    Aes128CmSha1_80 = 0x0001,
    Aes128CmSha1_32 = 0x0002,
    Aes128Gcm       = 0x0007,
    Aes256CmSha1_80 = 0x0003,
    /// SM4-GCM (national crypto, AEAD).  NimRTC-private profile id --
    /// NOT allocated by IANA.
    Sm4Gcm          = 0xFF01,
};

// The master-salt length (in bytes) implied by an SRTP protection
// profile.
//
// RFC 5764 §4.2 exports `2 * (master_key_len + master_salt_len)` bytes,
// so the export length is a function of the *profile*, not a constant.
// The AEAD (GCM) profiles use a 96-bit (12-byte) master salt
// (RFC 7714 §8.1 / §11 Table 2: `cipher_salt_length` = 96 bits); the
// AES-CM profiles use a 112-bit (14-byte) master salt.
//
// This matters because the fixed-size `SrtpKeyingMaterial` struct can
// only carry the longest salt; a profile with a shorter salt must have
// the *unused* tail zeroed, and the SRTP layer must be told how many
// bytes are actually meaningful.
NIMRTC_API_STABLE constexpr std::size_t srtp_master_salt_len(SrtpProfile p) noexcept {
    switch (p) {
        case SrtpProfile::Aes128Gcm:
        case SrtpProfile::Sm4Gcm:
            return 12;   // RFC 7714 Table 2: AEAD profiles -> 96-bit salt
        case SrtpProfile::Aes128CmSha1_80:
        case SrtpProfile::Aes128CmSha1_32:
        case SrtpProfile::Aes256CmSha1_80:
            return 14;   // RFC 5764 §4.2: AES-CM profiles -> 112-bit salt
    }
    return 14;
}

/// The total DTLS-SRTP keying-material export length (in bytes) for a
/// profile: `2 * (master_key_len + master_salt_len)` (RFC 5764 §4.2).
NIMRTC_API_STABLE constexpr std::size_t srtp_keying_material_len(SrtpProfile p) noexcept {
    return 2 * (kSrtpMasterKeyLen + srtp_master_salt_len(p));
}

// -----------------------------------------------------------------------------
// Endpoint address (mirrors ICE-selected pair)
// -----------------------------------------------------------------------------

struct NIMRTC_API_STABLE DtlsAddr {
    std::string host;       // IPv4 dotted-quad
    std::uint16_t port = 0;
};

// -----------------------------------------------------------------------------
// DTLS record (one application-visible message)
// -----------------------------------------------------------------------------

struct NIMRTC_API_STABLE DtlsRecord {
    std::vector<std::uint8_t> bytes;
    DtlsAddr                  to;       // empty = use session's peer
};

// -----------------------------------------------------------------------------
// SRTP keying material (RFC 5764 §4.2)
// -----------------------------------------------------------------------------

struct NIMRTC_API_STABLE SrtpKeyingMaterial {
    SrtpProfile               profile = SrtpProfile::Aes128CmSha1_80;

    std::array<std::uint8_t, kSrtpMasterKeyLen>  client_master_key{};
    std::array<std::uint8_t, kSrtpMasterSaltLen> client_master_salt{};
    std::array<std::uint8_t, kSrtpMasterKeyLen>  server_master_key{};
    std::array<std::uint8_t, kSrtpMasterSaltLen> server_master_salt{};

    /** Number of bytes of each master salt that are MEANINGFUL.
     *
     *  The arrays above are sized for the longest master salt
     *  (14 bytes, the AES-CM profiles).  The AEAD profiles
     *  (AES-GCM / SM4-GCM) use a 12-byte master salt
     *  (RFC 7714 Table 2), so their last two bytes are zero padding.
     *
     *  This field says how far the meaningful salt reaches.  It
     *  defaults to `kSrtpMasterSaltLen` (14) so that a backend that
     *  does not set it keeps the AES-CM behaviour.
     */
    std::size_t              master_salt_len = kSrtpMasterSaltLen;

    /** Number of times each direction may rollover without re-keying
     *  (informational; libsrtp doesn't need this). */
    std::uint32_t            lifetime = 0;
};

// -----------------------------------------------------------------------------
// Local fingerprint (advertised in SDP)
// -----------------------------------------------------------------------------

struct NIMRTC_API_STABLE Fingerprint {
    std::string algorithm;     // "sha-256"
    std::vector<std::uint8_t> bytes;     // raw hash
    std::string base64;        // base64-encoded (kept for legacy/debug; NOT for SDP)
    std::string hex_colon;     // colon-separated UPPER hex per RFC 8122 (SDP form)
};

// -----------------------------------------------------------------------------
// Config
// -----------------------------------------------------------------------------

struct NIMRTC_API_STABLE Config {
    DtlsRole role = DtlsRole::Server;

    /** SDP peer fingerprint (must match the certificate the peer presents). */
    std::string peer_fingerprint_algo  = "sha-256";
    std::vector<std::uint8_t> peer_fingerprint_value;  // raw bytes

    /** Preferred SRTP protection profile.  Default = AES-128-CM-SHA1-80. */
    SrtpProfile srtp_profile = SrtpProfile::Aes128CmSha1_80;

    /** How long to retry HelloVerifyRequest (seconds).  0 = no retry. */
    std::uint32_t hello_verify_timeout_s = 3;

    /** MTU for outbound records (typical: 1200 to fit IPv6 path). */
    std::uint16_t mtu = 1200;

    /** Whether the handshake must fail when no peer fingerprint is pinned.
     *
     *  WebRTC peers always publish `a=fingerprint`, but the handshake does
     *  not require a pin to succeed: the default (false) mirrors Chrome,
     *  which completes the session and leaves the caller to detect the
     *  missing pin from the stats.  A host that wants MITM protection to be
     *  mandatory sets this to true -- an unpinned handshake then fails
     *  instead of completing silently. */
    bool require_peer_fingerprint = false;

    /** DTLS retransmit backoff (RFC 6347 §4.2.4), in seconds.
     *
     *  The first timeout and its doubling cap.  wolfSSL's defaults (1 s up
     *  to 60 s) make a handshake over a lossy link take minutes: each lost
     *  flight waits for the next, longer timeout, and at 30 % loss several
     *  flights are lost in a row.  A shorter cap bounds the wait per
     *  attempt while still spacing retransmits far enough apart to be
     *  useful.  `timeout_init_s` must not exceed `timeout_max_s`.
     */
    std::uint32_t retransmit_timeout_init_s = 1;
    std::uint32_t retransmit_timeout_max_s = 8;

    /** Debug: enable verbose logging. */
    bool verbose = false;

    // ---------------------------------------------------------------------------
    // GMSSL-specific fields (ADR-013 / OH-DOD-4).
    // Present on dtls::Config for backward compatibility (default = empty / 0).
    // wolfSSL and future backends ignore these fields.
    // ---------------------------------------------------------------------------

    /** Path to the SM2 PEM certificate file (used by GMSSL backend).
     *  Empty = falls back to the test's bundled cert at
     *  tests/wolfssl_dtls/certs/server-ecc.pem. */
    std::string cert_path;

    /** Path to the SM2 PEM private key file (used by GMSSL backend).
     *  Empty = falls back to tests/wolfssl_dtls/certs/ecc-key.pem. */
    std::string key_path;

    /** Password for the private key file.  Empty = no password / env-var. */
    std::string key_pass;

    /** Local bind address for the UDP socket (used by GMSSL backend).
     *  Empty = defaults to "127.0.0.1". */
    std::string bind_host;

    /** Local bind port for the UDP socket.  0 = OS-assigned ephemeral port. */
    std::uint16_t bind_port = 0;

    /** Peer address for the UDP socket (used by GMSSL backend).
     *  Empty = defaults to "127.0.0.1". */
    std::string peer_host;

    /** Peer port for the UDP socket.  0 = OS-assigned ephemeral port. */
    std::uint16_t peer_port = 0;
};

} // namespace nimrtc::dtls

#endif // NIMRTC_DTLS_TYPES_HPP