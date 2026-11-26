/**
 * @file tests/test_engine_rtcp_processor.cpp
 * @brief The engine's RTCP behaviour collaborator (v1-rtcp-processor-collaborator).
 *
 * `src/engine/src/rtcp_processor.cpp` collects every piece of RTCP
 * behaviour the engine used to spread over `engine_media.cpp`,
 * `engine_rtcp.cpp` and `engine_rtcp_xr.cpp` — the receiver-side
 * sequence / jitter bookkeeping (RFC 3550 A.1), the receiver report
 * (RFC 3550 §6.4.2), the inbound demux and the SR / LSR hand-off.
 * A pure move with no behaviour change means the *arithmetic* is what
 * must be pinned: this suite tests the collaborator directly, no engine,
 * no transport, no clock.
 *
 * ## What the test is really for
 *
 * The extraction was a move, not a rewrite — so the danger is a silent
 * arithmetic change.  Five scenarios pin the RFC 3550 A.1 bookkeeping
 * exactly as the engine's pre-existing code did it:
 *
 *   1. a monotonic run reports the expected count;
 *   2. a 16-bit wrap (0xFFFF → 0x0000) bumps the *extended* sequence
 *      number by one cycle;
 *   3. a replayed duplicate wrap-bumps the extended maximum — the
 *      engine's actual pre-existing behaviour, recorded in the spec's
 *      §实施发现 (a "correct" reorder/duplicate policy that kept
 *      `max_seq` would be a behaviour change, so the test pins the
 *      wrap-bump instead);
 *   4. a jump ≥ RFC 3550's `MAX_DROPOUT` resets the counters, not a
 *      reorder;
 *   5. the interarrival jitter EWMA (RFC 3550 §6.4.1) is zero on a
 *      constant-rate stream and rises then decays after a burst.
 *
 * Two further tests cover the report side: the wire bytes the receiver
 * report carries (loss, extended highest sequence, jitter) and the
 * LSR / DLSR hand-off from an inbound Sender Report.
 *
 * The test compiles the engine's *private* header directory into its
 * include path, exactly as `test_rtp_packetizer` does.  That directory
 * is not installed and is not on the public surface (constraint L4).
 */

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include <nimrtc/core/bytes.hpp>
#include <nimrtc/rtp/packet.hpp>     // SrBuilder (the reference encoder)
#include <nimrtc/rtp/timeline.hpp>   // Ntp64::mid_32

#include "rtcp_processor.hpp"

namespace {

using nimrtc::core::ByteBuffer;
using nimrtc::core::ByteSpan;
using nimrtc::engine::detail::RtcpProcessor;

constexpr std::uint32_t kAudioSsrc  = 0xCAFEBABEu;
constexpr std::uint32_t kClockRate  = 48000;

/// One inbound media packet at 20 ms spacing (960 media ticks at 48 kHz).
void feed(RtcpProcessor& p, std::uint16_t seq) {
    p.note_inbound_packet(kAudioSsrc, seq,
                          /*rtp_timestamp=*/static_cast<std::uint32_t>(seq) * 960u,
                          /*arrival_us=*/static_cast<std::int64_t>(seq) * 20000,
                          kClockRate);
}

/// Load a big-endian 32-bit word (RFC 3550's wire byte order).
std::uint32_t load_be32(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

// ---------------------------------------------------------------------------
// RFC 3550 Appendix A.1 — the sequence / jitter bookkeeping
// ---------------------------------------------------------------------------

TEST(RtcpProcessorSeq, MonotonicSequenceExpected) {
    RtcpProcessor p;
    const std::uint16_t base = 0x1000;
    for (int i = 0; i < 10; ++i) {
        feed(p, base + i);
    }

    const auto& rx = p.rx_state();
    EXPECT_EQ(rx.ssrc, kAudioSsrc);
    EXPECT_EQ(rx.base_seq, base);
    EXPECT_EQ(rx.max_seq, static_cast<std::uint32_t>(base) + 9u);
    EXPECT_EQ(rx.received, 10u);
    // expected = max_seq − base_seq + 1 (RFC 3550 §6.4.1).
    EXPECT_EQ(rx.max_seq - rx.base_seq + 1u, 10u);
    // Constant transit ⇒ zero jitter.
    EXPECT_EQ(rx.jitter, 0u);
}

TEST(RtcpProcessorSeq, WrapSixteenBitCycle) {
    RtcpProcessor p;
    // The sequence space wraps: 0xFFFF is followed by 0x0000, and the
    // *extended* maximum must enter the next cycle — exactly once.
    feed(p, 0xFFFE);
    feed(p, 0xFFFF);
    feed(p, 0x0000);
    feed(p, 0x0001);

    const auto& rx = p.rx_state();
    EXPECT_EQ(rx.base_seq, 0xFFFE);
    EXPECT_EQ(rx.max_seq, 0x10001u);   // low 16 bits = 1, one cycle high
    EXPECT_EQ(rx.received, 4u);
    EXPECT_EQ(rx.max_seq - rx.base_seq + 1u, 4u);   // expected: no loss
}

TEST(RtcpProcessorSeq, ReorderDuplicateWrapBumpsExtendedMaximum) {
    RtcpProcessor p;
    // A clean run 0, 1, 2.
    feed(p, 0);
    feed(p, 1);
    feed(p, 2);
    EXPECT_EQ(p.rx_state().received, 3u);
    EXPECT_EQ(p.rx_state().max_seq, 2u);

    // A replayed duplicate (seq 1) is NOT a restart, so the A.1 else
    // branch runs: 1 < the low 16 bits of max_seq (2), so the extended
    // maximum is wrap-bumped one cycle.  This is the engine's actual
    // pre-existing arithmetic (§实施发现 records it) — pin it, so a
    // deliberate change updates the test consciously.
    feed(p, 1);
    const auto& rx = p.rx_state();
    EXPECT_EQ(rx.received, 4u);
    EXPECT_EQ(rx.max_seq, 0x10001u);
    // The duplicate therefore reads as cumulative loss: the expected
    // count (max_seq − base_seq + 1 = 0x10002) is two off the 4 packets
    // the A.1 counter actually saw.
    EXPECT_EQ(rx.max_seq - rx.base_seq + 1u, 0x10002u);
    EXPECT_EQ(rx.received, 4u);
}

TEST(RtcpProcessorSeq, RestartResetsCounters) {
    RtcpProcessor p;
    for (int i = 0; i < 10; ++i) {
        feed(p, i);
    }
    EXPECT_EQ(p.rx_state().received, 10u);

    // A jump of ≥ MAX_DROPOUT (3000) is a stream restart (RFC 3550
    // A.1), not a reorder: the counters reset to the new source's
    // first packet.
    feed(p, 10 + 3000);
    const auto& rx = p.rx_state();
    EXPECT_EQ(rx.base_seq, 3010u);
    EXPECT_EQ(rx.max_seq, 3010u);
    EXPECT_EQ(rx.received, 1u);
    EXPECT_EQ(rx.expected_prior, 1u);
    EXPECT_EQ(rx.received_prior, 1u);
    EXPECT_EQ(rx.jitter, 0u);
}

TEST(RtcpProcessorJitter, BurstRaisesJitterThenDecays) {
    RtcpProcessor p;
    // A steady 20 ms-per-packet stream (48000 Hz → 960 media ticks).
    for (int i = 0; i < 3; ++i) {
        feed(p, i);
    }
    EXPECT_EQ(p.rx_state().jitter, 0u);

    // One packet arrives 25 ms late: its transit is +1200 media ticks.
    p.note_inbound_packet(kAudioSsrc, 3, 3u * 960u,
                          3 * 20000 + 25000, kClockRate);
    EXPECT_GT(p.rx_state().jitter, 0u);

    // The next steady packet still sees the burst in |D| ...
    feed(p, 4);
    const std::uint32_t peak = p.rx_state().jitter;

    // ... then the EWMA decays ~1/16 per packet as |D| → 0
    // (J += (|D| − J) / 16, RFC 3550 §6.4.1).
    for (int i = 5; i < 25; ++i) {
        feed(p, i);
    }
    EXPECT_LT(p.rx_state().jitter, peak);
}

// ---------------------------------------------------------------------------
// The receiver report (RFC 3550 §6.4.2)
// ---------------------------------------------------------------------------

TEST(RtcpProcessorReport, ReceiverReportCarriesLossJitterAndCadence) {
    RtcpProcessor p;
    // seq 5 is "lost": it is never fed, so the sequence numbers imply
    // the gap (expected 8, counted 7).
    for (int i = 0; i <= 4; ++i) {
        feed(p, i);
    }
    feed(p, 6);
    feed(p, 7);

    ByteBuffer rr;
    ASSERT_TRUE(p.build_receiver_report(1'500'000, rr));   // past the 1 s cadence
    ASSERT_GE(rr.size(), 32u);

    // RR header: version 2, no padding, RC = 1, payload type 201.
    EXPECT_EQ(rr[0], 0x81);
    EXPECT_EQ(rr[1], 201);
    // The reporter's own SSRC (RFC 3550 §6.1), then the source block.
    EXPECT_EQ(load_be32(rr.data() + 4), p.reporter_ssrc());
    EXPECT_EQ(load_be32(rr.data() + 8), kAudioSsrc);
    // Cumulative packets lost (24-bit field at bytes 13-15): 1.
    EXPECT_EQ(load_be32(rr.data() + 12) & 0x00FFFFFFu, 1u);
    // Extended highest sequence received: 7.
    EXPECT_EQ(load_be32(rr.data() + 16), 7u);
    // Interarrival jitter: the constant-rate stream reports zero.
    EXPECT_EQ(load_be32(rr.data() + 20), 0u);

    // The cadence is consumed: a second report within the same second
    // is not due, even though the build itself would succeed.
    ByteBuffer again;
    EXPECT_FALSE(p.build_receiver_report(1'500'000 + 100, again));
}

TEST(RtcpProcessorReport, SenderReportFeedsLsrIntoReceiverReport) {
    RtcpProcessor p;
    feed(p, 0);
    feed(p, 1);

    // The peer's Sender Report, built with the RTP module's own
    // encoder — the processor must decode the same bytes back.
    const std::uint64_t ntp = 0x123456789ABCDEF0ull;
    const ByteBuffer sr_bytes = nimrtc::rtp::SrBuilder{}
        .set_ssrc(kAudioSsrc)
        .set_ntp_timestamp(ntp)
        .set_rtp_timestamp(960u)
        .set_sender_packet_count(1u)
        .set_sender_octet_count(320u)
        .build();

    p.demux(ByteSpan(sr_bytes.data(), sr_bytes.size()));
    ASSERT_EQ(p.actions().size(), 1u);
    const auto& a = p.actions()[0];
    EXPECT_EQ(a.kind, RtcpProcessor::InboundAction::Kind::kSenderReport);
    EXPECT_EQ(a.sr.ssrc, kAudioSsrc);
    EXPECT_EQ(a.sr.ntp_timestamp, ntp);
    EXPECT_EQ(a.sr.rtp_timestamp, 960u);
    EXPECT_EQ(a.sr.sender_packet_count, 1u);
    EXPECT_EQ(a.sr.sender_octet_count, 320u);

    // The LSR is the middle 32 bits of the SR's NTP timestamp, and it
    // is remembered for the next receiver report (RFC 3550 §6.4.1).
    const auto& rx = p.rx_state();
    EXPECT_EQ(rx.last_sr_lsr, nimrtc::rtp::Ntp64{ntp}.mid_32());
    EXPECT_GT(rx.last_sr_recv_us, 0);

    // The next receiver report copies that LSR into the report block.
    ByteBuffer rr;
    ASSERT_TRUE(p.build_receiver_report(2'000'000, rr));
    ASSERT_GE(rr.size(), 28u);
    EXPECT_EQ(load_be32(rr.data() + 24), nimrtc::rtp::Ntp64{ntp}.mid_32());
}

}  // namespace
