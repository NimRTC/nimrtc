/**
 * @file nimrtc/srtp/sm4gcm_backend.hpp
 * @brief SM4-GCM-backed `ISrtpSessionBackend` adapter (v1.4, ADR-081).
 *
 * The national-crypto SRTP backend.  It implements the same
 * `plugins::ISrtpSessionBackend` seam as the libsrtp backend, but
 * speaks **SM4-GCM** instead of the AES suites:
 *
 *   - the key derivation function is the RFC 3711 §4.3.3 AES-CM PRF
 *     with AES replaced by SM4 (ADR-081 §2);
 *   - the packet protection is GCM in its RFC 7714 §8.1 / §9.1 form
 *     (96-bit nonce built from the session salt, 128-bit tag).
 *
 * Registered under the id `"gmssl-sm4"` by
 * `nimrtc::srtp::register_default_plugins()`; the engine selects it
 * through `EngineConfig::srtp_backend_name`, or implicitly by naming
 * the wire profile `SRTP_SM4_GCM`.
 *
 * ## Why this is a separate backend and not a libsrtp profile
 *
 * libsrtp has no SM4-GCM profile.  It also cannot express the two
 * things this profile needs:
 *
 *   1. a PRF whose block cipher is SM4 (libsrtp's PRF is hard-wired
 *      to AES-CM), and
 *   2. a 12-byte master salt with a GCM nonce (libsrtp's AEAD support
 *      is AES-GCM with its own salt layout).
 *
 * So the crypto is implemented here, directly on vendored GmSSL's
 * SM4 / SM4-GCM primitives.
 *
 * ## Availability
 *
 * Compiled only when `NIMRTC_ENABLE_SRTP_SM4_GCM=ON` (default OFF).
 * The default build is byte-for-byte unchanged — the same discipline
 * ADR-013 applied to the GmSSL DTLS backend.
 */

#pragma once

#include <nimrtc/core/api_version.hpp>

#include <nimrtc/plugins/srtp_backend.hpp>

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace nimrtc::srtp {

/**
 * @brief SM4-GCM-backed seam session (one SRTP stream direction).
 *
 * Owns the derived session key and salt, the ROC, and the packet
 * counters.  Not thread-safe (same contract as every other SRTP
 * session).
 */
class NIMRTC_API_UNSTABLE Sm4GcmBackend : public plugins::ISrtpSessionBackend {
public:
    Sm4GcmBackend();
    ~Sm4GcmBackend() override;

    Sm4GcmBackend(const Sm4GcmBackend&) = delete;
    Sm4GcmBackend& operator=(const Sm4GcmBackend&) = delete;

    core::Result<void> init_outbound(std::span<const std::uint8_t> master_key,
                                     std::span<const std::uint8_t> master_salt,
                                     std::uint32_t suite_id) noexcept override;
    core::Result<void> init_inbound(std::span<const std::uint8_t> master_key,
                                    std::span<const std::uint8_t> master_salt,
                                    std::uint32_t suite_id) noexcept override;

    core::Result<core::ByteSpan> protect_rtp(
        core::ByteSpan header_and_plaintext) noexcept override;
    core::Result<core::ByteSpan> unprotect_rtp(
        core::ByteSpan srtp_packet) noexcept override;
    core::Result<core::ByteSpan> protect_rtcp(
        core::ByteSpan rtcp_packet) noexcept override;
    core::Result<core::ByteSpan> unprotect_rtcp(
        core::ByteSpan srtcp_packet) noexcept override;

    std::uint32_t current_roc() const noexcept override;
    void reset() noexcept override;
    std::uint64_t replay_attacks_dropped() const noexcept override {
        return replay_dropped_;
    }

private:
    /// Derived session state.  `installed_` gates every operation:
    /// an uninitialised backend refuses rather than protects with
    /// whatever happens to be in the buffers.
    struct State {
        /// The session encryption key (16 bytes, derived).
        std::uint8_t session_key[16] = {};
        /// The session salt (12 bytes, derived).
        std::uint8_t session_salt[12] = {};
        /// The GCM auth tag length (128 bit).
        std::size_t tag_len = 16;
        bool installed = false;
        bool outbound = false;
    };

    /// Install the master key/salt and derive the session key + salt.
    core::Result<void> install(std::span<const std::uint8_t> master_key,
                               std::span<const std::uint8_t> master_salt,
                               std::uint32_t suite_id,
                               bool outbound) noexcept;

    /**
     * @brief Commit an observed RTP sequence number.
     *
     * RFC 3711 §3.3.1: the ROC advances only when SEQ steps *forwards*
     * past the 16-bit boundary relative to the last index (a backward
     * step on its own is reordering, not a wrap).  See `roc_for`.
     */
    void observe_seq(std::uint16_t seq) noexcept;

    /**
     * @brief ROC for `seq` by RFC 3711 §3.3.1 index estimation.
     *
     * Let `s_l` be the last accepted SEQ and `v` its 48-bit index.
     * If `seq < s_l` and `s_l - seq > 2^15`, this is a forward wrap:
     * ROC+1.  If `seq > s_l` and `seq - s_l > 2^15`, the packet is a
     * late arrival from the previous epoch: ROC-1 (when ROC>0).
     * Otherwise the current ROC.  Plain reordering (small backward
     * step) never advances the ROC.
     */
    std::uint32_t estimate_roc(std::uint16_t seq) const noexcept;

    /// Index `i` (48-bit) for `seq` under current ROC estimate.
    std::uint64_t index_for(std::uint16_t seq) const noexcept;

    /**
     * @brief RFC 3711 §3.3.2 replay check + commit, post-authentication.
     * @return false if replay/too-old (already counted by caller).
     */
    bool replay_accept(std::uint64_t index) noexcept;

    State state_;

    /// The SSRC this session protects.  Set on the first protected
    /// packet; the seam's wildcard-SSRC contract (like libsrtp's
    /// `ssrc_any_outbound`) means the context is not per-SSRC.
    std::uint32_t ssrc_ = 0;
    bool ssrc_known_ = false;

    /// The 48-bit SRTP packet index: ROC (32 bit) || SEQ (16 bit).
    std::uint32_t roc_ = 0;

    /// The last accepted sequence number.  Used to detect the `2^16`
    /// rollover.  `seq_known_` is false until the first packet.
    std::uint16_t seq_ = 0;
    bool seq_known_ = false;

    /// The 31-bit SRTCP index.
    std::uint32_t srtcp_index_ = 0;

    /// RFC 3711 §3.3.2 replay window (64 packets, as in srtp.hpp Config).
    static constexpr std::size_t kReplayWindowBits = 64;
    bool replay_known_ = false;
    std::uint64_t replay_highest_ = 0;   // 48-bit index of newest accepted
    std::uint64_t replay_bits_ = 0;      // bit i = index (highest_-i) seen
    std::uint64_t replay_dropped_ = 0;
    // SRTCP replay: highest authenticated index seen (inbound).
    bool srtcp_known_ = false;
    std::uint32_t srtcp_highest_ = 0;

    /// Scratch buffers (protect output / unprotect output).
    ///
    /// Grown to a high-water mark and reused, so the steady-state path
    /// performs no allocation (same policy as `LibsrtpSessionBackend`).
    std::vector<std::uint8_t> work_buf_;
    std::vector<std::uint8_t> out_buf_;
};

/**
 * @brief Factory for the SM4-GCM backend (id `"gmssl-sm4"`).
 */
class NIMRTC_API_UNSTABLE Sm4GcmBackendFactory : public plugins::ISrtpBackendFactory {
public:
    std::string_view id() const noexcept override;
    std::string_view name() const noexcept override;
    std::unique_ptr<plugins::ISrtpSessionBackend> create() const noexcept override;
};

// ---------------------------------------------------------------------------
// Test-only surface
// ---------------------------------------------------------------------------

/**
 * @brief Test-only access to the SM4-GCM internals.
 *
 * These are the primitives that ADR-081's A7 test vectors pin down.
 * They are exposed so the vector test can assert on the **PRF input**
 * and the **nonce** directly, instead of only observing the
 * protect/unprotect round trip.
 *
 * A round-trip test alone is not enough: both sides of a round trip
 * use the same function, so a *wrong* nonce construction still passes
 * it.  Pinning the nonce against an independently computed value
 * (RFC 7714 §16.1's published IV) is what actually proves the
 * construction is right.
 *
 * @note This namespace is **not** part of the public API surface.  It
 *       exists for the unit tests only; do not use it from product
 *       code.
 */
namespace test_only {

/// The PRF labels (RFC 3711 §4.3.3).
NIMRTC_API_UNSTABLE inline constexpr std::uint8_t kLabelEncryptionKey = 0x00;
NIMRTC_API_UNSTABLE inline constexpr std::uint8_t kLabelAuthKey = 0x01;
NIMRTC_API_UNSTABLE inline constexpr std::uint8_t kLabelSaltingKey = 0x02;

/**
 * @brief The SRTP key-derivation PRF: SM4-CM with IV fixed at `x * 2^16`.
 *
 * @param master_key  the 16-octet master key.
 * @param master_salt the 12-octet master salt.
 * @param label       the RFC 3711 §4.3.1 label.
 * @param out         receives @p out_len octets.
 * @param out_len     the number of octets to derive.
 */
NIMRTC_API_UNSTABLE void srtp_prf_sm4(const std::uint8_t* master_key,
                                       const std::uint8_t* master_salt,
                                       std::uint8_t label,
                                       std::uint8_t* out,
                                       std::size_t out_len) noexcept;

/**
 * @brief Build the 12-octet SRTP GCM nonce (RFC 7714 §8.1).
 *
 * `nonce = salt XOR (0x0000 || SSRC[4] || ROC[4] || SEQ[2])`.
 */
NIMRTC_API_UNSTABLE void build_srtp_nonce(const std::uint8_t* salt,
                                           std::uint32_t ssrc,
                                           std::uint32_t roc,
                                           std::uint16_t seq,
                                           std::uint8_t* out) noexcept;

/**
 * @brief Build the 12-octet SRTCP GCM nonce (RFC 7714 §9.1).
 *
 * `nonce = salt XOR (0x0000 || SSRC[4] || 0x0000 || 0+SRTCP_index[31])`.
 */
NIMRTC_API_UNSTABLE void build_srtcp_nonce(const std::uint8_t* salt,
                                            std::uint32_t ssrc,
                                            std::uint32_t srtcp_index,
                                            std::uint8_t* out) noexcept;

/**
 * @brief The 128-bit PRF input `x * 2^16` for a given label.
 *
 * Exposed separately so the vector test can assert on the **IV that
 * the PRF starts from** — that is the part RFC 3711 §4.3.3 pins down,
 * and the part that a subtle alignment error gets wrong.
 *
 * @param master_salt the master salt.
 * @param salt_len    the master salt's length in octets (12 for this
 *                    profile; 14 for the RFC 3711 Appendix B.3 vector,
 *                    which is what pins the alignment rule down).
 * @param label       the RFC 3711 §4.3.1 label.
 * @param out         receives the 16-octet IV.
 */
NIMRTC_API_UNSTABLE void prf_iv(const std::uint8_t* master_salt,
                                 std::size_t salt_len,
                                 std::uint8_t label,
                                 std::uint8_t* out) noexcept;

} // namespace test_only

} // namespace nimrtc::srtp
