/**
 * @file src/engine/src/engine_srtp_profile.hpp
 * @brief PRIVATE engine collaborator: the SRTP profile resolution table.
 *
 * The engine's public `EngineConfig::srtp_profile` is a **wire profile
 * name** (RFC 5764 §4.1.2 `SRTPProtectionProfile`), not a backend id and
 * not a seam id.  This header holds the single, exhaustive table that
 * maps such a name onto the pair the rest of the engine needs:
 *
 *   - the **SRTP crypto backend id** (the `plugins::ISrtpBackendFactory`
 *     slot the SRTP context resolves), and
 *   - the **crypto suite** (`srtp::CryptoSuite`), which is what the
 *     SRTP layer installs the keys under.
 *
 * ## Why a table and not scattered `if`s
 *
 * The set of profiles is **closed and known**, and each profile's
 * (backend, suite) binding is a **protocol fact**, not a policy.  Writing
 * it as a table makes two things obvious at a glance:
 *
 *   1. where to add a new profile (one row, plus its seam value), and
 *   2. that "unknown name -> hard failure" is decided in exactly **one**
 *      place.
 *
 * The table is exhaustive over `srtp::CryptoSuite` and over
 * `dtls::SrtpProfile`; the static assertions in the .cpp file keep it
 * that way, so a new enum member cannot be added without either filling
 * in a row or deliberately failing to compile.
 *
 * ## The "profile wins" rule
 *
 * When `srtp_profile` names a known profile, the **profile decides the
 * backend**; `EngineConfig::srtp_backend_name` is ignored for it.  The
 * engine cannot distinguish "the user explicitly set `libsrtp`" from
 * "the user left the default alone" (`EngineConfig` is plain data with
 * no provenance tracking), so it does not attempt to detect the
 * contradiction.  `srtp_backend_name` therefore only applies to a
 * profile the engine does **not** know -- and an unknown profile is a
 * hard failure anyway, which means `srtp_backend_name` remains a
 * standalone knob for callers that set `srtp_profile` to a known value
 * AND drive the SRTP layer directly.
 *
 * @see specs/slices/v1-gm-srtp-profile.md
 * @see docs/adr/ADR-081-sm4-gcm-srtp-profile.md §5
 */
#pragma once

#include <cstdint>
#include <string_view>

#include <nimrtc/dtls/dtls_types.hpp>
#include <nimrtc/srtp/srtp.hpp>

namespace nimrtc::engine::detail {

/** One row of the SRTP profile resolution table. */
struct SrtpProfileBinding {
    /** The RFC 5764 wire profile name (what `EngineConfig::srtp_profile`
     *  holds). */
    std::string_view wire_name;

    /** The SRTP crypto backend id this profile must be used with. */
    std::string_view backend_id;

    /** The crypto suite the SRTP layer installs the keys under. */
    srtp::CryptoSuite suite;

    /** The DTLS-side profile that the handshake must negotiate. */
    dtls::SrtpProfile dtls_profile;
};

/**
 * @brief Resolve a wire profile name to its (backend, suite, DTLS profile).
 *
 * @return The binding, or `nullptr` when @p wire_name is not a profile
 *         the engine knows.  An unknown name is a **hard failure** at
 *         `open()` time -- the engine never silently falls back to
 *         AES-128-CM, because "declared national crypto, actually
 *         protected with AES" is a fail-open, which is worse than a
 *         refused session.
 */
const SrtpProfileBinding* find_srtp_profile_binding(std::string_view wire_name) noexcept;

/** All known profile bindings, in table order.  Used by the tests that
 *  assert the table is exhaustive and self-consistent. */
const SrtpProfileBinding* all_srtp_profile_bindings(std::size_t& count) noexcept;

}  // namespace nimrtc::engine::detail
