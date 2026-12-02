/**
 * @file src/modules/redundancy/src/redundancy.cpp
 * @brief The RFC 2198 §3 RED payload format + the `plugins::IRedundancyCodec`
 *        implementation registered under id "red".
 *
 * The whole format is small, and that is the point: the two ends of a
 * redundant transmission have to agree on it byte-for-byte, so there is
 * exactly one implementation of it in the tree and both sides use it.
 *
 * The normative text (RFC 2198 §3.1):
 *
 *   "The payload of an RTP packet consists of one or more blocks.  The
 *    first block ... is the primary block ...  Each block consists of a
 *    four-byte header followed by the data of the block."
 *
 * and §3.2:
 *
 *   "The first block in the packet is the primary block ...  The
 *    timestamp offset for the first block is 0."
 */

#include <nimrtc/redundancy/redundancy.hpp>

#include <cstring>
#include <string>
#include <vector>

#include <nimrtc/plugins/redundancy_codec.hpp>

namespace nimrtc::redundancy {

namespace {

/** Write one RFC 2198 §3.1 block header into `out` (four bytes).
 *
 *  The header is a 32-bit big-endian word:
 *    F (1 bit) | block PT (7 bits) | timestamp offset (14 bits) |
 *    block length (10 bits). */
void write_block_header(core::MutableByteSpan out,
                        bool has_more,
                        std::uint8_t block_pt,
                        std::uint16_t timestamp_offset,
                        std::size_t block_length) noexcept {
    const std::uint32_t value =
        (static_cast<std::uint32_t>(has_more ? 1u : 0u) << 31) |
        (static_cast<std::uint32_t>(block_pt & 0x7Fu) << 24) |
        (static_cast<std::uint32_t>(timestamp_offset & kMaxTimestampOffset)
         << 10) |
        (static_cast<std::uint32_t>(block_length & kMaxBlockLength));
    out[0] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
    out[1] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    out[2] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    out[3] = static_cast<std::uint8_t>(value & 0xFFu);
}

/** Append one block (header + data) to `out`, advancing `pos`. */
void append_block(core::MutableByteSpan out,
                  std::size_t& pos,
                  bool has_more,
                  std::uint8_t block_pt,
                  std::uint16_t timestamp_offset,
                  core::ByteSpan data) noexcept {
    write_block_header(out.subspan(pos, kBlockHeaderSize), has_more,
                       block_pt, timestamp_offset, data.size());
    pos += kBlockHeaderSize;
    if (!data.empty()) {
        std::memcpy(out.data() + pos, data.data(), data.size());
    }
    pos += data.size();
}

} // anonymous namespace

// ---------------------------------------------------------------------------
// Building a RED payload
// ---------------------------------------------------------------------------

core::Result<std::size_t>
build_payload(core::MutableByteSpan out,
              std::uint8_t primary_payload_type,
              core::ByteSpan primary_payload,
              std::span<const Block> redundant_blocks) noexcept {
    if (primary_payload.size() > kMaxBlockLength) {
        return core::Result<std::size_t>::fail(
            core::ErrorCode::InvalidArgument,
            "red: the primary block is longer than the 10-bit length "
            "field allows (" +
                std::to_string(primary_payload.size()) + " bytes)");
    }
    for (const Block& b : redundant_blocks) {
        if (b.timestamp_offset > kMaxTimestampOffset) {
            return core::Result<std::size_t>::fail(
                core::ErrorCode::InvalidArgument,
                "red: a redundant block's timestamp offset does not fit "
                "the 14-bit field");
        }
        if (b.data.size() > kMaxBlockLength) {
            return core::Result<std::size_t>::fail(
                core::ErrorCode::InvalidArgument,
                "red: a redundant block is longer than the 10-bit length "
                "field allows (" +
                    std::to_string(b.data.size()) + " bytes)");
        }
    }

    const std::size_t needed = payload_size_for(primary_payload, redundant_blocks);
    if (out.size() < needed) {
        return core::Result<std::size_t>::fail(
            core::ErrorCode::BufferTooSmall,
            "red: the destination buffer is too small (" +
                std::to_string(out.size()) + " < " + std::to_string(needed) +
                ")");
    }

    std::size_t pos = 0;
    append_block(out, pos, /*has_more=*/!redundant_blocks.empty(),
                 primary_payload_type, /*timestamp_offset=*/0,
                 primary_payload);
    for (std::size_t i = 0; i < redundant_blocks.size(); ++i) {
        append_block(out, pos,
                     /*has_more=*/i + 1 < redundant_blocks.size(),
                     redundant_blocks[i].payload_type,
                     redundant_blocks[i].timestamp_offset,
                     redundant_blocks[i].data);
    }
    return core::Result<std::size_t>::ok(needed);
}

// ---------------------------------------------------------------------------
// Parsing a RED payload
// ---------------------------------------------------------------------------

core::Result<ParsedPayload>
parse_payload(core::ByteSpan payload) noexcept {
    std::size_t pos = 0;
    std::size_t block_count = 0;
    std::uint8_t primary_payload_type = 0;
    core::ByteSpan primary_payload{};

    while (true) {
        if (payload.size() - pos < kBlockHeaderSize) {
            return core::Result<ParsedPayload>::fail(
                core::ErrorCode::ProtocolError,
                "red: a block header extends past the payload (" +
                    std::to_string(payload.size()) + " bytes)");
        }
        const bool has_more = (payload[pos] & 0x80u) != 0;
        const std::uint8_t block_pt = payload[pos] & 0x7Fu;
        const std::uint16_t timestamp_offset = static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(payload[pos + 1]) << 6) |
            (static_cast<std::uint16_t>(payload[pos + 2]) >> 2));
        const std::size_t block_length =
            (static_cast<std::size_t>(payload[pos + 2] & 0x03u) << 8) |
            static_cast<std::size_t>(payload[pos + 3]);
        pos += kBlockHeaderSize;

        if (payload.size() - pos < block_length) {
            return core::Result<ParsedPayload>::fail(
                core::ErrorCode::ProtocolError,
                "red: a block's data extends past the payload (block " +
                    std::to_string(block_count) + ", length " +
                    std::to_string(block_length) + ")");
        }

        if (block_count == 0) {
            // RFC 2198 §3.2: the first block is the primary and its
            // timestamp offset MUST be 0 — the RTP header timestamp is
            // the primary block's timestamp.
            if (timestamp_offset != 0) {
                return core::Result<ParsedPayload>::fail(
                    core::ErrorCode::ProtocolError,
                    "red: the primary block has a non-zero timestamp "
                    "offset");
            }
            primary_payload_type = block_pt;
            primary_payload = payload.subspan(pos, block_length);
        }
        pos += block_length;
        ++block_count;
        if (!has_more) break;
    }

    ParsedPayload out;
    out.primary_payload_type = primary_payload_type;
    out.primary_payload = primary_payload;
    out.block_count = block_count;
    return core::Result<ParsedPayload>::ok(out);
}

} // namespace nimrtc::redundancy

// ---------------------------------------------------------------------------
// The plugins::IRedundancyCodec implementation (id "red")
// ---------------------------------------------------------------------------

namespace nimrtc::plugins {

namespace {

/** The RFC 2198 codec behind the `plugins::IRedundancyCodec` seam.
 *
 *  Stateless: `encode()` / `decode()` are pure functions of their
 *  inputs, so a single instance is shared by every engine that uses the
 *  seam.  The factory owns the one instance and hands it out borrowed. */
class RedundancyCodec : public IRedundancyCodec {
public:
    // IPlugin ----------------------------------------------------------
    const char* name() const noexcept override {
        return "NimRTC-RED-RFC2198";
    }
    plugins::Status open() noexcept override {
        // The codec is stateless — there is nothing to allocate.  The
        // open phase exists because the plugin lifecycle demands it.
        return plugins::kOk;
    }
    void close() noexcept override {
        // Nothing to release.
    }

    // IRedundancyCodec -------------------------------------------------
    std::string_view scheme_id() const noexcept override {
        return nimrtc::redundancy::kEncodingName;
    }

    core::Result<std::size_t>
    encode(core::MutableByteSpan out,
           std::uint8_t primary_payload_type,
           core::ByteSpan primary_payload,
           std::span<const RedundancyBlock> redundant_blocks) const noexcept
        override {
        // The seam's block vocabulary and the module's are the same
        // shape; re-frame without copying the data spans.
        std::vector<nimrtc::redundancy::Block> blocks;
        blocks.reserve(redundant_blocks.size());
        for (const RedundancyBlock& b : redundant_blocks) {
            blocks.push_back(nimrtc::redundancy::Block{
                b.payload_type, b.timestamp_offset, b.data});
        }
        return nimrtc::redundancy::build_payload(
            out, primary_payload_type, primary_payload, blocks);
    }

    core::Result<RedundancyDecodedPayload>
    decode(core::ByteSpan red_payload) const noexcept override {
        const auto parsed = nimrtc::redundancy::parse_payload(red_payload);
        if (!parsed.ok()) {
            return core::Result<RedundancyDecodedPayload>::fail(parsed.error());
        }
        RedundancyDecodedPayload out;
        out.primary_payload_type = parsed.value().primary_payload_type;
        out.primary_payload = parsed.value().primary_payload;
        out.block_count = parsed.value().block_count;
        return core::Result<RedundancyDecodedPayload>::ok(out);
    }
};

/** The factory the engine resolves through `resolve_redundancy_codec()`.
 *
 *  Owns the one (stateless) codec instance and hands it out borrowed —
 *  the caller must not delete it. */
class RedundancyCodecFactory : public IRedundancyCodecFactory {
public:
    std::string_view id() const noexcept override { return "red"; }
    std::string_view display_name() const noexcept override {
        return "RFC 2198 RED redundancy";
    }

    // Q1-a: a redundancy codec has no CodecConfig — the owned-instance
    // path is a non-answer.
    ICodec* create(CodecConfig) const noexcept override { return nullptr; }

    IRedundancyCodec* create() const noexcept override {
        return &codec_;
    }

private:
    // `create()` is const — the factory is resolved and handed out through
    // the registry as a const pointer — yet it returns the codec borrowed,
    // so the one (stateless) instance must be mutable.
    mutable RedundancyCodec codec_;
};

RedundancyCodecFactory g_redundancy_codec_factory;

} // anonymous namespace

} // namespace nimrtc::plugins

// Q1-a: registered through the plain codec registry slot.  The factory
// implements `plugins::ICodecFactory` too (its `create(CodecConfig)` is
// nullptr — a redundancy codec has no `CodecConfig`), so
// `core::PluginRegistry::get_codec("red")` resolves it and
// `plugins::resolve_redundancy_codec()` casts it back.
NIMRTC_REGISTER_CODEC(red, &nimrtc::plugins::g_redundancy_codec_factory);
