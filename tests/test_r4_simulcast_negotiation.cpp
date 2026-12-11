/**
 * @file tests/test_r4_simulcast_negotiation.cpp
 * @brief R4 — the simulcast negotiation: offer/answer shapes
 *        (specs/slices/r4-simulcast-negotiation.md 验收标准 1–2).
 *
 * ## What this file proves
 *
 * The offer side of RFC 8853 is one `rid:` line per send encoding plus
 * one `simulcast:send` line naming the ladder in priority order; the
 * answer side is the single rid the answerer requests.  The engine's own
 * SDP writer lives in the signalling plane (not writable in this slice),
 * so the negotiation *state* carries the values and the SDP module
 * writes them.  The shapes are exercised two ways:
 *
 *   1. **through the SDP module** — a MediaDescription built from the
 *      negotiation state round-trips through the munger and the parser;
 *   2. **through the pure builders** — `offer_rid_list` / `answer_rid_list`
 *      produce exactly the list bodies the SDP module writes.
 *
 * The engine-level half of criterion 2 (the requested rid's SSRC on the
 * wire) lives in test_r4_layer_selection.cpp, which runs the engine.
 *
 * ## Why this file includes a private engine header
 *
 * `video_simulcast_negotiation.hpp` is the engine-private collaborator
 * this slice ships (计划 §2 R4 names it explicitly).  It is header-only
 * and has no engine dependencies, so a test can pin the pure builders
 * without constructing an engine — the same pattern the engine's other
 * negotiation collaborator (`video_rtx_negotiation.hpp`) is tested by.
 */

#include <cstdint>
#include <string>
#include <vector>

#include <nimrtc/engine/engine.hpp>
#include <nimrtc/sdp/session_description.hpp>

#include "video_simulcast_negotiation.hpp"

#include <gtest/gtest.h>

namespace nd = nimrtc::sdp;
namespace ned = nimrtc::engine::detail;
using nimrtc::engine::EngineConfig;

namespace {

/// A minimal video m-line with one payload type — the base every
/// MediaDescription in this file builds on.
nd::MediaDescription simulcast_video_media() {
    nd::MediaDescription m;
    m.type = nd::MediaType::Video;
    m.port = 9;
    m.protocol = "UDP/TLS/RTP/SAVPF";
    m.formats = {"96"};
    m.direction = nd::Direction::SendRecv;
    m.mid = "1";
    m.connection_address = "0.0.0.0";
    m.rtpmap.emplace("96", nd::MediaDescription::RtpMap{"VP8", 90000, 1});
    return m;
}

/** The offer's media section, built from a negotiation state: one rid
 *  line per offered encoding, then the simulcast:send list. */
nd::MediaDescription offer_media_from(const ned::VideoSimulcastNegotiation& n) {
    nd::MediaDescription m = simulcast_video_media();
    for (const auto& rid : n.offer_rids) {
        m.rids.push_back({rid, "send", "", {}});
    }
    nd::MediaDescription::Simulcast sim;
    sim.send_rids = n.offer_rids;
    m.simulcast = std::move(sim);
    return m;
}

/** The answer's media section: the requested rid as a recv restriction
 *  and as the sole simulcast:recv entry. */
nd::MediaDescription answer_media_from(const ned::VideoSimulcastNegotiation& n) {
    nd::MediaDescription m = simulcast_video_media();
    m.rids.push_back({n.requested_rid, "recv", "", {}});
    nd::MediaDescription::Simulcast sim;
    sim.recv_rids = {n.requested_rid};
    m.simulcast = std::move(sim);
    return m;
}

}  // namespace

// ---------------------------------------------------------------------------
// 验收标准 1: the RFC 8853 offer/answer shapes round-trip through the SDP
// module when built from the negotiation state.
// ---------------------------------------------------------------------------

TEST(R4SimulcastNegotiation, OfferShapeFromTheNegotiationStateRoundTrips) {
    ned::VideoSimulcastNegotiation n;
    n.enabled = true;
    n.offer_rids = {"f", "h", "q"};

    nd::SessionDescription sdp;
    sdp.media.push_back(offer_media_from(n));

    nd::Munger munger;
    auto r = munger.to_sdp(sdp);
    ASSERT_TRUE(r.ok()) << r.error().message();
    const std::string emitted = r.value();

    // One rid line per offered encoding, then one simulcast line naming
    // the ladder in the negotiation's priority order.
    EXPECT_NE(emitted.find("a=rid:f send\r\n"), std::string::npos);
    EXPECT_NE(emitted.find("a=rid:h send\r\n"), std::string::npos);
    EXPECT_NE(emitted.find("a=rid:q send\r\n"), std::string::npos);
    EXPECT_NE(emitted.find("a=simulcast:send f,h,q\r\n"), std::string::npos);

    nd::Parser parser;
    auto r2 = parser.parse(emitted);
    ASSERT_TRUE(r2.ok()) << r2.error().message();
    const auto& parsed = r2.value().media[0];
    ASSERT_EQ(parsed.rids.size(), 3u);
    EXPECT_EQ(parsed.rids[0].id, "f");
    EXPECT_EQ(parsed.rids[0].direction, "send");
    EXPECT_EQ(parsed.rids[2].id, "q");
    ASSERT_TRUE(parsed.simulcast.has_value());
    EXPECT_EQ(parsed.simulcast->send_rids, std::vector<std::string>({"f", "h", "q"}));
    EXPECT_TRUE(parsed.simulcast->recv_rids.empty());
}

TEST(R4SimulcastNegotiation, AnswerShapeFromTheRequestedRidRoundTrips) {
    ned::VideoSimulcastNegotiation n;
    n.enabled = true;
    n.offer_rids = {"f", "h", "q"};
    n.requested_rid = "h";

    nd::SessionDescription sdp;
    sdp.media.push_back(answer_media_from(n));

    nd::Munger munger;
    auto r = munger.to_sdp(sdp);
    ASSERT_TRUE(r.ok()) << r.error().message();
    const std::string emitted = r.value();
    EXPECT_NE(emitted.find("a=rid:h recv\r\n"), std::string::npos);
    EXPECT_NE(emitted.find("a=simulcast:recv h\r\n"), std::string::npos);

    nd::Parser parser;
    auto r2 = parser.parse(emitted);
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

// ---------------------------------------------------------------------------
// The pure builders — the list bodies the SDP module writes.
// ---------------------------------------------------------------------------

TEST(R4SimulcastNegotiation, OfferRidListKeepsThePriorityOrder) {
    ned::VideoSimulcastNegotiation n;
    n.enabled = true;
    n.offer_rids = {"f", "h", "q"};
    EXPECT_EQ(ned::offer_rid_list(n), "f,h,q");
}

TEST(R4SimulcastNegotiation, AnswerRidListIsTheRequestedRid) {
    ned::VideoSimulcastNegotiation n;
    n.enabled = true;
    n.offer_rids = {"f", "h", "q"};
    n.requested_rid = "h";
    // 验收标准 2 (answer side): the answer names exactly the rid the
    // answerer requests, and that rid is one of the offered layers.
    EXPECT_EQ(ned::answer_rid_list(n), "h");
    bool offered = false;
    for (const auto& rid : n.offer_rids) {
        if (rid == n.requested_rid) offered = true;
    }
    EXPECT_TRUE(offered);
}

// ---------------------------------------------------------------------------
// The send-rate rule: the requested layer at full rate, the unrequested
// layers reduced (not stopped), everything outside the ladder untouched.
// ---------------------------------------------------------------------------

TEST(R4SimulcastNegotiation, SendRateIsFullForEnabledLayersAndHalvedForTheRest) {
    ned::VideoSimulcastNegotiation n;
    n.enabled = true;
    n.offer_rids = {"f", "h", "q"};
    n.enabled_rids = {"h"};

    // The requested layer sends at 100 %.
    EXPECT_EQ(ned::send_rate_percent_of(n, "h"), 100u);
    // A layer the peer did not request is reduced — not stopped.
    EXPECT_EQ(ned::send_rate_percent_of(n, "f"),
              ned::kSimulcastReducedRatePercent);
    EXPECT_EQ(ned::send_rate_percent_of(n, "q"),
              ned::kSimulcastReducedRatePercent);
    // The primary encoding (rid "") and an encoding outside the ladder
    // are never part of the simulcast contract.
    EXPECT_EQ(ned::send_rate_percent_of(n, ""), 100u);
    EXPECT_EQ(ned::send_rate_percent_of(n, "screen"), 100u);
    // Simulcast off: every encoding at full rate.
    ned::VideoSimulcastNegotiation off;
    off.enabled = false;
    EXPECT_EQ(ned::send_rate_percent_of(off, "h"), 100u);
}

// ---------------------------------------------------------------------------
// The band table and the switching rule (spec §接收端层选择).
// ---------------------------------------------------------------------------

TEST(R4SimulcastNegotiation, BandsAreOrderedAndBoundariesAreShared) {
    // f = 160x120, q = 320x180, h = 640x480 at 30 fps.  The nominal
    // bitrates are 57.6 kbps, 172.8 kbps and 921.6 kbps, so the sorted
    // order is f, q, h and the shared boundaries sit at the midpoints.
    const auto bands = ned::derive_simulcast_bands(
        {{"f", 160, 120}, {"h", 640, 480}, {"q", 320, 180}}, 30);

    ASSERT_EQ(bands.size(), 3u);
    EXPECT_EQ(bands[0].rid, "f");
    EXPECT_EQ(bands[1].rid, "q");
    EXPECT_EQ(bands[2].rid, "h");

    // The lowest band starts at 0 and the highest is unbounded, so an
    // estimate always falls in exactly one band.
    EXPECT_EQ(bands[0].lower_bps, 0u);
    EXPECT_EQ(bands[2].upper_bps, std::uint32_t(-1));

    // A consecutive pair shares its boundary — the same number from both
    // sides, so a crossing does not depend on which band you read it from.
    EXPECT_EQ(bands[0].upper_bps, bands[1].lower_bps);
    EXPECT_EQ(bands[1].upper_bps, bands[2].lower_bps);
    EXPECT_EQ(bands[0].upper_bps, (57600u + 172800u) / 2u);
}

TEST(R4SimulcastNegotiation, CrossingMovesOneStepAndClampsAtTheEnds) {
    const auto bands = ned::derive_simulcast_bands(
        {{"f", 160, 120}, {"h", 640, 480}, {"q", 320, 180}}, 30);

    // Inside the current band: no change.
    EXPECT_EQ(ned::decide_simulcast_switch(bands, 1, 300'000, 0), 1u);
    // Below the band (minus hysteresis): drop one step.
    EXPECT_EQ(ned::decide_simulcast_switch(bands, 1, 100'000, 0), 0u);
    // Above the band (plus hysteresis): rise one step.
    EXPECT_EQ(ned::decide_simulcast_switch(bands, 1, 600'000, 0), 2u);
    // The ends clamp: no layer below the lowest, none above the highest.
    EXPECT_EQ(ned::decide_simulcast_switch(bands, 0, 1'000, 0), 0u);
    EXPECT_EQ(ned::decide_simulcast_switch(bands, 2, 100'000'000, 0), 2u);
}

TEST(R4SimulcastNegotiation, HysteresisKeepsABoundaryCrossingInsideTheBand) {
    const auto bands = ned::derive_simulcast_bands(
        {{"f", 160, 120}, {"h", 640, 480}, {"q", 320, 180}}, 30);
    const std::uint32_t hyst = 20'000;

    // An estimate just past the band's upper edge: with no hysteresis it
    // rises; the hysteresis band absorbs the crossing and it stays.
    EXPECT_EQ(ned::decide_simulcast_switch(bands, 1, 550'000, 0), 2u);
    EXPECT_EQ(ned::decide_simulcast_switch(bands, 1, 550'000, hyst), 1u);
    // The same from above: a drop just under the lower edge is absorbed.
    EXPECT_EQ(ned::decide_simulcast_switch(bands, 2, 540'000, 0), 1u);
    EXPECT_EQ(ned::decide_simulcast_switch(bands, 2, 540'000, hyst), 2u);
    // A crossing bigger than the hysteresis band still moves.
    EXPECT_EQ(ned::decide_simulcast_switch(bands, 1, 620'000, hyst), 2u);
    EXPECT_EQ(ned::decide_simulcast_switch(bands, 2, 400'000, hyst), 1u);
}
