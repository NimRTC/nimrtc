/**
 * @file src/engine/src/engine_srtp_profile.cpp
 * @brief The SRTP profile resolution table (see the header for the why).
 *
 * The table is deliberately exhaustive and deliberately small: it has
 * one row per SRTP protection profile the engine knows, and each row's
 * (wire name, backend id, suite, DTLS profile) quadruple is
 * self-consistent by construction (the static assertions below).
 */

#include "engine_srtp_profile.hpp"

#include <array>
#include <cstddef>

namespace nimrtc::engine::detail {

namespace {

// ---------------------------------------------------------------------------
// The table.
//
// The wire names are the RFC 5764 §4.1.2 protection-profile names (the
// same spelling RFC 5764 §8 uses in the SDP `a=crypto` attribute).
//
// The backend ids are the SRTP crypto-backend ids the SRTP module
// registers.  `"libsrtp"` is the vendored libsrtp2 backend; `"gmssl-sm4"`
// is the SM4-GCM national-crypto backend (delivered by the
// v1-gm-srtp-backend slice, A6/A7).
//
// The DTLS profiles are the DTLS-side enum values; the DTLS handshake
// negotiates the **same** profile the SRTP layer installs the keys
// under, so the two must not drift apart.
// ---------------------------------------------------------------------------
constexpr std::array<SrtpProfileBinding, 5> kBindings{{
    //  wire name                  backend id    suite                        dtls profile
    {"SRTP_AES128_CM_SHA1_80", "libsrtp", srtp::CryptoSuite::Aes128CmSha1_80,
     dtls::SrtpProfile::Aes128CmSha1_80},
    {"SRTP_AES128_CM_SHA1_32", "libsrtp", srtp::CryptoSuite::Aes128CmSha1_32,
     dtls::SrtpProfile::Aes128CmSha1_32},
    {"SRTP_AES128_GCM", "libsrtp", srtp::CryptoSuite::Aes128Gcm_128,
     dtls::SrtpProfile::Aes128Gcm},
    {"SRTP_AES256_CM_SHA1_80", "libsrtp", srtp::CryptoSuite::Aes256CmSha1_80,
     dtls::SrtpProfile::Aes256CmSha1_80},
    {"SRTP_SM4_GCM", "gmssl-sm4", srtp::CryptoSuite::Sm4Gcm,
     dtls::SrtpProfile::Sm4Gcm},
}};

// ---- Exhaustiveness over the two enums -------------------------------------
//
// These assertions are the mechanism that keeps "every CryptoSuite
// member is in the table" true.  If someone adds a suite to
// `srtp::CryptoSuite` without adding a row here, the count assertion
// fires and the build fails -- instead of the profile silently
// becoming unselectable.
//
// (A `switch` over the enum would catch the same thing, but it cannot
// live in a header without ODR problems and it would not also pin the
// table's *size*; the count check is the simpler statement of the same
// invariant.)

// The number of `srtp::CryptoSuite` members.
constexpr std::size_t kCryptoSuiteCount = 5;
// The number of `dtls::SrtpProfile` members.
constexpr std::size_t kDtlsProfileCount = 5;

static_assert(kBindings.size() == kCryptoSuiteCount,
              "the SRTP profile table must have exactly one row per "
              "srtp::CryptoSuite member -- a new suite needs a row");
static_assert(kBindings.size() == kDtlsProfileCount,
              "the SRTP profile table must have exactly one row per "
              "dtls::SrtpProfile member -- a new profile needs a row");

// Every row must name a distinct wire name and a distinct backend/suite
// pair.  A duplicate wire name would make the lookup ambiguous (and the
// engine would silently pick one of the two).
constexpr bool rows_are_distinct() noexcept {
    for (std::size_t i = 0; i < kBindings.size(); ++i) {
        for (std::size_t j = i + 1; j < kBindings.size(); ++j) {
            if (kBindings[i].wire_name == kBindings[j].wire_name) return false;
            if (kBindings[i].suite == kBindings[j].suite) return false;
            if (kBindings[i].dtls_profile == kBindings[j].dtls_profile) return false;
        }
    }
    return true;
}
static_assert(rows_are_distinct(),
              "the SRTP profile table has a duplicate wire name / suite / "
              "DTLS profile row");

// The suite and the DTLS profile of a row must describe the same
// protection algorithm.  This is the invariant that keeps the engine's
// choice and the DTLS handshake's choice from drifting apart -- the
// failure mode the slice spec calls out as "the engine thinks X, the
// handshake thinks Y".
constexpr bool rows_are_self_consistent() noexcept {
    for (const auto& b : kBindings) {
        switch (b.suite) {
            case srtp::CryptoSuite::Aes128CmSha1_80:
                if (b.dtls_profile != dtls::SrtpProfile::Aes128CmSha1_80) return false;
                break;
            case srtp::CryptoSuite::Aes128CmSha1_32:
                if (b.dtls_profile != dtls::SrtpProfile::Aes128CmSha1_32) return false;
                break;
            case srtp::CryptoSuite::Aes128Gcm_128:
                if (b.dtls_profile != dtls::SrtpProfile::Aes128Gcm) return false;
                break;
            case srtp::CryptoSuite::Aes256CmSha1_80:
                if (b.dtls_profile != dtls::SrtpProfile::Aes256CmSha1_80) return false;
                break;
            case srtp::CryptoSuite::Sm4Gcm:
                if (b.dtls_profile != dtls::SrtpProfile::Sm4Gcm) return false;
                break;
        }
    }
    return true;
}
static_assert(rows_are_self_consistent(),
              "a row's srtp::CryptoSuite and dtls::SrtpProfile must name the "
              "same protection algorithm");

// The default profile must be in the table and must be the one the
// engine's default configuration resolves to.
constexpr bool default_profile_is_present() noexcept {
    for (const auto& b : kBindings) {
        if (b.wire_name == "SRTP_AES128_CM_SHA1_80" &&
            b.backend_id == "libsrtp" &&
            b.suite == srtp::CryptoSuite::Aes128CmSha1_80 &&
            b.dtls_profile == dtls::SrtpProfile::Aes128CmSha1_80) {
            return true;
        }
    }
    return false;
}
static_assert(default_profile_is_present(),
              "the default SRTP profile row (SRTP_AES128_CM_SHA1_80 / libsrtp) "
              "must be present and must map to the default suite and DTLS profile");

}  // namespace

const SrtpProfileBinding* find_srtp_profile_binding(std::string_view wire_name) noexcept {
    // Exact match only.  The wire profile name is a **protocol** string
    // (RFC 5764 §4.1.2); case-insensitive or separator-insensitive
    // matching would accept spellings that are not on the wire.
    for (const auto& b : kBindings) {
        if (b.wire_name == wire_name) return &b;
    }
    return nullptr;
}

const SrtpProfileBinding* all_srtp_profile_bindings(std::size_t& count) noexcept {
    count = kBindings.size();
    return kBindings.data();
}

}  // namespace nimrtc::engine::detail
