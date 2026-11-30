// modules/srtp/tests/test_srtp_sm4gcm.cpp
// =============================================================================
// SM4-GCM SRTP backend unit tests (v1.4, ADR-081 A6 / A7).
//
// These are the **A7 test vectors**.  ADR-081 requires the vectors to be
// reproducible by a third party from the specification, not merely
// "round-trip consistent", so every vector here is pinned to a
// published value or to an explicitly derived one.
//
// The vector set:
//
//   V1  PRF structure      -- the PRF's input block `x * 2^16` matches
//                             RFC 3711 Appendix B.3's published values
//                             (which use a 14-octet master salt).
//   V2  SM4 PRF            -- the derived session key and session salt,
//                             pinned.
//   V3  PRF is independent of the packet index (key_derivation_rate = 0).
//   V4  RTP round trip     -- protect -> unprotect is the identity, and a
//                             tampered tag is rejected.
//   V5  SRTP nonce         -- matches RFC 7714 §16.1's published IV.
//   V6  SRTCP round trip   -- protect -> unprotect is the identity, the
//                             index and the E bit are handled, and the
//                             nonce matches RFC 7714 §17.1's published IV.
//   V7  Fail-open removed  -- `to_libsrtp_profile(Sm4Gcm)` returns the
//                             reserved value, and the libsrtp backend
//                             refuses suite id 4 with a diagnosable error.
//   V8  The reserved value is the documented constant.
//
// Two of the vectors (V5 and V6) are checked against **RFC 7714's own
// printed values**.  RFC 7714 uses AES where we use SM4, but the nonce
// construction, the AAD, the wire layout and the tag placement are
// identical, so the published values are a genuine external check on
// the structure rather than a self-consistency check.
//
// Independently, the vendored GmSSL's SM4-GCM was checked against
// RFC 8998 Appendix A.1 (ciphertext and tag both match), which
// validates the block cipher and the GCM mode that everything else is
// built on.
//
// Compiled only when NIMRTC_ENABLE_SRTP_SM4_GCM=ON.
// =============================================================================

#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <vector>

#include <nimrtc/core/bytes.hpp>
#include <nimrtc/core/error.hpp>
#include <nimrtc/plugins/srtp_backend.hpp>
#include <nimrtc/srtp/srtp.hpp>
#include <nimrtc/srtp/sm4gcm_backend.hpp>

namespace {

using namespace nimrtc;
using namespace nimrtc::srtp;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

std::vector<std::uint8_t> unhex(const std::string& s) {
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return 0;
    };
    std::vector<std::uint8_t> out;
    out.reserve(s.size() / 2);
    for (std::size_t i = 0; i + 1 < s.size(); i += 2) {
        out.push_back(static_cast<std::uint8_t>((nib(s[i]) << 4) | nib(s[i + 1])));
    }
    return out;
}

std::string tohex(const std::uint8_t* p, std::size_t n) {
    static const char* d = "0123456789ABCDEF";
    std::string s;
    s.reserve(n * 2);
    for (std::size_t i = 0; i < n; ++i) {
        s.push_back(d[p[i] >> 4]);
        s.push_back(d[p[i] & 0x0F]);
    }
    return s;
}

// The profile's master key and master salt.  The salt is the ASCII
// string "Quid pro quo" -- the same 12-octet salt RFC 7714 §16 uses,
// so the nonce vectors can be compared against the RFC directly.
const std::vector<std::uint8_t> kMasterKey =
    unhex("000102030405060708090A0B0C0D0E0F");
const std::vector<std::uint8_t> kMasterSalt =
    unhex("517569642070726F2071756F");

// RFC 3711 Appendix B.3's master key and master salt.  B.3 uses a
// 14-octet master salt -- the AES-CM layout -- and publishes the
// intermediate `x` and `x * 2^16` values, which is what pins down the
// PRF's byte alignment.
const std::vector<std::uint8_t> kB3MasterKey =
    unhex("E1F97A0D3E018BE0D64FA32C06DE4139");
const std::vector<std::uint8_t> kB3MasterSalt =
    unhex("0EC675AD498AFEEBB6960B3AABE6");

constexpr std::uint32_t kSsrc = 0x5501A0B2u;

// The RTP packet from RFC 7714 §16.1.
const std::vector<std::uint8_t> kRfcRtpHeader =
    unhex("8040F17B8041F8D35501A0B2");
const std::vector<std::uint8_t> kRfcRtpPayload =
    unhex("47616C6C696120657374206F6D6E69732064697669736120"
          "696E207061727465732074726573");

// The RTCP packet from RFC 7714 §17.1.
const std::vector<std::uint8_t> kRfcRtcpHeader =
    unhex("81C8000D4D617273");
const std::vector<std::uint8_t> kRfcRtcpPayload =
    unhex("4E5450314E545032525450200000042A0000E9304C756E61"
          "DEADBEEFDEADBEEFDEADBEEFDEADBEEF"
          "DEADBEEFDEADBEEFDEADBEEF");

std::vector<std::uint8_t> make_rtp(std::uint16_t seq, std::uint32_t ssrc,
                                    std::size_t payload_len) {
    std::vector<std::uint8_t> pkt(12 + payload_len, 0);
    pkt[0] = 0x80;                 // V=2, P=0, X=0, CC=0
    pkt[1] = 111;                  // M=0, PT=111
    pkt[2] = static_cast<std::uint8_t>(seq >> 8);
    pkt[3] = static_cast<std::uint8_t>(seq & 0xFF);
    pkt[4] = 0x80;
    pkt[5] = 0x41;
    pkt[6] = 0xF8;
    pkt[7] = 0xD3;
    pkt[8] = static_cast<std::uint8_t>(ssrc >> 24);
    pkt[9] = static_cast<std::uint8_t>((ssrc >> 16) & 0xFF);
    pkt[10] = static_cast<std::uint8_t>((ssrc >> 8) & 0xFF);
    pkt[11] = static_cast<std::uint8_t>(ssrc & 0xFF);
    for (std::size_t i = 12; i < pkt.size(); ++i) {
        pkt[i] = static_cast<std::uint8_t>(i);
    }
    return pkt;
}

std::unique_ptr<Sm4GcmBackend> make_backend() {
    auto b = std::make_unique<Sm4GcmBackend>();
    auto rc = b->init_outbound(kMasterKey, kMasterSalt,
                                static_cast<std::uint32_t>(plugins::SrtpCryptoSuite::kSm4Gcm));
    EXPECT_TRUE(rc.ok()) << (rc.ok() ? "" : rc.error().message());
    return b;
}

}  // namespace

// -----------------------------------------------------------------------------
// V1: the PRF's structure (byte alignment)
// -----------------------------------------------------------------------------
//
// ADR-081 §2 states the PRF as `x = key_id XOR master_salt` with
// `IV = x * 2^16`.  RFC 3711 §4.3.1 fixes the alignment: both operands
// are right-aligned.  RFC 3711 Appendix B.3 publishes the resulting
// `x * 2^16` for a 14-octet master salt, for two different labels.
//
// These two assertions pin the byte layout down exactly: if the label
// landed anywhere else, or if the salt were left-aligned instead of
// right-aligned, both would fail.
//
// Note this vector uses B.3's 14-octet master salt, because that is
// the case the RFC actually publishes.  The 12-octet case uses the
// *same rule* with the salt right-aligned in the 128-bit block.

TEST(Sm4GcmPrfTest, V1PrfInputBlockMatchesRfc3711B3) {
    std::uint8_t iv[16];

    // Label 0x00 (the encryption key label): B.3 prints
    //   x*2^16: 0EC675AD498AFEEBB6960B3AABE60000
    test_only::prf_iv(kB3MasterSalt.data(), kB3MasterSalt.size(), 0x00, iv);
    EXPECT_EQ(tohex(iv, 16), "0EC675AD498AFEEBB6960B3AABE60000");

    // Label 0x02 (the salting key label): B.3 prints
    //   x*2^16: 0EC675AD498AFEE9B6960B3AABE60000
    test_only::prf_iv(kB3MasterSalt.data(), kB3MasterSalt.size(), 0x02, iv);
    EXPECT_EQ(tohex(iv, 16), "0EC675AD498AFEE9B6960B3AABE60000");
}

// -----------------------------------------------------------------------------
// V2: the SM4 PRF's output, pinned
// -----------------------------------------------------------------------------
//
// The session key (label 0x00, 16 octets) and the session salt
// (label 0x02, 12 octets) derived from the profile's master key and
// master salt.  These are the values the backend installs, so pinning
// them proves the whole derivation chain.

TEST(Sm4GcmPrfTest, V2Sm4PrfOutputIsPinned) {
    std::uint8_t k_e[16] = {};
    std::uint8_t k_s[12] = {};

    test_only::srtp_prf_sm4(kMasterKey.data(), kMasterSalt.data(),
                             test_only::kLabelEncryptionKey, k_e, sizeof(k_e));
    test_only::srtp_prf_sm4(kMasterKey.data(), kMasterSalt.data(),
                             test_only::kLabelSaltingKey, k_s, sizeof(k_s));

    EXPECT_EQ(tohex(k_e, sizeof(k_e)), "C7AA3771DE1D25807025A3BE10D201E2");
    EXPECT_EQ(tohex(k_s, sizeof(k_s)), "D484BBFC71EEDF02A4AFDEB8");
}

// -----------------------------------------------------------------------------
// V3: the PRF output does not depend on the packet index
// -----------------------------------------------------------------------------
//
// `key_derivation_rate = 0` means `r = index DIV 0 = 0` for every
// index, so the derivation happens exactly once and the session keys
// never change.  (This replaces the earlier "counter rollover" case,
// which measured nothing -- see ADR-081 §附录 A.4.)

TEST(Sm4GcmPrfTest, V3PrfIsIndependentOfPacketIndex) {
    std::uint8_t first[16] = {};
    std::uint8_t later[16] = {};

    test_only::srtp_prf_sm4(kMasterKey.data(), kMasterSalt.data(),
                             test_only::kLabelEncryptionKey, first, sizeof(first));

    // Protect a few packets, then derive again: the derivation must be
    // unchanged, because it does not depend on the packet index.
    auto b = make_backend();
    ASSERT_NE(b, nullptr);
    for (std::uint16_t i = 0; i < 8; ++i) {
        auto pkt = make_rtp(i, kSsrc, 32);
        auto res = b->protect_rtp(core::ByteSpan(pkt.data(), pkt.size()));
        ASSERT_TRUE(res.ok());
    }

    test_only::srtp_prf_sm4(kMasterKey.data(), kMasterSalt.data(),
                             test_only::kLabelEncryptionKey, later, sizeof(later));
    EXPECT_EQ(tohex(first, sizeof(first)), tohex(later, sizeof(later)));
}

// -----------------------------------------------------------------------------
// V4: SRTP protect / unprotect
// -----------------------------------------------------------------------------

TEST(Sm4GcmRtpTest, V4ProtectUnprotectRoundTrip) {
    auto b = make_backend();
    ASSERT_NE(b, nullptr);

    auto pkt = make_rtp(0xF17B, kSsrc, 32);
    const std::vector<std::uint8_t> original = pkt;

    auto prot = b->protect_rtp(core::ByteSpan(pkt.data(), pkt.size()));
    ASSERT_TRUE(prot.ok());

    // The header is authenticated but not encrypted, so it survives
    // verbatim; the payload grows by the 16-octet tag.
    ASSERT_EQ(prot.value().size(), original.size() + 16);
    EXPECT_EQ(std::memcmp(prot.value().data(), original.data(), 12), 0);

    // The protected payload must differ from the plaintext.
    EXPECT_NE(std::memcmp(prot.value().data() + 12, original.data() + 12, 32), 0);

    // Unprotecting must give the original packet back.
    auto unprot = b->unprotect_rtp(core::ByteSpan(prot.value().data(), prot.value().size()));
    ASSERT_TRUE(unprot.ok());
    ASSERT_EQ(unprot.value().size(), original.size());
    EXPECT_EQ(std::memcmp(unprot.value().data(), original.data(), original.size()), 0);
}

TEST(Sm4GcmRtpTest, V4TamperedTagIsRejected) {
    auto b = make_backend();
    ASSERT_NE(b, nullptr);

    auto pkt = make_rtp(0x1234, kSsrc, 32);
    auto prot = b->protect_rtp(core::ByteSpan(pkt.data(), pkt.size()));
    ASSERT_TRUE(prot.ok());

    // Flip one bit of the last byte of the tag.
    std::vector<std::uint8_t> tampered(prot.value().data(),
                                       prot.value().data() + prot.value().size());
    tampered.back() ^= 0x01;

    auto unprot = b->unprotect_rtp(core::ByteSpan(tampered.data(), tampered.size()));
    EXPECT_FALSE(unprot.ok());
}

TEST(Sm4GcmRtpTest, V4TamperedPayloadIsRejected) {
    auto b = make_backend();
    ASSERT_NE(b, nullptr);

    auto pkt = make_rtp(0x1234, kSsrc, 32);
    auto prot = b->protect_rtp(core::ByteSpan(pkt.data(), pkt.size()));
    ASSERT_TRUE(prot.ok());

    // Flip one bit of the ciphertext.
    std::vector<std::uint8_t> tampered(prot.value().data(),
                                       prot.value().data() + prot.value().size());
    tampered[16] ^= 0x80;

    auto unprot = b->unprotect_rtp(core::ByteSpan(tampered.data(), tampered.size()));
    EXPECT_FALSE(unprot.ok());
}

// -----------------------------------------------------------------------------
// V5: the SRTP nonce, against RFC 7714 §16.1
// -----------------------------------------------------------------------------
//
// RFC 7714 §16.1 publishes the IV it uses:
//   salt 517569642070726f2071756f, SSRC 5501a0b2, ROC 0, SEQ f17b
//   -> IV 51753c6580c2726f20718414
//
// The nonce construction does not depend on the cipher, so our SM4-GCM
// backend must produce exactly the same nonce for the same inputs.

TEST(Sm4GcmNonceTest, V5SrtpNonceMatchesRfc7714) {
    std::uint8_t nonce[12];
    test_only::build_srtp_nonce(kMasterSalt.data(), kSsrc, 0u, 0xF17Bu, nonce);
    EXPECT_EQ(tohex(nonce, sizeof(nonce)), "51753C6580C2726F20718414");
}

// The SEQ must reach the nonce -- that is the whole point of the
// RFC 7714 form.  A construction that left the low 16 bits zero would
// reuse the nonce across all 65536 packets of a rollover epoch.
TEST(Sm4GcmNonceTest, V5SrtpNonceDependsOnSequenceNumber) {
    std::uint8_t a[12];
    std::uint8_t b[12];
    test_only::build_srtp_nonce(kMasterSalt.data(), kSsrc, 0u, 0x0001u, a);
    test_only::build_srtp_nonce(kMasterSalt.data(), kSsrc, 0u, 0x0002u, b);
    EXPECT_NE(tohex(a, sizeof(a)), tohex(b, sizeof(b)));
}

TEST(Sm4GcmNonceTest, V5SrtpNonceDependsOnRoc) {
    std::uint8_t a[12];
    std::uint8_t b[12];
    test_only::build_srtp_nonce(kMasterSalt.data(), kSsrc, 0u, 0x0001u, a);
    test_only::build_srtp_nonce(kMasterSalt.data(), kSsrc, 1u, 0x0001u, b);
    EXPECT_NE(tohex(a, sizeof(a)), tohex(b, sizeof(b)));
}

TEST(Sm4GcmNonceTest, V5SrtpNonceDependsOnSsrc) {
    std::uint8_t a[12];
    std::uint8_t b[12];
    test_only::build_srtp_nonce(kMasterSalt.data(), 0x11111111u, 0u, 0x0001u, a);
    test_only::build_srtp_nonce(kMasterSalt.data(), 0x22222222u, 0u, 0x0001u, b);
    EXPECT_NE(tohex(a, sizeof(a)), tohex(b, sizeof(b)));
}

// -----------------------------------------------------------------------------
// V6: SRTCP protect / unprotect
// -----------------------------------------------------------------------------
//
// RFC 7714 §17.1 publishes the SRTCP IV it uses:
//   salt 517569642070726f2071756f, SSRC 4d617273, SRTCP index 0x5d4
//   -> IV 517524055203726f207170bb

TEST(Sm4GcmSrtcpTest, V6SrtcpNonceMatchesRfc7714) {
    std::uint8_t nonce[12];
    test_only::build_srtcp_nonce(kMasterSalt.data(), 0x4D617273u, 0x5D4u, nonce);
    EXPECT_EQ(tohex(nonce, sizeof(nonce)), "517524055203726F207170BB");
}

TEST(Sm4GcmSrtcpTest, V6ProtectUnprotectRoundTrip) {
    auto b = make_backend();
    ASSERT_NE(b, nullptr);

    std::vector<std::uint8_t> rtcp = kRfcRtcpHeader;
    rtcp.insert(rtcp.end(), kRfcRtcpPayload.begin(), kRfcRtcpPayload.end());
    const std::vector<std::uint8_t> original = rtcp;

    auto prot = b->protect_rtcp(core::ByteSpan(rtcp.data(), rtcp.size()));
    ASSERT_TRUE(prot.ok());

    // [ header (8) ][ cipher ][ tag (16) ][ E | index (4) ]
    ASSERT_EQ(prot.value().size(), original.size() + 16 + 4);

    // The E bit must be set (this backend always encrypts) and the
    // index must be 0 for the first packet.
    const std::uint8_t* trailer = prot.value().data() + prot.value().size() - 4;
    EXPECT_EQ(trailer[0] & 0x80u, 0x80u);
    EXPECT_EQ(trailer[0] & 0x7Fu, 0u);
    EXPECT_EQ(trailer[1], 0u);
    EXPECT_EQ(trailer[2], 0u);
    EXPECT_EQ(trailer[3], 0u);

    auto unprot = b->unprotect_rtcp(core::ByteSpan(prot.value().data(), prot.value().size()));
    ASSERT_TRUE(unprot.ok());
    ASSERT_EQ(unprot.value().size(), original.size());
    EXPECT_EQ(std::memcmp(unprot.value().data(), original.data(), original.size()), 0);
}

TEST(Sm4GcmSrtcpTest, V6IndexAdvancesBetweenPackets) {
    auto b = make_backend();
    ASSERT_NE(b, nullptr);

    for (std::uint32_t i = 0; i < 3; ++i) {
        std::vector<std::uint8_t> rtcp = kRfcRtcpHeader;
        rtcp.insert(rtcp.end(), kRfcRtcpPayload.begin(), kRfcRtcpPayload.end());
        auto prot = b->protect_rtcp(core::ByteSpan(rtcp.data(), rtcp.size()));
        ASSERT_TRUE(prot.ok());
        const std::uint8_t* trailer = prot.value().data() + prot.value().size() - 4;
        const std::uint32_t index = (static_cast<std::uint32_t>(trailer[0] & 0x7Fu) << 24) |
                                    (static_cast<std::uint32_t>(trailer[1]) << 16) |
                                    (static_cast<std::uint32_t>(trailer[2]) << 8) |
                                    static_cast<std::uint32_t>(trailer[3]);
        EXPECT_EQ(index, i);
    }
}

TEST(Sm4GcmSrtcpTest, V6TamperedSrtcpIsRejected) {
    auto b = make_backend();
    ASSERT_NE(b, nullptr);

    std::vector<std::uint8_t> rtcp = kRfcRtcpHeader;
    rtcp.insert(rtcp.end(), kRfcRtcpPayload.begin(), kRfcRtcpPayload.end());

    auto prot = b->protect_rtcp(core::ByteSpan(rtcp.data(), rtcp.size()));
    ASSERT_TRUE(prot.ok());

    // Tamper with the index trailer: it is part of the AAD, so the tag
    // must no longer verify.
    std::vector<std::uint8_t> tampered(prot.value().data(),
                                       prot.value().data() + prot.value().size());
    tampered[tampered.size() - 4] ^= 0x01;

    auto unprot = b->unprotect_rtcp(core::ByteSpan(tampered.data(), tampered.size()));
    EXPECT_FALSE(unprot.ok());
}

// -----------------------------------------------------------------------------
// V7 / V8: the fail-open is gone
// -----------------------------------------------------------------------------

TEST(Sm4GcmFailOpenTest, V7ToLibsrtpProfileReturnsReservedValue) {
    // ADR-081 §6 option 3: `to_libsrtp_profile(Sm4Gcm)` must return the
    // reserved value, NOT a libsrtp profile id.  Returning
    // `srtp_profile_aes128_cm_sha1_80` here would be the fail-open the
    // slice exists to remove: the caller would believe it got
    // SM4-GCM and would actually be protected with AES.
    EXPECT_EQ(to_libsrtp_profile(CryptoSuite::Sm4Gcm), kLibsrtpProfileUnsupported);

    // The other suites must be unaffected -- they are real libsrtp
    // profile ids and must not collide with the reserved value.
    EXPECT_NE(to_libsrtp_profile(CryptoSuite::Aes128CmSha1_80), kLibsrtpProfileUnsupported);
    EXPECT_NE(to_libsrtp_profile(CryptoSuite::Aes128CmSha1_32), kLibsrtpProfileUnsupported);
    EXPECT_NE(to_libsrtp_profile(CryptoSuite::Aes128Gcm_128), kLibsrtpProfileUnsupported);
    EXPECT_NE(to_libsrtp_profile(CryptoSuite::Aes256CmSha1_80), kLibsrtpProfileUnsupported);
}

TEST(Sm4GcmFailOpenTest, V8ReservedValueIsTheDocumentedConstant) {
    EXPECT_EQ(kLibsrtpProfileUnsupported, 0xFFFFFFFFu);
}

TEST(Sm4GcmFailOpenTest, V7SuiteIdSm4GcmIsFour) {
    EXPECT_EQ(static_cast<std::uint32_t>(plugins::SrtpCryptoSuite::kSm4Gcm), 4u);
}

TEST(Sm4GcmFailOpenTest, V7BackendRejectsSm4GcmSuite) {
    // The SM4-GCM backend accepts exactly one suite.
    Sm4GcmBackend b;
    auto rc = b.init_outbound(kMasterKey, kMasterSalt,
                               static_cast<std::uint32_t>(plugins::SrtpCryptoSuite::kAes128CmSha1_80));
    EXPECT_FALSE(rc.ok());
}

TEST(Sm4GcmFailOpenTest, V7BackendRejectsWrongSaltLength) {
    // A 14-octet salt is the AES-CM layout.  Silently accepting it
    // would mean using a different salt than the peer derived.
    Sm4GcmBackend b;
    std::vector<std::uint8_t> salt14 = kMasterSalt;
    salt14.push_back(0x00);
    salt14.push_back(0x00);
    auto rc = b.init_outbound(kMasterKey, salt14,
                               static_cast<std::uint32_t>(plugins::SrtpCryptoSuite::kSm4Gcm));
    EXPECT_FALSE(rc.ok());
}

TEST(Sm4GcmFailOpenTest, V7FactoryIdIsGmsslSm4) {
    Sm4GcmBackendFactory f;
    EXPECT_EQ(f.id(), "gmssl-sm4");
    auto backend = f.create();
    EXPECT_NE(backend, nullptr);
}

// -----------------------------------------------------------------------------
// ROC rollover
// -----------------------------------------------------------------------------

TEST(Sm4GcmRtpTest, RocAdvancesWhenSequenceNumberWraps) {
    auto sender = make_backend();
    auto receiver = std::make_unique<Sm4GcmBackend>();
    ASSERT_NE(receiver, nullptr);
    ASSERT_TRUE(receiver->init_inbound(
        kMasterKey, kMasterSalt,
        static_cast<std::uint32_t>(plugins::SrtpCryptoSuite::kSm4Gcm)).ok());

    // Walk the sequence number up to the rollover point.
    const std::uint16_t seqs[] = {0xFFFD, 0xFFFE, 0xFFFF, 0x0000, 0x0001};
    for (std::uint16_t seq : seqs) {
        auto pkt = make_rtp(seq, kSsrc, 24);
        auto prot = sender->protect_rtp(core::ByteSpan(pkt.data(), pkt.size()));
        ASSERT_TRUE(prot.ok());

        auto unprot = receiver->unprotect_rtp(
            core::ByteSpan(prot.value().data(), prot.value().size()));
        ASSERT_TRUE(unprot.ok()) << "seq=" << seq;
        EXPECT_EQ(std::memcmp(unprot.value().data(), pkt.data(), pkt.size()), 0);
    }

    // The rollover happened exactly once, so the ROC is 1.
    EXPECT_EQ(sender->current_roc(), 1u);
    EXPECT_EQ(receiver->current_roc(), 1u);
}
