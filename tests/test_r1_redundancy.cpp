/**
 * @file tests/test_r1_redundancy.cpp
 * @brief v1.4 R1 (redundancy slice, Q3-a) — the RFC 2198 RED payload format,
 *        the `plugins::IRedundancyCodec` seam, and the SDP write/parse
 *        helpers.
 *
 * The module's own suite (`src/modules/redundancy/tests/test_redundancy.cpp`)
 * pins the full framing surface against the RFC 2198 §3.1 / §3.2 text.  This
 * file is the slice's designated format test (Q3-a): it re-checks the
 * negative control the slice depends on, proves the seam resolves through
 * the registry, and carries acceptance #1 — the SDP golden lines:
 *
 *     a=rtpmap:<pt> red/48000/2
 *     a=fmtp:<pt>   <primary-pt>/<primary-pt>
 *
 * appear together in the serialised offer, and the parse side recovers the
 * payload-type → primary association out of an answer.
 */

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <nimrtc/core/bytes.hpp>
#include <nimrtc/plugins/redundancy_codec.hpp>
#include <nimrtc/redundancy/redundancy.hpp>
#include <nimrtc/sdp/redundancy.hpp>
#include <nimrtc/sdp/session_description.hpp>

namespace {

using nimrtc::core::ByteSpan;
using nimrtc::core::MutableByteSpan;

// ---------------------------------------------------------------------------
// The module format — the negative control + a round trip (the full framing
// surface lives in src/modules/redundancy/tests/test_redundancy.cpp).
// ---------------------------------------------------------------------------

TEST(redundancy_slice, a_corrupt_redundant_block_drops_the_whole_payload) {
    // The primary block is intact; the *redundant* block's header claims a
    // 100-byte block when only 3 bytes remain.  The whole payload is
    // rejected — the intact primary does NOT leak out.
    const std::vector<std::uint8_t> bad{
        0x80 | 0x6F, 0x00, 0x00, 0x01,  // primary: F=1, PT 111, len 1
        0xAA,                            // primary data
        0x6F, 0x04, 0x00, 0x64,          // redundant: PT 111, len 100
        0x01, 0x02, 0x03,                // only 3 bytes of data
    };
    const auto parsed = nimrtc::redundancy::parse_payload(
        ByteSpan{bad.data(), bad.size()});
    EXPECT_FALSE(parsed.ok());
}

TEST(redundancy_slice, the_module_round_trip_restores_the_primary) {
    const std::vector<std::uint8_t> primary{0xDE, 0xAD, 0xBE, 0xEF};
    const std::vector<std::uint8_t> r1{0x11};
    const nimrtc::redundancy::Block blocks[] = {
        {111, 0x0100, ByteSpan{r1.data(), r1.size()}},
    };

    std::vector<std::uint8_t> out(64);
    const auto written = nimrtc::redundancy::build_payload(
        MutableByteSpan{out.data(), out.size()}, 111,
        ByteSpan{primary.data(), primary.size()}, blocks);
    ASSERT_TRUE(written.ok());
    out.resize(written.value());

    const auto parsed = nimrtc::redundancy::parse_payload(
        ByteSpan{out.data(), out.size()});
    ASSERT_TRUE(parsed.ok());
    EXPECT_EQ(parsed.value().primary_payload_type, 111u);
    EXPECT_EQ(parsed.value().block_count, 2u);
    ASSERT_EQ(parsed.value().primary_payload.size(), primary.size());
    for (std::size_t i = 0; i < primary.size(); ++i) {
        EXPECT_EQ(parsed.value().primary_payload[i], primary[i]);
    }
}

// ---------------------------------------------------------------------------
// The plugins::IRedundancyCodec seam (Q1-a)
// ---------------------------------------------------------------------------

TEST(redundancy_slice, the_seam_resolves_through_the_codec_registry) {
    // The module registers id "red" in a static initialiser.  Referencing
    // `redundancy::build_payload` in this binary pulls the module's object
    // in, so the registration really ran (Q1-a: hosts must ensure the
    // module object is linked).
    const auto* factory = nimrtc::plugins::resolve_redundancy_codec("red");
    ASSERT_NE(factory, nullptr)
        << "id \"red\" must be registered by the redundancy module";

    const nimrtc::plugins::IRedundancyCodec* codec = factory->create();
    ASSERT_NE(codec, nullptr);
    EXPECT_EQ(codec->scheme_id(), "red");

    // Q1-a: the factory refines ICodecFactory but a redundancy codec has
    // no CodecConfig — the owned-instance path is a non-answer.
    nimrtc::plugins::CodecConfig cc{};
    EXPECT_EQ(factory->create(cc), nullptr);
}

TEST(redundancy_slice, the_seam_round_trips_a_primary_and_redundant_blocks) {
    const auto* factory = nimrtc::plugins::resolve_redundancy_codec("red");
    ASSERT_NE(factory, nullptr);
    const nimrtc::plugins::IRedundancyCodec* codec = factory->create();
    ASSERT_NE(codec, nullptr);

    const std::vector<std::uint8_t> primary{0xDE, 0xAD, 0xBE, 0xEF};
    const std::vector<std::uint8_t> red{0x01, 0x02};
    const nimrtc::plugins::RedundancyBlock blocks[] = {
        {111, 0x3FFF, ByteSpan{red.data(), red.size()}},
    };

    std::vector<std::uint8_t> out(64);
    const auto written = codec->encode(
        MutableByteSpan{out.data(), out.size()}, 111,
        ByteSpan{primary.data(), primary.size()}, blocks);
    ASSERT_TRUE(written.ok());
    out.resize(written.value());

    const auto decoded = codec->decode(ByteSpan{out.data(), out.size()});
    ASSERT_TRUE(decoded.ok());
    EXPECT_EQ(decoded.value().primary_payload_type, 111u);
    EXPECT_EQ(decoded.value().block_count, 2u);
    ASSERT_EQ(decoded.value().primary_payload.size(), primary.size());
    for (std::size_t i = 0; i < primary.size(); ++i) {
        EXPECT_EQ(decoded.value().primary_payload[i], primary[i]);
    }
}

// ---------------------------------------------------------------------------
// The SDP write side (acceptance #1)
// ---------------------------------------------------------------------------

TEST(redundancy_slice, the_sdp_write_helpers_produce_the_rfc_values) {
    const auto rtpmap = nimrtc::sdp::red_rtpmap(48000, 2);
    EXPECT_EQ(rtpmap.encoding, "red");
    EXPECT_EQ(rtpmap.clock_rate, 48000u);
    EXPECT_EQ(rtpmap.channels, 2u);
    EXPECT_EQ(nimrtc::sdp::red_fmtp_body(111), "111/111");
}

TEST(redundancy_slice, the_offer_golden_lines_are_emitted_together) {
    // The munger emits `a=rtpmap:` / `a=fmtp:` from the description's maps
    // verbatim (munger.cpp); the helpers produce the *values*.
    constexpr char kRedPt[] = "96";
    constexpr char kOpusPt[] = "111";

    nimrtc::sdp::SessionDescription sdp;
    nimrtc::sdp::MediaDescription audio;
    audio.type = nimrtc::sdp::MediaType::Audio;
    audio.port = 9;
    audio.protocol = "UDP/TLS/RTP/SAVPF";
    audio.formats = {kOpusPt, kRedPt};
    audio.rtpmap[kOpusPt] = {"opus", 48000, 2};
    audio.rtpmap[kRedPt] = nimrtc::sdp::red_rtpmap(48000, 2);
    audio.fmtp[kRedPt] = nimrtc::sdp::red_fmtp_body(111);
    sdp.media.push_back(audio);

    const auto text = nimrtc::sdp::Munger().to_sdp(sdp);
    ASSERT_TRUE(text.ok());

    const std::string& offer = text.value();
    // The two RED lines must appear together (acceptance #1).
    EXPECT_NE(offer.find("a=rtpmap:96 red/48000/2"), std::string::npos)
        << "offer:\n" << offer;
    EXPECT_NE(offer.find("a=fmtp:96 111/111"), std::string::npos)
        << "offer:\n" << offer;
}

// ---------------------------------------------------------------------------
// The SDP parse side (the answer's association)
// ---------------------------------------------------------------------------

TEST(redundancy_slice, the_answer_parse_recovers_the_red_association) {
    constexpr char kRedPt[] = "96";
    constexpr char kOpusPt[] = "111";

    nimrtc::sdp::SessionDescription sdp;
    nimrtc::sdp::MediaDescription audio;
    audio.type = nimrtc::sdp::MediaType::Audio;
    audio.port = 9;
    audio.protocol = "UDP/TLS/RTP/SAVPF";
    audio.formats = {kOpusPt, kRedPt};
    audio.rtpmap[kOpusPt] = {"opus", 48000, 2};
    audio.rtpmap[kRedPt] = nimrtc::sdp::red_rtpmap(48000, 2);
    audio.fmtp[kRedPt] = nimrtc::sdp::red_fmtp_body(111);
    sdp.media.push_back(audio);

    const auto text = nimrtc::sdp::Munger().to_sdp(sdp);
    ASSERT_TRUE(text.ok());

    // The peer's offer round-trips through the parser, and the answer side
    // reads the RED payload type and the primary it protects.
    const auto parsed = nimrtc::sdp::Parser().parse(text.value());
    ASSERT_TRUE(parsed.ok()) << parsed.error().message();
    ASSERT_EQ(parsed.value().media.size(), 1u);

    const auto assoc = nimrtc::sdp::find_red_association(parsed.value().media[0]);
    ASSERT_TRUE(assoc.valid());
    EXPECT_EQ(assoc.red_pt, 96u);
    EXPECT_EQ(assoc.primary_pt, 111u);
}

TEST(redundancy_slice, red_fmtp_primary_pt_reads_the_last_slash_separated_number) {
    // RFC 2198 §4.2: the *last* payload type in the fmtp list is the
    // primary.
    EXPECT_EQ(nimrtc::sdp::red_fmtp_primary_pt("111/111").value_or(0), 111u);
    EXPECT_EQ(nimrtc::sdp::red_fmtp_primary_pt("96/111").value_or(0), 111u);
    EXPECT_EQ(nimrtc::sdp::red_fmtp_primary_pt("111").value_or(0), 111u);

    EXPECT_FALSE(nimrtc::sdp::red_fmtp_primary_pt("").has_value());
    EXPECT_FALSE(nimrtc::sdp::red_fmtp_primary_pt("abc").has_value());
    EXPECT_FALSE(nimrtc::sdp::red_fmtp_primary_pt("111/").has_value());
    EXPECT_FALSE(nimrtc::sdp::red_fmtp_primary_pt("111/999").has_value());
}

TEST(redundancy_slice, a_media_without_red_has_no_association) {
    nimrtc::sdp::MediaDescription audio;
    audio.type = nimrtc::sdp::MediaType::Audio;
    audio.rtpmap["111"] = {"opus", 48000, 2};
    EXPECT_FALSE(nimrtc::sdp::find_red_association(audio).valid());

    // "red" declared but no fmtp — no primary to associate.
    nimrtc::sdp::MediaDescription declared;
    declared.rtpmap["96"] = nimrtc::sdp::red_rtpmap(48000, 2);
    const auto assoc = nimrtc::sdp::find_red_association(declared);
    EXPECT_EQ(assoc.red_pt, 96u);
    EXPECT_FALSE(assoc.valid());
}

}  // namespace
