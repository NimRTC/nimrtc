/**
 * @file src/engine/tests/test_engine_srtp_profile.cpp
 * @brief The v1-gm-srtp-profile (A8b) deterministic tests.
 *
 * ## What this file proves
 *
 * The slice's engine-visible surface is the **SRTP profile resolution
 * table** (`detail::find_srtp_profile_binding`) plus the per-profile
 * master-salt lengths the DTLS layer uses.  Both are pure functions,
 * so they can be pinned without a network:
 *
 *   1. **The table is exhaustive and self-consistent.**  Every
 *      `srtp::CryptoSuite` member and every `dtls::SrtpProfile` member
 *      has a row, every row's suite and DTLS profile describe the same
 *      protection algorithm, no two rows share a wire name, and the
 *      default profile ("SRTP_AES128_CM_SHA1_80") resolves to the
 *      default backend and suite.
 *
 *   2. **The known names resolve to the right triples.**  This is the
 *      "the engine chose X, the handshake chose Y" invariant: the row's
 *      DTLS profile is what the DTLS handshake negotiates and the row's
 *      suite is what the SRTP layer installs the keys under.
 *
 *   3. **An unknown name is rejected, not defaulted.**  An unknown
 *      profile must be a hard failure at `open()` time — silently
 *      falling back to AES-128-CM would mean "the host declared
 *      national crypto, the media is actually protected with AES",
 *      which is a fail-open and far worse than a refused session.
 *      The spelling must also be **exact**: a wire profile name is a
 *      protocol string, so case- and separator-insensitive matching
 *      would accept names that are not on the wire.
 *
 *   4. **The master-salt length follows the profile.**  RFC 5764 §4.2
 *      exports `2 * (master_key_len + master_salt_len)` bytes, and the
 *      salt length is a property of the profile (RFC 7714 Table 2):
 *      14 bytes for the AES-CM profiles (60 bytes total), 12 bytes for
 *      the AEAD profiles (56 bytes total).  A backend that exports 60
 *      bytes for an AEAD profile would derive the wrong session salt.
 *
 * The end-to-end wiring (the engine's `open()` failing on an unknown
 * profile, and the profile reaching the DTLS handshake) is exercised by
 * the slice's acceptance test.
 */
#include <gtest/gtest.h>

#include <cstddef>
#include <set>
#include <string>
#include <string_view>

#include <nimrtc/dtls/dtls_types.hpp>
#include <nimrtc/engine/engine.hpp>
#include <nimrtc/srtp/srtp.hpp>

#include "engine_srtp_profile.hpp"

namespace {

namespace nd = nimrtc::engine::detail;

using nimrtc::dtls::SrtpProfile;
using nimrtc::srtp::CryptoSuite;

using nd::SrtpProfileBinding;

// -----------------------------------------------------------------------------
// 1. The table is exhaustive and self-consistent
// -----------------------------------------------------------------------------

TEST(EngineSrtpProfile, TableHasOneRowPerSuiteAndPerDtlsProfile) {
    std::size_t count = 0;
    const SrtpProfileBinding* all = nd::all_srtp_profile_bindings(count);
    ASSERT_NE(all, nullptr);
    ASSERT_GT(count, 0u);

    // Every `CryptoSuite` member appears exactly once.
    const CryptoSuite kSuites[] = {
        CryptoSuite::Aes128CmSha1_80,
        CryptoSuite::Aes128CmSha1_32,
        CryptoSuite::Aes128Gcm_128,
        CryptoSuite::Aes256CmSha1_80,
        CryptoSuite::Sm4Gcm,
    };
    for (const CryptoSuite suite : kSuites) {
        int hits = 0;
        for (std::size_t i = 0; i < count; ++i) {
            if (all[i].suite == suite) ++hits;
        }
        EXPECT_EQ(hits, 1)
            << "suite " << static_cast<int>(suite)
            << " must have exactly one row in the SRTP profile table";
    }

    // Every `SrtpProfile` member appears exactly once.
    const SrtpProfile kDtlsProfiles[] = {
        SrtpProfile::Aes128CmSha1_80,
        SrtpProfile::Aes128CmSha1_32,
        SrtpProfile::Aes128Gcm,
        SrtpProfile::Aes256CmSha1_80,
        SrtpProfile::Sm4Gcm,
    };
    for (const SrtpProfile p : kDtlsProfiles) {
        int hits = 0;
        for (std::size_t i = 0; i < count; ++i) {
            if (all[i].dtls_profile == p) ++hits;
        }
        EXPECT_EQ(hits, 1)
            << "DTLS profile " << static_cast<int>(p)
            << " must have exactly one row in the SRTP profile table";
    }

    // The table's size equals the number of enum members — no stale rows.
    EXPECT_EQ(count, static_cast<std::size_t>(std::size(kSuites)));
}

TEST(EngineSrtpProfile, RowsAreSelfConsistent) {
    std::size_t count = 0;
    const SrtpProfileBinding* all = nd::all_srtp_profile_bindings(count);
    ASSERT_NE(all, nullptr);

    for (std::size_t i = 0; i < count; ++i) {
        const SrtpProfileBinding& b = all[i];

        // The suite and the DTLS profile must describe the SAME
        // protection algorithm.  If they ever diverge, the DTLS
        // handshake would negotiate one profile while the SRTP layer
        // installed the keys under another — the media would then be
        // undecryptable with no diagnosable cause.
        switch (b.suite) {
            case CryptoSuite::Aes128CmSha1_80:
                EXPECT_EQ(b.dtls_profile, SrtpProfile::Aes128CmSha1_80);
                break;
            case CryptoSuite::Aes128CmSha1_32:
                EXPECT_EQ(b.dtls_profile, SrtpProfile::Aes128CmSha1_32);
                break;
            case CryptoSuite::Aes128Gcm_128:
                EXPECT_EQ(b.dtls_profile, SrtpProfile::Aes128Gcm);
                break;
            case CryptoSuite::Aes256CmSha1_80:
                EXPECT_EQ(b.dtls_profile, SrtpProfile::Aes256CmSha1_80);
                break;
            case CryptoSuite::Sm4Gcm:
                EXPECT_EQ(b.dtls_profile, SrtpProfile::Sm4Gcm);
                break;
        }

        // Every row must name a backend and a non-empty wire name.
        EXPECT_FALSE(b.backend_id.empty());
        EXPECT_FALSE(b.wire_name.empty());
    }
}

TEST(EngineSrtpProfile, WireNamesAreDistinct) {
    std::size_t count = 0;
    const SrtpProfileBinding* all = nd::all_srtp_profile_bindings(count);
    ASSERT_NE(all, nullptr);

    std::set<std::string> names;
    for (std::size_t i = 0; i < count; ++i) {
        EXPECT_TRUE(names.insert(std::string(all[i].wire_name)).second)
            << "duplicate wire profile name: " << all[i].wire_name;
    }
}

TEST(EngineSrtpProfile, DefaultProfileResolvesToTheDefaultBackend) {
    // The engine's default configuration must resolve to exactly what
    // it resolved to before this slice: libsrtp + AES-128-CM-SHA1-80.
    const SrtpProfileBinding* b =
        nd::find_srtp_profile_binding("SRTP_AES128_CM_SHA1_80");
    ASSERT_NE(b, nullptr);
    EXPECT_EQ(b->backend_id, "libsrtp");
    EXPECT_EQ(b->suite, CryptoSuite::Aes128CmSha1_80);
    EXPECT_EQ(b->dtls_profile, SrtpProfile::Aes128CmSha1_80);
}

TEST(EngineSrtpProfile, EngineConfigDefaultMatchesTheTable) {
    // The public default must be a name the table knows — otherwise
    // the default configuration would fail to open.
    const nimrtc::engine::EngineConfig cfg;
    const SrtpProfileBinding* b = nd::find_srtp_profile_binding(cfg.srtp_profile);
    ASSERT_NE(b, nullptr) << "the EngineConfig default profile name is unknown: "
                          << cfg.srtp_profile;
    EXPECT_EQ(b->backend_id, "libsrtp");
}

// -----------------------------------------------------------------------------
// 2. The known names resolve to the right triples
// -----------------------------------------------------------------------------

TEST(EngineSrtpProfile, KnownNamesResolve) {
    struct Expect {
        const char*             wire_name;
        const char*             backend_id;
        CryptoSuite             suite;
        SrtpProfile             dtls_profile;
    };
    const Expect kExpect[] = {
        {"SRTP_AES128_CM_SHA1_80", "libsrtp", CryptoSuite::Aes128CmSha1_80,
         SrtpProfile::Aes128CmSha1_80},
        {"SRTP_AES128_CM_SHA1_32", "libsrtp", CryptoSuite::Aes128CmSha1_32,
         SrtpProfile::Aes128CmSha1_32},
        {"SRTP_AES128_GCM", "libsrtp", CryptoSuite::Aes128Gcm_128,
         SrtpProfile::Aes128Gcm},
        {"SRTP_AES256_CM_SHA1_80", "libsrtp", CryptoSuite::Aes256CmSha1_80,
         SrtpProfile::Aes256CmSha1_80},
        {"SRTP_SM4_GCM", "gmssl-sm4", CryptoSuite::Sm4Gcm,
         SrtpProfile::Sm4Gcm},
    };

    for (const Expect& e : kExpect) {
        const SrtpProfileBinding* b = nd::find_srtp_profile_binding(e.wire_name);
        ASSERT_NE(b, nullptr) << "known profile not found: " << e.wire_name;
        EXPECT_EQ(b->backend_id, e.backend_id) << e.wire_name;
        EXPECT_EQ(b->suite, e.suite) << e.wire_name;
        EXPECT_EQ(b->dtls_profile, e.dtls_profile) << e.wire_name;
    }
}

TEST(EngineSrtpProfile, Sm4GcmRequiresTheGmSslBackend) {
    // The SM4-GCM profile is only implementable by the national-crypto
    // backend: the vendored libsrtp has no SM4 cipher.  If this row
    // ever said "libsrtp", the engine would hand the SM4-GCM suite to a
    // backend that cannot implement it.
    const SrtpProfileBinding* b = nd::find_srtp_profile_binding("SRTP_SM4_GCM");
    ASSERT_NE(b, nullptr);
    EXPECT_EQ(b->backend_id, "gmssl-sm4");
    EXPECT_EQ(b->suite, CryptoSuite::Sm4Gcm);
}

// -----------------------------------------------------------------------------
// 3. An unknown name is rejected, not defaulted
// -----------------------------------------------------------------------------

TEST(EngineSrtpProfile, UnknownNamesAreRejected) {
    const char* kUnknown[] = {
        "",
        "SRTP_BOGUS",
        "sm4-gcm",
        "srtp_sm4_gcm",
        "SRTP-SM4-GCM",
        "SRTP_SM4_GCM ",
        " SRTP_SM4_GCM",
        "SRTP_sm4_gcm",
        "AES128_CM_SHA1_80",
        "SRTP_AES128_CM_SHA1_80 ",
    };
    for (const char* name : kUnknown) {
        EXPECT_EQ(nd::find_srtp_profile_binding(name), nullptr)
            << "an unknown profile name must not resolve: '" << name << "'";
    }
}

TEST(EngineSrtpProfile, MatchingIsExactNotFuzzy) {
    // The wire profile name is a protocol string (RFC 5764 §4.1.2).
    // Case- and separator-insensitive matching would accept spellings
    // that are not on the wire, so the lookup must be exact.
    EXPECT_EQ(nd::find_srtp_profile_binding("srtp_sm4_gcm"), nullptr);
    EXPECT_EQ(nd::find_srtp_profile_binding("Srtp_Sm4_Gcm"), nullptr);
    EXPECT_EQ(nd::find_srtp_profile_binding("SRTP-SM4-GCM"), nullptr);
    EXPECT_NE(nd::find_srtp_profile_binding("SRTP_SM4_GCM"), nullptr);
}

// -----------------------------------------------------------------------------
// 4. The master-salt length follows the profile
// -----------------------------------------------------------------------------

TEST(EngineSrtpProfile, MasterSaltLengthFollowsTheProfile) {
    // RFC 7714 Table 2: the AEAD profiles use a 96-bit (12-byte) master
    // salt; the AES-CM profiles use a 112-bit (14-byte) master salt.
    EXPECT_EQ(nimrtc::dtls::srtp_master_salt_len(SrtpProfile::Aes128CmSha1_80), 14u);
    EXPECT_EQ(nimrtc::dtls::srtp_master_salt_len(SrtpProfile::Aes128CmSha1_32), 14u);
    EXPECT_EQ(nimrtc::dtls::srtp_master_salt_len(SrtpProfile::Aes256CmSha1_80), 14u);
    EXPECT_EQ(nimrtc::dtls::srtp_master_salt_len(SrtpProfile::Aes128Gcm), 12u);
    EXPECT_EQ(nimrtc::dtls::srtp_master_salt_len(SrtpProfile::Sm4Gcm), 12u);
}

TEST(EngineSrtpProfile, KeyingMaterialLengthIsTwiceKeyPlusSalt) {
    // RFC 5764 §4.2: the export is `2 * (master_key_len + master_salt_len)`.
    for (const SrtpProfile p : {SrtpProfile::Aes128CmSha1_80,
                                 SrtpProfile::Aes128CmSha1_32,
                                 SrtpProfile::Aes128Gcm,
                                 SrtpProfile::Aes256CmSha1_80,
                                 SrtpProfile::Sm4Gcm}) {
        const std::size_t expected =
            2 * (nimrtc::dtls::kSrtpMasterKeyLen +
                 nimrtc::dtls::srtp_master_salt_len(p));
        EXPECT_EQ(nimrtc::dtls::srtp_keying_material_len(p), expected);
    }

    // The concrete numbers the DTLS backends allocate for.
    EXPECT_EQ(nimrtc::dtls::srtp_keying_material_len(SrtpProfile::Aes128CmSha1_80),
              60u);
    EXPECT_EQ(nimrtc::dtls::srtp_keying_material_len(SrtpProfile::Aes128Gcm),
              56u);
    EXPECT_EQ(nimrtc::dtls::srtp_keying_material_len(SrtpProfile::Sm4Gcm),
              56u);
}

TEST(EngineSrtpProfile, Sm4GcmUsesANimRtcPrivateProfileId) {
    // SM4-GCM has no IANA SRTP Protection Profile id, so the enum value
    // must be a NimRTC-private one.  The existing four values must keep
    // their IANA ids (they are what goes on the wire).
    EXPECT_EQ(static_cast<std::uint16_t>(SrtpProfile::Aes128CmSha1_80), 0x0001);
    EXPECT_EQ(static_cast<std::uint16_t>(SrtpProfile::Aes128CmSha1_32), 0x0002);
    EXPECT_EQ(static_cast<std::uint16_t>(SrtpProfile::Aes256CmSha1_80), 0x0003);
    EXPECT_EQ(static_cast<std::uint16_t>(SrtpProfile::Aes128Gcm), 0x0007);

    const std::uint16_t sm4 = static_cast<std::uint16_t>(SrtpProfile::Sm4Gcm);
    EXPECT_EQ(sm4, 0xFF01);
    // The private id must not collide with any IANA-allocated one.
    EXPECT_NE(sm4, 0x0001);
    EXPECT_NE(sm4, 0x0002);
    EXPECT_NE(sm4, 0x0003);
    EXPECT_NE(sm4, 0x0007);
}

}  // namespace
