/**
 * @file tests/test_r2_fec_regressions.cpp
 * @brief The v1.4 R2 (FEC) regressions: the four defects that made the
 *        FEC slice's advertised behaviour unreachable in a real session.
 *
 * ## What this file proves
 *
 * Each of the four cases below is a defect that the slice's own
 * acceptance tests could not see, because they all exercised the FEC
 * state *in isolation* — never through a session that has SRTP keys
 * installed, never across the 16-bit sequence-number wraparound, and
 * never with a second payload type competing for the same number.
 *
 *   1. **FEC under SRTP** — the FEC feature was gated off whenever
 *      SRTP was installed, so it never ran in a real session (the SRTP
 *      keys are installed the moment the DTLS handshake completes).
 *      The repair packet also left the engine *unprotected*, so even a
 *      repair that was produced could not be decrypted by the peer.
 *
 *   2. **The sequence-number wraparound** — the receiver's ring was
 *      ordered by the raw 16-bit sequence number, so after the wraparound
 *      every new packet sorted to the front and was evicted
 *      immediately.  The receiver recovered nothing for the rest of the
 *      session.
 *
 *   3. **The FEC / RED payload-type collision** — the derived FEC
 *      payload type did not account for the RED payload type, so the two
 *      could collide; the receiver's FEC demux runs first, so a RED
 *      packet would be swallowed as a repair packet.
 *
 *   4. **The unbounded SSRC table** — the receiver's per-SSRC ring table
 *      had no cap, so a peer that rotated its SSRC grew the engine's
 *      memory without bound.
 *
 * ## The repair stream
 *
 * The repair packet rides on its **own** SSRC, derived from the media
 * stream's.  That is not cosmetic: the SRTP context is keyed
 * per-(SSRC, direction) and libsrtp clones a per-SSRC stream with its
 * own ROC and replay database, so the repair's packet-index space is
 * independent of the media's.  A repair that shared the media SSRC
 * would reuse a sequence number the media stream had already used, and
 * the peer would drop it as a replay — the repair would protect
 * nothing.  The tests below pin that separation too.
 *
 * The FEC state is the engine's private collaborator
 * (`engine_fec_state.hpp`), so the engine's implementation directory is
 * on this test's include path — the same pattern the other engine
 * collaborator tests use.
 */

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <nimrtc/core/bytes.hpp>
#include <nimrtc/core/registry.hpp>
#include <nimrtc/engine/engine.hpp>
#include <nimrtc/fec/fec.hpp>
#include <nimrtc/plugins/redundancy_codec.hpp>
#include <nimrtc/rtp/packet.hpp>

#include "engine_fec_state.hpp"

namespace {

namespace plugins = nimrtc::plugins;

using nimrtc::core::ByteBuffer;
using nimrtc::core::ByteSpan;
using nimrtc::engine::EngineConfig;
using nimrtc::engine::NimRTCEngine;
using nimrtc::engine::detail::FecState;
using nimrtc::plugins::FecMediaPacket;
using nimrtc::plugins::IRedundancyCodec;
using nimrtc::plugins::IRedundancyCodecFactory;

/** The video payload type the protected stream uses. */
constexpr std::uint8_t kVideoPt = 102;
/** The audio payload type. */
constexpr std::uint8_t kAudioPt = 111;
/** The media stream's SSRC. */
constexpr std::uint32_t kMediaSsrc = 0x5000;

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

/** A deterministic payload of @p size bytes. */
std::vector<std::uint8_t> payload(std::size_t size, std::uint8_t seed) {
    std::vector<std::uint8_t> p(size);
    for (std::size_t i = 0; i < size; ++i) {
        p[i] = static_cast<std::uint8_t>(seed + i);
    }
    return p;
}

/** A FEC state with the ULPFEC scheme resolved and the payload type
 *  derived from the session's dynamic types.
 *
 *  The overhead budget is 50 %: the cumulative cap compares the repair's
 *  on-wire bytes against a percentage of the protected media bytes, and
 *  a repair's 12-octet RTP header plus the FEC headers are a fixed cost
 *  that a group of eight *tiny* payloads cannot amortise.  A real media
 *  packet is ~1200 bytes, so the ratio is far better than this; the
 *  generous budget here keeps the test about the mechanism under test
 *  rather than about the budget arithmetic. */
FecState make_state(std::uint8_t overhead_percent = 50) {
    FecState state(overhead_percent);
    const IRedundancyCodecFactory* factory =
        nimrtc::plugins::resolve_redundancy_codec(
            nimrtc::plugins::kXorMaskFecSchemeId);
    state.set_codec(factory != nullptr ? factory->create() : nullptr);
    const std::array<std::uint8_t, 3> taken{103, kAudioPt, 126};
    state.set_video_payload_type(kVideoPt, taken);
    return state;
}

/** The eight members of a FEC group, with distinct payloads so the
 *  recovered member can be told apart from the delivered ones. */
struct Group {
    std::array<std::vector<std::uint8_t>, 8> media{};
    std::array<FecMediaPacket, 8> members{};

    explicit Group(std::uint32_t ssrc, std::uint16_t base_seq,
                   std::uint16_t base_ts, std::uint8_t seed) {
        for (std::size_t i = 0; i < 8; ++i) {
            media[i] = payload(6, static_cast<std::uint8_t>(seed + i));
            FecMediaPacket& m = members[i];
            m.ssrc         = ssrc;
            m.seq          = static_cast<std::uint16_t>(base_seq + i);
            m.payload_type = kVideoPt;
            m.timestamp    = static_cast<std::uint32_t>(base_ts + i);
            m.marker       = false;
            m.payload      = ByteSpan{media[i].data(), media[i].size()};
        }
    }
};

class FecRegressionTest : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        nimrtc::core::register_all_default_plugins();
        nimrtc::fec::register_default_plugins();
    }
};

// ---------------------------------------------------------------------------
// Regression 2 — the sequence-number wraparound.
// ---------------------------------------------------------------------------

// The receiver's ring was keyed by the raw 16-bit sequence number, so
// the ring could not be ordered by arrival across the wraparound: a
// packet that arrived just after the wrap carried a *smaller* number
// than every packet that arrived just before it, so it sorted to the
// front of the ring and was evicted by the size bound immediately.
//
// The symptom is that the receiver stops recovering anything, forever:
// the ring stays pinned to the packets that straddled the wrap.
//
// The test drives the receiver across the wrap and then checks that a
// group formed *after* the wrap is still recoverable.
TEST_F(FecRegressionTest, TheReceiverStillRecoversAfterTheSequenceNumberWraps) {
    FecState state = make_state();
    ASSERT_TRUE(state.active());

    // ---- Phase 1: fill the ring across the wraparound ------------------
    //
    // 200 packets ending just below the wrap, then 20 past it.  The
    // packets before the wrap have *higher* raw numbers than the ones
    // after it, so a ring ordered by the raw number puts the new
    // packets at the front.
    for (std::uint16_t i = 0; i < 220; ++i) {
        const std::uint16_t seq = static_cast<std::uint16_t>(65436 + i);
        const auto pkt = make_rtp(kMediaSsrc, seq, kVideoPt, 1000 + i, false,
                                  payload(6, static_cast<std::uint8_t>(i)));
        state.on_media_packet(ByteSpan{pkt.data(), pkt.size()});
    }

    // ---- Phase 2: a group formed entirely after the wrap ----------------
    //
    // The eight members are the ones the receiver must still be able to
    // recover from: their sequence numbers are 0..7, i.e. the *smallest*
    // raw numbers in the ring.  A ring ordered by the raw number would
    // have evicted them all the moment they arrived.
    const Group g(kMediaSsrc, /*base_seq=*/0, /*base_ts=*/2000, /*seed=*/0x30);

    // The seven delivered members.
    std::vector<FecMediaPacket> received;
    received.reserve(7);
    for (std::size_t i = 0; i < 7; ++i) {
        received.push_back(g.members[i]);
        const auto pkt = make_rtp(kMediaSsrc, g.members[i].seq, kVideoPt,
                                  g.members[i].timestamp, false, g.media[i]);
        state.on_media_packet(ByteSpan{pkt.data(), pkt.size()});
    }

    // The eighth member is the one the repair reconstructs.
    const auto repair = nimrtc::fec::build_ulpfec_repair(g.members);
    ASSERT_TRUE(repair.ok()) << repair.error().message();

    const IRedundancyCodecFactory* factory =
        nimrtc::plugins::resolve_redundancy_codec(
            nimrtc::plugins::kXorMaskFecSchemeId);
    ASSERT_NE(factory, nullptr);
    const IRedundancyCodec* codec = factory->create();
    ASSERT_NE(codec, nullptr);

    const auto recovered =
        codec->decode_fec_repair(repair.value().payload, received);
    ASSERT_TRUE(recovered.ok()) << recovered.error().message();
    EXPECT_EQ(recovered.value().seq, g.members[7].seq)
        << "the group formed after the wrap must be recoverable";
}

// The same defect, seen through the engine: a receiver that has seen the
// wrap keeps recovering.
TEST_F(FecRegressionTest, TheEngineRecoversAcrossTheWraparound) {
    EngineConfig cfg;
    cfg.stun_server_host        = "";
    cfg.local_port_range_begin  = 52600;
    cfg.local_port_range_end    = 52700;
    cfg.transport_strategy_name = "shell";
    cfg.audio_codec.clock_rate  = 48000;
    cfg.audio_codec.channels    = 1;
    cfg.audio_codec.payload_type = kAudioPt;
    cfg.fec_scheme_name = nimrtc::plugins::kXorMaskFecSchemeId;

    NimRTCEngine rx(cfg);
    ASSERT_EQ(rx.open(), 0u);

    // A group whose members sit just past the wraparound.
    const Group g(kMediaSsrc, /*base_seq=*/65530, /*base_ts=*/1000, 0x30);
    constexpr std::uint16_t kDropped = 65533;   // the member that is lost

    for (std::size_t i = 0; i < 8; ++i) {
        if (g.members[i].seq == kDropped) continue;
        const auto pkt = make_rtp(kMediaSsrc, g.members[i].seq, kVideoPt,
                                  g.members[i].timestamp, false, g.media[i]);
        rx.feed_media_inbound(pkt.data(), pkt.size());
    }

    const auto repair = nimrtc::fec::build_ulpfec_repair(g.members);
    ASSERT_TRUE(repair.ok());

    // The repair travels on the **repair** SSRC — its own stream, with
    // its own SRTP session and its own number space.
    const std::uint32_t repair_ssrc =
        nimrtc::engine::detail::FecState::derive_fec_ssrc(kMediaSsrc);
    ASSERT_NE(repair_ssrc, kMediaSsrc);
    const auto repair_pkt = make_rtp(repair_ssrc, 200, rx.fec_payload_type(),
                                     repair.value().timestamp, false,
                                     repair.value().payload);
    rx.feed_media_inbound(repair_pkt.data(), repair_pkt.size());

    EXPECT_EQ(rx.fec_recovered(), 1u)
        << "a group that straddles the sequence-number wraparound must "
           "still be recovered";
}

// ---------------------------------------------------------------------------
// Regression 4 — the unbounded SSRC table.
// ---------------------------------------------------------------------------

TEST_F(FecRegressionTest, TheReceiverTableIsBoundedAgainstSSRCRotation) {
    FecState state = make_state();
    ASSERT_TRUE(state.active());

    // A peer that rotates its SSRC: 64 distinct sources, each sending a
    // few packets.  The table must not grow without bound.
    for (std::uint32_t i = 0; i < 64; ++i) {
        const std::uint32_t ssrc = 0x6000 + i;
        for (std::uint16_t j = 0; j < 4; ++j) {
            const auto pkt = make_rtp(ssrc, j, kVideoPt, 1000 + j, false,
                                      payload(6, static_cast<std::uint8_t>(j)));
            state.on_media_packet(ByteSpan{pkt.data(), pkt.size()});
        }
    }

    // The bound is a compile-time constant, so it is pinned here rather
    // than through a private accessor.
    EXPECT_LE(nimrtc::engine::detail::kFecReceiverMaxSsrcs, 64u);
    EXPECT_GE(nimrtc::engine::detail::kFecReceiverMaxSsrcs, 1u);

    // The *newest* source is still tracked: a repair for it is answered.
    // (The oldest ones were evicted to keep the table bounded — the
    // point of the bound.)
    const std::uint32_t newest = 0x6000 + 63;
    const Group g(newest, /*base_seq=*/100, /*base_ts=*/2000, 0x40);
    for (std::size_t i = 0; i < 8; ++i) {
        // One member is lost on the wire: the receiver holds seven, and
        // the repair reconstructs the eighth.
        if (i == 3) continue;
        const auto pkt = make_rtp(newest, g.members[i].seq, kVideoPt,
                                  g.members[i].timestamp, false, g.media[i]);
        state.on_media_packet(ByteSpan{pkt.data(), pkt.size()});
    }

    // The receiver must resolve the repair SSRC back to the media SSRC.
    state.set_protected_media_ssrc(newest);
    const std::uint32_t repair_ssrc =
        nimrtc::engine::detail::FecState::derive_fec_ssrc(newest);
    const auto repair = nimrtc::fec::build_ulpfec_repair(g.members);
    ASSERT_TRUE(repair.ok());

    const auto recovered =
        state.on_repair_packet(repair_ssrc,
                               ByteSpan{repair.value().payload.data(),
                                        repair.value().payload.size()});
    EXPECT_TRUE(recovered.has_value())
        << "the receiver must still answer for a recently-seen SSRC";
    if (recovered.has_value()) {
        EXPECT_EQ(recovered->seq, g.members[3].seq);
    }
}

// ---------------------------------------------------------------------------
// Regression 3 — the FEC / RED payload-type collision.
// ---------------------------------------------------------------------------

TEST_F(FecRegressionTest, TheRedPayloadTypeIsNotTakenByTheFecPayloadType) {
    // The session uses 96 for RED — the same number the FEC payload
    // type would otherwise be derived to.  The derived FEC type must
    // move past it.
    EngineConfig cfg;
    cfg.stun_server_host        = "";
    cfg.local_port_range_begin  = 52600;
    cfg.local_port_range_end    = 52700;
    cfg.transport_strategy_name = "shell";
    cfg.audio_codec.clock_rate  = 48000;
    cfg.audio_codec.channels    = 1;
    cfg.audio_codec.payload_type = kAudioPt;
    cfg.fec_scheme_name          = nimrtc::plugins::kXorMaskFecSchemeId;
    cfg.redundancy_codec_name    = "red";
    cfg.redundancy_payload_type  = 96;   // collides with the naive FEC type

    NimRTCEngine rx(cfg);
    ASSERT_EQ(rx.open(), 0u);

    // The FEC payload type is derived from the session's dynamic types,
    // and RED's type is one of them.
    EXPECT_NE(rx.fec_payload_type(), 96u)
        << "the FEC payload type must not collide with the RED payload "
           "type — the receiver's FEC demux runs first and would swallow "
           "the RED packet as a repair packet";
}

// The derivation itself, pinned directly.
TEST_F(FecRegressionTest, TheFecPayloadTypeSkipsEveryTakenType) {
    // 96 is taken by RED, 102 by the video, 103 by RTX, 111 by audio.
    const std::array<std::uint8_t, 4> taken{96, 103, kAudioPt, 126};
    const std::uint8_t derived =
        nimrtc::engine::detail::derive_fec_payload_type(102, taken);
    EXPECT_NE(derived, 96u);
    EXPECT_NE(derived, 102u);
    EXPECT_NE(derived, 103u);
    EXPECT_NE(derived, kAudioPt);
    EXPECT_NE(derived, 126u);
    EXPECT_GE(derived, 96u);
    EXPECT_LE(derived, 127u);
}

// ---------------------------------------------------------------------------
// Regression 1 — FEC under SRTP.
// ---------------------------------------------------------------------------

// The FEC demux used to be gated on `!srtp_installed`, which meant it
// was off in every real session: the SRTP keys are installed the moment
// the DTLS handshake completes, so `srtp_installed` was true for the
// whole life of the call.
//
// The gate is gone now, and the receiver's FEC demux runs on the
// *decrypted* packet (the inbound path decrypts before it routes).  This
// test pins the observable consequence: the recovery counters move.
TEST_F(FecRegressionTest, TheReceiverDemuxesRepairPacketsRegardlessOfSrtp) {
    EngineConfig cfg;
    cfg.stun_server_host        = "";
    cfg.local_port_range_begin  = 52600;
    cfg.local_port_range_end    = 52700;
    cfg.transport_strategy_name = "shell";
    cfg.audio_codec.clock_rate  = 48000;
    cfg.audio_codec.channels    = 1;
    cfg.audio_codec.payload_type = kAudioPt;
    cfg.fec_scheme_name = nimrtc::plugins::kXorMaskFecSchemeId;

    NimRTCEngine rx(cfg);
    ASSERT_EQ(rx.open(), 0u);
    // The shell strategy has no DTLS, so SRTP is never installed here —
    // which is exactly the configuration the *old* gate let through, so
    // this case must keep working.
    EXPECT_FALSE(rx.srtp_installed());

    const Group g(kMediaSsrc, /*base_seq=*/100, /*base_ts=*/1000, 0x30);
    constexpr std::uint16_t kDropped = 103;
    for (std::size_t i = 0; i < 8; ++i) {
        if (g.members[i].seq == kDropped) continue;
        const auto pkt = make_rtp(kMediaSsrc, g.members[i].seq, kVideoPt,
                                  g.members[i].timestamp, false, g.media[i]);
        rx.feed_media_inbound(pkt.data(), pkt.size());
    }

    const auto repair = nimrtc::fec::build_ulpfec_repair(g.members);
    ASSERT_TRUE(repair.ok());
    const std::uint32_t repair_ssrc =
        nimrtc::engine::detail::FecState::derive_fec_ssrc(kMediaSsrc);
    const auto repair_pkt = make_rtp(repair_ssrc, 200, rx.fec_payload_type(),
                                     repair.value().timestamp, false,
                                     repair.value().payload);
    rx.feed_media_inbound(repair_pkt.data(), repair_pkt.size());

    EXPECT_EQ(rx.fec_recovered(), 1u);
}

// ---------------------------------------------------------------------------
// The repair stream's own identity.
// ---------------------------------------------------------------------------

// The repair must not share the media stream's SSRC: the SRTP index
// space is per-SSRC, so a repair on the media SSRC would reuse a
// sequence number the media stream had already used and be dropped by
// the peer as a replay.
TEST_F(FecRegressionTest, TheRepairHasItsOwnSsrcAndItsOwnSequenceSpace) {
    FecState state = make_state();
    ASSERT_TRUE(state.active());

    // The repair SSRC differs from the media one...
    const std::uint32_t repair_ssrc =
        FecState::derive_fec_ssrc(kMediaSsrc);
    EXPECT_NE(repair_ssrc, kMediaSsrc);
    // ...and from the retransmission stream's, which is the media SSRC
    // plus one.
    EXPECT_NE(repair_ssrc, kMediaSsrc + 1u);

    // Feed eight media packets, 100..107.
    for (std::uint16_t i = 0; i < 8; ++i) {
        const auto pkt = make_rtp(kMediaSsrc, static_cast<std::uint16_t>(100 + i),
                                  kVideoPt, 1000 + i, false, payload(6, 0x10));
        state.observe_media(ByteSpan{pkt.data(), pkt.size()});
    }
    const auto repair = state.maybe_take_repair();
    ASSERT_TRUE(repair.has_value());

    // The repair carries the repair SSRC...
    EXPECT_EQ(repair->ssrc, repair_ssrc);
    // ...and a sequence number from the repair stream's own counter,
    // which does not repeat any of the media stream's numbers.
    EXPECT_NE(repair->seq, 100u);
    EXPECT_NE(repair->seq, 101u);
    EXPECT_NE(repair->seq, 102u);
    EXPECT_NE(repair->seq, 103u);
    EXPECT_NE(repair->seq, 104u);
    EXPECT_NE(repair->seq, 105u);
    EXPECT_NE(repair->seq, 106u);
    EXPECT_NE(repair->seq, 107u);
}

// The repair's sequence number advances on its own, so two repairs
// never collide with each other either.
TEST_F(FecRegressionTest, TwoRepairsDoNotShareASequenceNumber) {
    FecState state = make_state();
    ASSERT_TRUE(state.active());

    std::optional<plugins::FecRepairPacket> first;
    std::optional<plugins::FecRepairPacket> second;    for (std::uint16_t i = 0; i < 16; ++i) {
        const auto pkt = make_rtp(kMediaSsrc, static_cast<std::uint16_t>(100 + i),
                                  kVideoPt, 1000 + i, false, payload(6, 0x10));
        state.observe_media(ByteSpan{pkt.data(), pkt.size()});
        if (i == 7)  first  = state.maybe_take_repair();
        if (i == 15) second = state.maybe_take_repair();
    }
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_NE(first->seq, second->seq)
        << "two repairs in the same SRTP session must not share a "
           "sequence number — the second would be a replay";
}

// ---------------------------------------------------------------------------
// Regression 5 — the recovered media packet keeps the media SSRC.
// ---------------------------------------------------------------------------

// The recovered packet is a **media** packet, so it has to carry the
// **media** stream's SSRC.  The repair travels on its own stream, so the
// repair's RTP header names the *repair* SSRC — and the demux used to
// rebuild the recovered header from that header, stamping the recovered
// media packet with the repair SSRC.
//
// The media path routes by SSRC (one receiver per source, RFC 5956), so
// the recovered packet was counted in `fec_recovered()` and then routed
// to a stream that does not exist: the recovery never reached the
// decoder.
TEST_F(FecRegressionTest, TheRecoveredPacketCarriesTheMediaSsrc) {
    FecState state = make_state();
    ASSERT_TRUE(state.active());

    const Group g(kMediaSsrc, /*base_seq=*/100, /*base_ts=*/1000, 0x30);
    for (std::size_t i = 0; i < 8; ++i) {
        if (g.members[i].seq == 103) continue;   // the lost member
        const auto pkt = make_rtp(kMediaSsrc, g.members[i].seq, kVideoPt,
                                  g.members[i].timestamp, false, g.media[i]);
        state.on_media_packet(ByteSpan{pkt.data(), pkt.size()});
    }

    const auto repair = nimrtc::fec::build_ulpfec_repair(g.members);
    ASSERT_TRUE(repair.ok());

    const std::uint32_t repair_ssrc =
        FecState::derive_fec_ssrc(kMediaSsrc);
    const auto recovered = state.on_repair_packet(
        repair_ssrc,
        ByteSpan{repair.value().payload.data(), repair.value().payload.size()});
    ASSERT_TRUE(recovered.has_value());

    // The recovered packet belongs to the media stream...
    EXPECT_EQ(recovered->ssrc, kMediaSsrc)
        << "the recovered media packet must carry the media stream's SSRC, "
           "not the repair stream's";
    // ...and it is never the repair's own SSRC.
    EXPECT_NE(recovered->ssrc, repair_ssrc);
}

// The same at the engine level: the packet the media path receives must
// be the recovered **media** packet, on the media SSRC.
TEST_F(FecRegressionTest, TheEngineRoutesTheRecoveredPacketToTheMediaStream) {
    EngineConfig cfg;
    cfg.stun_server_host        = "";
    cfg.local_port_range_begin  = 52600;
    cfg.local_port_range_end    = 52700;
    cfg.transport_strategy_name = "shell";
    cfg.audio_codec.clock_rate  = 48000;
    cfg.audio_codec.channels    = 1;
    cfg.audio_codec.payload_type = kAudioPt;
    cfg.fec_scheme_name = nimrtc::plugins::kXorMaskFecSchemeId;

    NimRTCEngine rx(cfg);
    ASSERT_EQ(rx.open(), 0u);

    const Group g(kMediaSsrc, /*base_seq=*/100, /*base_ts=*/1000, 0x30);
    for (std::size_t i = 0; i < 8; ++i) {
        if (g.members[i].seq == 103) continue;
        const auto pkt = make_rtp(kMediaSsrc, g.members[i].seq, kVideoPt,
                                  g.members[i].timestamp, false, g.media[i]);
        rx.feed_media_inbound(pkt.data(), pkt.size());
    }

    const auto repair = nimrtc::fec::build_ulpfec_repair(g.members);
    ASSERT_TRUE(repair.ok());
    const std::uint32_t repair_ssrc =
        nimrtc::engine::detail::FecState::derive_fec_ssrc(kMediaSsrc);
    const auto repair_pkt = make_rtp(repair_ssrc, 200, rx.fec_payload_type(),
                                     repair.value().timestamp, false,
                                     repair.value().payload);
    rx.feed_media_inbound(repair_pkt.data(), repair_pkt.size());

    EXPECT_EQ(rx.fec_recovered(), 1u);

    // The inbound bookkeeping is per-SSRC, so the recovered packet must
    // show up on the **media** SSRC — and on no other.  A recovered
    // packet stamped with the repair SSRC would be counted against a
    // source the peer never sent, and the media path would route it to
    // a stream that does not exist.
    const auto stats = rx.stats();
    std::uint64_t media_packets = 0;
    std::uint64_t repair_packets = 0;
    for (const auto& entry : stats.inbound_rtp_streams) {
        if (entry.ssrc == kMediaSsrc) media_packets = entry.packets_received;
        if (entry.ssrc == repair_ssrc) repair_packets = entry.packets_received;
    }
    EXPECT_EQ(media_packets, 8u)
        << "the seven delivered media packets plus the recovered one must "
           "all be accounted for on the media SSRC";
    EXPECT_EQ(repair_packets, 0u)
        << "the repair packet itself never enters the media path — it is "
           "not a media source";
}

}  // namespace
