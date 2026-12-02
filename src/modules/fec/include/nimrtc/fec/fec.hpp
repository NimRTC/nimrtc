/**
 * @file nimrtc/fec/fec.hpp
 * @brief The FEC payload formats NimRTC protects media streams with:
 *        ULPFEC (RFC 5109) and FlexFEC (RFC 8627).
 *
 * ## What this module is
 *
 * FEC ("forward error correction") is the *sibling* of the RED payload
 * format (RFC 2198, the `nimrtc::redundancy` module): where RED carries
 * one older *encoding* inside the media packet itself, FEC protects a
 * **group** of media packets with a separate **repair** packet that
 * carries their XOR (RFC 5109 §8 / RFC 8627 §6.2).  A receiver that
 * buffered the group recovers a lost member from the repair packet.
 *
 * The two schemes NimRTC implements are the two standardized RTP FEC
 * payload formats:
 *
 *   - **ULPFEC** (RFC 5109, "Unequal Level Protection"): a 10-octet FEC
 *     header whose recovery fields are the XOR of the protected bit
 *     strings of the group, a level-0 header carrying the protection
 *     length and a 16-bit mask, and a repair payload of the XORed media
 *     bytes (from the octet after the 12-byte RTP header).
 *   - **FlexFEC** (RFC 8627, flexible mask, F=0): a 13-octet FEC header
 *     (for a single source SSRC) whose recovery fields are the XOR of a
 *     *differently-ordered* bit string — first 16 bits of the RTP
 *     header, the length, then the timestamp — a 15-bit mask, and the
 *     same XORed repair payload.
 *
 * Both schemes are **systematic**: the media packets go out unchanged and
 * the repair packets ride alongside them on the FEC payload type.
 *
 * ## What this module is NOT
 *
 * It is a **format** module, not a transport.  It does not:
 *
 *   - build or parse RTP headers (that is `nimrtc::rtp`);
 *   - decide *whether* or *how much* to protect (that is the sender's
 *     budget policy, which the engine owns in
 *     `src/engine/src/engine_fec_state.hpp`);
 *   - buffer groups or wait for the repair packet (that is the engine's
 *     receiver state);
 *   - demultiplex the FEC payload type from the media stream (that is
 *     the payload-type routing, which the engine owns).
 *
 * What it owns is the arithmetic that is easy to get wrong and that both
 * ends must agree on byte-for-byte: the protected bit strings, the FEC
 * headers, the masks, the network byte order, and the recovery of a
 * missing member.
 *
 * ## Relationship to the seam
 *
 * The engine reaches FEC *only* through `plugins::IRedundancyCodec` (the
 * v1.4 R1 seam), which this module implements — `nimrtc::fec`'s format
 * functions below are the raw format, and `src/fec_codec.cpp` adapts
 * them to the seam and registers the schemes under the ids "ulpfec" and
 * "flexfec" (v1.4 R2).  The value types the format functions speak are
 * therefore the seam's own `plugins::FecMediaPacket`,
 * `plugins::FecRepairPacket` and `plugins::FecRecoveredPacket`.
 *
 * ## Dependencies
 *
 * `nimrtc::core` (byte spans and results) and the seam header
 * `nimrtc/plugins/redundancy_codec.hpp` (the value types).  No vendor
 * libraries; pure C++20.
 */

#pragma once

// Stability classification: NIMRTC_API_STABLE (visual marker;
// see ADR-015 / docs/plan/v0.13-plan.md).
#include <nimrtc/core/api_version.hpp>

#include <cstddef>
#include <cstdint>
#include <span>

#include <nimrtc/core/bytes.hpp>
#include <nimrtc/core/error.hpp>
#include <nimrtc/plugins/redundancy_codec.hpp>

namespace nimrtc::fec {

// ---------------------------------------------------------------------------
// The wire formats' constants
// ---------------------------------------------------------------------------

/** The MIME subtype RFC 5109 registers for its payload format. */
NIMRTC_API_STABLE inline constexpr const char* kUlpfecEncodingName = "ulpfec";

/** The MIME subtype RFC 8627 registers for the flexible-mask payload
 *  format. */
NIMRTC_API_STABLE inline constexpr const char* kFlexfecEncodingName = "flexfec";

/** The size of the ULPFEC FEC header: 10 octets (RFC 5109 §7.3). */
NIMRTC_API_STABLE inline constexpr std::size_t kUlpfecHeaderSize = 10;

/** The size of the ULPFEC level-0 header: 4 octets — the protection
 *  length field plus the 16-bit mask (RFC 5109 §7.4). */
NIMRTC_API_STABLE inline constexpr std::size_t kUlpfecLevelHeaderSize = 4;

/** The size of the complete ULPFEC payload prefix before the XOR repair
 *  payload: the FEC header plus the level-0 header. */
NIMRTC_API_STABLE inline constexpr std::size_t kUlpfecPayloadPrefixSize =
    kUlpfecHeaderSize + kUlpfecLevelHeaderSize;

/** The ULPFEC mask is 16 bits: at most 16 media packets per group, at
 *  offsets 0..15 from the SN base (RFC 5109 §7.4). */
NIMRTC_API_STABLE inline constexpr std::size_t kUlpfecMaxGroupSize = 16;

/** The size of the FlexFEC (F=0, k=0, one source SSRC) FEC header:
 *  4 octets common (R,F,P,X,CC,M,PT) + 2 octets length recovery +
 *  4 octets TS recovery + 2 octets SN base + 3 octets k/mask
 *  (RFC 8627 §4.2.2.1). */
NIMRTC_API_STABLE inline constexpr std::size_t kFlexfecHeaderSize = 13;

/** The FlexFEC flexible mask is 15 bits when k=0: at most 15 media
 *  packets per group, at offsets 0..14 from the SN base (RFC 8627
 *  §4.2.2.1). */
NIMRTC_API_STABLE inline constexpr std::size_t kFlexfecMaxGroupSize = 15;

// ---------------------------------------------------------------------------
// ULPFEC (RFC 5109)
// ---------------------------------------------------------------------------

/** Build the ULPFEC repair packet that protects @p group (RFC 5109 §8).
 *
 *  The repair payload carries the 10-octet FEC header, the 4-octet
 *  level-0 header (protection length + 16-bit mask) and the XOR of the
 *  media packets' bytes after the 12-byte RTP header, padded to the
 *  longest member with zero octets.  The FEC header's recovery fields
 *  (P, X, CC, M, PT, TS and length) are the XOR of the members' protected
 *  bit strings (RFC 5109 §7.3, §8.1); the returned packet's timestamp is
 *  the member with the highest sequence number (the deterministic choice
 *  — the engine re-stamps the repair RTP header with the media clock if
 *  it wishes).
 *
 *  @param group  The media packets the repair packet protects, in any
 *                order, all from one SSRC, with sequence numbers within
 *                the scheme's mask span (0..15 from the lowest).
 *  @return The repair packet (owned payload), or a failure when the
 *          group is empty, mixes SSRCs, or spans more than 16 sequence
 *          numbers. */
NIMRTC_API_STABLE core::Result<plugins::FecRepairPacket>
build_ulpfec_repair(std::span<const plugins::FecMediaPacket> group) noexcept;

/** Recover the one missing media packet of a ULPFEC group (RFC 5109 §9).
 *
 *  Parses @p repair_payload (the full RTP payload of the repair packet),
 *  XORs the received @p group members' protected bit strings with the FEC
 *  header to reconstruct the missing member's RTP header fields, and XORs
 *  their payloads with the repair payload to reconstruct its bytes after
 *  the 12-byte RTP header.
 *
 *  @param repair_payload  The full RTP payload of the repair packet.
 *  @param group           The group members the receiver *did* receive
 *                         (any order; members outside the mask are
 *                         ignored).
 *  @return The recovered media packet (owned payload), or a failure when
 *          the repair payload is malformed (`ProtocolError`) or when
 *          zero or more than one member is missing (`NotFound`). */
NIMRTC_API_STABLE core::Result<plugins::FecRecoveredPacket>
recover_ulpfec(core::ByteSpan repair_payload,
               std::span<const plugins::FecMediaPacket> group) noexcept;

// ---------------------------------------------------------------------------
// FlexFEC (RFC 8627, F=0 flexible mask)
// ---------------------------------------------------------------------------

/** Build the FlexFEC repair packet that protects @p group (RFC 8627 §6.2).
 *
 *  The repair payload carries the 13-octet FEC header (for one source
 *  SSRC) and the XOR of the media packets' bytes after the 12-byte RTP
 *  header, padded to the longest member with zero octets.  The FEC
 *  header's recovery fields are the XOR of the members' bit strings,
 *  which for FlexFEC order the fields as first 16 RTP-header bits,
 *  length, then timestamp (RFC 8627 §6.2); the returned packet's
 *  timestamp is the member with the highest sequence number (deterministic,
 *  as for ULPFEC).
 *
 *  @param group  The media packets the repair packet protects, in any
 *                order, all from one SSRC, with sequence numbers within
 *                the scheme's mask span (0..14 from the lowest).
 *  @return The repair packet (owned payload), or a failure when the
 *          group is empty, mixes SSRCs, or spans more than 15 sequence
 *          numbers. */
NIMRTC_API_STABLE core::Result<plugins::FecRepairPacket>
build_flexfec_repair(std::span<const plugins::FecMediaPacket> group) noexcept;

/** Recover the one missing media packet of a FlexFEC group (RFC 8627
 *  §6.3).
 *
 *  Parses @p repair_payload (the full RTP payload of the repair packet),
 *  XORs the received @p group members' protected bit strings with the FEC
 *  header to reconstruct the missing member's RTP header fields, and XORs
 *  their payloads with the repair payload to reconstruct its bytes after
 *  the 12-byte RTP header.
 *
 *  @param repair_payload  The full RTP payload of the repair packet.
 *  @param group           The group members the receiver *did* receive
 *                         (any order; members outside the mask are
 *                         ignored).
 *  @return The recovered media packet (owned payload), or a failure when
 *          the repair payload is malformed (`ProtocolError`), carries a
 *          multi-SSRC k>0 mask this implementation does not decode
 *          (`ProtocolError`), or when zero or more than one member is
 *          missing (`NotFound`). */
NIMRTC_API_STABLE core::Result<plugins::FecRecoveredPacket>
recover_flexfec(core::ByteSpan repair_payload,
                std::span<const plugins::FecMediaPacket> group) noexcept;

// ---------------------------------------------------------------------------
// Registration
// ---------------------------------------------------------------------------

/** Force the fec module's static registrars into the binary.
 *
 *  The "ulpfec" and "flexfec" factories are registered by static
 *  initialisers in `fec_codec.cpp` (Q1-a — the same MSVC-linker quirk R1
 *  documents for "red").  Referencing this entry point pulls that TU into
 *  the executable, so both scheme ids resolve through
 *  `plugins::resolve_redundancy_codec()`; the function itself does nothing.
 *  Hosts / tests that drive FEC through the seam must call it once at
 *  startup (the documented "call the module-specific entry point directly"
 *  pattern, registry.hpp). */
NIMRTC_API_STABLE void register_default_plugins() noexcept;

} // namespace nimrtc::fec
