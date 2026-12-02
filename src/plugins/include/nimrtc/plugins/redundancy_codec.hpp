/**
 * @file nimrtc/plugins/redundancy_codec.hpp
 * @brief IRedundancyCodec — the RFC 2198 (RED) payload-format seam.
 *
 * `docs/plan/v1.4x-loss-layers-plan.md` R1 — the redundancy slice.
 *
 * ## Why this seam exists
 *
 * RFC 2198 defines a *payload format* for redundant audio: a single RTP
 * packet carries one **primary** block — the media the sender is
 * committing to right now — plus zero or more **redundant** blocks,
 * which are older encodings of the same media, carried so a receiver
 * that lost a packet can reconstruct it from a later one.
 *
 * The RED framing (four-byte block headers, timestamp-offset
 * arithmetic) is a *format*, not a transport.  Both ends of a redundant
 * transmission have to agree on it byte-for-byte, so it is implemented
 * in exactly one place — the `nimrtc::redundancy` module — and reached
 * by the engine *only* through this seam (Layout Invariant 4).
 *
 * ## Relationship to the engine
 *
 * The engine resolves the codec through the registry's **codec** slot:
 *
 *     const plugins::IRedundancyCodecFactory* f =
 *         plugins::resolve_redundancy_codec(EngineConfig::redundancy_codec_name);
 *
 * and drives it through the interface declared here.  The built-in
 * implementation lives in `src/modules/redundancy/` and registers under
 * the id "red" (Q1-a); the engine never includes that module's headers.
 *
 * ## Why it rides the codec slot and not a slot of its own
 *
 * The registry has typed slots for the seams that are *categories* of
 * their own (DTMF, video codec, transport, ...).  RED is not a category:
 * it is one payload format protecting an ordinary media stream, and it
 * is **off by default** — with `EngineConfig::redundancy_codec_name`
 * empty the engine never resolves it and inbound RED packets keep
 * taking the pre-existing unknown-payload-type drop path.  A new typed
 * slot would register an empty category for the whole library to carry;
 * the codec slot is already there, so RED registers through it and
 * `resolve_redundancy_codec()` casts the resolved factory back
 * (Q1-a).
 *
 * ## Instance ownership
 *
 * A redundancy codec is **stateless**: `encode()` / `decode()` are pure
 * functions of their inputs.  The factory therefore owns a single
 * instance and hands it out *borrowed* (`create()`), and the caller
 * must not delete it — unlike `ICodecFactory::create(CodecConfig)`,
 * which hands out an owned instance the caller must delete.  That is
 * why `IRedundancyCodecFactory` has its own `create()` and its
 * `ICodecFactory::create(CodecConfig)` returns nullptr: a redundancy
 * codec has no `CodecConfig`, so the owned-instance path is a
 * non-answer by contract, and instance creation goes through
 * `IRedundancyCodecFactory::create()` only.
 */

// base.hpp must be before the include guard -- see transport.hpp for the
// rationale behind that ordering.
#include <nimrtc/core/api_version.hpp>
#include "nimrtc/plugins/base.hpp"

#ifndef NIMRTC_PLUGINS_REDUNDANCY_CODEC_HPP
#define NIMRTC_PLUGINS_REDUNDANCY_CODEC_HPP

// Stability classification: NIMRTC_API_STABLE (visual marker;
// see ADR-015 / docs/plan/v0.13-plan.md).

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

// The byte spans and the Result type the seam's encode/decode return.
// Included here (not just transitively) so the header is self-sufficient:
// a TU that includes the seam before any module header must still see
// `core::ByteSpan` and `core::Result`.
#include <nimrtc/core/bytes.hpp>
#include <nimrtc/core/error.hpp>

// The ICodecFactory base this seam's factory refines.
#include <nimrtc/plugins/codec.hpp>
// The registry the resolve helper reaches through.
#include <nimrtc/core/registry.hpp>

namespace nimrtc::plugins {

// ---------------------------------------------------------------------------
// Value types
// ---------------------------------------------------------------------------

/** One redundant block of a RED payload.
 *
 *  The primary block is represented by the separate `encode()` parameters
 *  (its timestamp offset is 0 by definition); this struct describes a
 *  *redundant* block.  The wire format's field widths are enforced by the
 *  implementation — a timestamp offset that does not fit in 14 bits or a
 *  block longer than 1023 bytes is rejected (RFC 2198 §3.1). */
struct NIMRTC_API_STABLE RedundancyBlock {
    /** The block's payload type (the encoding this block carries). */
    std::uint8_t payload_type = 0;

    /** The block's media timestamp minus the RTP header timestamp, in
     *  the media clock's units (RFC 2198 §3.1).  Must fit in 14 bits. */
    std::uint16_t timestamp_offset = 0;

    /** The block's data — an encoding of the media at that timestamp.
     *  Must be at most 1023 bytes (the 10-bit length field). */
    core::ByteSpan data{};
};

/** The result of unwrapping a RED payload: the primary block, restored.
 *
 *  The redundant blocks are validated for structure (headers and lengths
 *  must line up) but not returned — the receiver's job is to recover the
 *  primary payload, and a payload whose framing is corrupt is dropped
 *  whole, costing exactly one packet. */
struct NIMRTC_API_STABLE RedundancyDecodedPayload {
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

// ---------------------------------------------------------------------------
// IRedundancyCodec
// ---------------------------------------------------------------------------

/** The RFC 2198 redundancy codec behind the seam.
 *
 *  Stateless: `encode()` / `decode()` are pure functions of their inputs,
 *  so a single instance can be shared by every engine that uses the seam.
 *  Thread-safety: the engine drives this from its own thread only (the
 *  thread that calls `tick()`); the interface does not promise internal
 *  locking. */
class NIMRTC_API_STABLE IRedundancyCodec : public IPlugin {
public:
    /** The negotiated MIME subtype this codec implements — "red" for the
     *  built-in implementation (RFC 2198 §4). */
    virtual std::string_view scheme_id() const noexcept = 0;

    /** Wrap a primary payload plus redundant blocks in the RFC 2198 §3
     *  framing.
     *
     *  The first block header carries @p primary_payload_type and a
     *  timestamp offset of 0; the redundant blocks follow, in
     *  oldest-first or newest-first order as the sender chooses (the
     *  receiver reads each block's own timestamp offset).
     *
     *  @param out                  Destination buffer; must have room for
     *                              the full payload.
     *  @param primary_payload_type The block PT the primary block carries —
     *                              the payload type the receiver forwards the
     *                              restored payload as.
     *  @param primary_payload      The media payload being protected.
     *  @param redundant_blocks     The redundant copies.
     *  @return The number of bytes written, or a failure when the
     *          destination is too small, a redundant block's timestamp
     *          offset exceeds 14 bits, or a block exceeds the 10-bit
     *          length field.  Nothing is written on failure. */
    virtual core::Result<std::size_t>
    encode(core::MutableByteSpan out,
           std::uint8_t primary_payload_type,
           core::ByteSpan primary_payload,
           std::span<const RedundancyBlock> redundant_blocks) const
        noexcept = 0;

    /** Unwrap an RFC 2198 §3 RED payload.
     *
     *  Walks the block headers, validating each one, and returns the first
     *  (primary) block.
     *
     *  @param red_payload The RED payload (block headers + block data).
     *  @return The restored primary payload, or a failure when the payload
     *          is too short to carry a header, a block header or its data
     *          extends past the payload, the primary block's timestamp
     *          offset is non-zero, or a redundant block exceeds the 10-bit
     *          length field.  On failure the payload is dropped whole. */
    virtual core::Result<RedundancyDecodedPayload>
    decode(core::ByteSpan red_payload) const noexcept = 0;
};

// ---------------------------------------------------------------------------
// Factory
// ---------------------------------------------------------------------------

/** The factory for `IRedundancyCodec` instances.
 *
 *  Refines `plugins::ICodecFactory`: a redundancy codec has no
 *  `CodecConfig`, so the owned-instance `create(CodecConfig)` is a
 *  non-answer — it returns nullptr and instance creation goes through
 *  the borrowed `create()` below (Q1-a).  The registry's codec slot
 *  holds the factory as an `ICodecFactory*`; `resolve_redundancy_codec()`
 *  casts it back. */
class NIMRTC_API_STABLE IRedundancyCodecFactory : public ICodecFactory {
public:
    /** A redundancy codec has no `CodecConfig`.  Always returns nullptr:
     *  use the borrowed `create()` below instead. */
    ICodec* create(CodecConfig) const noexcept override = 0;

    /** The one (stateless) codec instance this factory owns, borrowed —
     *  the caller must NOT delete it. */
    virtual IRedundancyCodec* create() const noexcept = 0;
};

// ---------------------------------------------------------------------------
// Resolution
// ---------------------------------------------------------------------------

/** Resolve the redundancy-codec factory registered under @p id.
 *
 *  Resolves through the registry's codec slot and casts the result to
 *  `IRedundancyCodecFactory`.  Returns nullptr when nothing is registered
 *  under @p id.
 *
 *  @note The cast assumes whatever is registered under @p id *is* an
 *        `IRedundancyCodecFactory` — that is the contract of this seam.  A
 *        host that registers an ordinary `ICodecFactory` (not a
 *        redundancy factory) under an id resolved through this helper
 *        violates the contract. */
[[nodiscard]] inline NIMRTC_API_STABLE const IRedundancyCodecFactory*
resolve_redundancy_codec(std::string_view id) noexcept {
    return static_cast<const IRedundancyCodecFactory*>(
        nimrtc::core::PluginRegistry::instance().get_codec(id));
}

} // namespace nimrtc::plugins
#endif // NIMRTC_PLUGINS_REDUNDANCY_CODEC_HPP
