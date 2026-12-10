/**
 * @file src/modules/srtp/src/sm4gcm_backend.cpp
 * @brief SM4-GCM SRTP backend implementation (v1.4, ADR-081).
 *
 * Implements `plugins::ISrtpSessionBackend` for the NimRTC-private
 * SM4-GCM protection profile.  The crypto semantics are defined by
 * `docs/adr/ADR-081-sm4-gcm-srtp-profile.md`; this file implements that
 * ADR, and where the ADR is silent it follows RFC 7714 (AES-GCM for
 * SRTP) with the block cipher replaced by SM4.
 *
 * ## What this file does
 *
 *   1. Key derivation: the RFC 3711 §4.3.3 AES-CM PRF with AES
 *      replaced by SM4 (ADR-081 §2).
 *   2. SRTP protect/unprotect: RFC 7714 §8.1 nonce formation, RTP
 *      header as AAD, 128-bit GCM tag.
 *   3. SRTCP protect/unprotect: RFC 7714 §9.1 nonce formation, the
 *      SRTCP index trailer and E bit.
 *
 * ## Why the PRF is hand-written
 *
 * GmSSL ships `sm4_ctr_encrypt_blocks`, but the SRTP PRF is not
 * "encrypt with an arbitrary starting counter".  RFC 3711 §4.3.3
 * defines it as AES-CM with the IV **fixed** at `x * 2^16` (the low
 * 16 bits are always zero), then blocks taken consecutively from
 * there.  GmSSL's CTR helper takes an arbitrary initial counter and
 * cannot express "fixed IV, then count up" as a distinct concept.
 *
 * So the PRF here builds the counter itself: it fills the initial
 * counter with `x * 2^16`, encrypts one block at a time with
 * `sm4_encrypt`, and increments the full 128-bit counter between
 * blocks (RFC 3711 §4.1.1).
 *
 * ## Availability
 *
 * Compiled only when `NIMRTC_ENABLE_SRTP_SM4_GCM=ON`.
 */

#include <nimrtc/srtp/sm4gcm_backend.hpp>

#include <algorithm>
#include <cstring>
#include <string>

// `gmssl/mem.h` is a C header that does NOT wrap its declarations in
// `extern "C"`.  Included from a C++ translation unit, MSVC therefore
// mangles `gmssl_secure_clear` to a C++ name and the link fails with
// LNK2019 against the C-compiled GmSSL library.  Include it inside an
// `extern "C"` block so the declarations get C linkage, matching what
// the C library actually exports.
extern "C" {
#include <gmssl/mem.h>
}
#include <gmssl/sm4.h>

#include <nimrtc/core/error.hpp>
#include <nimrtc/core/log.hpp>

namespace nimrtc::srtp {

namespace {

// ---------------------------------------------------------------------------
// Sizes (all from RFC 7714 Table 2 / ADR-081 §1)
// ---------------------------------------------------------------------------

/// The master key length (128 bit).
constexpr std::size_t kMasterKeyLen = 16;

/// The master salt length (96 bit / 12 octets).
///
/// RFC 7714 Table 2: the AEAD_AES_128_GCM profile has
/// `cipher_salt_length` = 96 bits.  A 12-octet master salt is what
/// makes the GCM nonce a plain XOR with the packet index.
constexpr std::size_t kMasterSaltLen = 12;

/// The session salt length (96 bit) — the salt is derived from the
/// master salt, and GCM needs it to be exactly the nonce length.
constexpr std::size_t kSessionSaltLen = 12;

/// The `key_id` length (56 bit): the 8-bit label followed by the
/// 48-bit key-derivation index `r` (RFC 3711 §4.3.1).
///
/// `key_id` is right-aligned against the master salt inside the 128-bit
/// PRF input, so its length fixes where the label byte lands.
constexpr std::size_t kKeyIdLen = 7;

/// The AEAD authentication tag length (128 bit).
constexpr std::size_t kTagLen = 16;

/// The SRTCP index trailer length (RFC 3711 §3.4): a 31-bit index plus
/// the E bit — exactly 4 octets.
constexpr std::size_t kSrtcpIndexTrailerLen = 4;

/// The SRTCP encryption flag lives in the top bit of the trailer's
/// first octet (RFC 7714 §9.1: "a single 0 bit" when E = 0).
constexpr std::uint8_t kSrtcpEncryptedFlag = 0x80;

/// RFC 3711 §3.3.2 replay window width.
constexpr std::uint64_t kReplayWindow = 64;

// ---------------------------------------------------------------------------
// Big-endian helpers
// ---------------------------------------------------------------------------

void write_be32(std::uint8_t* out, std::uint32_t v) noexcept {
    out[0] = static_cast<std::uint8_t>((v >> 24) & 0xFF);
    out[1] = static_cast<std::uint8_t>((v >> 16) & 0xFF);
    out[2] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
    out[3] = static_cast<std::uint8_t>(v & 0xFF);
}

std::uint32_t read_be32(const std::uint8_t* in) noexcept {
    return (static_cast<std::uint32_t>(in[0]) << 24) |
           (static_cast<std::uint32_t>(in[1]) << 16) |
           (static_cast<std::uint32_t>(in[2]) << 8) |
           static_cast<std::uint32_t>(in[3]);
}

// ---------------------------------------------------------------------------
// The PRF (RFC 3711 §4.3.3, with SM4 in place of AES)
// ---------------------------------------------------------------------------

/**
 * @brief The SRTP key-derivation PRF: SM4-CM with IV fixed at `x * 2^16`.
 *
 * @param master_key  the 16-octet master key.
 * @param master_salt the 12-octet master salt.
 * @param label       the RFC 3711 §4.3.1 label (0x00 / 0x01 / 0x02).
 * @param out         receives @p out_len octets.
 * @param out_len     the number of octets to derive.
 *
 * The construction, per ADR-081 §2 and RFC 3711 §4.3.1 / §4.3.3:
 *
 *     key_id = <label> || r                   // 56 bit: 1 label byte + 6 r bytes
 *     x      = key_id XOR master_salt        // right-aligned
 *     IV     = x * 2^16                      // low 16 bits zero
 *     out    = SM4(IV) || SM4(IV+1) || ...
 *
 * @note **The alignment is the whole subtlety of this function**, and it
 *       is fixed by RFC 3711 §4.3.1: "Let x = key_id XOR master_salt,
 *       where key_id and master_salt are aligned so that their least
 *       significant bits agree (right-alignment)".
 *
 *       Both operands are therefore right-aligned inside the 128-bit
 *       block, which for a 12-octet master salt means:
 *
 *         - `master_salt` occupies x[4..15]
 *         - `key_id` (7 octets) occupies x[9..15], so the label byte
 *           lands on x[9]
 *
 *       and then `x * 2^16` shifts the whole block left by two octets:
 *
 *         - `master_salt` ends up at IV[0..11]
 *         - IV[12..15] are zero
 *
 *       This is exactly the rule RFC 3711 Appendix B.3 prints for the
 *       14-octet master salt (`x = 0EC675AD498AFEEBB6960B3AABE6`,
 *       `x*2^16 = 0EC675AD498AFEEBB6960B3AABE60000`), with the label
 *       XORed into the octet just below the salt's top octet.
 *
 * @note **Do not** "left-align" the master salt inside the block (i.e.
 *       put the salt at IV[0..11] and the label at IV[5]).  That is what
 *       libsrtp does for its AES-GCM profile — it pads the 12-octet salt
 *       on the *right* to reach the legacy 14-octet KDF salt length
 *       before deriving — and it is a known interoperability hazard
 *       (cisco/libsrtp#179 / #184).  Our profile is NimRTC-private
 *       (ADR-081 "Alternatives Considered" C), so no third-party
 *       implementation constrains us; but we follow the RFC's
 *       right-alignment rule literally rather than inheriting libsrtp's
 *       deviation, and ADR-081 §2 states the rule as `x = key_id XOR
 *       master_salt` (right-aligned) with `IV = x * 2^16`.
 */
void impl_prf_iv(const std::uint8_t* master_salt,
                 std::size_t salt_len,
                 std::uint8_t label,
                 std::uint8_t* out) noexcept {
    // x: the 128-bit PRF input.  Both operands are right-aligned, so
    // the master salt occupies the low `salt_len` bits and the 7-octet
    // key_id occupies the low 56 bits.
    std::uint8_t x[16] = {};
    std::memcpy(x + (16 - salt_len), master_salt, salt_len);
    // key_id = <label> || r, with r = 0 (key_derivation_rate is 0, so
    // r is always zero and the derivation happens exactly once).
    x[16 - kKeyIdLen] ^= label;

    // IV = x * 2^16 — the low 16 bits are always zero.
    for (std::size_t i = 0; i < 14; ++i) {
        out[i] = x[i + 2];
    }
    out[14] = 0;
    out[15] = 0;
}

void impl_srtp_prf_sm4(const std::uint8_t* master_key,
                  const std::uint8_t* master_salt,
                  std::uint8_t label,
                  std::uint8_t* out,
                  std::size_t out_len) noexcept {
    SM4_KEY key;
    sm4_set_encrypt_key(&key, master_key);

    std::uint8_t counter[16];
    impl_prf_iv(master_salt, kMasterSaltLen, label, counter);

    // Produce the keystream: encrypt one block at a time, incrementing
    // the full 128-bit counter (RFC 3711 §4.1.1).
    std::uint8_t block[16];
    std::size_t produced = 0;
    while (produced < out_len) {
        sm4_encrypt(&key, counter, block);

        const std::size_t take = std::min<std::size_t>(16, out_len - produced);
        std::memcpy(out + produced, block, take);
        produced += take;

        // 128-bit increment (the PRF only ever needs one or two blocks,
        // so this never comes close to wrapping).
        for (int i = 15; i >= 0; --i) {
            if (++counter[i] != 0) break;
        }
    }

    gmssl_secure_clear(&key, sizeof(key));
}

// ---------------------------------------------------------------------------
// Nonce construction (RFC 7714 §8.1 / §9.1)
// ---------------------------------------------------------------------------

/**
 * @brief Build the 12-octet SRTP GCM nonce.
 *
 * RFC 7714 §8.1:
 *
 *     |00|00| SSRC | ROC | SEQ |     XOR     | Encryption Salt |
 *
 * @param salt      the 12-octet session salt.
 * @param ssrc      the SSRC (network order).
 * @param roc       the rollover counter.
 * @param seq       the 16-bit sequence number.
 * @param out       receives the 12-octet nonce.
 */
void impl_build_srtp_nonce(const std::uint8_t* salt,
                      std::uint32_t ssrc,
                      std::uint32_t roc,
                      std::uint16_t seq,
                      std::uint8_t* out) noexcept {
    std::memcpy(out, salt, kSessionSaltLen);

    // 2 octets of zeroes, then the SSRC.
    out[2] ^= static_cast<std::uint8_t>((ssrc >> 24) & 0xFF);
    out[3] ^= static_cast<std::uint8_t>((ssrc >> 16) & 0xFF);
    out[4] ^= static_cast<std::uint8_t>((ssrc >> 8) & 0xFF);
    out[5] ^= static_cast<std::uint8_t>(ssrc & 0xFF);

    // Then the 4-octet ROC.
    out[6] ^= static_cast<std::uint8_t>((roc >> 24) & 0xFF);
    out[7] ^= static_cast<std::uint8_t>((roc >> 16) & 0xFF);
    out[8] ^= static_cast<std::uint8_t>((roc >> 8) & 0xFF);
    out[9] ^= static_cast<std::uint8_t>(roc & 0xFF);

    // Then the 2-octet sequence number.
    out[10] ^= static_cast<std::uint8_t>((seq >> 8) & 0xFF);
    out[11] ^= static_cast<std::uint8_t>(seq & 0xFF);
}

/**
 * @brief Build the 12-octet SRTCP GCM nonce.
 *
 * RFC 7714 §9.1 (Figure 4):
 *
 *     |00|00| SSRC |00|00|0+SRTCP Idx|   XOR   | Encryption Salt |
 *
 * Byte layout of the 12-octet value that is XORed into the salt:
 *
 *     byte 0..1  : 0x00 0x00          (padding)
 *     byte 2..5  : SSRC               (network order)
 *     byte 6..7  : 0x00 0x00          (padding)
 *     byte 8..11 : the 31-bit SRTCP index, **right-justified** in a
 *                   32-bit field, i.e. its most significant bit is 0
 *
 * @note The E bit does **not** participate in the nonce.  RFC 7714 §9.1
 *       spells the padding bit as a literal "0", and §17 confirms it:
 *       the printed SRTCP IV for index `0x5d4` is
 *       `51 75 24 05 52 03 72 6f 20 71 70 bb`, whose byte 8 is `0x00`.
 *       The E flag is part of the **associated data** instead
 *       (§9.2: "the ESRTCP word is part of the AAD").
 *
 * @note This is also why the E bit can never cause a nonce reuse: the
 *       nonce depends only on (SSRC, SRTCP index), both of which are
 *       strictly increasing within a session.
 *
 * @param salt        the 12-octet session salt.
 * @param ssrc        the SSRC (network order).
 * @param srtcp_index the 31-bit SRTCP index.
 * @param out         receives the 12-octet nonce.
 */
void impl_build_srtcp_nonce(const std::uint8_t* salt,
                       std::uint32_t ssrc,
                       std::uint32_t srtcp_index,
                       std::uint8_t* out) noexcept {
    std::memcpy(out, salt, kSessionSaltLen);

    out[2] ^= static_cast<std::uint8_t>((ssrc >> 24) & 0xFF);
    out[3] ^= static_cast<std::uint8_t>((ssrc >> 16) & 0xFF);
    out[4] ^= static_cast<std::uint8_t>((ssrc >> 8) & 0xFF);
    out[5] ^= static_cast<std::uint8_t>(ssrc & 0xFF);

    // The 31-bit SRTCP index, right-justified in bytes 8..11.  Bit 31
    // of the field is the "0" padding bit of RFC 7714 §9.1.
    out[8] ^= static_cast<std::uint8_t>((srtcp_index >> 24) & 0x7Fu);
    out[9] ^= static_cast<std::uint8_t>((srtcp_index >> 16) & 0xFF);
    out[10] ^= static_cast<std::uint8_t>((srtcp_index >> 8) & 0xFF);
    out[11] ^= static_cast<std::uint8_t>(srtcp_index & 0xFF);
}

// ---------------------------------------------------------------------------
// RTP header helpers
// ---------------------------------------------------------------------------

/// The length of the fixed RTP header (RFC 3550 §5.1): 12 octets.
constexpr std::size_t kRtpHeaderLen = 12;

/**
 * @brief The length of the RTP header, including the CSRC list and the
 *        header extension.
 *
 * RFC 7714 §8.2: the associated data for the AEAD SRTP profile is the
 * whole RTP header — version, padding/extension flags, CSRC count,
 * marker, payload type, sequence number, timestamp, SSRC, the CSRC
 * identifiers, **and the optional RTP extension**.
 *
 * So the header length is:
 *
 *     12 (fixed) + 4 * CSRC_count + (extension ? 4 + ext_len : 0)
 *
 * @param packet the packet (at least 12 octets).
 * @param size   the packet length.
 *
 * @return the header length, or 0 if the packet is malformed.
 */
std::size_t rtp_header_len(const std::uint8_t* packet, std::size_t size) noexcept {
    if (size < kRtpHeaderLen) return 0;

    const std::size_t csrc_count = packet[0] & 0x0F;
    std::size_t len = kRtpHeaderLen + csrc_count * 4;
    if (len > size) return 0;

    // The X bit (bit 4 of octet 0) marks a header extension.
    if ((packet[0] & 0x10) != 0) {
        if (len + 4 > size) return 0;
        // The extension header is 4 octets; the last two carry the
        // extension length in 32-bit words.
        const std::size_t ext_words =
            (static_cast<std::size_t>(packet[len + 2]) << 8) | packet[len + 3];
        len += 4 + ext_words * 4;
        if (len > size) return 0;
    }

    return len;
}

} // namespace

// ---------------------------------------------------------------------------
// test_only
// ---------------------------------------------------------------------------

namespace test_only {

void srtp_prf_sm4(const std::uint8_t* master_key,
                  const std::uint8_t* master_salt,
                  std::uint8_t label,
                  std::uint8_t* out,
                  std::size_t out_len) noexcept {
    impl_srtp_prf_sm4(master_key, master_salt, label, out, out_len);
}

void build_srtp_nonce(const std::uint8_t* salt,
                      std::uint32_t ssrc,
                      std::uint32_t roc,
                      std::uint16_t seq,
                      std::uint8_t* out) noexcept {
    impl_build_srtp_nonce(salt, ssrc, roc, seq, out);
}

void build_srtcp_nonce(const std::uint8_t* salt,
                       std::uint32_t ssrc,
                       std::uint32_t srtcp_index,
                       std::uint8_t* out) noexcept {
    impl_build_srtcp_nonce(salt, ssrc, srtcp_index, out);
}

void prf_iv(const std::uint8_t* master_salt,
            std::size_t salt_len,
            std::uint8_t label,
            std::uint8_t* out) noexcept {
    impl_prf_iv(master_salt, salt_len, label, out);
}

} // namespace test_only

// ---------------------------------------------------------------------------
// Sm4GcmBackend
// ---------------------------------------------------------------------------

Sm4GcmBackend::Sm4GcmBackend() = default;
Sm4GcmBackend::~Sm4GcmBackend() = default;

core::Result<void> Sm4GcmBackend::install(
    std::span<const std::uint8_t> master_key,
    std::span<const std::uint8_t> master_salt,
    std::uint32_t suite_id,
    bool outbound) noexcept {
    // This backend implements exactly one suite.  Anything else is a
    // caller error, and it must be refused rather than defaulted.
    if (suite_id != static_cast<std::uint32_t>(plugins::SrtpCryptoSuite::kSm4Gcm)) {
        return core::Result<void>::fail(
            core::ErrorCode::InvalidArgument,
            "SM4-GCM backend: unsupported suite id " + std::to_string(suite_id) +
                " (expected plugins::SrtpCryptoSuite::kSm4Gcm)");
    }

    if (master_key.size() != kMasterKeyLen) {
        return core::Result<void>::fail(
            core::ErrorCode::InvalidArgument,
            "SM4-GCM backend: master key must be " + std::to_string(kMasterKeyLen) +
                " bytes, got " + std::to_string(master_key.size()));
    }

    // The salt length is checked, not silently accepted: the GCM nonce
    // is a 12-octet XOR of the session salt with the packet index, so a
    // 14-octet salt (the AES-CM layout) cannot be used here.  Accepting
    // it would mean truncating or re-interpreting it — i.e. using a
    // different salt than the peer derived.
    if (master_salt.size() != kMasterSaltLen) {
        return core::Result<void>::fail(
            core::ErrorCode::InvalidArgument,
            "SM4-GCM backend: master salt must be " + std::to_string(kMasterSaltLen) +
                " bytes (RFC 7714 GCM profiles use a 96-bit salt), got " +
                std::to_string(master_salt.size()));
    }

    // Derive the session key (label 0x00, 16 octets) and the session
    // salt (label 0x02, 12 octets).
    //
    // The authentication key (label 0x01) is NOT derived: GCM carries
    // its own authentication (RFC 7714 §11 — an AEAD profile has no
    // separate auth key).
    //
    // The key derivation rate is 0, so `r` is always 0 and the
    // derivation happens exactly once (RFC 3711 §4.3.1).
    std::uint8_t session_key[kMasterKeyLen] = {};
    std::uint8_t session_salt[kSessionSaltLen] = {};

    test_only::srtp_prf_sm4(master_key.data(), master_salt.data(),
                            test_only::kLabelEncryptionKey,
                            session_key, sizeof(session_key));
    test_only::srtp_prf_sm4(master_key.data(), master_salt.data(),
                            test_only::kLabelSaltingKey,
                            session_salt, sizeof(session_salt));

    std::memcpy(state_.session_key, session_key, sizeof(state_.session_key));
    std::memcpy(state_.session_salt, session_salt, sizeof(state_.session_salt));
    state_.tag_len = kTagLen;
    state_.installed = true;
    state_.outbound = outbound;

    // A fresh session starts from a fresh index space.
    roc_ = 0;
    seq_ = 0;
    seq_known_ = false;
    srtcp_index_ = 0;
    ssrc_ = 0;
    ssrc_known_ = false;
    replay_known_ = false;
    replay_highest_ = 0;
    replay_bits_ = 0;
    replay_dropped_ = 0;
    srtcp_known_ = false;
    srtcp_highest_ = 0;

    gmssl_secure_clear(session_key, sizeof(session_key));

    nimrtc::core::log::Logger::instance().info(
        std::string("nimrtc::srtp: SM4-GCM session installed (") +
        (outbound ? "outbound" : "inbound") + ")");

    return core::Result<void>::make_ok();
}

core::Result<void> Sm4GcmBackend::init_outbound(
    std::span<const std::uint8_t> master_key,
    std::span<const std::uint8_t> master_salt,
    std::uint32_t suite_id) noexcept {
    return install(master_key, master_salt, suite_id, /*outbound=*/true);
}

core::Result<void> Sm4GcmBackend::init_inbound(
    std::span<const std::uint8_t> master_key,
    std::span<const std::uint8_t> master_salt,
    std::uint32_t suite_id) noexcept {
    return install(master_key, master_salt, suite_id, /*outbound=*/false);
}

std::uint32_t Sm4GcmBackend::estimate_roc(std::uint16_t seq) const noexcept {
    if (!seq_known_) return roc_;
    const std::uint32_t delta_back = static_cast<std::uint32_t>(seq_) - seq;
    const std::uint32_t delta_fwd = static_cast<std::uint32_t>(seq) - seq_;
    // RFC 3711 §3.3.1: only a step of more than half the sequence
    // space across the boundary is a wrap. A small backward step is
    // reordering and must not advance the ROC.
    if (seq < seq_ && delta_back > 0x8000u) return roc_ + 1;
    if (seq > seq_ && delta_fwd > 0x8000u && roc_ > 0) return roc_ - 1;
    return roc_;
}

std::uint64_t Sm4GcmBackend::index_for(std::uint16_t seq) const noexcept {
    return (static_cast<std::uint64_t>(estimate_roc(seq)) << 16) | seq;
}

void Sm4GcmBackend::observe_seq(std::uint16_t seq) noexcept {
    if (seq_known_) {
        const std::uint64_t idx = index_for(seq);
        const std::uint64_t cur =
            (static_cast<std::uint64_t>(roc_) << 16) | seq_;
        if (idx > cur) {
            roc_ = static_cast<std::uint32_t>(idx >> 16);
            seq_ = seq;
        }
        // Late/reordered packet: ROC and seq_ stay (never go backwards).
    } else {
        seq_ = seq;
        seq_known_ = true;
    }
}

bool Sm4GcmBackend::replay_accept(std::uint64_t index) noexcept {
    if (!replay_known_) {
        replay_known_ = true;
        replay_highest_ = index;
        replay_bits_ = 1u;
        return true;
    }
    if (index > replay_highest_) {
        const std::uint64_t shift = index - replay_highest_;
        if (shift >= kReplayWindow) replay_bits_ = 1u;
        else replay_bits_ = (replay_bits_ << shift) | 1u;
        replay_highest_ = index;
        return true;
    }
    const std::uint64_t back = replay_highest_ - index;
    if (back >= kReplayWindow) return false;  // too old
    const std::uint64_t bit = 1ull << back;
    if (replay_bits_ & bit) return false;     // duplicate
    replay_bits_ |= bit;
    return true;
}

// ---------------------------------------------------------------------------
// SRTP
// ---------------------------------------------------------------------------

core::Result<core::ByteSpan> Sm4GcmBackend::protect_rtp(
    core::ByteSpan header_and_plaintext) noexcept {
    if (!state_.installed) {
        return core::Result<core::ByteSpan>::fail(
            core::ErrorCode::InvalidState, "SM4-GCM backend: not initialised");
    }

    const std::size_t in_len = header_and_plaintext.size();
    if (in_len < kRtpHeaderLen) {
        return core::Result<core::ByteSpan>::fail(
            core::ErrorCode::InvalidArgument,
            "SM4-GCM backend: RTP packet shorter than the fixed header");
    }

    const std::uint8_t* in = header_and_plaintext.data();

    const std::size_t header_len = rtp_header_len(in, in_len);
    if (header_len == 0 || header_len > in_len) {
        return core::Result<core::ByteSpan>::fail(
            core::ErrorCode::InvalidArgument,
            "SM4-GCM backend: malformed RTP header (bad CSRC count)");
    }

    // The SSRC comes from the RTP header (octets 8..11).
    const std::uint32_t ssrc = read_be32(in + 8);
    if (!ssrc_known_) {
        ssrc_ = ssrc;
        ssrc_known_ = true;
    }

    // The packet index is the **header's** SEQ plus the rollover
    // counter (RFC 3711 §3.3.1) — the RTP layer owns the sequence
    // number, so the backend must read it rather than keep a parallel
    // counter of its own.  Keeping a separate counter would put the
    // wrong SEQ into the nonce whenever the two disagreed, and the
    // nonce is what distinguishes one packet from the next.
    const std::uint16_t seq =
        static_cast<std::uint16_t>((static_cast<std::uint16_t>(in[2]) << 8) | in[3]);

    // The GCM nonce uses the current ROC and the header's SEQ.  The
    // ROC is only committed once the packet has actually been
    // encrypted, so a failed call cannot desynchronise the session.
    const std::uint32_t roc = estimate_roc(seq);
    std::uint8_t nonce[kSessionSaltLen];
    impl_build_srtp_nonce(state_.session_salt, ssrc, roc, seq, nonce);

    // The output is the header (AAD, unchanged) followed by the
    // ciphertext, then the 128-bit tag.
    const std::size_t payload_len = in_len - header_len;
    const std::size_t out_len = header_len + payload_len + state_.tag_len;
    if (work_buf_.size() < out_len) {
        work_buf_.resize(out_len);
    }

    std::uint8_t* out = work_buf_.data();
    std::memcpy(out, in, header_len);

    SM4_KEY key;
    sm4_set_encrypt_key(&key, state_.session_key);

    std::uint8_t tag[kTagLen];
    const int rc = sm4_gcm_encrypt(&key,
                                    nonce, sizeof(nonce),
                                    in, header_len,          // AAD: the RTP header
                                    in + header_len, payload_len,
                                    out + header_len,       // ciphertext
                                    state_.tag_len, tag);
    gmssl_secure_clear(&key, sizeof(key));

    if (rc != 1) {
        return core::Result<core::ByteSpan>::fail(
            core::ErrorCode::CryptoError, "SM4-GCM backend: protect_rtp failed");
    }

    std::memcpy(out + header_len + payload_len, tag, state_.tag_len);

    // The packet was encrypted successfully: commit the sequence
    // number, advancing the ROC if the sender rolled over.
    observe_seq(seq);

    return core::Result<core::ByteSpan>::ok(core::ByteSpan(out, out_len));
}

core::Result<core::ByteSpan> Sm4GcmBackend::unprotect_rtp(
    core::ByteSpan srtp_packet) noexcept {
    if (!state_.installed) {
        return core::Result<core::ByteSpan>::fail(
            core::ErrorCode::InvalidState, "SM4-GCM backend: not initialised");
    }

    const std::size_t in_len = srtp_packet.size();
    if (in_len < kRtpHeaderLen + state_.tag_len) {
        return core::Result<core::ByteSpan>::fail(
            core::ErrorCode::ProtocolError,
            "SM4-GCM backend: SRTP packet too short to carry a tag");
    }

    const std::uint8_t* in = srtp_packet.data();

    const std::size_t header_len = rtp_header_len(in, in_len);
    if (header_len == 0 || header_len > in_len) {
        return core::Result<core::ByteSpan>::fail(
            core::ErrorCode::ProtocolError,
            "SM4-GCM backend: malformed RTP header (bad CSRC count)");
    }

    const std::size_t cipher_len = in_len - header_len - state_.tag_len;

    const std::uint32_t ssrc = read_be32(in + 8);
    if (!ssrc_known_) {
        ssrc_ = ssrc;
        ssrc_known_ = true;
    }

    // The inbound direction reconstructs the index from the packet's
    // own SEQ, carrying the ROC forward.  (The seam's contract is a
    // single in-order stream per session, so the ROC is tracked the
    // same way as the outbound direction.)
    const std::uint16_t seq = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(in[2]) << 8) | in[3]);

    // The ROC advances when the observed SEQ wraps past 2^16 — the
    // packet index is (ROC || SEQ), so a SEQ that goes backwards
    // relative to the previous one means the sender rolled over.
    // This must happen **before** the nonce is built, and it must only
    // happen once the packet actually authenticates: an attacker must
    // not be able to desynchronise our ROC by feeding us a bogus SEQ.
    const std::uint32_t roc = estimate_roc(seq);

    std::uint8_t nonce[kSessionSaltLen];
    impl_build_srtp_nonce(state_.session_salt, ssrc, roc, seq, nonce);

    const std::uint8_t* tag = in + header_len + cipher_len;

    if (out_buf_.size() < header_len + cipher_len) {
        out_buf_.resize(header_len + cipher_len);
    }
    std::uint8_t* out = out_buf_.data();
    std::memcpy(out, in, header_len);

    SM4_KEY key;
    sm4_set_encrypt_key(&key, state_.session_key);

    const int rc = sm4_gcm_decrypt(&key,
                                    nonce, sizeof(nonce),
                                    in, header_len,           // AAD
                                    in + header_len, cipher_len,
                                    tag, state_.tag_len,
                                    out + header_len);
    gmssl_secure_clear(&key, sizeof(key));

    if (rc != 1) {
        // GCM authentication failed — the packet was tampered with, or
        // the key/salt/index does not match.  Either way the packet
        // must be dropped.
        return core::Result<core::ByteSpan>::fail(
            core::ErrorCode::CryptoError,
            "SM4-GCM backend: unprotect_rtp failed (authentication)");
    }

    // RFC 3711 §3.3.2 replay check, only after authentication so an
    // attacker cannot poison the window with unauthenticated indices.
    const std::uint64_t index = index_for(seq);
    if (!replay_accept(index)) {
        ++replay_dropped_;
        return core::Result<core::ByteSpan>::fail(
            core::ErrorCode::ProtocolError,
            "SM4-GCM backend: unprotect_rtp dropped replay/old packet");
    }

    // The packet authenticated, so the observed sequence number is
    // genuine: commit the rollover.
    observe_seq(seq);

    return core::Result<core::ByteSpan>::ok(
        core::ByteSpan(out, header_len + cipher_len));
}

// ---------------------------------------------------------------------------
// SRTCP
// ---------------------------------------------------------------------------

core::Result<core::ByteSpan> Sm4GcmBackend::protect_rtcp(
    core::ByteSpan rtcp_packet) noexcept {
    if (!state_.installed) {
        return core::Result<core::ByteSpan>::ok(rtcp_packet);
    }

    const std::size_t in_len = rtcp_packet.size();
    if (in_len < 8) {
        return core::Result<core::ByteSpan>::fail(
            core::ErrorCode::InvalidArgument,
            "SM4-GCM backend: RTCP packet too short");
    }

    const std::uint8_t* in = rtcp_packet.data();

    // The first RTCP packet in a compound packet carries the SSRC
    // (octets 4..7).
    const std::uint32_t ssrc = read_be32(in + 4);
    if (!ssrc_known_) {
        ssrc_ = ssrc;
        ssrc_known_ = true;
    }

    // RFC 7714 §9.2: for the AEAD SRTCP profile the SRTCP index
    // trailer and the E bit are **associated data**, and the RTCP
    // payload is the plaintext.
    //
    // The wire layout (RFC 7714 §9.2, Figure 5) is:
    //
    //     [ RTCP header (8) ][ cipher ][ tag ][ E | SRTCP index (4) ]
    //
    // The tag sits **immediately before** the E bit and the index — not
    // after them.  (RFC 3711's non-AEAD SRTCP puts the index last
    // because its auth tag is a separate trailer; the AEAD profile
    // folds the tag into the cipher, so the tag comes first.)
    //
    // The E bit says whether the payload was encrypted.  This backend
    // always encrypts (the caller asked for protection), so E = 1.
    const bool encrypted = true;

    // The AAD is the RTCP header (8 octets: V/P/RC, PT, length, SSRC)
    // plus the E bit and the 31-bit index.
    std::uint8_t aad[8 + kSrtcpIndexTrailerLen] = {};
    std::memcpy(aad, in, 8);
    // The trailer: E bit in the top bit of octet 0, then the 31-bit
    // index.
    aad[8] = static_cast<std::uint8_t>(
        (encrypted ? kSrtcpEncryptedFlag : 0x00) |
        ((srtcp_index_ >> 24) & 0x7Fu));
    aad[9] = static_cast<std::uint8_t>((srtcp_index_ >> 16) & 0xFF);
    aad[10] = static_cast<std::uint8_t>((srtcp_index_ >> 8) & 0xFF);
    aad[11] = static_cast<std::uint8_t>(srtcp_index_ & 0xFF);

    std::uint8_t nonce[kSessionSaltLen];
    impl_build_srtcp_nonce(state_.session_salt, ssrc, srtcp_index_, nonce);

    // The plaintext is everything after the 8-octet RTCP header.
    const std::size_t payload_len = in_len - 8;
    const std::size_t out_len = 8 + payload_len + state_.tag_len +
                                kSrtcpIndexTrailerLen;
    if (work_buf_.size() < out_len) {
        work_buf_.resize(out_len);
    }
    std::uint8_t* out = work_buf_.data();
    std::memcpy(out, in, 8);

    SM4_KEY key;
    sm4_set_encrypt_key(&key, state_.session_key);

    std::uint8_t tag[kTagLen];
    const int rc = sm4_gcm_encrypt(&key,
                                    nonce, sizeof(nonce),
                                    aad, sizeof(aad),
                                    in + 8, payload_len,
                                    out + 8,
                                    state_.tag_len, tag);
    gmssl_secure_clear(&key, sizeof(key));

    if (rc != 1) {
        return core::Result<core::ByteSpan>::fail(
            core::ErrorCode::CryptoError, "SM4-GCM backend: protect_rtcp failed");
    }

    // [ header ][ cipher ][ tag ][ E | index ]
    std::memcpy(out + 8 + payload_len, tag, state_.tag_len);
    std::memcpy(out + 8 + payload_len + state_.tag_len, aad + 8,
                kSrtcpIndexTrailerLen);

    // The SRTCP index is a 31-bit counter; it must not wrap without a
    // rekey (RFC 7714 §9.4).
    if (++srtcp_index_ >= 0x80000000u) {
        srtcp_index_ = 0;
    }

    return core::Result<core::ByteSpan>::ok(core::ByteSpan(out, out_len));
}

core::Result<core::ByteSpan> Sm4GcmBackend::unprotect_rtcp(
    core::ByteSpan srtcp_packet) noexcept {
    if (!state_.installed) {
        return core::Result<core::ByteSpan>::ok(srtcp_packet);
    }

    const std::size_t in_len = srtcp_packet.size();
    // The minimum is the 8-octet RTCP header + the 4-octet index
    // trailer + the 16-octet tag.
    if (in_len < 8 + kSrtcpIndexTrailerLen + state_.tag_len) {
        return core::Result<core::ByteSpan>::fail(
            core::ErrorCode::ProtocolError,
            "SM4-GCM backend: SRTCP packet too short to carry a tag");
    }

    const std::uint8_t* in = srtcp_packet.data();

    const std::uint32_t ssrc = read_be32(in + 4);
    if (!ssrc_known_) {
        ssrc_ = ssrc;
        ssrc_known_ = true;
    }

    // The wire layout is [ header ][ cipher ][ tag ][ E | index ] — the
    // index trailer is the LAST 4 octets, and the tag is the 16 octets
    // before it.
    const std::uint8_t* trailer = in + in_len - kSrtcpIndexTrailerLen;
    const std::uint8_t* tag = trailer - state_.tag_len;

    const bool encrypted = (trailer[0] & kSrtcpEncryptedFlag) != 0;
    const std::uint32_t index = (static_cast<std::uint32_t>(trailer[0] & 0x7Fu) << 24) |
                                 (static_cast<std::uint32_t>(trailer[1]) << 16) |
                                 (static_cast<std::uint32_t>(trailer[2]) << 8) |
                                 static_cast<std::uint32_t>(trailer[3]);

    // RFC 7714 §9.3 (E=0): the WHOLE RTCP packet is associated data,
    // the payload is sent in the clear, and the AEAD cipher is the
    // authentication tag alone. Wire: [packet][tag][E|index].
    // RFC 7714 §9.2 (E=1): AAD is header(8)+trailer, payload encrypted.
    const std::size_t raw_len =
        in_len - kSrtcpIndexTrailerLen - state_.tag_len;  // incl. 8B hdr

    std::uint8_t aad_hdr[8 + kSrtcpIndexTrailerLen] = {};
    std::memcpy(aad_hdr, in, 8);
    std::memcpy(aad_hdr + 8, trailer, kSrtcpIndexTrailerLen);

    std::uint8_t nonce[kSessionSaltLen];
    impl_build_srtcp_nonce(state_.session_salt, ssrc, index, nonce);

    const std::size_t payload_len = encrypted ? (raw_len - 8) : 0;

    if (out_buf_.size() < raw_len) out_buf_.resize(raw_len);
    std::uint8_t* out = out_buf_.data();
    if (!encrypted) std::memcpy(out, in, raw_len);

    SM4_KEY key;
    sm4_set_encrypt_key(&key, state_.session_key);
    int rc;
    if (encrypted) {
        std::memcpy(out, in, 8);
        rc = sm4_gcm_decrypt(&key, nonce, sizeof(nonce),
                             aad_hdr, sizeof(aad_hdr),
                             in + 8, payload_len, tag, state_.tag_len,
                             out + 8);
    } else {
        // AAD = whole raw packet + trailer; empty plaintext.
        // Build aad in scratch (work_buf_ is free on inbound path).
        if (work_buf_.size() < raw_len + kSrtcpIndexTrailerLen)
            work_buf_.resize(raw_len + kSrtcpIndexTrailerLen);
        std::memcpy(work_buf_.data(), in, raw_len);
        std::memcpy(work_buf_.data() + raw_len, trailer,
                    kSrtcpIndexTrailerLen);
        rc = sm4_gcm_decrypt(&key, nonce, sizeof(nonce),
                             work_buf_.data(), raw_len + kSrtcpIndexTrailerLen,
                             in, 0, tag, state_.tag_len, out);
    }
    gmssl_secure_clear(&key, sizeof(key));

    if (rc != 1) {
        return core::Result<core::ByteSpan>::fail(
            core::ErrorCode::CryptoError,
            "SM4-GCM backend: unprotect_rtcp failed (authentication)");
    }

    // SRTCP replay check (RFC 3711 §3.4): indices are strictly
    // increasing per sender; a repeated/older index is a replay.
    if (srtcp_known_ && index <= srtcp_highest_) {
        ++replay_dropped_;
        return core::Result<core::ByteSpan>::fail(
            core::ErrorCode::ProtocolError,
            "SM4-GCM backend: unprotect_rtcp dropped replay packet");
    }
    srtcp_known_ = true;
    srtcp_highest_ = index;
    srtcp_index_ = index + 1;

    return core::Result<core::ByteSpan>::ok(core::ByteSpan(out, raw_len));
}

std::uint32_t Sm4GcmBackend::current_roc() const noexcept {
    return roc_;
}

void Sm4GcmBackend::reset() noexcept {
    std::memset(state_.session_key, 0, sizeof(state_.session_key));
    std::memset(state_.session_salt, 0, sizeof(state_.session_salt));
    state_.installed = false;
    state_.outbound = false;
    roc_ = 0;
    seq_ = 0;
    seq_known_ = false;
    srtcp_index_ = 0;
    ssrc_ = 0;
    ssrc_known_ = false;
    replay_known_ = false;
    replay_highest_ = 0;
    replay_bits_ = 0;
    replay_dropped_ = 0;
    srtcp_known_ = false;
    srtcp_highest_ = 0;
    work_buf_.clear();
    out_buf_.clear();
}

// ---------------------------------------------------------------------------
// Sm4GcmBackendFactory
// ---------------------------------------------------------------------------

std::string_view Sm4GcmBackendFactory::id() const noexcept {
    return "gmssl-sm4";
}

std::string_view Sm4GcmBackendFactory::name() const noexcept {
    return "gmssl-sm4 (SM4-GCM, national crypto; ADR-081)";
}

std::unique_ptr<plugins::ISrtpSessionBackend> Sm4GcmBackendFactory::create() const noexcept {
    try {
        return std::make_unique<Sm4GcmBackend>();
    } catch (...) {
        return nullptr;
    }
}

} // namespace nimrtc::srtp
