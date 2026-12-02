/**
 * @file nimrtc/redundancy/redundancy.hpp
 * @brief The RFC 2198 RED payload format: block framing + timestamp-offset
 *        arithmetic + the SDP payload-type association.
 *
 * ## What this module is
 *
 * RFC 2198 defines a *payload format* for redundant audio: a single RTP
 * packet carries one **primary** block — the media the sender is
 * committing to right now — plus zero or more **redundant** blocks,
 * which are older encodings of the same media, carried so a receiver
 * that lost a packet can reconstruct it from a later one.
 *
 * The wire format (RFC 2198 §3.1):
 *
 * ```
 *  0                   1                   2                   3
 *  0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
 * +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
 * |F|   block PT  |  timestamp offset        |   block length    |
 * +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
 * ```
 *
 * Every block begins with the four-byte header above, followed by the
 * block's data.  The blocks appear in chronological order: the **first**
 * block is the primary (RFC 2198 §3.2 — "the first block in the packet
 * is the primary block" and its timestamp offset MUST be 0), and each
 * following block is older.  The `F` flag is 1 when another header
 * follows this block's data and 0 on the last block.
 *
 * The **timestamp offset** is the difference between the primary block's
 * timestamp — which is the RTP header's timestamp — and the redundant
 * block's own media timestamp, in the media clock's units (14 bits).
 * The **block length** is the length of the block's data in bytes,
 * *excluding* the four-byte header (10 bits, so at most 1023 bytes).
 *
 * @note A RED packet's RTP header payload type is the RED payload type;
 *       the primary block's *own* payload type lives in the block
 *       header.  Restoring the primary payload therefore means reading
 *       the block PT out of the first block header and presenting the
 *       first block's data as an ordinary media payload.
 *
 * ## What this module is NOT
 *
 * It is a **format** module, not a transport.  It does not:
 *
 *   - build or parse RTP headers (that is `nimrtc::rtp`);
 *   - decide *whether* to send redundancy (that is the sender's policy);
 *   - send or receive anything (that is the engine and the transport);
 *   - demultiplex the RED payload type from the media stream (that is
 *     the payload-type routing, which the engine owns).
 *
 * What it owns is the arithmetic that is easy to get wrong and that
 * both ends must agree on byte-for-byte: the four-byte block header,
 * the timestamp-offset field, the network byte order, and the
 * validation that a corrupt block costs exactly the one packet that
 * carried it.
 *
 * ## The SDP association (RFC 2198 §4)
 *
 * RED is negotiated as an ordinary dynamic payload type:
 *
 *   - `a=rtpmap:<pt> red/48000/2` — the RED payload type.  The clock
 *     rate and channel count are the primary media's own.
 *   - `a=fmtp:<pt> <primary-pt>/<primary-pt>` — the **associated
 *     payload type**: how the receiver knows which stream the RED
 *     packets belong to.  The fmtp body is a slash-separated list of
 *     the payload types that may appear in the blocks; the *last*
 *     entry is the primary block's payload type.
 *
 * The SDP parse / write helpers themselves live in `nimrtc::sdp`
 * (`src/modules/sdp/`) because the write-set keeps SDP vocabulary in
 * the SDP module; this module only owns the wire format.
 *
 * ## Dependencies
 *
 * `nimrtc::core` only (byte spans and results).  No vendor libraries;
 * pure C++20.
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

namespace nimrtc::redundancy {

// ---------------------------------------------------------------------------
// The wire format's constants
// ---------------------------------------------------------------------------

/** The size of the RFC 2198 §3.1 block header: exactly four octets.
 *
 *  The header is a 32-bit big-endian word: F (1 bit) | block PT
 *  (7 bits) | timestamp offset (14 bits) | block length (10 bits). */
NIMRTC_API_STABLE inline constexpr std::size_t kBlockHeaderSize = 4;

/** The size of a *complete* RED payload: the primary block header plus
 *  a primary block of at least one byte.
 *
 *  A primary block whose data is empty is not a media packet worth
 *  sending, so the minimum useful RED payload is five octets. */
NIMRTC_API_STABLE inline constexpr std::size_t kMinPayloadSize =
    kBlockHeaderSize + 1;

/** The MIME subtype RFC 2198 registers for this payload format. */
NIMRTC_API_STABLE inline constexpr const char* kEncodingName = "red";

/** The clock rate of an audio RED stream.
 *
 *  RFC 2198 §4: the RED payload type is negotiated "in the same way as
 *  the payload types for the encodings that are being redundant", so the
 *  clock rate is the *primary media's* rate.  Opus — the first encoding
 *  RED protects here — runs on the 48 kHz audio clock (RFC 7587 §4.1),
 *  so 48000 is the value the `a=rtpmap:` line carries. */
NIMRTC_API_STABLE inline constexpr std::uint32_t kAudioClockRateHz = 48000;

/** The timestamp offset field is 14 bits: offsets 0..0x3FFF. */
NIMRTC_API_STABLE inline constexpr std::uint16_t kMaxTimestampOffset = 0x3FFF;

/** The block length field is 10 bits: lengths 0..0x3FF (1023) bytes. */
NIMRTC_API_STABLE inline constexpr std::size_t kMaxBlockLength = 0x3FF;

// ---------------------------------------------------------------------------
// One redundant block
// ---------------------------------------------------------------------------

/** One block of a RED payload: a payload-type / timestamp-offset pair
 *  plus the block's data.
 *
 *  The primary block is represented by the separate
 *  `build_payload()` parameters (its timestamp offset is 0 by
 *  definition); this struct describes a *redundant* block. */
struct NIMRTC_API_STABLE Block {
    /** The block's payload type (the encoding this block carries). */
    std::uint8_t payload_type = 0;

    /** The block's media timestamp minus the RTP header timestamp, in
     *  the media clock's units (RFC 2198 §3.1).  Must fit in 14 bits
     *  (0..0x3FFF). */
    std::uint16_t timestamp_offset = 0;

    /** The block's data — an encoding of the media at that timestamp.
     *  Must be at most 1023 bytes (the 10-bit length field). */
    core::ByteSpan data{};
};

// ---------------------------------------------------------------------------
// Building a RED payload
// ---------------------------------------------------------------------------

/** The size a RED payload for @p primary_payload and
 *  @p redundant_blocks would occupy. */
NIMRTC_API_STABLE constexpr std::size_t
payload_size_for(core::ByteSpan primary_payload,
                 std::span<const Block> redundant_blocks) noexcept {
    std::size_t total = kBlockHeaderSize + primary_payload.size();
    for (const Block& b : redundant_blocks) {
        total += kBlockHeaderSize + b.data.size();
    }
    return total;
}

/** Wrap a primary payload plus redundant blocks in the RFC 2198 §3
 *  framing.
 *
 *  The first block header carries the primary payload type and a
 *  timestamp offset of 0; the redundant blocks follow, in
 *  oldest-first or newest-first order as the sender chooses (the
 *  receiver reads each block's own timestamp offset).
 *
 *  @param out                 Destination buffer; must have room for
 *                             `payload_size_for(primary_payload,
 *                             redundant_blocks)` bytes.
 *  @param primary_payload_type The block PT the primary block carries —
 *                             the payload type the receiver forwards the
 *                             restored payload as.
 *  @param primary_payload     The media payload being protected.
 *  @param redundant_blocks    The redundant copies.
 *  @return The number of bytes written, or a failure when the
 *          destination is too small, a redundant block's timestamp
 *          offset exceeds 14 bits, or a block exceeds the 10-bit
 *          length field.  Nothing is written on failure. */
NIMRTC_API_STABLE core::Result<std::size_t>
build_payload(core::MutableByteSpan out,
              std::uint8_t primary_payload_type,
              core::ByteSpan primary_payload,
              std::span<const Block> redundant_blocks) noexcept;

// ---------------------------------------------------------------------------
// Parsing a RED payload
// ---------------------------------------------------------------------------

/** The result of unwrapping a RED payload: the primary block, restored.
 *
 *  The redundant blocks are validated for structure (headers and
 *  lengths must line up) but not returned — the receiver's job is to
 *  recover the primary payload, and a payload whose framing is corrupt
 *  is dropped whole, costing exactly one packet. */
struct NIMRTC_API_STABLE ParsedPayload {
    /** The primary block's payload type, restored from the first block
     *  header.  This is the payload type the media should be forwarded
     *  as. */
    std::uint8_t primary_payload_type = 0;

    /** The primary block's data — the media payload, exactly as the
     *  primary encoding carried it.  A span into the original RED
     *  payload (no copy). */
    core::ByteSpan primary_payload{};

    /** The number of blocks the packet carried (primary + redundant). */
    std::size_t block_count = 0;
};

/** Unwrap an RFC 2198 §3 RED payload.
 *
 *  Walks the block headers, validating each one, and returns the first
 *  (primary) block.
 *
 *  @param payload The RED payload (block headers + block data).
 *  @return The restored primary payload, or a failure when the payload
 *          is too short to carry a header, a block header or its data
 *          extends past the payload, the primary block's timestamp
 *          offset is non-zero, or a redundant block exceeds the 10-bit
 *          length field.  On failure the payload is dropped whole. */
NIMRTC_API_STABLE core::Result<ParsedPayload>
parse_payload(core::ByteSpan payload) noexcept;

} // namespace nimrtc::redundancy
