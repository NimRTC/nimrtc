/**
 * @file tests/test_r2_fec_budget.cpp
 * @brief v1.4 R2 (FEC slice, acceptance #5 / #4 / #6) — the sender's
 *        budget (the cumulative cap + the pacer clamp) and the engine's
 *        FEC counters.
 *
 * The FEC *format* lives in `nimrtc::fec`, the codec behind the seam in
 * `plugins::IRedundancyCodec` — but how much to protect is a *budget*
 * the engine owns, in `nimrtc::engine::detail::FecState` (R2-2).  This
 * file pins that budget deterministically, exactly where the sender
 * enforces it:
 *
 *   1. **The cumulative cap** — a completed group's repair is only taken
 *      while the total repair bytes stay within `fec_overhead_percent` of
 *      the protected media bytes; a group that would push the cumulative
 *      over the cap is dropped whole (宁可不发 — the sender prefers no
 *      repair over an over-budget one).
 *   2. **The pacer clamp** — a repair only rides while the media alone has
 *      not saturated the scheduler's video pacing rate over the sliding
 *      window; when the link is tight repairs are suspended and the actual
 *      overhead gauge (`fec_overhead_bps()`) decays to 0.  A zero pacer
 *      rate (no pacer configured) disables the clamp.
 *   3. **The engine counters** — FEC is off by default (an empty scheme
 *      and a non-whitelisted profile protect nothing), and a media packet
 *      dropped before the receiver is recovered from the FEC stream and
 *      counted in `fec_recovered()` — the recovery is FEC, not RTX
 *      retransmission.
 *
 * The engine-level tests use the shell transport strategy (no ICE / DTLS /
 * SRTP), the same seam the R1 engine tests drive.
 */

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include <nimrtc/core/bytes.hpp>
#include <nimrtc/core/registry.hpp>
#include <nimrtc/engine/engine.hpp>
#include <nimrtc/fec/fec.hpp>
#include <nimrtc/plugins/redundancy_codec.hpp>
#include <nimrtc/rtp/packet.hpp>

// The engine's implementation directory, so the test can drive the budget
// exactly where the sender enforces it (the tests/CMakeLists.txt target
// puts it on the include path, like test_r4_simulcast_negotiation).
#include "engine_fec_state.hpp"

namespace {

using nimrtc::core::ByteBuffer;
using nimrtc::core::ByteSpan;
using nimrtc::engine::EngineConfig;
using nimrtc::engine::NimRTCEngine;
using nimrtc::engine::detail::FecState;
using nimrtc::plugins::FecMediaPacket;
using nimrtc::plugins::IRedundancyCodec;
using nimrtc::plugins::IRedundancyCodecFactory;

/** The video payload type the protected stream uses (the engine's default;
 *  the FEC payload type is derived from it). */
constexpr std::uint8_t kVideoPt = 102;

/** The audio payload type the shell config negotiates (RFC 7587 Opus). */
constexpr std::uint8_t kAudioPt = 111;

/** The derived FEC payload type for {video 102, rtx 103, audio 111, DTMF
 *  126}: the lowest free dynamic type, 96. */
constexpr std::uint8_t kFecPt = 96;

// ---------------------------------------------------------------------------
// RTP synthesis
// ---------------------------------------------------------------------------

/** Build a 12-byte-header RTP packet (no extension, no CSRC, no padding). */
ByteBuffer make_rtp(std::uint32_t ssrc, std::uint16_t seq, std::uint8_t pt,
                    std::uint32_t ts, bool marker,
                    const std::vector<std::uint8_t>& payload) {
    nimrtc::rtp::PacketBuilder pb;
    pb.set_ssrc(ssrc)
      .set_seq(seq)
      .set_timestamp(ts)
      .set_payload_type(pt)
      .set_marker(marker);
    pb.set_payload(ByteSpan{payload.data(), payload.size()});
    return pb.build();
}

// ---------------------------------------------------------------------------
// The unit fixture — the sender's budget in `detail::FecState`
// ---------------------------------------------------------------------------

class FecBudgetUnitTest : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        nimrtc::core::register_all_default_plugins();
        // Force fec_codec.o into this binary so the "ulpfec" / "flexfec"
        // static registrars run (Q1-a).
        nimrtc::fec::register_default_plugins();
    }

    /** The RFC 5109 codec the sender protects with. */
    static const IRedundancyCodec* ulpfec() {
        const IRedundancyCodecFactory* factory =
            nimrtc::plugins::resolve_redundancy_codec(
                nimrtc::plugins::kXorMaskFecSchemeId);
        return factory != nullptr ? factory->create() : nullptr;
    }

    /** A sender with the scheme resolved and the FEC payload type derived
     *  from the session's dynamic payload types. */
    static FecState make_state(std::uint8_t overhead_percent) {
        FecState state(overhead_percent);
        state.set_codec(ulpfec());
        const std::array<std::uint8_t, 3> taken{103, kAudioPt, 126};
        state.set_video_payload_type(kVideoPt, taken);
        return state;
    }

    /** A deterministic payload of @p size bytes. */
    static std::vector<std::uint8_t> payload(std::size_t size,
                                             std::uint8_t seed) {
        std::vector<std::uint8_t> p(size);
        for (std::size_t i = 0; i < size; ++i) {
            p[i] = static_cast<std::uint8_t>(seed + i);
        }
        return p;
    }

    /** Feed one complete group (kFecTargetGroupSize packets) and return
     *  the repair packet the budget allowed, if any. */
    static std::optional<nimrtc::plugins::FecRepairPacket>
    feed_group(FecState& state, std::uint16_t base_seq, std::uint32_t ts_base,
               const std::vector<std::uint8_t>& media) {
        for (std::size_t i = 0; i < nimrtc::engine::detail::kFecTargetGroupSize;
             ++i) {
            const auto pkt = make_rtp(kSsrc, static_cast<std::uint16_t>(base_seq + i),
                                      kVideoPt, ts_base + i, false, media);
            state.observe_media(ByteSpan{pkt.data(), pkt.size()});
        }
        return state.maybe_take_repair();
    }

    static constexpr std::uint32_t kSsrc = 0x5000;
};

// ---------------------------------------------------------------------------
// Acceptance #5 — the cumulative cap
// ---------------------------------------------------------------------------

TEST_F(FecBudgetUnitTest, TheCumulativeCapNeverExceedsTheConfiguredOverhead) {
    // 14%: a 200-byte group's repair is 13.3% of the group — allowed; a
    // 4-byte group's repair is 23.4% — over the cap, so the sender prefers
    // no repair (宁可不发) until enough media accumulates to re-fit.
    FecState state = make_state(14);
    ASSERT_TRUE(state.active());
    EXPECT_EQ(state.fec_payload_type(), kFecPt);

    // Phase 1 — a repair that fits the budget is taken.
    auto repair = feed_group(state, 100, 1000, payload(200, 0x10));
    ASSERT_TRUE(repair.has_value()) << "a 13.3% group must fit the 14% cap";
    EXPECT_EQ(state.fec_sent(), 1u);
    // The ULPFEC repair payload: 14-octet prefix + the XORed media payload.
    EXPECT_EQ(repair->payload.size(), nimrtc::fec::kUlpfecPayloadPrefixSize + 200);

    // Phase 2 — a group whose repair would push the cumulative over the
    // cap is dropped whole: the media still flows (observed), no repair
    // goes out.
    repair = feed_group(state, 108, 2000, payload(4, 0x20));
    ASSERT_FALSE(repair.has_value())
        << "a 23.4% group must be refused once the budget is exhausted";
    EXPECT_EQ(state.fec_sent(), 1u) << "宁可不发 — no over-budget repair";

    // Phase 3 — the budget is cumulative: once enough media has accumulated
    // to fit one more repair, the sender protects again.
    repair = feed_group(state, 116, 3000, payload(4, 0x20));
    ASSERT_TRUE(repair.has_value())
        << "the budget is cumulative, not a permanent freeze";
    EXPECT_EQ(state.fec_sent(), 2u);
    EXPECT_EQ(repair->payload.size(), nimrtc::fec::kUlpfecPayloadPrefixSize + 4);
}

// ---------------------------------------------------------------------------
// Acceptance #5 — the pacer clamp
// ---------------------------------------------------------------------------

TEST_F(FecBudgetUnitTest, ThePacerClampSuspendsRepairsWhenTheLinkIsTight) {
    FecState state = make_state(20);
    ASSERT_TRUE(state.active());

    // A comfortable video rate (2 Mbps): over the 100 ms window the budget
    // is 25 000 bytes — the group (896 media + 126 repair) rides.
    state.on_tick(0, 2'000'000);
    auto repair = feed_group(state, 100, 1000, payload(100, 0x10));
    ASSERT_TRUE(repair.has_value());
    EXPECT_EQ(state.fec_sent(), 1u);
    // The one repair over the window: 126 bytes → 126 × 8 / 0.1 s.
    EXPECT_EQ(state.fec_overhead_bps(), 126u * 8 * 10);

    // The link tightens (40 kbps → 500 bytes per window).  The media alone
    // now fills the window, so the next group's repair is refused.
    state.on_tick(1'000, 40'000);
    repair = feed_group(state, 108, 2000, payload(100, 0x10));
    ASSERT_FALSE(repair.has_value())
        << "链路紧张 — media alone saturates the window, repairs suspend";
    EXPECT_EQ(state.fec_sent(), 1u);

    // The old repair ages out of the window: the overhead gauge decays to 0
    // once the 100 ms window holds no repair bytes.
    state.on_tick(200'000, 40'000);
    EXPECT_EQ(state.fec_overhead_bps(), 0u)
        << "a window with no repairs reports zero actual overhead";
    repair = feed_group(state, 116, 3000, payload(100, 0x10));
    ASSERT_FALSE(repair.has_value());
    EXPECT_EQ(state.fec_sent(), 1u);

    // A zero pacing rate (no pacer configured) disables the clamp: the
    // repair rides again.
    state.on_tick(300'000, 0);
    repair = feed_group(state, 124, 4000, payload(100, 0x10));
    ASSERT_TRUE(repair.has_value()) << "no pacer → no clamp";
    EXPECT_EQ(state.fec_sent(), 2u);
}

// ---------------------------------------------------------------------------
// The engine fixture — the counters on the real engine
// ---------------------------------------------------------------------------

class FecEngineTest : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        nimrtc::core::register_all_default_plugins();
        nimrtc::fec::register_default_plugins();  // Q1-a
    }

    /** A "shell" configuration: no ICE, no DTLS, no SRTP (R1's recipe). */
    static EngineConfig shell_config() {
        EngineConfig cfg;
        cfg.stun_server_host       = "";
        cfg.local_port_range_begin = 52600;
        cfg.local_port_range_end   = 52700;
        cfg.transport_strategy_name = "shell";
        cfg.audio_codec.clock_rate = 48000;
        cfg.audio_codec.channels   = 1;
        cfg.audio_codec.payload_type = kAudioPt;
        return cfg;
    }

    /** A deterministic media payload. */
    static std::vector<std::uint8_t> payload(std::size_t size,
                                             std::uint8_t seed) {
        std::vector<std::uint8_t> p(size);
        for (std::size_t i = 0; i < size; ++i) {
            p[i] = static_cast<std::uint8_t>(seed + i);
        }
        return p;
    }
};

TEST_F(FecEngineTest, FecIsOffByDefaultAndARepairPacketIsNotRecovered) {
    EngineConfig cfg = shell_config();  // empty scheme, profile "auto"
    NimRTCEngine rx(cfg);
    ASSERT_EQ(rx.open(), 0u);

    EXPECT_EQ(rx.fec_sent(), 0u);
    EXPECT_EQ(rx.fec_recovered(), 0u);
    EXPECT_EQ(rx.fec_overhead_bps(), 0u);

    // A complete FEC group minus one member, plus the repair packet — all
    // fed inbound.  With FEC off the media packets are ordinary video and
    // the repair-shaped packet is an unknown payload type; nothing is
    // recovered.
    constexpr std::uint32_t kSsrc = 0x5001;
    std::array<std::vector<std::uint8_t>, 8> media{
        payload(6, 0x30), payload(6, 0x31), payload(6, 0x32), payload(6, 0x33),
        payload(6, 0x34), payload(6, 0x35), payload(6, 0x36), payload(6, 0x37)};
    std::array<FecMediaPacket, 8> members{};
    for (std::size_t i = 0; i < 8; ++i) {
        FecMediaPacket& m = members[i];
        m.ssrc         = kSsrc;
        m.seq          = static_cast<std::uint16_t>(100 + i);
        m.payload_type = kVideoPt;
        m.timestamp    = static_cast<std::uint32_t>(1000 + i);
        m.marker       = false;
        m.payload      = ByteSpan{media[i].data(), media[i].size()};
        const auto pkt = make_rtp(kSsrc, m.seq, kVideoPt, m.timestamp, false,
                                  media[i]);
        if (m.seq != 103) {  // drop seq 103
            rx.feed_media_inbound(pkt.data(), pkt.size());
        }
    }
    const auto repair = nimrtc::fec::build_ulpfec_repair(members);
    ASSERT_TRUE(repair.ok());
    const auto repair_pkt = make_rtp(kSsrc, 200, kFecPt, repair.value().timestamp,
                                     false, repair.value().payload);
    rx.feed_media_inbound(repair_pkt.data(), repair_pkt.size());

    EXPECT_EQ(rx.fec_recovered(), 0u)
        << "an FEC-off engine must not attribute the repair-shaped packet "
           "to FEC recovery";
    EXPECT_EQ(rx.fec_sent(), 0u);
}

TEST_F(FecEngineTest, AMediaPacketDroppedOnTheWireIsRecoveredFromTheFecStream) {
    EngineConfig cfg = shell_config();
    cfg.fec_scheme_name    = nimrtc::plugins::kXorMaskFecSchemeId;
    cfg.connectivity_profile = "conference";  // a whitelisted profile too

    NimRTCEngine rx(cfg);
    ASSERT_EQ(rx.open(), 0u);
    EXPECT_EQ(rx.fec_recovered(), 0u);

    // Eight members, one dropped before it reaches the receiver.
    constexpr std::uint32_t kSsrc = 0x5001;
    constexpr std::uint16_t kDroppedSeq = 103;
    std::array<std::vector<std::uint8_t>, 8> media{
        payload(6, 0x30), payload(6, 0x31), payload(6, 0x32), payload(6, 0x33),
        payload(6, 0x34), payload(6, 0x35), payload(6, 0x36), payload(6, 0x37)};
    std::array<FecMediaPacket, 8> members{};
    for (std::size_t i = 0; i < 8; ++i) {
        FecMediaPacket& m = members[i];
        m.ssrc         = kSsrc;
        m.seq          = static_cast<std::uint16_t>(100 + i);
        m.payload_type = kVideoPt;
        m.timestamp    = static_cast<std::uint32_t>(1000 + i);
        m.marker       = false;
        m.payload      = ByteSpan{media[i].data(), media[i].size()};
        if (m.seq == kDroppedSeq) continue;
        const auto pkt = make_rtp(kSsrc, m.seq, kVideoPt, m.timestamp, false,
                                  media[i]);
        rx.feed_media_inbound(pkt.data(), pkt.size());
    }

    // The repair packet protects the whole group; the receiver holds every
    // member but the dropped one.
    //
    // The repair travels on its **own** SSRC — the repair stream's, derived
    // from the media stream's (see `FecState::derive_fec_ssrc`).  It cannot
    // ride on the media SSRC: the SRTP context is keyed per-(SSRC,
    // direction), so a repair on the media SSRC would share the media
    // stream's packet-index space and a reused sequence number would arrive
    // at the peer as a replay (RFC 3711 §3.1).
    const auto repair = nimrtc::fec::build_ulpfec_repair(members);
    ASSERT_TRUE(repair.ok());
    const std::uint32_t repair_ssrc =
        nimrtc::engine::detail::FecState::derive_fec_ssrc(kSsrc);
    const auto repair_pkt = make_rtp(repair_ssrc, 200, kFecPt,
                                     repair.value().timestamp, false,
                                     repair.value().payload);
    rx.feed_media_inbound(repair_pkt.data(), repair_pkt.size());

    EXPECT_EQ(rx.fec_recovered(), 1u)
        << "recovery counts in fec_recovered — the FEC stream, not RTX "
           "retransmission";
}

}  // namespace
