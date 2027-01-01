/**
 * @file tests/test_engine_sdp_alignment.cpp
 * @brief The answer is aligned with the offer's m-sections, one to one.
 *
 * Three properties are pinned down here, and they are the three the
 * 2027-01-01 review found unpinned (report `2027-01-01-review.md`, S1 /
 * A1 / A2):
 *
 *   1. **A mid is unique.**  A legacy offer carries no `a=mid:` at all,
 *      so the answer has to name each section itself.  The fallback used
 *      to be the offer's m-section *count*, which is one value shared by
 *      every section: two mid-less m-lines both answered `a=mid:2`, and
 *      the BUNDLE rebuild then emitted `a=group:BUNDLE 2 2`.  RFC 5888 §6
 *      wants the index, and so does the session model — it looks a
 *      transceiver up by mid and stops at the first match.
 *
 *   2. **A rejected section stays in the answer.**  RFC 3264 §6.1: the
 *      answer carries one m-section per offer m-section.  A section the
 *      peer rejected (`m=video 0 …`) or one whose type this engine does
 *      not handle (`m=text …`) is answered with port 0 and no format
 *      list — never dropped, because a shorter answer is a protocol error
 *      to the offerer.
 *
 *   3. **A rejected section describes no stream.**  It carries no
 *      `a=rtpmap:`, no `a=ssrc:`, and it is `a=inactive`; shipping a
 *      fingerprint, ICE credentials and an SSRC for a stream nobody
 *      agreed to open is how the port-0 answer used to be undermined by
 *      its own attributes.
 *
 *   4. **A rejected section is not bundled.**  Keeping the rejected
 *      sections in the answer (property 2) put their mids into the
 *      rebuilt `a=group:BUNDLE` line, where a port-0 section does not
 *      belong (RFC 8843 §7.1) — the 2027-01-02 review's S1.
 *
 * The suite uses the "shell" transport strategy (the sentinel
 * `test_engine_session` uses) so `open()` reaches the open state without
 * binding an ICE UDP socket: these cases are about SDP, not transport.
 */

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

#include <nimrtc/core/registry.hpp>
#include <nimrtc/engine/engine.hpp>

namespace {

using nimrtc::engine::EngineConfig;
using nimrtc::engine::NimRTCEngine;

/** Every `m=` line of @p sdp, in order.  Sections are cut at the `m=`
 *  lines, never by searching for the text of an m-line: two sections can
 *  carry identical text. */
std::vector<std::string> media_lines(const std::string& sdp) {
    std::vector<std::string> out;
    std::size_t pos = 0;
    std::size_t first = sdp.rfind("m=", 0) == 0 ? 0 : std::string::npos;
    if (first != std::string::npos) {
        std::size_t e = sdp.find("\r\n", first);
        out.push_back(sdp.substr(first, e - first));
        pos = first + 2;
    }
    while (true) {
        const std::size_t p = sdp.find("\nm=", pos);
        if (p == std::string::npos) break;
        const std::size_t s = p + 1;
        std::size_t e = sdp.find("\r\n", s);
        if (e == std::string::npos) e = sdp.size();
        out.push_back(sdp.substr(s, e - s));
        pos = s + 2;
    }
    return out;
}

/** The attributes of the m-section at @p index (the text after its `m=`
 *  line, up to the next `m=` line). */
std::string section_attrs(const std::string& sdp, std::size_t index) {
    std::vector<std::size_t> starts;
    std::size_t pos = 0;
    if (sdp.rfind("m=", 0) == 0) {
        starts.push_back(0);
        pos = 2;
    }
    while (true) {
        const std::size_t p = sdp.find("\nm=", pos);
        if (p == std::string::npos) break;
        starts.push_back(p + 1);
        pos = p + 3;
    }
    if (index >= starts.size()) return {};

    const std::size_t s = starts[index];
    std::size_t e = sdp.find("\r\n", s);
    if (e == std::string::npos) return {};
    const std::size_t end = (index + 1 < starts.size()) ? starts[index + 1]
                                                       : sdp.size();
    return sdp.substr(e, end - e);
}

/** The `a=mid:` value of the m-section at @p index, or "" when it has
 *  none. */
std::string mid_of(const std::string& sdp, std::size_t index) {
    const std::string attrs = section_attrs(sdp, index);
    const std::string key = "a=mid:";
    const std::size_t p = attrs.find(key);
    if (p == std::string::npos) return {};
    const std::size_t v = p + key.size();
    std::size_t e = v;
    while (e < attrs.size() && attrs[e] != '\r' && attrs[e] != '\n') ++e;
    return attrs.substr(v, e - v);
}

/** The media-level direction attribute of the m-section at @p index, or
 *  "" when the section carries none. */
std::string direction_of(const std::string& sdp, std::size_t index) {
    const std::string attrs = section_attrs(sdp, index);
    for (const char* dir : {"sendonly", "recvonly", "sendrecv", "inactive"}) {
        const std::string attr = std::string("a=") + dir;
        std::size_t p = attrs.find(attr);
        while (p != std::string::npos) {
            const std::size_t after = p + attr.size();
            const bool boundary = after >= attrs.size() ||
                                  attrs[after] == '\r' || attrs[after] == '\n';
            if (boundary) return dir;
            p = attrs.find(attr, p + 1);
        }
    }
    return {};
}

/** The mids listed in the `a=group:BUNDLE` line, in order. */
std::vector<std::string> bundle_mids(const std::string& sdp) {
    std::vector<std::string> out;
    const std::size_t p = sdp.find("a=group:BUNDLE");
    if (p == std::string::npos) return out;
    std::size_t e = sdp.find("\r\n", p);
    if (e == std::string::npos) e = sdp.size();
    const std::string line = sdp.substr(p, e - p);
    std::size_t i = line.find("BUNDLE");
    if (i == std::string::npos) return out;
    i = line.find(' ', i);
    while (i != std::string::npos && i + 1 < line.size()) {
        ++i;
        if (line[i] == ' ') continue;
        std::size_t j = i;
        while (j < line.size() && line[j] != ' ') ++j;
        out.push_back(line.substr(i, j - i));
        i = j;
    }
    return out;
}

class EngineSdpAlignment : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        nimrtc::core::register_all_default_plugins();
    }

    static EngineConfig make_test_config() {
        EngineConfig cfg;
        cfg.stun_server_host        = "";
        cfg.local_port_range_begin  = 53000;
        cfg.local_port_range_end    = 53100;
        cfg.transport_strategy_name = "shell";
        return cfg;
    }

    /** The audio half of a peer offer: a decodable Opus section. */
    static std::string audio_section(const char* mid_line) {
        return std::string("m=audio 9 UDP/TLS/RTP/SAVPF 111\r\n"
                           "c=IN IP4 0.0.0.0\r\n") +
               mid_line +
               "a=sendrecv\r\n"
               "a=rtcp-mux\r\n"
               "a=rtpmap:111 opus/48000/2\r\n";
    }
};

// ============================================================================
// 1. A mid is unique — the legacy offer with no `a=mid:` at all
// ============================================================================

TEST_F(EngineSdpAlignment, AMidlessMultiMLineOfferGetsUniqueMids) {
    EngineConfig cfg = make_test_config();
    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);

    // Not one `a=mid:` in the whole offer — the legacy shape.  The answer
    // has to invent both mids, and they must differ.
    const std::string peer_offer =
        "v=0\r\n"
        "o=- 4611731400430051336 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n" +
        audio_section("") +
        "m=video 9 UDP/TLS/RTP/SAVPF 102\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=sendrecv\r\n"
        "a=rtcp-mux\r\n"
        "a=rtpmap:102 H264/90000\r\n";

    const auto answer = engine.process_remote_sdp(peer_offer);
    ASSERT_TRUE(answer.has_value());
    ASSERT_FALSE(answer->empty());

    const auto lines = media_lines(*answer);
    ASSERT_EQ(lines.size(), 2u)
        << "the answer mirrors the offer's m-sections:\n" << *answer;

    const std::string mid0 = mid_of(*answer, 0);
    const std::string mid1 = mid_of(*answer, 1);
    EXPECT_FALSE(mid0.empty()) << "every answered m-section needs a mid:\n" << *answer;
    EXPECT_FALSE(mid1.empty()) << "every answered m-section needs a mid:\n" << *answer;
    EXPECT_NE(mid0, mid1)
        << "RFC 5888 §6: a mid is unique within the description.  The answer "
           "gave both m-sections the same mid:\n" << *answer;

    // The index is the identifier the rest of the world uses for this
    // case, and the session model keys its transceivers on it.
    EXPECT_EQ(mid0, "0");
    EXPECT_EQ(mid1, "1");

    const auto bundled = bundle_mids(*answer);
    ASSERT_EQ(bundled.size(), 2u) << *answer;
    EXPECT_NE(bundled[0], bundled[1])
        << "a=group:BUNDLE lists a mid once per section:\n" << *answer;

    engine.close();
}

// ============================================================================
// 2. A rejected section stays in the answer — port 0, no format list
// ============================================================================

TEST_F(EngineSdpAlignment, ASectionThePeerRejectedIsAnsweredRejected) {
    EngineConfig cfg = make_test_config();
    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);

    // The base audio + video transceivers exist as soon as the engine is
    // open; the offer below must not add another one for its rejected
    // section.
    const std::size_t base_transceivers = engine.transceivers().size();

    // The peer refuses video: `m=video 0` with no usable format list, which
    // is exactly what an offerer sends when it does not want that stream.
    const std::string peer_offer =
        "v=0\r\n"
        "o=- 4611731400430051336 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n" +
        audio_section("a=mid:0\r\n") +
        "m=video 0 UDP/TLS/RTP/SAVPF 102\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=mid:1\r\n"
        "a=inactive\r\n";

    const auto answer = engine.process_remote_sdp(peer_offer);
    ASSERT_TRUE(answer.has_value());
    ASSERT_FALSE(answer->empty());

    const auto lines = media_lines(*answer);
    ASSERT_EQ(lines.size(), 2u)
        << "RFC 3264 §6.1: the answer has one m-section per offer m-section:\n"
        << *answer;
    EXPECT_EQ(lines[1], "m=video 0 UDP/TLS/RTP/SAVPF")
        << "a stream the peer rejected must be answered with port 0 and no "
           "format list:\n" << *answer;

    const std::string attrs = section_attrs(*answer, 1);
    EXPECT_EQ(attrs.find("a=rtpmap:"), std::string::npos)
        << "a rejected section names no codec:\n" << attrs;
    EXPECT_EQ(attrs.find("a=ssrc:"), std::string::npos)
        << "a rejected section names no SSRC:\n" << attrs;
    EXPECT_EQ(direction_of(*answer, 1), "inactive")
        << "neither side may believe a rejected stream is open:\n" << *answer;

    // The audio section is untouched: this is about the rejected one.
    EXPECT_EQ(lines[0].rfind("m=audio 9 ", 0), 0u) << *answer;

    // No transceiver may be created for a section that carries no media.
    // The engine's own base transceivers exist before the offer (that is
    // why the count — not the mid — is the thing to compare: the base
    // video transceiver already owns a mid of its own).
    EXPECT_EQ(engine.transceivers().size(), base_transceivers)
        << "a rejected m-section must not become a transceiver";

    // And the rejected section is not bundled.  A BUNDLE group names the
    // sections that share one transport (RFC 8843 §7.1), and a port-0
    // section carries no media: naming it in the group hands the peer a
    // dead mid, and a peer that validates the group (libwebrtc does) can
    // give up on BUNDLE altogether instead of on that one section.
    const auto bundled = bundle_mids(*answer);
    EXPECT_EQ(std::find(bundled.begin(), bundled.end(), "1"), bundled.end())
        << "the rejected section must not appear in a=group:BUNDLE:\n"
        << *answer;
    EXPECT_NE(std::find(bundled.begin(), bundled.end(), "0"), bundled.end())
        << "the accepted section is still bundled:\n" << *answer;

    engine.close();
}

// ============================================================================
// 3. A section we cannot handle is answered rejected, not dropped
// ============================================================================

TEST_F(EngineSdpAlignment, AnUnhandledMediaTypeIsAnsweredRejected) {
    EngineConfig cfg = make_test_config();
    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);

    // `m=text` is a type this engine has no handler for.  Dropping it from
    // the answer would leave a one-section answer to a two-section offer.
    const std::string peer_offer =
        "v=0\r\n"
        "o=- 4611731400430051336 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n" +
        audio_section("a=mid:0\r\n") +
        "m=text 9 UDP/TLS/RTP/SAVPF 100\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=mid:1\r\n"
        "a=sendrecv\r\n"
        "a=rtpmap:100 t140/1000\r\n";

    const auto answer = engine.process_remote_sdp(peer_offer);
    ASSERT_TRUE(answer.has_value());
    ASSERT_FALSE(answer->empty());

    const auto lines = media_lines(*answer);
    ASSERT_EQ(lines.size(), 2u)
        << "an m-section we cannot handle is answered rejected, not dropped — "
           "the offerer reads a shorter answer as a protocol error:\n"
        << *answer;

    // The m-line keeps the offer's type, with port 0 and no format list.
    EXPECT_EQ(lines[1].rfind("m=text 0 ", 0), 0u) << *answer;
    EXPECT_EQ(section_attrs(*answer, 1).find("a=rtpmap:"), std::string::npos)
        << "a rejected section names no codec:\n" << *answer;
    EXPECT_EQ(direction_of(*answer, 1), "inactive") << *answer;

    // Kept in the answer, but not in the BUNDLE group (same rule as the
    // peer-rejected case): a rejected section shares no transport.
    const auto bundled = bundle_mids(*answer);
    ASSERT_EQ(bundled.size(), 1u)
        << "only the audio section is bundled:\n" << *answer;
    EXPECT_EQ(bundled[0], "0") << *answer;

    engine.close();
}

} // namespace
