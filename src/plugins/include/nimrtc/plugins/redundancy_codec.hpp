/**
 * @file nimrtc/plugins/redundancy_codec.hpp
 * @brief IRedundancyCodec — the redundancy/FEC payload-format seam.
 *
 * `docs/plan/v1.4x-loss-layers-plan.md` R1 (RED) and R2 (FEC) — the
 * redundancy and FEC slices.
 *
 * ## Why this seam exists
 *
 * The seam is the *only* place the engine matches a scheme name.  Both
 * families of loss repair are payload formats, not transports, so both
 * ends have to agree on them byte-for-byte and each is implemented in
 * exactly one module, reached by the engine *only* through this seam
 * (Layout Invariant 4).
 *
 * - **RED** (RFC 2198, R1) — a redundant *audio* encoding: one RTP
 *   packet carries one **primary** block plus zero or more older
 *   encodings of the same media, so a receiver that lost a packet can
 *   reconstruct it from a later one.
 * - **FEC** (RFC 5109 "ULPFEC" / RFC 8627 "FlexFEC", R2) — a *group*
 *   of media packets protected by a separate repair packet carrying
 *   their XOR.  A receiver buffers the group and recovers a lost
 *   member from the repair packet.
 *
 * The seam has two shapes of call: the per-packet RED wrap/unwrap
 * (`encode()` / `decode()`) and the per-group FEC repair
 * (`encode_fec_repair()` / `decode_fec_repair()`).  A scheme
 * implements one shape; the other shape's methods report
 * `NotImplemented` by default.
 *
 * ## Relationship to the engine
 *
 * The engine resolves the codec through the registry's **codec** slot:
 *
 *     const plugins::IRedundancyCodecFactory* f =
 *         plugins::resolve_redundancy_codec(EngineConfig::redundancy_codec_name);
 *
 * and drives it through the interface declared here.  The built-in
 * implementations live in `src/modules/redundancy/` (id "red", Q1-a)
 * and `src/modules/fec/` (ids "ulpfec" and "flexfec"); the engine never
 * includes those modules' headers.
 *
 * ## Why it rides the codec slot and not a slot of its own
 *
 * The registry has typed slots for the seams that are *categories* of
 * their own (DTMF, video codec, transport, ...).  RED and FEC are not a
 * category: they are payload formats protecting ordinary media streams,
 * and they are **off by default** — with
 * `EngineConfig::redundancy_codec_name` / `fec_scheme_name` empty the
 * engine never resolves them.  A new typed slot would register an empty
 * category for the whole library to carry; the codec slot is already
 * there, so the schemes register through it and
 * `resolve_redundancy_codec()` casts the resolved factory back (Q1-a).
 *
 * ## Instance ownership
 *
 * A redundancy codec is **stateless**: its methods are pure functions
 * of their inputs.  The factory therefore owns a single instance and
 * hands it out *borrowed* (`create()`), and the caller must not delete
 * it — unlike `ICodecFactory::create(CodecConfig)`, which hands out an
 * owned instance the caller must delete.  That is why
 * `IRedundancyCodecFactory` has its own `create()` and its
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
#include <vector>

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
// FEC value types (v1.4 R2 — ULPFEC / FlexFEC)
// ---------------------------------------------------------------------------
//
// FEC protects a *group* of media packets with a separate repair packet
// that carries their XOR (RFC 5109 §8, RFC 8627 §6.2), rather than
// wrapping each media packet the way RED does.  The three value types
// below are the group vocabulary the seam speaks: what a media packet
// contributes, what the sender puts on the wire, and what the receiver
// recovers.

/** One media packet that a FEC group protects (v1.4 R2).
 *
 *  `payload` is **everything after the fixed 12-byte RTP header** — the
 *  CSRC list, the header extension, the media payload and the RTP
 *  padding, if present (RFC 5109 §8.2 / RFC 8627 §6.2 both XOR from the
 *  octet after the SSRC field).  Its size is therefore the "media packet
 *  length minus 12" both specs XOR into the length-recovery field.
 *
 *  The view is non-owning: it is valid only for the duration of the call
 *  that received it. */
struct NIMRTC_API_STABLE FecMediaPacket {
    /** The media stream's SSRC (RFC 3550 §5.1). */
    std::uint32_t ssrc         = 0;
    /** The media packet's sequence number. */
    std::uint16_t seq          = 0;
    /** The media packet's payload type. */
    std::uint8_t  payload_type = 0;
    /** The media packet's RTP timestamp. */
    std::uint32_t timestamp    = 0;
    /** The media packet's marker bit (RFC 5109 §7.3's M recovery). */
    bool          marker       = false;
    /** The RTP header's padding bit (P recovery, RFC 5109 §7.3). */
    bool          padding      = false;
    /** The RTP header's extension bit (the X bit — the field RFC 5109's
     *  E recovery and RFC 8627's X recovery carry). */
    bool          extension    = false;
    /** The RTP header's CSRC count (the CC recovery, RFC 5109 §7.3). */
    std::uint8_t  csrc_count   = 0;
    /** Everything after the fixed 12-byte RTP header (see above). */
    core::ByteSpan payload{};
};

/** The repair packet a FEC sender emits for one group (v1.4 R2).
 *
 *  The payload is **owned** by the codec that produced it: it carries
 *  the FEC header(s) followed by the XOR repair payload, exactly the
 *  bytes the engine places after the repair packet's RTP header.  The
 *  engine stamps the RTP header itself (the FEC payload type it derived,
 *  the repair stream's sequence number and the media SSRC), so those
 *  fields ride on the engine side; the header metadata below is what the
 *  repair RTP header and the receiver's routing need from the codec. */
struct NIMRTC_API_STABLE FecRepairPacket {
    /** The **repair stream's** SSRC — the SSRC the repair packet itself
     *  travels on.
     *
     *  It is deliberately *not* the media stream's SSRC.  The SRTP
     *  context is keyed per-(SSRC, direction) with a wildcard SSRC
     *  policy, so two streams on one SSRC share a packet-index space
     *  (RFC 3711 §3.1).  The repair's SRTP index is derived from its RTP
     *  sequence number, so a repair sharing the media SSRC would collide
     *  with the media packets' indices and be dropped by the peer as a
     *  replay.  A separate SSRC gives the repair its own session, its
     *  own index space and its own sequence numbering — the same shape
     *  the retransmission stream uses (RFC 4588 §5.2).
     *
     *  The *media* stream's SSRC is still carried by the FEC payload
     *  itself (the FEC header's SSRC recovery field, RFC 5109 §7.3), so
     *  the receiver knows which media stream the repair belongs to. */
    std::uint32_t ssrc         = 0;
    /** The repair RTP header's sequence number.
     *
     *  It belongs to the **repair stream's own** number space (see
     *  `ssrc` above), so it is drawn from a private counter and never
     *  collides with the media stream's numbers. */
    std::uint16_t seq          = 0;
    /** The repair RTP header's timestamp: the media RTP clock at the
     *  instant the repair is transmitted (RFC 5109 §7.2). */
    std::uint32_t timestamp    = 0;
    /** The full RTP payload of the repair packet: the FEC header(s) and
     *  the XOR repair payload, as built by the codec. */
    std::vector<std::uint8_t> payload{};
};

/** The media packet a FEC receiver recovered from a group (v1.4 R2).
 *
 *  `payload` is **owned** by the codec: the XOR reconstruction, which is
 *  the missing media packet's bytes after the fixed 12-byte RTP header.
 *  The receiver rebuilds the RTP header (SSRC from the group, sequence
 *  number and timestamp from the recovery) and hands the packet to the
 *  media path. */
struct NIMRTC_API_STABLE FecRecoveredPacket {
    /** The **media** stream's SSRC — the SSRC the recovered packet
     *  belongs to.
     *
     *  It is *not* the repair's SSRC: the repair travels on its own
     *  stream (see `FecRepairPacket::ssrc`), so a receiver that rebuilt
     *  the header from the repair's own header would stamp the recovered
     *  **media** packet with the repair's SSRC.  The media path routes
     *  by SSRC (one receiver per source, RFC 5956), so a recovered
     *  packet on the wrong SSRC would be routed to a stream that does
     *  not exist — the recovery would be counted and then dropped.
     *
     *  The codec fills it in from the group it was given (every member
     *  of a group shares one SSRC — a group that mixed SSRCs is
     *  rejected by `encode_fec_repair()`), so it is the *media* SSRC
     *  by construction. */
    std::uint32_t ssrc        = 0;
    /** The recovered packet's sequence number (the one the group was
     *  missing). */
    std::uint16_t seq          = 0;
    /** The recovered packet's payload type, from the FEC header's PT
     *  recovery field. */
    std::uint8_t  payload_type = 0;
    /** The recovered packet's RTP timestamp, from the FEC header's TS
     *  recovery field. */
    std::uint32_t timestamp    = 0;
    /** The recovered packet's marker bit (the FEC header's M recovery
     *  field). */
    bool          marker       = false;
    /** The recovered bytes after the fixed 12-byte RTP header. */
    std::vector<std::uint8_t> payload{};
};

// ---------------------------------------------------------------------------
// IRedundancyCodec
// ---------------------------------------------------------------------------

/** The redundancy / FEC codec behind the seam.
 *
 *  Stateless: the RED methods and the FEC methods are pure functions of
 *  their inputs, so a single instance can be shared by every engine that
 *  uses the seam.  Thread-safety: the engine drives this from its own
 *  thread only (the thread that calls `tick()`); the interface does not
 *  promise internal locking. */
class NIMRTC_API_STABLE IRedundancyCodec : public IPlugin {
public:
    /** The negotiated MIME subtype this codec implements — "red" for the
     *  built-in RED implementation (RFC 2198 §4), "ulpfec" for the
     *  RFC 5109 implementation and "flexfec" for the RFC 8627
     *  implementation (v1.4 R2). */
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

    /** Build the repair packet that protects a group of media packets
     *  (v1.4 R2 — FEC).
     *
     *  Applies the scheme's XOR protection to the group: the FEC
     *  header's recovery fields are the XOR of the media packets'
     *  protected bit strings (RFC 5109 §8.1 / RFC 8627 §6.2) and the
     *  repair payload is the XOR of their bytes after the 12-byte RTP
     *  header, padded to the longest member.  The returned packet's
     *  payload is owned by the codec.
     *
     *  @param group  The media packets the repair packet protects, in
     *                any order (the codec derives the SN base as the
     *                lowest sequence number, RFC 5109 §7.3).
     *  @return The repair packet, or a failure when the group is empty
     *          or no member can be protected (NotImplemented for a codec
     *          that implements only the RED shape — the built-in "red"
     *          codec). */
    virtual core::Result<FecRepairPacket>
    encode_fec_repair(std::span<const FecMediaPacket> group) const noexcept {
        (void)group;
        return core::Result<FecRepairPacket>::fail(
            core::ErrorCode::NotImplemented,
            "this redundancy codec does not implement FEC repair encoding");
    }

    /** Recover the one missing media packet of a group from its repair
     *  packet (v1.4 R2 — FEC).
     *
     *  XORs the repair packet's FEC headers and payload with the group
     *  members that were received, reconstructing the single member the
     *  group's mask names but @p group does not carry.  The returned
     *  packet's payload is owned by the codec.
     *
     *  @param repair_payload  The full RTP payload of the repair packet
     *                         (the FEC header(s) followed by the XOR
     *                         repair payload).
     *  @param group           The group members the receiver *did*
     *                         receive.
     *  @return The recovered media packet, or a failure when exactly one
     *          member is not recoverable (NotImplemented for a codec
     *          that implements only the RED shape; `ProtocolError` when
     *          the repair payload is malformed; `NotFound` when zero or
     *          more than one member is missing). */
    virtual core::Result<FecRecoveredPacket>
    decode_fec_repair(core::ByteSpan repair_payload,
                      std::span<const FecMediaPacket> group) const noexcept {
        (void)repair_payload;
        (void)group;
        return core::Result<FecRecoveredPacket>::fail(
            core::ErrorCode::NotImplemented,
            "this redundancy codec does not implement FEC repair decoding");
    }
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

// ---------------------------------------------------------------------------
// The FEC scheme ids (v1.4 R2)
// ---------------------------------------------------------------------------
//
// The seam is the *only* place the engine matches a scheme name, so the
// two FEC scheme ids live here as constants and the engine refers to a
// scheme only through them — never by spelling the name itself.

/** The scheme id of the RFC 5109 XOR-mask FEC payload format. */
NIMRTC_API_STABLE inline constexpr const char* kXorMaskFecSchemeId = "ulpfec";

/** The scheme id of the RFC 8627 flexible-mask FEC payload format. */
NIMRTC_API_STABLE inline constexpr const char* kFlexibleMaskFecSchemeId = "flexfec";

/** Resolve the engine's default FEC scheme (v1.4 R2, R2-2).
 *
 *  "Default" is a *priority order*, not a negotiation: ULPFEC when the
 *  module registered it, FlexFEC otherwise, nothing when neither is
 *  linked (Q1-a — FEC is off).  Both ends share the engine's
 *  registration set, so resolving this helper on each side picks the
 *  same scheme and the derived FEC payload type lines up.
 *
 *  @return The codec of the first registered scheme in the default
 *          priority order (xor-mask, then flexible-mask), or nullptr
 *          when no FEC module is linked. */
[[nodiscard]] inline NIMRTC_API_STABLE const IRedundancyCodec*
resolve_default_fec_codec() noexcept {
    const IRedundancyCodecFactory* factory =
        resolve_redundancy_codec(kXorMaskFecSchemeId);
    if (factory == nullptr) {
        factory = resolve_redundancy_codec(kFlexibleMaskFecSchemeId);
    }
    return factory != nullptr ? factory->create() : nullptr;
}

} // namespace nimrtc::plugins
#endif // NIMRTC_PLUGINS_REDUNDANCY_CODEC_HPP
