// modules/rtp/tests/test_rtp.cpp
// =============================================================================
// RTP module tests — covers data-structure invariants, parser/builder
// round-trips, error paths, and the RFC 3550 / RFC 5285 fixtures.
// =============================================================================

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

#include <nimrtc/core/bytes.hpp>
#include <nimrtc/core/error.hpp>
#include <nimrtc/rtp/packet.hpp>

namespace {

using namespace nimrtc::rtp;
using nimrtc::core::ByteSpan;
using nimrtc::core::ErrorCode;
using nimrtc::core::Result;

namespace bspan {

// Build a ByteSpan from an initializer-list of bytes (tests only).
inline ByteSpan of(std::initializer_list<std::uint8_t> il) {
    static std::vector<std::uint8_t> storage;  // single-threaded test, OK
    storage.assign(il);
    return ByteSpan{storage.data(), storage.size()};
}

}  // namespace bspan

// -----------------------------------------------------------------------------
// PacketView — default construction
// -----------------------------------------------------------------------------
TEST(RtpPacketView, DefaultConstructsToZero) {
    PacketView pv;
    EXPECT_EQ(pv.ssrc, 0u);
    EXPECT_EQ(pv.seq, 0u);
    EXPECT_EQ(pv.timestamp, 0u);
    EXPECT_EQ(pv.payload_type, 0u);
    EXPECT_FALSE(pv.marker);
    EXPECT_TRUE(pv.csrc.empty());
    EXPECT_FALSE(pv.extension.has_value());
    EXPECT_TRUE(pv.extmap_uri.empty());
    EXPECT_FALSE(pv.arrival.has_value());
}

// -----------------------------------------------------------------------------
// PacketBuilder — fluent setter chain
// -----------------------------------------------------------------------------
TEST(RtpPacketBuilder, FluentSetters) {
    PacketBuilder b;
    auto& ref = b.set_ssrc(0x12345678)
                    .set_seq(42)
                    .set_timestamp(0xDEADBEEF)
                    .set_payload_type(96)
                    .set_marker(true);

    // Chain returns self.
    EXPECT_EQ(&ref, &b);

    // Values are stored.
    EXPECT_EQ(b.compute_size(), 12u);  // fixed header only
}

TEST(RtpPacketBuilder, ComputeSizeAccountsForAllFields) {
    PacketBuilder b;
    b.set_ssrc(0xCAFEBABE)
        .set_seq(7)
        .set_timestamp(12345)
        .set_payload_type(96)
        .add_csrc(0x11111111)
        .add_csrc(0x22222222)
        .set_extension(0xBEDE, bspan::of({1, 2, 3, 4}))    // 4 bytes → +8 (header + 1 word)
        .set_payload(bspan::of({'a', 'b', 'c'}))
        .set_padding(4);                       // 4 padding-data bytes + 1 count byte

    // 12 (fixed) + 8 (csrc) + 8 (ext header + 1 word) + 3 (payload) + 5 (pad+count) = 36
    EXPECT_EQ(b.compute_size(), 36u);
}

TEST(RtpPacketBuilder, ResetClearsState) {
    PacketBuilder b;
    b.set_ssrc(1).set_seq(2).set_timestamp(3).set_payload_type(96);
    b.reset();
    EXPECT_EQ(b.compute_size(), 12u);  // back to fixed header only
}

// -----------------------------------------------------------------------------
// Seq helpers
// -----------------------------------------------------------------------------
TEST(RtpSeqHelpers, SeqIsNewer) {
    EXPECT_TRUE(seq_is_newer(5, 4));
    EXPECT_TRUE(seq_is_newer(0, 65535));   // wrap-around
    EXPECT_FALSE(seq_is_newer(4, 5));
    EXPECT_FALSE(seq_is_newer(100, 100));
}

TEST(RtpSeqHelpers, SeqDistance) {
    // Forward distance
    EXPECT_EQ(seq_distance(5, 3), 2u);
    // Wrap-around: 0->65535 means distance 1
    EXPECT_EQ(seq_distance(0, 65535), 1u);
    // Same → 0
    EXPECT_EQ(seq_distance(42, 42), 0u);
}

// -----------------------------------------------------------------------------
// RTCP enums
// -----------------------------------------------------------------------------
TEST(RtcpTypes, EnumValuesMatchRfc3550) {
    EXPECT_EQ(static_cast<std::uint8_t>(RtcpType::SR), 200u);
    EXPECT_EQ(static_cast<std::uint8_t>(RtcpType::RR), 201u);
    EXPECT_EQ(static_cast<std::uint8_t>(RtcpType::SDES), 202u);
    EXPECT_EQ(static_cast<std::uint8_t>(RtcpType::BYE), 203u);
    EXPECT_EQ(static_cast<std::uint8_t>(RtcpType::RTPFB), 205u);
    EXPECT_EQ(static_cast<std::uint8_t>(RtcpType::PSFB), 206u);
}

TEST(RtcpFbKind, Values) {
    EXPECT_EQ(static_cast<std::uint8_t>(RtcpFbKind::GenericNACK), 1u);
    EXPECT_EQ(static_cast<std::uint8_t>(RtcpFbKind::PLI), 6u);
    EXPECT_EQ(static_cast<std::uint8_t>(RtcpFbKind::FIR), 8u);
}

TEST(RtcpPsFbKind, RembValue) {
    EXPECT_EQ(static_cast<std::uint8_t>(RtcpPsFbKind::REMB), 15u);
}

// -----------------------------------------------------------------------------
// Parser — state (extension URI table)
// -----------------------------------------------------------------------------
TEST(RtpParser, ExtensionUriTable) {
    Parser p;
    EXPECT_EQ(p.declared_extension_uri_count(), 0u);
    EXPECT_FALSE(p.declared_extension_uri(1).has_value());

    p.declare_extension_uri(1, "urn:ietf:params:rtp-hdrext:sdes:mid");
    p.declare_extension_uri(4, "urn:ietf:params:rtp-hdrext:sdes:rtp-stream-id");

    EXPECT_EQ(p.declared_extension_uri_count(), 2u);
    ASSERT_TRUE(p.declared_extension_uri(1).has_value());
    EXPECT_EQ(*p.declared_extension_uri(1), "urn:ietf:params:rtp-hdrext:sdes:mid");
    EXPECT_FALSE(p.declared_extension_uri(99).has_value());

    p.clear_extension_uris();
    EXPECT_EQ(p.declared_extension_uri_count(), 0u);
}

// -----------------------------------------------------------------------------
// Parser — error paths
// -----------------------------------------------------------------------------
TEST(RtpParser, RejectsTooShort) {
    Parser p;
    auto r = p.parse(bspan::of({0x80, 0x00, 0x00}));  // only 3 bytes
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code(), ErrorCode::ProtocolError);
}

TEST(RtpParser, RejectsBadVersion) {
    Parser p;
    auto r = p.parse(bspan::of({
        0xC0, 0x00, 0x00, 0x01,    // version=3 (top bits = 11)
        0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x01,
    }));
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code(), ErrorCode::ProtocolError);
    EXPECT_NE(r.error().message().find("version"), std::string::npos);
}

// -----------------------------------------------------------------------------
// Parser + Builder — minimal round-trip (no extension, no padding)
// -----------------------------------------------------------------------------
TEST(RtpRoundTrip, MinimalPacket) {
    // Build a fixed 12-byte header + 4-byte payload.
    auto buf = PacketBuilder()
        .set_ssrc(0x12345678)
        .set_seq(42)
        .set_timestamp(0xDEADBEEF)
        .set_payload_type(96)
        .set_marker(true)
        .set_payload(bspan::of({'h','e','l','l','o','!'}))
        .build();
    ASSERT_EQ(buf.size(), 18u);

    Parser p;
    auto r = p.parse(ByteSpan{buf.data(), buf.size()});
    ASSERT_TRUE(r.ok()) << r.error().message();

    const auto& pv = r.value();
    EXPECT_EQ(pv.ssrc, 0x12345678u);
    EXPECT_EQ(pv.seq, 42u);
    EXPECT_EQ(pv.timestamp, 0xDEADBEEFu);
    EXPECT_EQ(pv.payload_type, 96u);
    EXPECT_TRUE(pv.marker);
    EXPECT_TRUE(pv.csrc.empty());
    EXPECT_FALSE(pv.extension.has_value());
    ASSERT_EQ(pv.payload.size(), 6u);
    EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(pv.payload.data()), pv.payload.size()),
              "hello!");
}

TEST(RtpRoundTrip, CsrcListRoundTrip) {
    auto buf = PacketBuilder()
        .set_ssrc(0xCAFEBABE)
        .set_seq(7)
        .set_timestamp(12345)
        .set_payload_type(98)
        .add_csrc(0xAAAAAAAA)
        .add_csrc(0xBBBBBBBB)
        .add_csrc(0xCCCCCCCC)
        .set_payload(bspan::of({1, 2, 3}))
        .build();

    Parser p;
    auto r = p.parse(ByteSpan{buf.data(), buf.size()});
    ASSERT_TRUE(r.ok()) << r.error().message();

    const auto& pv = r.value();
    ASSERT_EQ(pv.csrc.size(), 3u);
    EXPECT_EQ(pv.csrc[0], 0xAAAAAAAAu);
    EXPECT_EQ(pv.csrc[1], 0xBBBBBBBBu);
    EXPECT_EQ(pv.csrc[2], 0xCCCCCCCCu);
    EXPECT_EQ(pv.payload.size(), 3u);
}

// -----------------------------------------------------------------------------
// Parser — one-byte RFC 5285 extension walk
// -----------------------------------------------------------------------------
TEST(RtpParser, OneByteExtensionWalk) {
    // Build an RTP packet with a one-byte extension containing two elements:
    //   id=1, len=2, data="ab"   (4 bytes total after id|len)
    //   id=4, len=1, data="x"    (2 bytes total after id|len)
    //   terminator 0x00          (1 byte)
    //   1 byte padding           → total data = 8 bytes → 1 word (4 bytes)
    //   But 8 bytes doesn't align to 4 nicely; use exactly 8 → 2 words.
    //
    // We'll use: 1 hdr(1) + 2 data + 1 hdr(1) + 1 data + 3 pad = 8 bytes = 2 words.
    //
    // RFC 8285 §4.2: the 4-bit length field is "the number, minus one, of
    // data bytes".  So a *two*-byte payload is the header 0x1{1} and a
    // *one*-byte payload is the header 0x4{0}.  The old walk read the
    // nibble as the length itself, which made it disagree with
    // `find_extension_element` (which already used the RFC's "+1") and
    // mis-parse every real packet.
    std::vector<std::uint8_t> packet = {
        0x90, 0x60,                          // V=2, P=0, X=1, CC=0, M=0, PT=96
        0x00, 0x01,                          // seq=1
        0x00, 0x00, 0x00, 0x0A,              // timestamp=10
        0x12, 0x34, 0x56, 0x78,              // ssrc
        0xBE, 0xDE,                          // one-byte profile
        0x00, 0x02,                          // length = 2 words = 8 bytes
        // extension data (8 bytes):
        0x11, 0x61, 0x62,                    // id=1 len=2 data="ab"
        0x40, 0x78,                          // id=4 len=1 data="x"
        0x00, 0x00, 0x00,                    // padding to the 32-bit boundary
        // payload:
        0xDE, 0xAD, 0xBE, 0xEF,
    };

    Parser p;
    p.declare_extension_uri(1, "urn:ietf:params:rtp-hdrext:sdes:mid");
    p.declare_extension_uri(4, "urn:ietf:params:rtp-hdrext:sdes:rtp-stream-id");

    auto r = p.parse(ByteSpan{packet.data(), packet.size()});
    ASSERT_TRUE(r.ok()) << r.error().message();

    const auto& pv = r.value();
    ASSERT_TRUE(pv.extension.has_value());
    EXPECT_EQ(pv.extension->type, 0xBEDEu);
    ASSERT_EQ(pv.extmap_uri.size(), 2u);
    EXPECT_EQ(pv.extmap_uri.at(1), "urn:ietf:params:rtp-hdrext:sdes:mid");
    EXPECT_EQ(pv.extmap_uri.at(4), "urn:ietf:params:rtp-hdrext:sdes:rtp-stream-id");
    EXPECT_EQ(pv.payload.size(), 4u);
}

// A padding byte inside the block is NOT an element and NOT a terminator:
// RFC 8285 §4.1 says it supplies neither an id nor a length, and the
// parser "ignores it, and moves on to interpreting the next byte".  The
// old walk treated 0x00 as a terminator, so an element *after* a pad was
// invisible.
TEST(RtpParser, OneByteExtensionPaddingByteIsSkippedNotTerminated) {
    std::vector<std::uint8_t> packet = {
        0x90, 0x60,
        0x00, 0x01,
        0x00, 0x00, 0x00, 0x0A,
        0x12, 0x34, 0x56, 0x78,
        0xBE, 0xDE,
        0x00, 0x02,                          // length = 2 words = 8 bytes
        0x00,                                // padding byte (between elements)
        0x21, 0x66, 0x6F,                    // id=2 len=2 data="fo"
        0x00, 0x00, 0x00,                    // padding to the boundary
        0xDE, 0xAD, 0xBE, 0xEF,
    };
    Parser p;
    p.declare_extension_uri(2, kRtpStreamIdUri);
    auto r = p.parse(ByteSpan{packet.data(), packet.size()});
    ASSERT_TRUE(r.ok()) << r.error().message();
    ASSERT_EQ(r.value().extmap_uri.size(), 1u);
    EXPECT_EQ(r.value().extmap_uri.at(2), kRtpStreamIdUri);
}

// The two-byte header form's element header is TWO bytes — an 8-bit id
// followed by an 8-bit length — and the length IS the data length (the
// "minus one" rule belongs to the one-byte form only).  The old walk
// read a *three*-byte header and took the id from the second byte, so
// it never found a two-byte-form element at all.
TEST(RtpParser, TwoByteExtensionWalk) {
    std::vector<std::uint8_t> packet = {
        0x90, 0x60,
        0x00, 0x01,
        0x00, 0x00, 0x00, 0x0A,
        0x12, 0x34, 0x56, 0x78,
        0x10, 0x00,                          // two-byte profile
        0x00, 0x01,                          // length = 1 word = 4 bytes
        0x02, 0x02, 0x66, 0x6F,              // id=2, len=2, data="fo"
        0xDE, 0xAD, 0xBE, 0xEF,
    };
    Parser p;
    p.declare_extension_uri(2, kRtpStreamIdUri);
    auto r = p.parse(ByteSpan{packet.data(), packet.size()});
    ASSERT_TRUE(r.ok()) << r.error().message();
    ASSERT_EQ(r.value().extmap_uri.size(), 1u);
    EXPECT_EQ(r.value().extmap_uri.at(2), kRtpStreamIdUri);
}

// The id 15 terminates the whole one-byte extension (RFC 8285 §4.2):
// "If the ID value 15 is encountered, its length field MUST be ignored,
// processing of the entire extension MUST terminate at that point."
TEST(RtpParser, OneByteExtensionId15TerminatesTheBlock) {
    std::vector<std::uint8_t> packet = {
        0x90, 0x60,
        0x00, 0x01,
        0x00, 0x00, 0x00, 0x0A,
        0x12, 0x34, 0x56, 0x78,
        0xBE, 0xDE,
        0x00, 0x02,                          // length = 2 words = 8 bytes
        0x20, 0x61,                          // id=2 len=1 data="a"
        0xF0,                                // id=15 — the block ends here
        0x11, 0x62,                          // id=1 len=2 — NOT reachable
        0x00, 0x00,
        0xDE, 0xAD, 0xBE, 0xEF,
    };
    Parser p;
    p.declare_extension_uri(1, "urn:ietf:params:rtp-hdrext:sdes:mid");
    p.declare_extension_uri(2, kRtpStreamIdUri);
    auto r = p.parse(ByteSpan{packet.data(), packet.size()});
    ASSERT_TRUE(r.ok()) << r.error().message();
    // Only the element *before* the id 15 is visible.
    ASSERT_EQ(r.value().extmap_uri.size(), 1u);
    EXPECT_EQ(r.value().extmap_uri.at(2), kRtpStreamIdUri);
}
// -----------------------------------------------------------------------------
// find_extension_element — locating one element in a parsed block
// -----------------------------------------------------------------------------

TEST(RtpExtensionElement, FindsTheRtpStreamIdInAComposedBlock) {
    // The block the builder emits for abs-send-time (id 4) + the stream
    // id (id 2): a single 0xBEDE block, 8 bytes.
    //
    //   0x40, <3 bytes ast>      id=4, len nibble 0 → 1?? no: len nibble 2 → 3 bytes
    //   0x13, <3 bytes rid>      id=2, len nibble 2 → 3 bytes
    const std::vector<std::uint8_t> block = {
        0x42, 0x11, 0x22, 0x33,              // id=4, 3 bytes of abs-send-time
        0x22, 0x66, 0x6F, 0x6F,              // id=2, 3 bytes of stream id
    };
    auto rid = find_extension_element(
        ByteSpan{block.data(), block.size()}, kExtProfileOneByte, 2);
    ASSERT_TRUE(rid.ok()) << rid.error().message();
    ASSERT_EQ(rid.value().size(), 3u);
    EXPECT_EQ(std::string(reinterpret_cast<const char*>(rid.value().data()), 3),
              "foo");
}

TEST(RtpExtensionElement, OneByteLengthIsTheNibblePlusOne) {
    // RFC 8285 §4.2: a length nibble of 0 means ONE data byte follows.
    const std::vector<std::uint8_t> block = {0x40, 0x7A};  // id=4, 1 byte
    auto e = find_extension_element(
        ByteSpan{block.data(), block.size()}, kExtProfileOneByte, 4);
    ASSERT_TRUE(e.ok()) << e.error().message();
    ASSERT_EQ(e.value().size(), 1u);
    EXPECT_EQ(e.value()[0], 0x7A);
}

TEST(RtpExtensionElement, TwoByteLengthIsTheDataLength) {
    // RFC 8285 §4.3: the 8-bit length IS the data length — no "+1".
    const std::vector<std::uint8_t> block = {
        0x02, 0x03, 0x66, 0x6F, 0x6F,        // id=2, len=3, data="foo"
    };
    auto e = find_extension_element(
        ByteSpan{block.data(), block.size()}, kExtProfileTwoByte, 2);
    ASSERT_TRUE(e.ok()) << e.error().message();
    ASSERT_EQ(e.value().size(), 3u);
    EXPECT_EQ(std::string(reinterpret_cast<const char*>(e.value().data()), 3),
              "foo");
}

TEST(RtpExtensionElement, PaddingByteIsSkippedNotTerminated) {
    // RFC 8285 §4.1: a 0x00 byte is padding, not a terminator.
    const std::vector<std::uint8_t> block = {
        0x00,                                // padding
        0x21, 0x66, 0x6F,                    // id=2, 2 bytes "fo"
    };
    auto e = find_extension_element(
        ByteSpan{block.data(), block.size()}, kExtProfileOneByte, 2);
    ASSERT_TRUE(e.ok()) << e.error().message();
    EXPECT_EQ(e.value().size(), 2u);
}

TEST(RtpExtensionElement, MissingIdIsNotFound) {
    const std::vector<std::uint8_t> block = {0x40, 0x01};
    auto e = find_extension_element(
        ByteSpan{block.data(), block.size()}, kExtProfileOneByte, 2);
    ASSERT_FALSE(e.ok());
    EXPECT_EQ(e.error().code(), ErrorCode::NotFound);
}

// RFC 8285 §4.2: the id 15 terminates the whole one-byte extension — so
// an element *after* it does not exist, and a lookup for it must fail
// rather than read past the terminator.
TEST(RtpExtensionElement, AnElementAfterTheId15TerminatorIsNotFound) {
    const std::vector<std::uint8_t> block = {
        0xF0,                                // id=15 — the block ends here
        0x21, 0x66, 0x6F,                    // id=2, 2 bytes "fo" — NOT reachable
    };
    auto e = find_extension_element(
        ByteSpan{block.data(), block.size()}, kExtProfileOneByte, 2);
    ASSERT_FALSE(e.ok());
    EXPECT_EQ(e.error().code(), ErrorCode::NotFound);
}

// -----------------------------------------------------------------------------
// Builder — the RTP Stream Identifier element (RFC 8852 §3.3)
// -----------------------------------------------------------------------------

TEST(RtpPacketBuilder, EmitsTheRtpStreamIdElement) {
    auto buf = PacketBuilder()
        .set_ssrc(0xAAAA)
        .set_seq(1)
        .set_timestamp(2)
        .set_payload_type(96)
        .set_rtp_stream_id("f", 2)
        .set_payload(bspan::of({'p'}))
        .build();

    // 12-byte header + 4-byte extension header + 4-byte block + 1 payload.
    ASSERT_EQ(buf.size(), 21u);
    // The profile is the one-byte form (RFC 8285 §4.2) and the length is
    // one 32-bit word.
    EXPECT_EQ(buf[12], 0xBE);
    EXPECT_EQ(buf[13], 0xDE);
    EXPECT_EQ(buf[14], 0x00);
    EXPECT_EQ(buf[15], 0x01);
    // The element: id=2, length nibble 0 → ONE data byte ("f").
    EXPECT_EQ(buf[16], 0x20);
    EXPECT_EQ(buf[17], 'f');
    // The rest of the word is zero padding (RFC 8285 §4.1).
    EXPECT_EQ(buf[18], 0x00);
    EXPECT_EQ(buf[19], 0x00);
}

TEST(RtpPacketBuilder, ComposesTheStreamIdWithTheAbsSendTime) {
    // RFC 8285 §4.1.2 forbids mixing the one-byte and the two-byte header
    // form in one packet, so the two elements have to share a profile.
    auto buf = PacketBuilder()
        .set_ssrc(1)
        .set_seq(1)
        .set_timestamp(1)
        .set_payload_type(96)
        .set_abs_send_time(AbsSendTime{0x112233}, 4)
        .set_rtp_stream_id("f", 2)
        .set_payload(bspan::of({'p'}))
        .build();

    // 12 + 4 + 8 (two elements + padding) + 1 payload = 25.
    ASSERT_EQ(buf.size(), 25u);
    EXPECT_EQ(buf[12], 0xBE);
    EXPECT_EQ(buf[13], 0xDE);
    EXPECT_EQ(buf[15], 0x02);        // two 32-bit words
    // abs-send-time: id=4, len nibble 2 → 3 bytes.
    EXPECT_EQ(buf[16], 0x42);
    EXPECT_EQ(buf[17], 0x11);
    EXPECT_EQ(buf[18], 0x22);
    EXPECT_EQ(buf[19], 0x33);
    // the stream id: id=2, len nibble 0 → 1 byte.
    EXPECT_EQ(buf[20], 0x20);
    EXPECT_EQ(buf[21], 'f');
    // 2 bytes of padding to the 32-bit boundary.
    EXPECT_EQ(buf[22], 0x00);
    EXPECT_EQ(buf[23], 0x00);
}

TEST(RtpPacketBuilder, TheStreamIdAndTheAbsSendTimeAreBothReadable) {
    // The round trip: build the packet, parse it, and find both
    // elements in the parsed block.
    auto buf = PacketBuilder()
        .set_ssrc(1)
        .set_seq(1)
        .set_timestamp(1)
        .set_payload_type(96)
        .set_abs_send_time(AbsSendTime{0x112233}, 4)
        .set_rtp_stream_id("hi", 2)
        .set_payload(bspan::of({'p'}))
        .build();

    Parser p;
    auto r = p.parse(ByteSpan{buf.data(), buf.size()});
    ASSERT_TRUE(r.ok()) << r.error().message();
    ASSERT_TRUE(r.value().extension.has_value());

    auto rid = find_extension_element(r.value().extension->data,
                                      r.value().extension->type, 2);
    ASSERT_TRUE(rid.ok()) << rid.error().message();
    EXPECT_EQ(std::string(reinterpret_cast<const char*>(rid.value().data()),
                           rid.value().size()),
              "hi");

    auto ast = find_extension_element(r.value().extension->data,
                                      r.value().extension->type, 4);
    ASSERT_TRUE(ast.ok()) << ast.error().message();
    ASSERT_EQ(ast.value().size(), 3u);
    EXPECT_EQ(ast.value()[0], 0x11);
}

TEST(RtpPacketBuilder, AnEmptyStreamIdEmitsNoElement) {
    auto buf = PacketBuilder()
        .set_ssrc(1)
        .set_seq(1)
        .set_timestamp(1)
        .set_payload_type(96)
        .set_rtp_stream_id("", 2)
        .set_payload(bspan::of({'p'}))
        .build();
    // No extension at all: 12-byte header + 1 payload byte.
    EXPECT_EQ(buf.size(), 13u);
    EXPECT_EQ(buf[0] & 0x10, 0x00);   // the X (extension) bit is clear
}

TEST(RtpPacketBuilder, AStreamIdLongerThanTheOneByteFormUsesTwoByteForm) {
    // A rid >16 bytes must NOT be silently truncated (the wire rid
    // would match no `a=rid` declaration). The composed block switches
    // to the RFC 8285 §4.3 two-byte form, which carries up to 255
    // bytes, and the full rid reaches the wire.
    const std::string rid20 = "0123456789abcdefghij";
    auto buf = PacketBuilder()
        .set_ssrc(1)
        .set_seq(1)
        .set_timestamp(1)
        .set_payload_type(96)
        .set_rtp_stream_id(rid20, 2)
        .set_payload(bspan::of({'p'}))
        .build();
    // Two-byte profile 0x1000, one word of elements + padding:
    // data = 2 (rid hdr) + 20 = 22 -> padded to 24 (6 words).
    EXPECT_EQ(buf[12], 0x10);
    EXPECT_EQ(buf[13], 0x00);
    EXPECT_EQ(buf[16], 2);    // element id
    EXPECT_EQ(buf[17], 20);   // element length
    EXPECT_EQ(buf[18], '0');
    EXPECT_EQ(buf[37], 'j');  // last byte of the full rid
    EXPECT_EQ(buf.size(), 12u + 4u + 24u + 1u);

    Parser p;
    auto r = p.parse(ByteSpan{buf.data(), buf.size()});
    ASSERT_TRUE(r.ok()) << r.error().message();
    auto rid = find_extension_element(r.value().extension->data,
                                      r.value().extension->type, 2);
    ASSERT_TRUE(rid.ok()) << rid.error().message();
    EXPECT_EQ(std::string(reinterpret_cast<const char*>(rid.value().data()),
                          rid.value().size()),
              rid20);
}

TEST(RtpPacketBuilder, ADashUnderscoreStreamIdRoundTrips) {
    // RFC 8851 §10 grammar allows "-" and "_": "layer-1" must survive.
    auto buf = PacketBuilder()
        .set_ssrc(1).set_seq(1).set_timestamp(1).set_payload_type(96)
        .set_rtp_stream_id("layer-1_x", 2)
        .set_payload(bspan::of({'p'}))
        .build();
    Parser p;
    auto r = p.parse(ByteSpan{buf.data(), buf.size()});
    ASSERT_TRUE(r.ok()) << r.error().message();
    auto rid = find_extension_element(r.value().extension->data,
                                      r.value().extension->type, 2);
    ASSERT_TRUE(rid.ok()) << rid.error().message();
    EXPECT_EQ(std::string(reinterpret_cast<const char*>(rid.value().data()),
                          rid.value().size()),
              "layer-1_x");
}

TEST(RtpPacketBuilder, AStreamIdOfSixteenBytesFitsTheOneByteForm) {
    const std::string rid16 = "0123456789abcdef";
    auto buf = PacketBuilder()
        .set_ssrc(1)
        .set_seq(1)
        .set_timestamp(1)
        .set_payload_type(96)
        .set_rtp_stream_id(rid16, 2)
        .set_payload(bspan::of({'p'}))
        .build();
    EXPECT_EQ(buf[12], 0xBE);
    EXPECT_EQ(buf[16], 0x2F);
    EXPECT_EQ(buf.size(), 12u + 4u + 20u + 1u);
}

TEST(RtpParser, OneByteExtensionEmptyUriTableSkipsWalk) {
    // Same packet as above, but Parser has no URI declarations → extmap_uri empty,
    // but raw extension data is still preserved.
    std::vector<std::uint8_t> packet = {
        0x90, 0x60,
        0x00, 0x01,
        0x00, 0x00, 0x00, 0x0A,
        0x12, 0x34, 0x56, 0x78,
        0xBE, 0xDE,
        0x00, 0x01,                          // length = 1 word = 4 bytes
        0x12, 0x61, 0x62, 0x00,              // id=1 len=2 data="ab" + 1 pad byte
        0xDE, 0xAD, 0xBE, 0xEF,              // payload
    };
    Parser p;
    auto r = p.parse(ByteSpan{packet.data(), packet.size()});
    ASSERT_TRUE(r.ok()) << r.error().message();
    EXPECT_TRUE(r.value().extmap_uri.empty());
    ASSERT_TRUE(r.value().extension.has_value());
    EXPECT_EQ(r.value().extension->data.size(), 4u);
}

// -----------------------------------------------------------------------------
// Parser — padding handling
// -----------------------------------------------------------------------------
TEST(RtpParser, PaddingTrimmedFromPayload) {
    // Build manually: header(12) + payload(4) + pad(2) + pad_count(1) = 19
    // Last byte = 2 (padding count).
    std::vector<std::uint8_t> packet = {
        0xA0, 0x60,                          // V=2, P=1, X=0, CC=0, M=0, PT=96
        0x00, 0x01,
        0x00, 0x00, 0x00, 0x0A,
        0x12, 0x34, 0x56, 0x78,
        0xDE, 0xAD, 0xBE, 0xEF,              // payload (4 bytes)
        0x00, 0x00,                          // padding bytes (2)
        0x02,                                // last byte = pad count = 2
    };
    Parser p;
    auto r = p.parse(ByteSpan{packet.data(), packet.size()});
    ASSERT_TRUE(r.ok()) << r.error().message();
    EXPECT_EQ(r.value().payload.size(), 4u);
    // Raw is the full packet including pad.
    EXPECT_EQ(r.value().raw.size(), 19u);
}

TEST(RtpParser, InvalidPaddingCountRejected) {
    // Pad count of 0 must be rejected.
    std::vector<std::uint8_t> packet = {
        0xA0, 0x60,
        0x00, 0x01,
        0x00, 0x00, 0x00, 0x0A,
        0x12, 0x34, 0x56, 0x78,
        0xDE, 0xAD, 0xBE, 0xEF,
        0x00,                                // pad count = 0 — invalid
    };
    Parser p;
    auto r = p.parse(ByteSpan{packet.data(), packet.size()});
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code(), ErrorCode::ProtocolError);
}

// -----------------------------------------------------------------------------
// Builder + Parser — full round-trip with extension
// -----------------------------------------------------------------------------
TEST(RtpRoundTrip, PacketWithExtension) {
    auto buf = PacketBuilder()
        .set_ssrc(0xAAAA)
        .set_seq(100)
        .set_timestamp(2000)
        .set_payload_type(111)
        .set_marker(false)
        .set_extension(0xBEDE, bspan::of({0x12, 0x61, 0x62, 0x00}))
        .set_payload(bspan::of({'p', 'a', 'y'}))
        .build();

    Parser p;
    auto r = p.parse(ByteSpan{buf.data(), buf.size()});
    ASSERT_TRUE(r.ok()) << r.error().message();

    const auto& pv = r.value();
    EXPECT_EQ(pv.ssrc, 0xAAAAu);
    EXPECT_EQ(pv.seq, 100u);
    EXPECT_EQ(pv.timestamp, 2000u);
    EXPECT_EQ(pv.payload_type, 111u);
    EXPECT_FALSE(pv.marker);
    ASSERT_TRUE(pv.extension.has_value());
    EXPECT_EQ(pv.extension->type, 0xBEDEu);
    EXPECT_EQ(pv.payload.size(), 3u);
}

TEST(RtpRoundTrip, PacketWithPadding) {
    auto buf = PacketBuilder()
        .set_ssrc(0x5555)
        .set_seq(10)
        .set_timestamp(20)
        .set_payload_type(96)
        .set_payload(bspan::of({1, 2, 3}))
        .set_padding(4)                       // 4 bytes of zero padding + 1 trailer
        .build();

    Parser p;
    auto r = p.parse(ByteSpan{buf.data(), buf.size()});
    ASSERT_TRUE(r.ok()) << r.error().message();

    const auto& pv = r.value();
    EXPECT_EQ(pv.payload.size(), 3u);   // padding stripped
    EXPECT_EQ(pv.raw.size(), buf.size());
}

// -----------------------------------------------------------------------------
// RTCP — round-trip tests for SR / RR / NACK (in-process; no UDP).
// -----------------------------------------------------------------------------
TEST(Rtcp, SrRoundTrip) {
    SrBuilder b;
    b.set_ssrc(0xAABBCCDD)
        .set_ntp_timestamp((static_cast<std::uint64_t>(0x12345678) << 32) | 0x9ABCDEF0u)
        .set_rtp_timestamp(0xDEADBEEFu)
        .set_sender_packet_count(12345)
        .set_sender_octet_count(987654321);
    b.add_report_block(ReportBlock{
        0x11111111u, 13, -7,
        0x00010000u + 0x1234u, 0x00010002u, 0x80000000u, 0x00010003u});

    auto buf = b.build();
    Parser p;
    auto r = p.parse_sr(ByteSpan{buf.data(), buf.size()});
    ASSERT_TRUE(r.ok()) << r.error().message();
    const auto& sr = r.value();
    EXPECT_EQ(sr.ssrc, 0xAABBCCDDu);
    EXPECT_EQ(sr.ntp_timestamp,
              (static_cast<std::uint64_t>(0x12345678) << 32) | 0x9ABCDEF0u);
    EXPECT_EQ(sr.rtp_timestamp, 0xDEADBEEFu);
    EXPECT_EQ(sr.sender_packet_count, 12345u);
    EXPECT_EQ(sr.sender_octet_count, 987654321u);
    ASSERT_EQ(sr.report_blocks.size(), 1u);
    EXPECT_EQ(sr.report_blocks[0].cumulative_packets_lost, -7);
}

TEST(Rtcp, RrRoundTrip) {
    RrBuilder b;
    b.set_ssrc(0xF1F1F1F1u);
    b.add_report_block(ReportBlock{
        0xFEEDFACEu, 0, -1,
        0x00070000u + 0xBE, 0x00070010u, 0u, 0u});
    auto buf = b.build();
    Parser p;
    auto r = p.parse_rr(ByteSpan{buf.data(), buf.size()});
    ASSERT_TRUE(r.ok()) << r.error().message();
    EXPECT_EQ(r.value().ssrc, 0xF1F1F1F1u);
    ASSERT_EQ(r.value().report_blocks.size(), 1u);
    EXPECT_EQ(r.value().report_blocks[0].cumulative_packets_lost, -1);
}

TEST(Rtcp, NackRoundTrip) {
    NackBuilder b;
    b.set_sender_ssrc(0x44444444u)
        .set_media_ssrc(0x55555555u)
        .add_entry(100, 0x8001)
        .add_entry(200, 0xFFFF)
        .add_entry(300, 0);
    auto buf = b.build();
    Parser p;
    auto r = p.parse_nack(ByteSpan{buf.data(), buf.size()});
    ASSERT_TRUE(r.ok()) << r.error().message();
    EXPECT_EQ(r.value().sender_ssrc, 0x44444444u);
    EXPECT_EQ(r.value().media_ssrc,  0x55555555u);
    ASSERT_EQ(r.value().entries.size(), 3u);
    EXPECT_EQ(r.value().entries[0].packet_id, 100);
    EXPECT_EQ(r.value().entries[0].blp, 0x8001);
    EXPECT_EQ(r.value().entries[2].blp, 0u);
}

TEST(Rtcp, SrZeroReportBlocks) {
    // Edge case: SR with RC=0 is legal — 28-byte packed (4 hdr + 4 ssrc + 20 sender info).
    auto buf = SrBuilder{}.set_ssrc(0x123u).build();
    EXPECT_EQ(buf.size(), 28u);
    // Verify the length field equals total_words - 1 = (28/4) - 1 = 6.
    const std::uint16_t length_words = static_cast<std::uint16_t>(
        (std::uint16_t(buf[2]) << 8) | buf[3]);
    EXPECT_EQ(length_words, 6u);

    Parser p;
    auto r = p.parse_sr(ByteSpan{buf.data(), buf.size()});
    ASSERT_TRUE(r.ok()) << r.error().message();
    EXPECT_EQ(r.value().ssrc, 0x123u);
    EXPECT_EQ(r.value().report_blocks.size(), 0u);
}

}  // namespace
