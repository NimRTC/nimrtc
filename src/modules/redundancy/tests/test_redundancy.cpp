/**
 * @file src/modules/redundancy/tests/test_redundancy.cpp
 * @brief The RFC 2198 RED payload format: block framing + timestamp-offset
 *        arithmetic.
 *
 * ## What is pinned here
 *
 * The framing is the one thing both ends of a redundant transmission have
 * to agree on byte-for-byte, so the tests are written against the
 * *normative text* (RFC 2198 §3.1 / §3.2) rather than against the
 * implementation:
 *
 *   "The payload of an RTP packet consists of one or more blocks.  The
 *    first block ... is the primary block."
 *
 *   "The timestamp offset for the first block is 0."
 *
 * and the block header:
 *
 *   "F: 1 bit — First bit in header indicates whether another header
 *    block follows ...  block PT: 7 bits — RTP payload type for this
 *    block.  timestamp offset: 14 bits ...  block length: 10 bits —
 *    length in bytes of the corresponding data block excluding the
 *    4-byte header."
 *
 * The negative control the slice depends on — a corrupt redundant block
 * costs exactly one packet — is pinned here as a parse failure: a payload
 * whose block lengths do not line up yields no primary payload at all.
 */

#include <gtest/gtest.h>

#include <nimrtc/redundancy/redundancy.hpp>

#include <cstdint>
#include <vector>

namespace {

using nimrtc::core::ByteSpan;
using nimrtc::core::MutableByteSpan;

using nimrtc::redundancy::Block;

/// A byte span over a std::vector, for the builder's output.
MutableByteSpan mutable_span(std::vector<std::uint8_t>& v) {
    return MutableByteSpan{v.data(), v.size()};
}

ByteSpan const_span(const std::vector<std::uint8_t>& v) {
    return ByteSpan{v.data(), v.size()};
}

// ---------------------------------------------------------------------------
// The block header is four octets
// ---------------------------------------------------------------------------

TEST(redundancy_format, the_block_header_is_four_octets) {
    EXPECT_EQ(nimrtc::redundancy::kBlockHeaderSize, 4u);
    EXPECT_EQ(nimrtc::redundancy::kMinPayloadSize, 5u);
    EXPECT_STREQ(nimrtc::redundancy::kEncodingName, "red");
}

TEST(redundancy_format, the_field_widths_are_the_rfc_ones) {
    // 14-bit timestamp offset, 10-bit block length.
    EXPECT_EQ(nimrtc::redundancy::kMaxTimestampOffset, 0x3FFFu);
    EXPECT_EQ(nimrtc::redundancy::kMaxBlockLength, 0x3FFu);
}

// ---------------------------------------------------------------------------
// Building: the primary block comes first with a zero timestamp offset
// ---------------------------------------------------------------------------

TEST(redundancy_format, a_single_primary_block_is_one_header_plus_the_data) {
    const std::vector<std::uint8_t> primary{0xAA, 0xBB, 0xCC};

    std::vector<std::uint8_t> out(nimrtc::redundancy::payload_size_for(
        const_span(primary), {}));
    const auto written = nimrtc::redundancy::build_payload(
        mutable_span(out), /*primary_payload_type=*/111,
        const_span(primary), {});
    ASSERT_TRUE(written.ok());
    ASSERT_EQ(written.value(), out.size());
    ASSERT_EQ(written.value(), 7u);

    // Byte 0: F=0 (last block), block PT=111 (0x6F).
    EXPECT_EQ(out[0], 0x6Fu);
    // Bytes 1-2: timestamp offset 0.
    EXPECT_EQ(out[1], 0x00u);
    EXPECT_EQ(out[2], 0x00u);
    // Byte 3: block length 3.
    EXPECT_EQ(out[3], 0x03u);
    // Then the primary data, verbatim.
    EXPECT_EQ(out[4], 0xAAu);
    EXPECT_EQ(out[5], 0xBBu);
    EXPECT_EQ(out[6], 0xCCu);
}

TEST(redundancy_format, a_redundant_block_carries_its_own_header) {
    const std::vector<std::uint8_t> primary{0x01, 0x02};
    const std::vector<std::uint8_t> redundant{0x03, 0x04, 0x05};
    const Block blocks[] = {
        {/*payload_type=*/111, /*timestamp_offset=*/0x1234,
         const_span(redundant)},
    };

    std::vector<std::uint8_t> out(nimrtc::redundancy::payload_size_for(
        const_span(primary), blocks));
    const auto written = nimrtc::redundancy::build_payload(
        mutable_span(out), 111, const_span(primary), blocks);
    ASSERT_TRUE(written.ok());
    ASSERT_EQ(written.value(), out.size());
    ASSERT_EQ(written.value(), 13u);  // 4 + 2 + 4 + 3

    // Primary block header: F=1 (another block follows), PT 111.
    EXPECT_EQ(out[0], 0x80u | 0x6Fu);
    EXPECT_EQ(out[1], 0x00u);  // offset 0
    EXPECT_EQ(out[2], 0x00u);  // length 2 -> high bits 0
    EXPECT_EQ(out[3], 0x02u);  // length 2
    EXPECT_EQ(out[4], 0x01u);  // primary data
    EXPECT_EQ(out[5], 0x02u);

    // Redundant block header at offset 6: F=0, PT 111, offset 0x1234.
    EXPECT_EQ(out[6], 0x6Fu);
    // offset 0x1234: byte1 = 0x1234 >> 6 = 0x48, byte2 = (0x1234 & 0x3F)<<2
    // | (3>>8) = 0x34<<2 | 0 = 0xD0.
    EXPECT_EQ(out[7], 0x48u);
    EXPECT_EQ(out[8], 0xD0u);
    EXPECT_EQ(out[9], 0x03u);  // length 3
    EXPECT_EQ(out[10], 0x03u);  // redundant data
    EXPECT_EQ(out[11], 0x04u);
    EXPECT_EQ(out[12], 0x05u);
}

// ---------------------------------------------------------------------------
// The round trip
// ---------------------------------------------------------------------------

TEST(redundancy_format, the_round_trip_restores_the_primary) {
    const std::vector<std::uint8_t> primary{0xDE, 0xAD, 0xBE, 0xEF};
    const std::vector<std::uint8_t> r1{0x11};
    const std::vector<std::uint8_t> r2{0x22, 0x33};
    const Block blocks[] = {
        {111, 0x0100, const_span(r1)},
        {111, 0x0200, const_span(r2)},
    };

    std::vector<std::uint8_t> out(nimrtc::redundancy::payload_size_for(
        const_span(primary), blocks));
    ASSERT_TRUE(nimrtc::redundancy::build_payload(
                    mutable_span(out), 111, const_span(primary), blocks)
                    .ok());

    const auto parsed = nimrtc::redundancy::parse_payload(const_span(out));
    ASSERT_TRUE(parsed.ok());
    EXPECT_EQ(parsed.value().primary_payload_type, 111u);
    EXPECT_EQ(parsed.value().block_count, 3u);
    ASSERT_EQ(parsed.value().primary_payload.size(), primary.size());
    for (std::size_t i = 0; i < primary.size(); ++i) {
        EXPECT_EQ(parsed.value().primary_payload[i], primary[i]);
    }
}

TEST(redundancy_format, the_round_trip_preserves_the_primary_payload_type) {
    const std::vector<std::uint8_t> primary{0xAB};
    std::vector<std::uint8_t> out(nimrtc::redundancy::payload_size_for(
        const_span(primary), {}));
    ASSERT_TRUE(nimrtc::redundancy::build_payload(
                    mutable_span(out), 96, const_span(primary), {})
                    .ok());
    const auto parsed = nimrtc::redundancy::parse_payload(const_span(out));
    ASSERT_TRUE(parsed.ok());
    EXPECT_EQ(parsed.value().primary_payload_type, 96u);
}

TEST(redundancy_format, the_round_trip_survives_an_empty_primary_payload) {
    // A zero-length primary block is degenerate but must not corrupt the
    // framing: the header still round-trips.
    const std::vector<std::uint8_t> primary;
    std::vector<std::uint8_t> out(nimrtc::redundancy::payload_size_for(
        const_span(primary), {}));
    ASSERT_TRUE(nimrtc::redundancy::build_payload(
                    mutable_span(out), 111, const_span(primary), {})
                    .ok());
    const auto parsed = nimrtc::redundancy::parse_payload(const_span(out));
    ASSERT_TRUE(parsed.ok());
    EXPECT_TRUE(parsed.value().primary_payload.empty());
}

// ---------------------------------------------------------------------------
// The builder's bounds
// ---------------------------------------------------------------------------

TEST(redundancy_format, the_builder_refuses_a_buffer_that_is_too_small) {
    const std::vector<std::uint8_t> primary{0x01, 0x02, 0x03};
    std::vector<std::uint8_t> out(nimrtc::redundancy::payload_size_for(
                                      const_span(primary), {}) -
                                  1);
    const auto written = nimrtc::redundancy::build_payload(
        mutable_span(out), 111, const_span(primary), {});
    EXPECT_FALSE(written.ok());
    EXPECT_EQ(written.error().code(), nimrtc::core::ErrorCode::BufferTooSmall);
}

TEST(redundancy_format, the_builder_refuses_a_block_that_exceeds_10_bits) {
    // A block longer than 1023 bytes cannot be framed by the 10-bit
    // length field (RFC 2198 §3.1).
    std::vector<std::uint8_t> primary(1024, 0xAA);
    std::vector<std::uint8_t> out(1024 + 4);
    EXPECT_FALSE(nimrtc::redundancy::build_payload(
                     mutable_span(out), 111, const_span(primary), {})
                     .ok());
}

TEST(redundancy_format, the_builder_refuses_an_offset_that_exceeds_14_bits) {
    const std::vector<std::uint8_t> primary{0x01};
    const std::vector<std::uint8_t> redundant{0x02};
    const Block blocks[] = {{111, 0x4000, const_span(redundant)}};  // > 0x3FFF
    std::vector<std::uint8_t> out(nimrtc::redundancy::payload_size_for(
        const_span(primary), blocks));
    EXPECT_FALSE(nimrtc::redundancy::build_payload(
                     mutable_span(out), 111, const_span(primary), blocks)
                     .ok());
}

// ---------------------------------------------------------------------------
// The parser's bounds
// ---------------------------------------------------------------------------

TEST(redundancy_format, the_parser_rejects_a_payload_shorter_than_a_header) {
    const std::vector<std::uint8_t> too_short{0x6F, 0x00, 0x00};
    const auto parsed = nimrtc::redundancy::parse_payload(const_span(too_short));
    EXPECT_FALSE(parsed.ok());
    EXPECT_EQ(parsed.error().code(), nimrtc::core::ErrorCode::ProtocolError);

    const std::vector<std::uint8_t> empty;
    EXPECT_FALSE(nimrtc::redundancy::parse_payload(const_span(empty)).ok());
}

TEST(redundancy_format, the_parser_rejects_a_block_data_that_overruns) {
    // The primary header claims a 10-byte block but only 2 bytes follow.
    const std::vector<std::uint8_t> bad{
        0x6F, 0x00, 0x00, 0x0A,  // primary header, length 10
        0x01, 0x02,              // only 2 bytes of data
    };
    const auto parsed = nimrtc::redundancy::parse_payload(const_span(bad));
    EXPECT_FALSE(parsed.ok());
    EXPECT_EQ(parsed.error().code(), nimrtc::core::ErrorCode::ProtocolError);
}

TEST(redundancy_format, the_parser_rejects_a_corrupt_redundant_block) {
    // The primary block is intact; the *redundant* block's header claims a
    // 100-byte block when only 3 bytes remain.  This is the negative
    // control of the slice: the whole packet is dropped — the intact
    // primary does NOT leak out as a second media packet.
    const std::vector<std::uint8_t> bad{
        0x80 | 0x6F, 0x00, 0x00, 0x01,  // primary: F=1, PT 111, len 1
        0xAA,                            // primary data
        0x6F, 0x04, 0x00, 0x64,          // redundant: PT 111, len 100
        0x01, 0x02, 0x03,                // only 3 bytes of data
    };
    const auto parsed = nimrtc::redundancy::parse_payload(const_span(bad));
    EXPECT_FALSE(parsed.ok());
}

TEST(redundancy_format, the_parser_rejects_a_primary_block_with_a_nonzero_offset) {
    // RFC 2198 §3.2: the first block's timestamp offset MUST be 0.
    const std::vector<std::uint8_t> bad{
        0x6F, 0x10, 0x00, 0x01,  // PT 111, offset 0x400 (!), len 1
        0xAA,
    };
    const auto parsed = nimrtc::redundancy::parse_payload(const_span(bad));
    EXPECT_FALSE(parsed.ok());
}

TEST(redundancy_format, the_parser_rejects_a_missing_last_block_header) {
    // The primary header says another block follows (F=1) but the payload
    // ends after the primary data — no redundant header to find.
    const std::vector<std::uint8_t> bad{
        0x80 | 0x6F, 0x00, 0x00, 0x01,  // primary: F=1, len 1
        0xAA,
    };
    const auto parsed = nimrtc::redundancy::parse_payload(const_span(bad));
    EXPECT_FALSE(parsed.ok());
}

} // anonymous namespace
