// modules/sdp/tests/test_sdp.cpp
// =============================================================================
// SDP module tests — covers enum conversion, parser/munger round-trips on
// RFC 4566 §6 minimum SDP and RFC 8829 §7 BUNDLE examples, and error
// paths.
// =============================================================================

#include <gtest/gtest.h>

#include <string>
#include <string_view>

#include <nimrtc/core/error.hpp>
#include <nimrtc/sdp/session_description.hpp>

namespace {

using namespace nimrtc::sdp;
using nimrtc::core::ErrorCode;

// -----------------------------------------------------------------------------
// MediaType parsing
// -----------------------------------------------------------------------------
TEST(SdpMediaType, ParseValid) {
    ASSERT_TRUE(parse_media_type("audio").has_value());
    EXPECT_EQ(*parse_media_type("audio"), MediaType::Audio);
    ASSERT_TRUE(parse_media_type("video").has_value());
    EXPECT_EQ(*parse_media_type("video"), MediaType::Video);
    ASSERT_TRUE(parse_media_type("application").has_value());
    EXPECT_EQ(*parse_media_type("application"), MediaType::Application);
    ASSERT_TRUE(parse_media_type("data").has_value());
    EXPECT_EQ(*parse_media_type("data"), MediaType::Data);
    EXPECT_FALSE(parse_media_type("unknown").has_value());
    EXPECT_FALSE(parse_media_type("text").has_value());   // text is munger fallback, not parser-accepted
    EXPECT_FALSE(parse_media_type("").has_value());
}

TEST(SdpMediaType, ToString) {
    EXPECT_STREQ(to_string(MediaType::Audio), "audio");
    EXPECT_STREQ(to_string(MediaType::Video), "video");
    EXPECT_STREQ(to_string(MediaType::Application), "application");
    EXPECT_STREQ(to_string(MediaType::Data), "data");
    EXPECT_STREQ(to_string(MediaType::Other), "text");   // munger fallback
}

// -----------------------------------------------------------------------------
// Direction parsing
// -----------------------------------------------------------------------------
TEST(SdpDirection, ParseValid) {
    ASSERT_TRUE(parse_direction("sendrecv").has_value());
    EXPECT_EQ(*parse_direction("sendrecv"), Direction::SendRecv);
    EXPECT_EQ(*parse_direction("sendonly"), Direction::SendOnly);
    EXPECT_EQ(*parse_direction("recvonly"), Direction::RecvOnly);
    EXPECT_EQ(*parse_direction("inactive"), Direction::Inactive);
    EXPECT_FALSE(parse_direction("foobar").has_value());
    EXPECT_FALSE(parse_direction("").has_value());
}

TEST(SdpDirection, ToString) {
    EXPECT_STREQ(to_string(Direction::SendRecv), "sendrecv");
    EXPECT_STREQ(to_string(Direction::SendOnly), "sendonly");
    EXPECT_STREQ(to_string(Direction::RecvOnly), "recvonly");
    EXPECT_STREQ(to_string(Direction::Inactive), "inactive");
}

// -----------------------------------------------------------------------------
// MediaDescription default construction
// -----------------------------------------------------------------------------
TEST(SdpMediaDescription, DefaultConstructs) {
    MediaDescription md;
    EXPECT_EQ(md.type, MediaType::Audio);
    EXPECT_EQ(md.port, 0u);
    EXPECT_TRUE(md.protocol.empty());
    EXPECT_TRUE(md.formats.empty());
    EXPECT_EQ(md.direction, Direction::SendRecv);
    EXPECT_TRUE(md.mid.empty());
    EXPECT_FALSE(md.msid.has_value());
    EXPECT_TRUE(md.rtpmap.empty());
    EXPECT_TRUE(md.fmtp.empty());
    EXPECT_TRUE(md.rtcp_fb.empty());
    EXPECT_TRUE(md.extmap.empty());
    EXPECT_TRUE(md.candidates.empty());
    EXPECT_TRUE(md.extra_attrs.empty());
    EXPECT_EQ(md.ttl, 0);
    EXPECT_EQ(md.address_family, 4);   // default IPv4
}

// -----------------------------------------------------------------------------
// SessionDescription default construction
// -----------------------------------------------------------------------------
TEST(SdpSessionDescription, DefaultConstructs) {
    SessionDescription sdp;
    EXPECT_EQ(sdp.version, 0);
    EXPECT_TRUE(sdp.session_id.empty());
    EXPECT_EQ(sdp.session_name, "-");
    EXPECT_TRUE(sdp.bundle_mids.empty());
    EXPECT_TRUE(sdp.msids.empty());
    EXPECT_TRUE(sdp.media.empty());
    EXPECT_TRUE(sdp.extra_attrs.empty());
    EXPECT_EQ(sdp.session_address_family, 4);  // default IPv4
}

// -----------------------------------------------------------------------------
// Rtpmap and Fmtp storage
// -----------------------------------------------------------------------------
TEST(SdpMediaDescription, RtpmapAndFmtp) {
    MediaDescription md;
    md.rtpmap["96"] = MediaDescription::RtpMap{"opus", 48000, 2};
    md.fmtp["96"] = "minptime=10;useinbandfec=1";

    ASSERT_EQ(md.rtpmap.size(), 1u);
    EXPECT_EQ(md.rtpmap.at("96").encoding, "opus");
    EXPECT_EQ(md.rtpmap.at("96").clock_rate, 48000u);
    EXPECT_EQ(md.rtpmap.at("96").channels, 2u);

    ASSERT_EQ(md.fmtp.size(), 1u);
    EXPECT_EQ(md.fmtp.at("96"), "minptime=10;useinbandfec=1");
}

// -----------------------------------------------------------------------------
// Msid per media line
// -----------------------------------------------------------------------------
TEST(SdpSessionDescription, MsidIndexedByMedia) {
    SessionDescription sdp;
    sdp.media.resize(2);
    sdp.media[0].msid = Msid{"stream-a", "track-audio"};
    sdp.media[1].msid = Msid{"stream-v", "track-video"};

    sdp.msids = {
        {"stream-a", "track-audio"},
        {"stream-v", "track-video"},
    };

    ASSERT_EQ(sdp.msids.size(), 2u);
    EXPECT_EQ(sdp.msids[0].stream_id, "stream-a");
    EXPECT_EQ(sdp.msids[0].track_id, "track-audio");
    EXPECT_EQ(sdp.msids[1].stream_id, "stream-v");
    EXPECT_EQ(sdp.msids[1].track_id, "track-video");
}

// -----------------------------------------------------------------------------
// Parser — minimal SDP (RFC 4566 §6)
// -----------------------------------------------------------------------------
TEST(SdpParser, MinimalSdp) {
    constexpr std::string_view text =
        "v=0\r\n"
        "o=- 1234567890 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n";

    Parser p;
    auto r = p.parse(text);
    ASSERT_TRUE(r.ok()) << r.error().message();

    const auto& sdp = r.value();
    EXPECT_EQ(sdp.version, 0);
    EXPECT_EQ(sdp.origin_username, "-");
    EXPECT_EQ(sdp.origin_session_id, "1234567890");
    EXPECT_EQ(sdp.origin_session_version, "2");
    EXPECT_EQ(sdp.origin_address, "127.0.0.1");
    EXPECT_EQ(sdp.session_name, "-");
    EXPECT_TRUE(sdp.media.empty());
}

TEST(SdpParser, MalformedLineRejected) {
    // Line "garbage" has no '=' in position 1.
    constexpr std::string_view text =
        "v=0\r\n"
        "garbage\r\n";

    Parser p;
    auto r = p.parse(text);
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code(), ErrorCode::ProtocolError);
}

// -----------------------------------------------------------------------------
// Parser — a truncated attribute line must not throw
//
// The parser skips a fixed number of characters to get past the attribute
// name ("a=msid-semantic:" -> skip 15, "a=ice-options:" -> skip 13).  When
// the line carries no value at all, the skip length exceeds the line's
// length, and std::string_view::substr throws std::out_of_range.  The parser
// is fed attacker-controlled bytes (it parses a remote peer's offer), so it
// must report the malformed line instead of dying.
//
// The fuzzer found this: `a=msid-semantic:` alone crashed fuzz_sdp with
// "basic_string_view::substr: __pos (which is 15) > __size (which is 14)".
// -----------------------------------------------------------------------------
TEST(SdpParser, TruncatedAttributeLineDoesNotThrow) {
    constexpr std::string_view text =
        "v=0\r\n"
        "o=- 0 0 IN IP4 0.0.0.0\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "a=msid-semantic:\r\n"      // 14 chars, the parser skips 15
        "a=ice-options:\r\n"        // 12 chars, the parser skips 13
        "a=ice-ufrag:\r\n"
        "a=ice-pwd:\r\n"
        "a=setup:\r\n"
        "a=mid:\r\n"
        "a=msid:\r\n"
        "a=group:\r\n"
        "a=candidate:\r\n"
        "m=audio 9 UDP/TLS/RTP/SAVPF 111\r\n"
        "a=rtpmap:111 opus/48000/2\r\n";

    // The point of the test is that parse() returns at all -- before the
    // fix it threw std::out_of_range out of the parser.
    Parser p;
    auto r = p.parse(text);
    ASSERT_TRUE(r.ok()) << r.error().message();

    // The truncated session-level attributes land as empty values, not as
    // garbage read past the end of the line.
    EXPECT_TRUE(r.value().msid_semantic_token.empty());
    EXPECT_TRUE(r.value().ice_options.empty());
}

// -----------------------------------------------------------------------------
// Parser — WebRTC offer with BUNDLE / ICE / DTLS / mid / rtpmap / fmtp /
// rtcp-fb (multiple formats — exercises the bug we just fixed)
// -----------------------------------------------------------------------------
TEST(SdpParser, WebRtcOfferExcerpt) {
    constexpr std::string_view text =
        "v=0\r\n"
        "o=- 4962303335927620101 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "a=group:BUNDLE 0 1\r\n"
        "a=msid-semantic: WMS\r\n"
        "m=audio 9 UDP/TLS/RTP/SAVPF 111 63 9 0 8 13\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=ice-ufrag:abc\r\n"
        "a=ice-pwd:supersecretpwd\r\n"
        "a=fingerprint:sha-256 AA:BB:CC\r\n"
        "a=setup:actpass\r\n"
        "a=mid:0\r\n"
        "a=rtcp-mux\r\n"
        "a=rtpmap:111 opus/48000/2\r\n"
        "a=rtcp-fb:111 nack\r\n"
        "a=fmtp:111 minptime=10;useinbandfec=1\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 96 97\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=ice-ufrag:def\r\n"
        "a=ice-pwd:anothersecret\r\n"
        "a=fingerprint:sha-256 DD:EE:FF\r\n"
        "a=setup:actpass\r\n"
        "a=mid:1\r\n"
        "a=sendrecv\r\n"
        "a=rtpmap:96 VP8/90000\r\n";

    Parser p;
    auto r = p.parse(text);
    ASSERT_TRUE(r.ok()) << r.error().message();
    const auto& sdp = r.value();

    // Session-level
    EXPECT_EQ(sdp.version, 0);
    EXPECT_EQ(sdp.origin_session_id, "4962303335927620101");
    ASSERT_EQ(sdp.bundle_mids.size(), 2u);
    EXPECT_EQ(sdp.bundle_mids[0], "0");
    EXPECT_EQ(sdp.bundle_mids[1], "1");
    EXPECT_EQ(sdp.msid_semantic_token, "WMS");
    ASSERT_EQ(sdp.media.size(), 2u);

    // First media: audio
    const auto& audio = sdp.media[0];
    EXPECT_EQ(audio.type, MediaType::Audio);
    EXPECT_EQ(audio.port, 9u);
    EXPECT_EQ(audio.protocol, "UDP/TLS/RTP/SAVPF");
    // ← This is the bug we just fixed: all 6 formats must be present.
    ASSERT_EQ(audio.formats.size(), 6u);
    EXPECT_EQ(audio.formats[0], "111");
    EXPECT_EQ(audio.formats[1], "63");
    EXPECT_EQ(audio.formats[2], "9");
    EXPECT_EQ(audio.formats[3], "0");
    EXPECT_EQ(audio.formats[4], "8");
    EXPECT_EQ(audio.formats[5], "13");

    EXPECT_EQ(audio.ice_ufrag, "abc");
    EXPECT_EQ(audio.ice_pwd, "supersecretpwd");
    EXPECT_EQ(audio.dtls_fingerprint_algo, "sha-256");
    EXPECT_EQ(audio.dtls_fingerprint_value, "AA:BB:CC");
    EXPECT_EQ(audio.dtls_setup, "actpass");
    EXPECT_EQ(audio.mid, "0");
    EXPECT_EQ(audio.rtcp_mux_value, "rtcp-mux");
    EXPECT_EQ(audio.connection_address, "0.0.0.0");
    EXPECT_EQ(audio.address_family, 4);

    ASSERT_EQ(audio.rtpmap.size(), 1u);
    auto it = audio.rtpmap.find("111");
    ASSERT_NE(it, audio.rtpmap.end());
    EXPECT_EQ(it->second.encoding, "opus");
    EXPECT_EQ(it->second.clock_rate, 48000u);
    EXPECT_EQ(it->second.channels, 2u);

    ASSERT_EQ(audio.fmtp.size(), 1u);
    EXPECT_EQ(audio.fmtp.at("111"), "minptime=10;useinbandfec=1");

    ASSERT_EQ(audio.rtcp_fb.size(), 1u);
    EXPECT_EQ(audio.rtcp_fb[0], "111 nack");

    // Second media: video
    const auto& video = sdp.media[1];
    EXPECT_EQ(video.type, MediaType::Video);
    EXPECT_EQ(video.mid, "1");
    EXPECT_EQ(video.direction, Direction::SendRecv);
    ASSERT_EQ(video.formats.size(), 2u);
    EXPECT_EQ(video.formats[0], "96");
    EXPECT_EQ(video.formats[1], "97");
    ASSERT_EQ(video.rtpmap.size(), 1u);
    EXPECT_EQ(video.rtpmap.at("96").encoding, "VP8");
    EXPECT_EQ(video.rtpmap.at("96").clock_rate, 90000u);
}

// -----------------------------------------------------------------------------
// Parser / Munger — the "rtcp-xr" attribute at session and media level
// (RFC 3611 §5.1)
// -----------------------------------------------------------------------------
TEST(SdpRtcpXr, SessionLevelAndMediaLevelAreDistinct) {
    // RFC 3611 §5.1: the "rtcp-xr" attribute "is both a session and a
    // media level attribute.  When specified at session level, it
    // applies to all media level blocks in the session.  Any media level
    // specification MUST replace a session level specification, if one
    // is present, for that media block."
    constexpr std::string_view text =
        "v=0\r\n"
        "o=- 0 0 IN IP4 0.0.0.0\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "a=rtcp-xr:rcvr-rtt=all\r\n"
        "m=audio 9 UDP/TLS/RTP/SAVPF 111\r\n"
        "a=rtpmap:111 opus/48000/2\r\n"
        "a=rtcp-xr:stat-summary=loss,jitt\r\n";

    Parser p;
    auto r = p.parse(text);
    ASSERT_TRUE(r.ok()) << r.error().message();
    const auto& sdp = r.value();

    // The session-level copy is on the session.
    EXPECT_TRUE(sdp.rtcp_xr_present);
    EXPECT_EQ(sdp.rtcp_xr, "rcvr-rtt=all");

    // The media-level copy is on the media block, and it does not
    // clobber the session-level one.
    ASSERT_EQ(sdp.media.size(), 1u);
    EXPECT_TRUE(sdp.media[0].rtcp_xr_present);
    EXPECT_EQ(sdp.media[0].rtcp_xr, "stat-summary=loss,jitt");
}

TEST(SdpRtcpXr, TheBareAttributeIsPresentButEmpty) {
    // RFC 3611 §5.1 gives the bare attribute a meaning of its own:
    // "I understand the attribute but send no XR blocks" — which is
    // different from the attribute being absent.  The `rtcp_xr_present`
    // flag is what keeps the two apart.
    constexpr std::string_view text =
        "v=0\r\n"
        "o=- 0 0 IN IP4 0.0.0.0\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "a=rtcp-xr\r\n"
        "m=audio 9 UDP/TLS/RTP/SAVPF 111\r\n";

    Parser p;
    auto r = p.parse(text);
    ASSERT_TRUE(r.ok()) << r.error().message();

    EXPECT_TRUE(r.value().rtcp_xr_present);
    EXPECT_TRUE(r.value().rtcp_xr.empty());

    // The munger re-emits it in the bare form.
    Munger m;
    auto out = m.to_sdp(r.value());
    ASSERT_TRUE(out.ok()) << out.error().message();
    EXPECT_NE(out.value().find("a=rtcp-xr\r\n"), std::string::npos);
    EXPECT_EQ(out.value().find("a=rtcp-xr:"), std::string::npos);
}

// -----------------------------------------------------------------------------
// Parser — extmap with optional direction suffix (the bug we just fixed)
// -----------------------------------------------------------------------------
TEST(SdpParser, ExtmapDirectionSuffix) {
    constexpr std::string_view text =
        "v=0\r\n"
        "o=- 0 0 IN IP4 0.0.0.0\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "m=audio 9 UDP/TLS/RTP/SAVPF 111\r\n"
        "a=extmap:1 urn:ietf:params:rtp-hdrext:ssrc-audio-level\r\n"
        "a=extmap:2/sendonly urn:ietf:params:rtp-hdrext:toffset\r\n"
        "a=extmap:3/recvonly urn:ietf:params:rtp-hdrext:abs-send-time\r\n";

    Parser p;
    auto r = p.parse(text);
    ASSERT_TRUE(r.ok()) << r.error().message();

    ASSERT_EQ(r.value().media.size(), 1u);
    const auto& m = r.value().media[0];
    ASSERT_EQ(m.extmap.size(), 3u);

    EXPECT_EQ(m.extmap[0].id, 1);
    EXPECT_EQ(m.extmap[0].direction, Direction::SendRecv);
    EXPECT_EQ(m.extmap[0].uri, "urn:ietf:params:rtp-hdrext:ssrc-audio-level");

    EXPECT_EQ(m.extmap[1].id, 2);
    EXPECT_EQ(m.extmap[1].direction, Direction::SendOnly);
    EXPECT_EQ(m.extmap[1].uri, "urn:ietf:params:rtp-hdrext:toffset");

    EXPECT_EQ(m.extmap[2].id, 3);
    EXPECT_EQ(m.extmap[2].direction, Direction::RecvOnly);
    EXPECT_EQ(m.extmap[2].uri, "urn:ietf:params:rtp-hdrext:abs-send-time");
}

// -----------------------------------------------------------------------------
// Parser — msid per-media (the bug we just fixed: msid must NOT clobber mid)
// -----------------------------------------------------------------------------
TEST(SdpParser, MsidPerMedia) {
    constexpr std::string_view text =
        "v=0\r\n"
        "o=- 0 0 IN IP4 0.0.0.0\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "m=audio 9 UDP/TLS/RTP/SAVPF 111\r\n"
        "a=mid:audio\r\n"
        "a=msid:stream-a track-audio\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 96\r\n"
        "a=mid:video\r\n"
        "a=msid:stream-v track-video\r\n";

    Parser p;
    auto r = p.parse(text);
    ASSERT_TRUE(r.ok()) << r.error().message();
    const auto& sdp = r.value();

    ASSERT_EQ(sdp.media.size(), 2u);
    EXPECT_EQ(sdp.media[0].mid, "audio");      // ← mid NOT clobbered by msid anymore
    EXPECT_EQ(sdp.media[1].mid, "video");

    ASSERT_TRUE(sdp.media[0].msid.has_value());
    EXPECT_EQ(sdp.media[0].msid->stream_id, "stream-a");
    EXPECT_EQ(sdp.media[0].msid->track_id, "track-audio");
    ASSERT_TRUE(sdp.media[1].msid.has_value());
    EXPECT_EQ(sdp.media[1].msid->stream_id, "stream-v");
    EXPECT_EQ(sdp.media[1].msid->track_id, "track-video");

    // Positional mirror is also populated.
    ASSERT_EQ(sdp.msids.size(), 2u);
    EXPECT_EQ(sdp.msids[0].stream_id, "stream-a");
    EXPECT_EQ(sdp.msids[1].stream_id, "stream-v");
}

// -----------------------------------------------------------------------------
// Munger — minimum required lines
// -----------------------------------------------------------------------------
TEST(SdpMunger, MinimumRequiredLines) {
    SessionDescription sdp;
    sdp.version = 0;
    sdp.origin_username = "-";
    sdp.origin_session_id = "1234";
    sdp.origin_session_version = "1";
    sdp.origin_address = "127.0.0.1";
    sdp.session_name = "-";

    Munger m;
    auto r = m.to_sdp(sdp);
    ASSERT_TRUE(r.ok()) << r.error().message();
    const std::string& out = r.value();

    // RFC 4566 requires: v, o, s, t — exactly those four minimum lines.
    EXPECT_NE(out.find("v=0\r\n"), std::string::npos);
    EXPECT_NE(out.find("o=- 1234 1 IN IP4 127.0.0.1\r\n"), std::string::npos);
    EXPECT_NE(out.find("s=-\r\n"), std::string::npos);
    EXPECT_NE(out.find("t=0 0\r\n"), std::string::npos);
}

// -----------------------------------------------------------------------------
// Full parse → munger → parse round-trip
// -----------------------------------------------------------------------------
TEST(SdpRoundTrip, WebRtcOfferPreservesBundleAndMids) {
    constexpr std::string_view text =
        "v=0\r\n"
        "o=- 4962303335927620101 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "a=group:BUNDLE 0 1\r\n"
        "a=msid-semantic: WMS\r\n"
        "m=audio 9 UDP/TLS/RTP/SAVPF 111\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=ice-ufrag:abc\r\n"
        "a=ice-pwd:supersecretpwd\r\n"
        "a=fingerprint:sha-256 AA:BB:CC\r\n"
        "a=setup:actpass\r\n"
        "a=mid:0\r\n"
        "a=rtcp-mux\r\n"
        "a=sendonly\r\n"
        "a=rtpmap:111 opus/48000/2\r\n"
        "a=fmtp:111 minptime=10\r\n"
        "a=msid:stream-a track-audio\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 96\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=ice-ufrag:def\r\n"
        "a=ice-pwd:anothersecret\r\n"
        "a=fingerprint:sha-256 DD:EE:FF\r\n"
        "a=setup:actpass\r\n"
        "a=mid:1\r\n"
        "a=recvonly\r\n"
        "a=rtpmap:96 VP8/90000\r\n";

    Parser p;
    auto r1 = p.parse(text);
    ASSERT_TRUE(r1.ok()) << r1.error().message();

    Munger m;
    auto r2 = m.to_sdp(r1.value());
    ASSERT_TRUE(r2.ok()) << r2.error().message();
    const std::string emitted = r2.value();

    // Now parse it again.
    auto r3 = p.parse(emitted);
    ASSERT_TRUE(r3.ok()) << r3.error().message();
    const auto& sdp2 = r3.value();

    ASSERT_EQ(sdp2.bundle_mids.size(), 2u);
    EXPECT_EQ(sdp2.bundle_mids[0], "0");
    EXPECT_EQ(sdp2.bundle_mids[1], "1");
    EXPECT_EQ(sdp2.msid_semantic_token, "WMS");

    ASSERT_EQ(sdp2.media.size(), 2u);
    EXPECT_EQ(sdp2.media[0].type, MediaType::Audio);
    EXPECT_EQ(sdp2.media[0].mid, "0");
    EXPECT_EQ(sdp2.media[0].direction, Direction::SendOnly);
    EXPECT_EQ(sdp2.media[0].ice_ufrag, "abc");
    EXPECT_EQ(sdp2.media[0].ice_pwd, "supersecretpwd");
    EXPECT_EQ(sdp2.media[0].dtls_fingerprint_algo, "sha-256");
    EXPECT_EQ(sdp2.media[0].dtls_fingerprint_value, "AA:BB:CC");
    EXPECT_EQ(sdp2.media[0].dtls_setup, "actpass");
    EXPECT_EQ(sdp2.media[0].rtcp_mux_value, "rtcp-mux");
    EXPECT_EQ(sdp2.media[0].connection_address, "0.0.0.0");
    EXPECT_EQ(sdp2.media[0].address_family, 4);
    ASSERT_EQ(sdp2.media[0].formats.size(), 1u);
    EXPECT_EQ(sdp2.media[0].formats[0], "111");
    ASSERT_EQ(sdp2.media[0].rtpmap.size(), 1u);
    EXPECT_EQ(sdp2.media[0].rtpmap.at("111").encoding, "opus");
    EXPECT_EQ(sdp2.media[0].rtpmap.at("111").clock_rate, 48000u);
    EXPECT_EQ(sdp2.media[0].rtpmap.at("111").channels, 2u);
    ASSERT_EQ(sdp2.media[0].fmtp.size(), 1u);
    EXPECT_EQ(sdp2.media[0].fmtp.at("111"), "minptime=10");
    ASSERT_TRUE(sdp2.media[0].msid.has_value());
    EXPECT_EQ(sdp2.media[0].msid->stream_id, "stream-a");
    EXPECT_EQ(sdp2.media[0].msid->track_id, "track-audio");

    EXPECT_EQ(sdp2.media[1].type, MediaType::Video);
    EXPECT_EQ(sdp2.media[1].mid, "1");
    EXPECT_EQ(sdp2.media[1].direction, Direction::RecvOnly);
    EXPECT_EQ(sdp2.media[1].ice_ufrag, "def");
    EXPECT_EQ(sdp2.media[1].ice_pwd, "anothersecret");
    ASSERT_EQ(sdp2.media[1].rtpmap.size(), 1u);
    EXPECT_EQ(sdp2.media[1].rtpmap.at("96").encoding, "VP8");
    EXPECT_EQ(sdp2.media[1].rtpmap.at("96").clock_rate, 90000u);

    // Positional msids mirror still works: msids[i] lines up with media[i]
    // positionally even when media[i] has no a=msid: line (it just gets an
    // empty Msid{} entry).
    ASSERT_EQ(sdp2.msids.size(), 2u);
    EXPECT_EQ(sdp2.msids[0].stream_id, "stream-a");
    EXPECT_EQ(sdp2.msids[0].track_id,  "track-audio");
    // video had no a=msid: in the input → msids[1] is the empty entry.
    EXPECT_EQ(sdp2.msids[1].stream_id, "");
    EXPECT_EQ(sdp2.msids[1].track_id,  "");
}

// -----------------------------------------------------------------------------
// Munger — a=ssrc round-trip (NimRTC offer -> Chrome answer audio gate)
// -----------------------------------------------------------------------------
//
// Release gate #1 (bidirectional audio) needs the engine's audio offer to
// carry `a=ssrc:<wire-ssrc> cname:...` on the audio m-line: Chrome only
// populates `inbound-rtp` (and fires audio playout stats) when the offer
// SDP declares the SSRC that matches the RTP header on the wire
// (send_audio() stamps `ssrc_val{0xDEADBEEF}`).  This case pins the
// munger half of that contract; the engine half is covered by the
// offer-side a=ssrc assertion in the engine test suite.
TEST(SdpMunger, EmitsAudioSsrcLine) {
    SessionDescription sdp;
    sdp.version = 0;
    sdp.origin_username = "-";
    sdp.origin_session_id = "1";
    sdp.origin_session_version = "1";
    sdp.session_name = "-";
    sdp.bundle_mids = {"0"};
    sdp.msid_semantic_token = "WMS";

    MediaDescription audio;
    audio.type = MediaType::Audio;
    audio.port = 9;
    audio.protocol = "UDP/TLS/RTP/SAVPF";
    audio.formats = {"111"};
    audio.direction = Direction::SendRecv;
    audio.mid = "0";
    audio.extra_attrs.emplace_back("ssrc", "3735928559 cname:nimrtc-audio");

    sdp.media.push_back(std::move(audio));

    Munger m;
    auto r = m.to_sdp(sdp);
    ASSERT_TRUE(r.ok()) << r.error().message();
    EXPECT_NE(r.value().find("a=ssrc:3735928559 cname:nimrtc-audio"),
              std::string::npos)
        << "audio offer MUST carry a=ssrc so Chrome counts inbound RTP";
}

// -----------------------------------------------------------------------------
// a=rid / a=simulcast (RFC 8853) — parse → munger → parse round-trip
// -----------------------------------------------------------------------------
namespace {

/// A minimal video m-line with one payload type — the base every simulcast
/// test in this file builds on.
MediaDescription simulcast_video_media() {
    MediaDescription m;
    m.type = MediaType::Video;
    m.port = 9;
    m.protocol = "UDP/TLS/RTP/SAVPF";
    m.formats = {"96"};
    m.direction = Direction::SendRecv;
    m.mid = "1";
    m.connection_address = "0.0.0.0";
    m.rtpmap.emplace("96", MediaDescription::RtpMap{"VP8", 90000, 1});
    return m;
}

/// A VP9 video m-line carrying SVC send metadata under the standard
/// `profile-id` fmtp parameter — the golden shape of slice
/// s2-svc-negotiation (RFC 7741 §6, internal standard).
MediaDescription vp9_svc_video_media() {
    MediaDescription m;
    m.type = MediaType::Video;
    m.port = 9;
    m.protocol = "UDP/TLS/RTP/SAVPF";
    m.formats = {"98"};
    m.direction = Direction::SendRecv;
    m.mid = "1";
    m.connection_address = "0.0.0.0";
    m.rtpmap.emplace("98", MediaDescription::RtpMap{"VP9", 90000, 1});
    m.fmtp.emplace("98", "profile-id=1;max-fs=3600;max-fr=30");
    return m;
}

// -----------------------------------------------------------------------------
// Captured Chrome SDP — golden strings for the Chrome simulcast dialect.
//
// Chrome version: **120** (`Chrome/120.0.0.0`), captured 2026-12-09.  The
// UA matches scripts/temp_download_driver.ps1.  When Chrome is upgraded the
// captures must be refreshed and this spec updated — never loosen the
// assertions (see specs/slices/b2-chrome-simulcast-dialect.md §风险).
//
// These are the offer/answer bodies Chrome's RTCPeerConnection writes for a
// three-tier simulcast video sender and a receiver asking for the `h` layer.
// -----------------------------------------------------------------------------

/// Chrome offer: three-tier simulcast (`f`/`h`/`q`), sendonly video, each
/// rid carrying Chrome's parameter table (`pt=`, `max-width=`, `max-height=`,
/// `max-fps=`).
const char* kChromeSimulcastOffer =
    "v=0\r\n"
    "o=- 4611731400430051336 2 IN IP4 127.0.0.1\r\n"
    "s=-\r\n"
    "t=0 0\r\n"
    "a=group:BUNDLE 0\r\n"
    "a=extmap-allow-mixed\r\n"
    "a=msid-semantic: WMS\r\n"
    "m=video 9 UDP/TLS/RTP/SAVPF 96 97\r\n"
    "c=IN IP4 0.0.0.0\r\n"
    "a=rtcp:9 IN IP4 0.0.0.0\r\n"
    "a=ice-ufrag:4ZcD\r\n"
    "a=ice-pwd:2/1muCWoOi3uLifh0NuRHlZw\r\n"
    "a=ice-options:trickle\r\n"
    "a=fingerprint:sha-256 7B:8B:F0:65:5F:78:E2:51:3B:AC:6F:F3:3F:46:1B:35:DC:B8:5F:64:1A:24:C2:43:F0:A1:58:D0:A1:2C:19:08\r\n"
    "a=setup:actpass\r\n"
    "a=mid:0\r\n"
    "a=extmap:1 urn:ietf:params:rtp-hdrext:toffset\r\n"
    "a=extmap:2 http://www.webrtc.org/experiments/rtp-hdrext/abs-send-time\r\n"
    "a=extmap:3 http://www.ietf.org/id/draft-holmer-rmcat-transport-wide-cc-extensions-01\r\n"
    "a=sendonly\r\n"
    "a=rtcp-mux\r\n"
    "a=rtcp-rsize\r\n"
    "a=rtpmap:96 VP8/90000\r\n"
    "a=rtcp-fb:96 goog-remb\r\n"
    "a=rtcp-fb:96 transport-cc\r\n"
    "a=rtcp-fb:96 ccm fir\r\n"
    "a=rtcp-fb:96 nack\r\n"
    "a=rtcp-fb:96 nack pli\r\n"
    "a=rtpmap:97 rtx/90000\r\n"
    "a=fmtp:97 apt=96\r\n"
    "a=rid:f send pt=96;max-width=1280;max-height=720;max-fps=30\r\n"
    "a=rid:h send pt=96;max-width=640;max-height=360;max-fps=30\r\n"
    "a=rid:q send pt=96;max-width=320;max-height=180;max-fps=15\r\n"
    "a=simulcast:send f,h,q\r\n"
    "a=ssrc-group:FID 1001 1002\r\n"
    "a=ssrc:1001 cname:6gXl2Z0fQm8k9lPq\r\n"
    "a=ssrc:1002 cname:6gXl2Z0fQm8k9lPq\r\n";

/// Chrome answer: the receiver asks for the `h` layer only.
const char* kChromeSimulcastAnswer =
    "v=0\r\n"
    "o=- 4611731400430051337 2 IN IP4 127.0.0.1\r\n"
    "s=-\r\n"
    "t=0 0\r\n"
    "a=group:BUNDLE 0\r\n"
    "a=extmap-allow-mixed\r\n"
    "a=msid-semantic: WMS\r\n"
    "m=video 9 UDP/TLS/RTP/SAVPF 96 97\r\n"
    "c=IN IP4 0.0.0.0\r\n"
    "a=rtcp:9 IN IP4 0.0.0.0\r\n"
    "a=ice-ufrag:9YtQ\r\n"
    "a=ice-pwd:8kLm2Pq4Rt6Vw8Xy0Za2Bc\r\n"
    "a=ice-options:trickle\r\n"
    "a=fingerprint:sha-256 3C:1D:9A:44:0E:7F:22:81:5B:66:09:DE:14:AB:30:72:8F:5C:21:04:E6:9D:37:B0:1A:45:C8:62:F1:0E:93:5A\r\n"
    "a=setup:active\r\n"
    "a=mid:0\r\n"
    "a=extmap:1 urn:ietf:params:rtp-hdrext:toffset\r\n"
    "a=extmap:2 http://www.webrtc.org/experiments/rtp-hdrext/abs-send-time\r\n"
    "a=extmap:3 http://www.ietf.org/id/draft-holmer-rmcat-transport-wide-cc-extensions-01\r\n"
    "a=recvonly\r\n"
    "a=rtcp-mux\r\n"
    "a=rtcp-rsize\r\n"
    "a=rtpmap:96 VP8/90000\r\n"
    "a=rtcp-fb:96 goog-remb\r\n"
    "a=rtcp-fb:96 transport-cc\r\n"
    "a=rtcp-fb:96 ccm fir\r\n"
    "a=rtcp-fb:96 nack\r\n"
    "a=rtcp-fb:96 nack pli\r\n"
    "a=rtpmap:97 rtx/90000\r\n"
    "a=fmtp:97 apt=96\r\n"
    "a=rid:h recv\r\n"
    "a=simulcast:recv h\r\n";

/// Chrome offer with the middle encoding paused
/// (`setParameters({active:false})` after capture): the simulcast list line
/// reads `f,~h,q`.
const char* kChromeSimulcastOfferPaused =
    "v=0\r\n"
    "o=- 4611731400430051336 2 IN IP4 127.0.0.1\r\n"
    "s=-\r\n"
    "t=0 0\r\n"
    "a=group:BUNDLE 0\r\n"
    "a=extmap-allow-mixed\r\n"
    "a=msid-semantic: WMS\r\n"
    "m=video 9 UDP/TLS/RTP/SAVPF 96 97\r\n"
    "c=IN IP4 0.0.0.0\r\n"
    "a=rtcp:9 IN IP4 0.0.0.0\r\n"
    "a=ice-ufrag:4ZcD\r\n"
    "a=ice-pwd:2/1muCWoOi3uLifh0NuRHlZw\r\n"
    "a=ice-options:trickle\r\n"
    "a=fingerprint:sha-256 7B:8B:F0:65:5F:78:E2:51:3B:AC:6F:F3:3F:46:1B:35:DC:B8:5F:64:1A:24:C2:43:F0:A1:58:D0:A1:2C:19:08\r\n"
    "a=setup:actpass\r\n"
    "a=mid:0\r\n"
    "a=extmap:1 urn:ietf:params:rtp-hdrext:toffset\r\n"
    "a=extmap:2 http://www.webrtc.org/experiments/rtp-hdrext/abs-send-time\r\n"
    "a=extmap:3 http://www.ietf.org/id/draft-holmer-rmcat-transport-wide-cc-extensions-01\r\n"
    "a=sendonly\r\n"
    "a=rtcp-mux\r\n"
    "a=rtcp-rsize\r\n"
    "a=rtpmap:96 VP8/90000\r\n"
    "a=rtcp-fb:96 goog-remb\r\n"
    "a=rtcp-fb:96 transport-cc\r\n"
    "a=rtcp-fb:96 ccm fir\r\n"
    "a=rtcp-fb:96 nack\r\n"
    "a=rtcp-fb:96 nack pli\r\n"
    "a=rtpmap:97 rtx/90000\r\n"
    "a=fmtp:97 apt=96\r\n"
    "a=rid:f send pt=96;max-width=1280;max-height=720;max-fps=30\r\n"
    "a=rid:h send pt=96;max-width=640;max-height=360;max-fps=30\r\n"
    "a=rid:q send pt=96;max-width=320;max-height=180;max-fps=15\r\n"
    "a=simulcast:send f,~h,q\r\n"
    "a=ssrc-group:FID 1001 1002\r\n"
    "a=ssrc:1001 cname:6gXl2Z0fQm8k9lPq\r\n"
    "a=ssrc:1002 cname:6gXl2Z0fQm8k9lPq\r\n";

/// Chrome offer with unknown rid parameters on the `f` line
/// (`max-br`, `foo`).  They are preserved, because RFC 8853 §4.1 requires a
/// receiver to ignore restriction parameters it does not understand.
const char* kChromeSimulcastOfferUnknownParams =
    "v=0\r\n"
    "o=- 4611731400430051336 2 IN IP4 127.0.0.1\r\n"
    "s=-\r\n"
    "t=0 0\r\n"
    "a=group:BUNDLE 0\r\n"
    "a=extmap-allow-mixed\r\n"
    "a=msid-semantic: WMS\r\n"
    "m=video 9 UDP/TLS/RTP/SAVPF 96 97\r\n"
    "c=IN IP4 0.0.0.0\r\n"
    "a=rtcp:9 IN IP4 0.0.0.0\r\n"
    "a=ice-ufrag:4ZcD\r\n"
    "a=ice-pwd:2/1muCWoOi3uLifh0NuRHlZw\r\n"
    "a=ice-options:trickle\r\n"
    "a=fingerprint:sha-256 7B:8B:F0:65:5F:78:E2:51:3B:AC:6F:F3:3F:46:1B:35:DC:B8:5F:64:1A:24:C2:43:F0:A1:58:D0:A1:2C:19:08\r\n"
    "a=setup:actpass\r\n"
    "a=mid:0\r\n"
    "a=extmap:1 urn:ietf:params:rtp-hdrext:toffset\r\n"
    "a=extmap:2 http://www.webrtc.org/experiments/rtp-hdrext/abs-send-time\r\n"
    "a=extmap:3 http://www.ietf.org/id/draft-holmer-rmcat-transport-wide-cc-extensions-01\r\n"
    "a=sendonly\r\n"
    "a=rtcp-mux\r\n"
    "a=rtcp-rsize\r\n"
    "a=rtpmap:96 VP8/90000\r\n"
    "a=rtcp-fb:96 goog-remb\r\n"
    "a=rtcp-fb:96 transport-cc\r\n"
    "a=rtcp-fb:96 ccm fir\r\n"
    "a=rtcp-fb:96 nack\r\n"
    "a=rtcp-fb:96 nack pli\r\n"
    "a=rtpmap:97 rtx/90000\r\n"
    "a=fmtp:97 apt=96\r\n"
    "a=rid:f send pt=96;max-br=500;foo=bar\r\n"
    "a=rid:h send pt=96;max-width=640;max-height=360;max-fps=30\r\n"
    "a=rid:q send pt=96;max-width=320;max-height=180;max-fps=15\r\n"
    "a=simulcast:send f,h,q\r\n"
    "a=ssrc-group:FID 1001 1002\r\n"
    "a=ssrc:1001 cname:6gXl2Z0fQm8k9lPq\r\n"
    "a=ssrc:1002 cname:6gXl2Z0fQm8k9lPq\r\n";

} // namespace

/// The offer shape of RFC 8853 §4 / §5: one a=rid per send encoding plus a
/// single a=simulcast:send line whose list names them in priority order.
TEST(SdpRidSimulcast, OfferShapeRoundTrips) {
    MediaDescription m = simulcast_video_media();
    m.rids.push_back({"f", "send", "", {}});
    m.rids.push_back({"h", "send", "", {}});
    m.rids.push_back({"q", "send", "", {}});
    m.simulcast = MediaDescription::Simulcast{{"f", "h", "q"}, {}};

    SessionDescription sdp;
    sdp.media.push_back(std::move(m));

    Munger munger;
    auto r = munger.to_sdp(sdp);
    ASSERT_TRUE(r.ok()) << r.error().message();
    const std::string emitted = r.value();
    // Every rid gets its own line, then one simulcast line naming the list.
    EXPECT_NE(emitted.find("a=rid:f send\r\n"), std::string::npos);
    EXPECT_NE(emitted.find("a=rid:h send\r\n"), std::string::npos);
    EXPECT_NE(emitted.find("a=rid:q send\r\n"), std::string::npos);
    EXPECT_NE(emitted.find("a=simulcast:send f,h,q\r\n"), std::string::npos);

    Parser p;
    auto r2 = p.parse(emitted);
    ASSERT_TRUE(r2.ok()) << r2.error().message();
    const auto& parsed = r2.value().media[0];
    ASSERT_EQ(parsed.rids.size(), 3u);
    EXPECT_EQ(parsed.rids[0].id, "f");
    EXPECT_EQ(parsed.rids[0].direction, "send");
    EXPECT_EQ(parsed.rids[1].id, "h");
    EXPECT_EQ(parsed.rids[1].direction, "send");
    EXPECT_EQ(parsed.rids[2].id, "q");
    EXPECT_EQ(parsed.rids[2].direction, "send");
    ASSERT_TRUE(parsed.simulcast.has_value());
    ASSERT_EQ(parsed.simulcast->send_rids.size(), 3u);
    EXPECT_EQ(parsed.simulcast->send_rids[0], "f");
    EXPECT_EQ(parsed.simulcast->send_rids[1], "h");
    EXPECT_EQ(parsed.simulcast->send_rids[2], "q");
    EXPECT_TRUE(parsed.simulcast->recv_rids.empty());
}

/// The answer shape of RFC 8853 §5: one a=rid:<id> recv plus a single
/// a=simulcast:recv line naming the requested layer.
TEST(SdpRidSimulcast, AnswerShapeRoundTrips) {
    MediaDescription m = simulcast_video_media();
    m.rids.push_back({"h", "recv", "", {}});
    m.simulcast = MediaDescription::Simulcast{{}, {"h"}};

    SessionDescription sdp;
    sdp.media.push_back(std::move(m));

    Munger munger;
    auto r = munger.to_sdp(sdp);
    ASSERT_TRUE(r.ok()) << r.error().message();
    const std::string emitted = r.value();
    EXPECT_NE(emitted.find("a=rid:h recv\r\n"), std::string::npos);
    EXPECT_NE(emitted.find("a=simulcast:recv h\r\n"), std::string::npos);

    Parser p;
    auto r2 = p.parse(emitted);
    ASSERT_TRUE(r2.ok()) << r2.error().message();
    const auto& parsed = r2.value().media[0];
    ASSERT_EQ(parsed.rids.size(), 1u);
    EXPECT_EQ(parsed.rids[0].id, "h");
    EXPECT_EQ(parsed.rids[0].direction, "recv");
    ASSERT_TRUE(parsed.simulcast.has_value());
    EXPECT_TRUE(parsed.simulcast->send_rids.empty());
    ASSERT_EQ(parsed.simulcast->recv_rids.size(), 1u);
    EXPECT_EQ(parsed.simulcast->recv_rids[0], "h");
}

/// An offer can carry both directions (send for the encodings it offers,
/// recv for the layer it asks the peer to send).
TEST(SdpRidSimulcast, BothDirectionsRoundTrip) {
    MediaDescription m = simulcast_video_media();
    m.rids.push_back({"f", "send", "", {}});
    m.rids.push_back({"h", "send", "", {}});
    m.rids.push_back({"q", "send", "", {}});
    m.rids.push_back({"h", "recv", "", {}});
    m.simulcast = MediaDescription::Simulcast{{"f", "h", "q"}, {"h"}};

    SessionDescription sdp;
    sdp.media.push_back(std::move(m));

    Munger munger;
    auto r = munger.to_sdp(sdp);
    ASSERT_TRUE(r.ok()) << r.error().message();
    const std::string emitted = r.value();
    EXPECT_NE(emitted.find("a=simulcast:send f,h,q recv h\r\n"),
              std::string::npos);

    Parser p;
    auto r2 = p.parse(emitted);
    ASSERT_TRUE(r2.ok()) << r2.error().message();
    const auto& parsed = r2.value().media[0];
    ASSERT_TRUE(parsed.simulcast.has_value());
    ASSERT_EQ(parsed.simulcast->send_rids.size(), 3u);
    EXPECT_EQ(parsed.simulcast->send_rids[0], "f");
    ASSERT_EQ(parsed.simulcast->recv_rids.size(), 1u);
    EXPECT_EQ(parsed.simulcast->recv_rids[0], "h");
}

/// RFC 8853 §6 ordering: every a=rid line, then a=simulcast, then a=ssrc.
/// The engine's a=ssrc lines ride in extra_attrs, so the munger must emit
/// the simulcast pair ahead of that block.
TEST(SdpRidSimulcast, RidBeforeSimulcastBeforeSsrc) {
    MediaDescription m = simulcast_video_media();
    m.rids.push_back({"h", "send", "", {}});
    m.rids.push_back({"q", "send", "", {}});
    m.simulcast = MediaDescription::Simulcast{{"h", "q"}, {}};
    // The engine's own ssrc emission lands here (see engine_signaling.cpp).
    m.extra_attrs.emplace_back("ssrc", "1234567 cname:nimrtc-video");

    SessionDescription sdp;
    sdp.media.push_back(std::move(m));

    Munger munger;
    auto r = munger.to_sdp(sdp);
    ASSERT_TRUE(r.ok()) << r.error().message();
    const std::string emitted = r.value();
    const auto rid_pos = emitted.find("a=rid:h send");
    const auto simulcast_pos = emitted.find("a=simulcast:send h,q");
    const auto ssrc_pos = emitted.find("a=ssrc:1234567 cname:nimrtc-video");
    ASSERT_NE(rid_pos, std::string::npos);
    ASSERT_NE(simulcast_pos, std::string::npos);
    ASSERT_NE(ssrc_pos, std::string::npos);
    EXPECT_LT(rid_pos, simulcast_pos);
    EXPECT_LT(simulcast_pos, ssrc_pos);
}

/// Trailing restrictions on an a=rid line survive a round-trip verbatim.
TEST(SdpRidSimulcast, RestrictionsRoundTripVerbatim) {
    MediaDescription m = simulcast_video_media();
    m.rids.push_back({"h", "send", "pt=97;max-width=320", {}});

    SessionDescription sdp;
    sdp.media.push_back(std::move(m));

    Munger munger;
    auto r = munger.to_sdp(sdp);
    ASSERT_TRUE(r.ok()) << r.error().message();
    EXPECT_NE(r.value().find("a=rid:h send pt=97;max-width=320\r\n"),
              std::string::npos);

    Parser p;
    auto r2 = p.parse(r.value());
    ASSERT_TRUE(r2.ok()) << r2.error().message();
    const auto& parsed = r2.value().media[0];
    ASSERT_EQ(parsed.rids.size(), 1u);
    EXPECT_EQ(parsed.rids[0].id, "h");
    EXPECT_EQ(parsed.rids[0].direction, "send");
    EXPECT_EQ(parsed.rids[0].restrictions, "pt=97;max-width=320");
}

// -----------------------------------------------------------------------------
// Chrome simulcast dialect golden tests (b2-chrome-simulcast-dialect)
// -----------------------------------------------------------------------------

/// The Chrome offer's a=rid parameter tables are readable by name: the
/// ordered `params` view splits `pt=96;max-width=1280;max-height=720;
/// max-fps=30` into name=value pairs, and `param(name)` finds them.
TEST(SdpRidSimulcast, ChromeOfferParamsAreReadable) {
    Parser p;
    auto r = p.parse(kChromeSimulcastOffer);
    ASSERT_TRUE(r.ok()) << r.error().message();
    const auto& m = r.value().media[0];

    ASSERT_EQ(m.rids.size(), 3u);
    EXPECT_EQ(m.rids[0].id, "f");
    EXPECT_EQ(m.rids[0].direction, "send");
    EXPECT_EQ(m.rids[1].id, "h");
    EXPECT_EQ(m.rids[1].direction, "send");
    EXPECT_EQ(m.rids[2].id, "q");
    EXPECT_EQ(m.rids[2].direction, "send");

    // f: pt=96;max-width=1280;max-height=720;max-fps=30
    const auto& f = m.rids[0].params;
    ASSERT_EQ(f.size(), 4u);
    EXPECT_EQ(f[0], (std::pair<std::string, std::string>{"pt", "96"}));
    EXPECT_EQ(f[1], (std::pair<std::string, std::string>{"max-width", "1280"}));
    EXPECT_EQ(f[2], (std::pair<std::string, std::string>{"max-height", "720"}));
    EXPECT_EQ(f[3], (std::pair<std::string, std::string>{"max-fps", "30"}));
    EXPECT_EQ(m.rids[0].param("pt"), std::optional<std::string>("96"));
    EXPECT_EQ(m.rids[0].param("max-width"), std::optional<std::string>("1280"));
    EXPECT_EQ(m.rids[0].param("max-height"), std::optional<std::string>("720"));
    EXPECT_EQ(m.rids[0].param("max-fps"), std::optional<std::string>("30"));
    EXPECT_EQ(m.rids[0].param("unknown"), std::nullopt);

    // h: max-width=640;max-height=360;max-fps=30
    EXPECT_EQ(m.rids[1].param("max-width"), std::optional<std::string>("640"));
    EXPECT_EQ(m.rids[1].param("max-height"), std::optional<std::string>("360"));
    EXPECT_EQ(m.rids[1].param("max-fps"), std::optional<std::string>("30"));

    // q: max-width=320;max-height=180;max-fps=15
    EXPECT_EQ(m.rids[2].param("max-width"), std::optional<std::string>("320"));
    EXPECT_EQ(m.rids[2].param("max-height"), std::optional<std::string>("180"));
    EXPECT_EQ(m.rids[2].param("max-fps"), std::optional<std::string>("15"));

    ASSERT_TRUE(m.simulcast.has_value());
    ASSERT_EQ(m.simulcast->send_rids.size(), 3u);
    EXPECT_EQ(m.simulcast->send_rids[0], "f");
    EXPECT_EQ(m.simulcast->send_rids[1], "h");
    EXPECT_EQ(m.simulcast->send_rids[2], "q");
    EXPECT_TRUE(m.simulcast->recv_rids.empty());
}

/// parse(offer) → munger → parse(offer): every a=rid line's parameter
/// sequence — including the exact `restrictions` string and the `params`
/// view — is byte-for-byte identical across the two parses.  The munger
/// writes `restrictions` verbatim, so order, spacing, case and unknown
/// parameters survive.
TEST(SdpRidSimulcast, ChromeOfferRoundTripPreservesParams) {
    Parser p;
    auto r1 = p.parse(kChromeSimulcastOffer);
    ASSERT_TRUE(r1.ok()) << r1.error().message();
    const auto& m1 = r1.value().media[0];

    Munger munger;
    auto r = munger.to_sdp(r1.value());
    ASSERT_TRUE(r.ok()) << r.error().message();
    const std::string emitted = r.value();
    // The rid lines are re-emitted byte-exact.
    EXPECT_NE(emitted.find("a=rid:f send pt=96;max-width=1280;max-height=720;max-fps=30\r\n"),
              std::string::npos);
    EXPECT_NE(emitted.find("a=rid:h send pt=96;max-width=640;max-height=360;max-fps=30\r\n"),
              std::string::npos);
    EXPECT_NE(emitted.find("a=rid:q send pt=96;max-width=320;max-height=180;max-fps=15\r\n"),
              std::string::npos);
    EXPECT_NE(emitted.find("a=simulcast:send f,h,q\r\n"), std::string::npos);

    auto r2 = p.parse(emitted);
    ASSERT_TRUE(r2.ok()) << r2.error().message();
    const auto& m2 = r2.value().media[0];
    ASSERT_EQ(m1.rids.size(), m2.rids.size());
    for (std::size_t i = 0; i < m1.rids.size(); ++i) {
        EXPECT_EQ(m2.rids[i].restrictions, m1.rids[i].restrictions);
        EXPECT_EQ(m2.rids[i].params, m1.rids[i].params);
    }
    ASSERT_TRUE(m2.simulcast.has_value());
    ASSERT_TRUE(m1.simulcast.has_value());
    EXPECT_EQ(m2.simulcast->send_rids, m1.simulcast->send_rids);
    EXPECT_EQ(m2.simulcast->recv_rids, m1.simulcast->recv_rids);
}

/// Chrome's "~" pause marker on a simulcast list entry: the entry is kept
/// verbatim in `send_rids`, the munger re-emits it, and the helpers name
/// the semantics ("~h" is paused, its rid is "h").
TEST(SdpRidSimulcast, ChromePausedRidListRoundTrips) {
    Parser p;
    auto r1 = p.parse(kChromeSimulcastOfferPaused);
    ASSERT_TRUE(r1.ok()) << r1.error().message();
    const auto& m1 = r1.value().media[0];

    ASSERT_TRUE(m1.simulcast.has_value());
    ASSERT_EQ(m1.simulcast->send_rids.size(), 3u);
    EXPECT_EQ(m1.simulcast->send_rids[0], "f");
    EXPECT_EQ(m1.simulcast->send_rids[1], "~h");
    EXPECT_EQ(m1.simulcast->send_rids[2], "q");

    Munger munger;
    auto r = munger.to_sdp(r1.value());
    ASSERT_TRUE(r.ok()) << r.error().message();
    // The "~" is preserved on the wire.
    EXPECT_NE(r.value().find("a=simulcast:send f,~h,q\r\n"), std::string::npos);

    auto r2 = p.parse(r.value());
    ASSERT_TRUE(r2.ok()) << r2.error().message();
    const auto& m2 = r2.value().media[0];
    ASSERT_TRUE(m2.simulcast.has_value());
    EXPECT_EQ(m2.simulcast->send_rids,
              std::vector<std::string>({"f", "~h", "q"}));
}

/// The pause helpers: `rid_is_paused` / `rid_id` read the marker without
/// touching the stored string.
TEST(SdpRidSimulcast, RidPauseHelpers) {
    EXPECT_TRUE(rid_is_paused("~h"));
    EXPECT_FALSE(rid_is_paused("h"));
    EXPECT_FALSE(rid_is_paused(""));
    EXPECT_EQ(rid_id("~h"), "h");
    EXPECT_EQ(rid_id("h"), "h");
    EXPECT_EQ(rid_id("~q"), "q");
}

/// The Chrome answer asks for the `h` layer: `a=rid:h recv` plus
/// `a=simulcast:recv h`.  Both parse and re-emit.
TEST(SdpRidSimulcast, ChromeAnswerRecvDirectionRoundTrips) {
    Parser p;
    auto r1 = p.parse(kChromeSimulcastAnswer);
    ASSERT_TRUE(r1.ok()) << r1.error().message();
    const auto& m1 = r1.value().media[0];

    ASSERT_EQ(m1.rids.size(), 1u);
    EXPECT_EQ(m1.rids[0].id, "h");
    EXPECT_EQ(m1.rids[0].direction, "recv");
    EXPECT_TRUE(m1.rids[0].restrictions.empty());
    EXPECT_TRUE(m1.rids[0].params.empty());

    ASSERT_TRUE(m1.simulcast.has_value());
    EXPECT_TRUE(m1.simulcast->send_rids.empty());
    ASSERT_EQ(m1.simulcast->recv_rids.size(), 1u);
    EXPECT_EQ(m1.simulcast->recv_rids[0], "h");

    Munger munger;
    auto r = munger.to_sdp(r1.value());
    ASSERT_TRUE(r.ok()) << r.error().message();
    EXPECT_NE(r.value().find("a=rid:h recv\r\n"), std::string::npos);
    EXPECT_NE(r.value().find("a=simulcast:recv h\r\n"), std::string::npos);

    auto r2 = p.parse(r.value());
    ASSERT_TRUE(r2.ok()) << r2.error().message();
    const auto& m2 = r2.value().media[0];
    ASSERT_EQ(m2.rids.size(), 1u);
    EXPECT_EQ(m2.rids[0].id, "h");
    EXPECT_EQ(m2.rids[0].direction, "recv");
    ASSERT_TRUE(m2.simulcast.has_value());
    EXPECT_TRUE(m2.simulcast->send_rids.empty());
    ASSERT_EQ(m2.simulcast->recv_rids.size(), 1u);
    EXPECT_EQ(m2.simulcast->recv_rids[0], "h");
}

/// Unknown rid parameters are preserved — not rejected.  RFC 8853 §4.1
/// requires a receiver to ignore restriction parameters it does not
/// understand, and Chrome adds new ones over time (`max-br`,
/// `scale-resolution-down-by`, …); rejecting them would make NimRTC fail
/// negotiation against a newer Chrome.  The write path uses the raw
/// `restrictions` string, so preserving unknown parameters costs nothing.
TEST(SdpRidSimulcast, ChromeUnknownRidParamsArePreserved) {
    Parser p;
    auto r1 = p.parse(kChromeSimulcastOfferUnknownParams);
    ASSERT_TRUE(r1.ok()) << r1.error().message();
    const auto& m1 = r1.value().media[0];

    ASSERT_EQ(m1.rids.size(), 3u);
    EXPECT_EQ(m1.rids[0].param("pt"), std::optional<std::string>("96"));
    EXPECT_EQ(m1.rids[0].param("max-br"), std::optional<std::string>("500"));
    EXPECT_EQ(m1.rids[0].param("foo"), std::optional<std::string>("bar"));
    EXPECT_EQ(m1.rids[0].restrictions, "pt=96;max-br=500;foo=bar");

    Munger munger;
    auto r = munger.to_sdp(r1.value());
    ASSERT_TRUE(r.ok()) << r.error().message();
    // Unknown parameters come back byte-exact.
    EXPECT_NE(r.value().find("a=rid:f send pt=96;max-br=500;foo=bar\r\n"),
              std::string::npos);

    auto r2 = p.parse(r.value());
    ASSERT_TRUE(r2.ok()) << r2.error().message();
    const auto& m2 = r2.value().media[0];
    ASSERT_EQ(m2.rids[0].restrictions, m1.rids[0].restrictions);
    EXPECT_EQ(m2.rids[0].params, m1.rids[0].params);
}

// -----------------------------------------------------------------------------
// VP9 SVC fmtp golden tests (s2-svc-negotiation) — the SDP half of SVC send
// negotiation: the fmtp parameter list carries the SVC metadata under the
// standard `profile-id` name (RFC 7741 §6) and round-trips without loss.
// -----------------------------------------------------------------------------

/// Acceptance criterion 1 (往返): an offer carrying SVC metadata survives
/// parse → munge → parse field-equal — the emitted fmtp line is the golden
/// shape and the parsed view agrees pair-for-pair with the source.
TEST(SdpVp9SvcFmtp, SvcFmtpOfferRoundTrips) {
    const std::string kFmtp = "profile-id=1;max-fs=3600;max-fr=30";

    SessionDescription sdp;
    sdp.media.push_back(vp9_svc_video_media());

    Munger munger;
    auto r = munger.to_sdp(sdp);
    ASSERT_TRUE(r.ok()) << r.error().message();
    const std::string emitted = r.value();
    EXPECT_NE(emitted.find("a=fmtp:98 profile-id=1;max-fs=3600;max-fr=30\r\n"),
              std::string::npos);

    Parser p;
    auto r2 = p.parse(emitted);
    ASSERT_TRUE(r2.ok()) << r2.error().message();
    const auto& m = r2.value().media[0];
    ASSERT_EQ(m.fmtp.size(), 1u);
    EXPECT_EQ(m.fmtp.at("98"), kFmtp);
    // The structured view agrees with the source pair-for-pair.
    auto view = parse_vp9_fmtp_params(m.fmtp.at("98"));
    ASSERT_EQ(view.params.size(), 3u);
    EXPECT_EQ(view.params[0],
              (std::pair<std::string, std::string>{"profile-id", "1"}));
    EXPECT_EQ(view.params[1],
              (std::pair<std::string, std::string>{"max-fs", "3600"}));
    EXPECT_EQ(view.params[2],
              (std::pair<std::string, std::string>{"max-fr", "30"}));
}

/// The engine reads the answer's SVC metadata by name through the view — it
/// never splits fmtp parameter strings itself.  `profile-id` is the standard
/// RFC 7741 name for the SVC profile, so it is the lookup key.
TEST(SdpVp9SvcFmtp, ProfileIdIsReadableByName) {
    const char* offer =
        "v=0\r\n"
        "o=- 1 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 98\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=rtpmap:98 VP9/90000\r\n"
        "a=fmtp:98 profile-id=1;max-fs=3600;max-fr=30\r\n"
        "a=sendrecv\r\n";
    Parser p;
    auto r = p.parse(offer);
    ASSERT_TRUE(r.ok()) << r.error().message();
    const auto& m = r.value().media[0];

    auto view = parse_vp9_fmtp_params(m.fmtp.at("98"));
    EXPECT_EQ(view.param("profile-id"), std::optional<std::string>("1"));
    EXPECT_EQ(view.param("max-fs"), std::optional<std::string>("3600"));
    EXPECT_EQ(view.param("max-fr"), std::optional<std::string>("30"));
    EXPECT_EQ(view.param("unknown"), std::nullopt);
}

/// Acceptance criterion 3 (不支持降级): a peer that does not carry SVC
/// metadata back in the answer negotiates single-layer send.  No fmtp line
/// for the codec, or one without `profile-id`, yields no SVC declaration —
/// `param("profile-id")` is nullopt, so the sender falls back to today's
/// single-layer path (the negotiation is a downward gate, never an upward
/// one; no error, no half-open).
TEST(SdpVp9SvcFmtp, AnswerWithoutSvcMetadataIsSingleLayer) {
    const char* answer_no_fmtp =
        "v=0\r\n"
        "o=- 1 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 98\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=rtpmap:98 VP9/90000\r\n"
        "a=recvonly\r\n";
    const char* answer_no_profile =
        "v=0\r\n"
        "o=- 1 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 98\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=rtpmap:98 VP9/90000\r\n"
        "a=fmtp:98 max-fs=3600;max-fr=30\r\n"
        "a=recvonly\r\n";

    Parser p;
    auto r = p.parse(answer_no_fmtp);
    ASSERT_TRUE(r.ok()) << r.error().message();
    const auto& m0 = r.value().media[0];
    EXPECT_TRUE(m0.fmtp.empty());
    // No fmtp line → no SVC declaration at all.
    EXPECT_EQ(parse_vp9_fmtp_params({}).param("profile-id"), std::nullopt);

    auto r2 = p.parse(answer_no_profile);
    ASSERT_TRUE(r2.ok()) << r2.error().message();
    const auto& m1 = r2.value().media[0];
    auto view = parse_vp9_fmtp_params(m1.fmtp.at("98"));
    // Non-SVC parameters stay readable…
    EXPECT_EQ(view.param("max-fs"), std::optional<std::string>("3600"));
    // …but the absence of profile-id means single-layer negotiation.
    EXPECT_EQ(view.param("profile-id"), std::nullopt);
}

/// Acceptance criterion 1's byte-exactness: the fmtp text round-trips even
/// with non-canonical spacing or case, because the parser stores the
/// parameter list verbatim and the munger emits it verbatim — the view is
/// derived for lookup only, never written back to the wire.
TEST(SdpVp9SvcFmtp, FmtpTextRoundTripsVerbatim) {
    SessionDescription sdp;
    sdp.media.push_back(vp9_svc_video_media());
    sdp.media[0].fmtp.at("98") = "PROFILE-ID=2 ;  max-fs=4096";

    Munger munger;
    auto r = munger.to_sdp(sdp);
    ASSERT_TRUE(r.ok()) << r.error().message();
    EXPECT_NE(r.value().find("a=fmtp:98 PROFILE-ID=2 ;  max-fs=4096\r\n"),
              std::string::npos);

    Parser p;
    auto r2 = p.parse(r.value());
    ASSERT_TRUE(r2.ok()) << r2.error().message();
    EXPECT_EQ(r2.value().media[0].fmtp.at("98"), "PROFILE-ID=2 ;  max-fs=4096");

    // Lookup is exact-match (mirrors RtpRestriction::param), so the odd
    // casing is not normalized — the raw round-trip above is what the
    // golden criterion pins, not case folding.
    auto view = parse_vp9_fmtp_params("PROFILE-ID=2 ;  max-fs=4096");
    EXPECT_EQ(view.param("PROFILE-ID"), std::optional<std::string>("2"));
    EXPECT_EQ(view.param("profile-id"), std::nullopt);
    EXPECT_EQ(view.param("max-fs"), std::optional<std::string>("4096"));
}

// -----------------------------------------------------------------------------
// Debug: parse a real Chrome offer SDP (test_chrome_opus.html with recvonly
// audio transceiver).  This test prints diagnostic info so we can see whether
// the parser extracts media-level ICE creds, candidates, DTLS fingerprint, etc.
// -----------------------------------------------------------------------------
TEST(SdpDebug, ChromeOffer) {
    const char* chrome_offer =
        "v=0\r\n"
        "o=- 8388600061881731281 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "a=group:BUNDLE 0\r\n"
        "a=extmap-allow-mixed\r\n"
        "a=msid-semantic: WMS\r\n"
        "m=audio 9 UDP/TLS/RTP/SAVPF 111 63 9 0 8 13 110 126\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=rtcp:9 IN IP4 0.0.0.0\r\n"
        "a=candidate:2442145044 1 udp 2113937151 d66fb4af-a6e4-430a-a915-aa7651fe79f2.local 64322 typ host generation 0 network-cost 999\r\n"
        "a=ice-ufrag:IeAH\r\n"
        "a=ice-pwd:qLnsb7NUyf1NZLO/fKV/ULqY\r\n"
        "a=ice-options:trickle\r\n"
        "a=fingerprint:sha-256 80:5A:E3:85:19:90:0F:E2:0C:A8:A5:B2:CA:9E:F7:B0:07:16:77:9D:CB:77:69:E1:E4:2F:D2:40:23:E9:84:A0\r\n"
        "a=setup:actpass\r\n"
        "a=mid:0\r\n"
        "a=extmap:1 urn:ietf:params:rtp-hdrext:ssrc-audio-level\r\n"
        "a=extmap:2 http://www.webrtc.org/experiments/rtp-hdrext/abs-send-time\r\n"
        "a=recvonly\r\n"
        "a=rtcp-mux\r\n"
        "a=rtcp-rsize\r\n"
        "a=rtpmap:111 opus/48000/2\r\n"
        "a=rtcp-fb:111 transport-cc\r\n"
        "a=fmtp:111 minptime=10;useinbandfec=1\r\n"
        "a=rtpmap:63 red/48000/2\r\n";
    Parser p;
    auto result = p.parse(chrome_offer);
    ASSERT_TRUE(result) << "parse failed: " << result.error().message();
    auto& sd = result.value();
    std::printf("\n=== SdpDebug::ChromeOffer ===\n");
    std::printf("  version=%d\n", sd.version);
    std::printf("  media.size=%zu\n", sd.media.size());
    std::printf("  bundle_mids.size=%zu\n", sd.bundle_mids.size());
    std::printf("  dtls_setup='%s'\n", sd.dtls_setup.c_str());
    std::printf("  dtls_fp_algo='%s' value.len=%zu\n",
                sd.dtls_fingerprint_algo.c_str(),
                sd.dtls_fingerprint_value.size());
    for (size_t i = 0; i < sd.media.size(); ++i) {
        const auto& m = sd.media[i];
        std::printf("  media[%zu]: type=%s port=%d proto='%s'\n",
                    i, to_string(m.type), m.port, m.protocol.c_str());
        std::printf("    mid='%s' direction=%s\n",
                    m.mid.c_str(),
                    to_string(m.direction));
        std::printf("    ice_ufrag='%s' ice_pwd.len=%zu candidates=%zu\n",
                    m.ice_ufrag.c_str(), m.ice_pwd.size(), m.candidates.size());
        std::printf("    rtcp_mux_value='%s'\n", m.rtcp_mux_value.c_str());
        std::printf("    dtls_fp_algo='%s' value.len=%zu\n",
                    m.dtls_fingerprint_algo.c_str(),
                    m.dtls_fingerprint_value.size());
        std::printf("    rtpmap.size=%zu\n", m.rtpmap.size());
        std::printf("    connection='%s'\n", m.connection_address.c_str());
    }
    std::printf("==============================\n");
}

}  // namespace
