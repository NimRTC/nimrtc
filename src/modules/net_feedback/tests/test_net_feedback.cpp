/**
 * @file tests/test_net_feedback.cpp
 * @brief Tests for the receiver-side network-feedback collector (F2 / F4 / F7).
 *
 * Covers:
 *   C1  - a Receiver Report produces a loss rate
 *   C2  - the cumulative loss is carried through
 *   C3  - the RTT comes from the LSR / DLSR pair against our own SR
 *   C4  - a report whose LSR does not match our SR yields no RTT
 *   C5  - the jitter is converted with the stream's clock rate
 *   C6  - a REMB becomes the snapshot's REMB value
 *   C7  - a transport-cc feedback yields a non-empty arrival series (F4)
 *   C8  - the transport-cc receive/loss counts are aggregated
 *   C9  - the source discriminator follows the negotiated policy
 *   C10 - an unknown payload type is ignored
 *   C11 - reset() clears the snapshot
 *
 *   P1  - the automatic default: transport-cc drives only when the peer
 *         advertised it (ADR-018 Decision 2)
 *   P2  - a stale transport-cc path falls back to the loss/RTT path
 *   P3  - the loss/RTT override ignores transport-cc entirely
 *   P4  - the "require transport-cc" policy fails loudly
 *   P5  - the policy configuration round-trips
 *
 * The wire formats are the ones the `rtp` module owns: the Receiver
 * Report of RFC 3550 §6.4.2, the REMB of draft-alvestrand-rmcat-remb-03
 * and the transport-cc of draft-holmer-rmcat-transport-wide-cc-extensions-01.
 */

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <vector>

#include <nimrtc/core/bytes.hpp>
#include <nimrtc/net_feedback/net_feedback.hpp>

using nimrtc::core::ByteBuffer;
using nimrtc::core::ByteSpan;
using nimrtc::core::TimePoint;

namespace {

// ---------------------------------------------------------------------------
// Wire-format helpers
// ---------------------------------------------------------------------------

void put_be32(ByteBuffer& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>(v >> 24));
    out.push_back(static_cast<std::uint8_t>(v >> 16));
    out.push_back(static_cast<std::uint8_t>(v >> 8));
    out.push_back(static_cast<std::uint8_t>(v));
}

void put_be24(ByteBuffer& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
}

void put_be16(ByteBuffer& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v >> 8));
    out.push_back(static_cast<std::uint8_t>(v));
}

void put_u8(ByteBuffer& out, std::uint8_t v) { out.push_back(v); }

/// One report block of a Receiver Report (RFC 3550 §6.4.3).
struct ReportBlockFields {
    std::uint32_t ssrc = 0;
    std::uint8_t  fraction_lost = 0;
    std::int32_t  cumulative_lost = 0;
    std::uint32_t highest_seq = 0;
    std::uint32_t jitter = 0;
    std::uint32_t lsr = 0;
    std::uint32_t dlsr = 0;
};

/// Build a Receiver Report (PT 201) with one report block.
ByteBuffer make_rr(const ReportBlockFields& rb) {
    ByteBuffer body;
    put_be32(body, 0xDEADBEEFu);        // SSRC of the report sender
    put_be32(body, rb.ssrc);
    put_u8(body, rb.fraction_lost);
    put_be24(body, static_cast<std::uint32_t>(rb.cumulative_lost) & 0xFFFFFFu);
    put_be32(body, rb.highest_seq);
    put_be32(body, rb.jitter);
    put_be32(body, rb.lsr);
    put_be32(body, rb.dlsr);

    ByteBuffer out;
    put_u8(out, 0x81u);                  // V=2, RC=1
    put_u8(out, 201u);
    put_be16(out, static_cast<std::uint16_t>(out.size() / 4u + body.size() / 4u));
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

/// Build a REMB message (PSFB, FMT 15).
ByteBuffer make_remb(std::uint64_t bitrate_bps) {
    constexpr std::uint32_t kMaxMantissa = 0x3FFFF;
    std::uint64_t mantissa = bitrate_bps;
    std::uint8_t exponent = 0;
    while (mantissa > kMaxMantissa) {
        mantissa >>= 1;
        ++exponent;
    }

    ByteBuffer body;
    put_be32(body, 0x11223344u);   // sender SSRC
    put_be32(body, 0);             // media SSRC
    put_be32(body, 0x52454D42u);   // 'R' 'E' 'M' 'B'
    put_u8(body, 0);              // no SSRC list
    put_u8(body, static_cast<std::uint8_t>((static_cast<std::uint64_t>(exponent) << 2) | (mantissa >> 16)));
    put_be16(body, static_cast<std::uint16_t>(mantissa & 0xFFFF));

    ByteBuffer out;
    put_u8(out, static_cast<std::uint8_t>(0x80u | 15u));
    put_u8(out, 206u);
    put_be16(out, static_cast<std::uint16_t>(out.size() / 4u + body.size() / 4u));
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

/// Assemble the RTCP framing around a transport-cc feedback body.
ByteBuffer finish_transport_cc(std::uint16_t base_seq, std::uint16_t count,
                               const ByteBuffer& body);

/// Build a transport-cc feedback (RTPFB, FMT 15) with one run-length chunk
/// of "received with a small delta" packets.
///
/// The message is padded to a 32-bit word and the padding bit is set in
/// the header, exactly as a real transport-cc feedback is: without it the
/// RTCP `length` field would not describe the whole datagram and the
/// parser would (correctly) refuse the trailing receive deltas.
ByteBuffer make_transport_cc(std::uint16_t base_seq, std::uint16_t count,
                             const std::vector<std::uint8_t>& deltas) {
    ByteBuffer body;
    // Run length chunk: 0 | symbol (2 bit) | run length (13 bit).
    put_be16(body, static_cast<std::uint16_t>(
                       (static_cast<std::uint16_t>(1u & 0x3u) << 13) | (count & 0x1FFFu)));
    for (std::uint8_t d : deltas) {
        put_u8(body, d);
    }
    return finish_transport_cc(base_seq, count, body);
}

/// Build a transport-cc feedback whose packets have **mixed** statuses.
///
/// `statuses` holds one symbol per packet: 1 = "received, small delta",
/// 0 = "not received".  The statuses are emitted as consecutive run-length
/// chunks, one per run, which is what a real encoder produces for a mixed
/// window.
///
/// The receive deltas are **not** interleaved with the chunks: the wire
/// format puts the whole chunk section first and the whole delta list
/// after it, and the parser reads them in that order.
///
/// This is what the loss-window tests need: a window that contains both
/// arrivals and losses, with a *known* sequence number per packet.
ByteBuffer make_transport_cc_mixed(std::uint16_t base_seq,
                                   const std::vector<std::uint8_t>& statuses) {
    ByteBuffer chunks;
    std::size_t i = 0;
    while (i < statuses.size()) {
        const std::uint8_t symbol = statuses[i];
        std::size_t run = 1;
        while (i + run < statuses.size() && statuses[i + run] == symbol) {
            ++run;
        }
        // Run length chunk: 0 | symbol (2 bit) | run length (13 bit).
        put_be16(chunks, static_cast<std::uint16_t>(
                            (static_cast<std::uint16_t>(symbol & 0x3u) << 13) |
                            (static_cast<std::uint16_t>(run) & 0x1FFFu)));
        i += run;
    }

    // The delta list: one 8-bit delta per received packet, in packet
    // order.
    ByteBuffer deltas;
    for (const std::uint8_t symbol : statuses) {
        if (symbol == 1u) {
            put_u8(deltas, 4u);   // 4 ticks = 1 ms
        }
    }

    ByteBuffer body = chunks;
    body.insert(body.end(), deltas.begin(), deltas.end());
    return finish_transport_cc(base_seq, static_cast<std::uint16_t>(statuses.size()),
                               body);
}

/// Assemble the RTCP framing around a transport-cc feedback body.
ByteBuffer finish_transport_cc(std::uint16_t base_seq, std::uint16_t count,
                               const ByteBuffer& body) {
    // 4 B RTCP header + 16 B feedback header + body, padded to a 32-bit word.
    const std::size_t total = 20u + body.size();
    const std::size_t pad = (4u - (total % 4u)) % 4u;
    const std::size_t padded = total + pad;

    ByteBuffer out(padded, 0);
    out[0] = static_cast<std::uint8_t>(0x80u | (pad ? 0x20u : 0x00u) | 15u);
    out[1] = 205u;
    const std::uint16_t length_words = static_cast<std::uint16_t>(padded / 4u - 1u);
    out[2] = static_cast<std::uint8_t>(length_words >> 8);
    out[3] = static_cast<std::uint8_t>(length_words & 0xFFu);
    // sender SSRC / media SSRC
    out[4] = 0x01; out[5] = 0x02; out[6] = 0x03; out[7] = 0x04;
    out[8] = 0x05; out[9] = 0x06; out[10] = 0x07; out[11] = 0x08;
    // base sequence number / packet status count
    out[12] = static_cast<std::uint8_t>(base_seq >> 8);
    out[13] = static_cast<std::uint8_t>(base_seq & 0xFFu);
    out[14] = static_cast<std::uint8_t>(count >> 8);
    out[15] = static_cast<std::uint8_t>(count & 0xFFu);
    // reference time (24 bit) / feedback packet count
    out[16] = 0; out[17] = 0; out[18] = 0; out[19] = 0;
    for (std::size_t i = 0; i < body.size(); ++i) {
        out[20u + i] = body[i];
    }
    if (pad) {
        // The last padding octet carries the count of padding octets.
        out[padded - 1u] = static_cast<std::uint8_t>(pad);
    }
    return out;
}

/// A monotonic instant `ms` milliseconds after the epoch.
TimePoint at_ms(std::int64_t ms) {
    return TimePoint{} + std::chrono::milliseconds{ms};
}

} // namespace

// ---------------------------------------------------------------------------
// Receiver Report
// ---------------------------------------------------------------------------

TEST(NetFeedback, ReceiverReportProducesALossRate) {
    nimrtc::net_feedback::Collector collector;
    ASSERT_EQ(collector.open(), nimrtc::plugins::kOk);

    ByteBuffer rr = make_rr({.fraction_lost = 64});   // 64 / 256 = 25 %
    collector.on_rtcp_block(201, 1, ByteSpan{rr.data(), rr.size()}, at_ms(1000));

    const auto snap = collector.snapshot();
    EXPECT_TRUE(snap.has_loss_rtt);
    EXPECT_DOUBLE_EQ(snap.loss_rate, 0.25);
    EXPECT_EQ(snap.source, nimrtc::plugins::NetFeedbackSource::kLossRtt);
}

TEST(NetFeedback, ReceiverReportCarriesTheCumulativeLoss) {
    nimrtc::net_feedback::Collector collector;
    collector.open();

    ByteBuffer rr = make_rr({.cumulative_lost = 1234});
    collector.on_rtcp_block(201, 1, ByteSpan{rr.data(), rr.size()}, at_ms(1000));

    EXPECT_EQ(collector.snapshot().cumulative_packets_lost, 1234u);
}

TEST(NetFeedback, RttComesFromTheLsrDlsrPair) {
    nimrtc::net_feedback::Collector collector;
    collector.open();

    // We sent a Sender Report whose NTP middle-32 is 0xAABBCCDD at t=0.
    collector.on_local_sender_report(0xAABBCCDDu, at_ms(0));

    // The peer received it after 20 ms and answered 100 ms later, so the
    // round trip is 100 ms - 20 ms = 80 ms.
    // DLSR is in 1/65536 s units: 20 ms = 20 * 65536 / 1000 = 1310.
    ByteBuffer rr = make_rr({.lsr = 0xAABBCCDDu, .dlsr = 1310});
    collector.on_rtcp_block(201, 1, ByteSpan{rr.data(), rr.size()}, at_ms(100));

    const auto snap = collector.snapshot();
    ASSERT_TRUE(snap.has_loss_rtt);
    EXPECT_EQ(snap.rtt.count(), 80);
}

TEST(NetFeedback, AMismatchedLsrYieldsNoRtt) {
    nimrtc::net_feedback::Collector collector;
    collector.open();
    collector.on_local_sender_report(0xAABBCCDDu, at_ms(0));

    // The report refers to a Sender Report we did not send (or one that
    // has already been superseded).
    ByteBuffer rr = make_rr({.lsr = 0x01020304u, .dlsr = 1310});
    collector.on_rtcp_block(201, 1, ByteSpan{rr.data(), rr.size()}, at_ms(100));

    EXPECT_EQ(collector.snapshot().rtt.count(), 0);
}

TEST(NetFeedback, TheJitterUsesTheStreamClockRate) {
    nimrtc::net_feedback::Collector collector;
    collector.open();
    collector.set_stream_clock_rate(90000);

    // 900 ticks at 90 kHz = 10 ms.
    ByteBuffer rr = make_rr({.jitter = 900});
    collector.on_rtcp_block(201, 1, ByteSpan{rr.data(), rr.size()}, at_ms(1000));

    EXPECT_DOUBLE_EQ(collector.snapshot().jitter_ms, 10.0);
}

// ---------------------------------------------------------------------------
// REMB
// ---------------------------------------------------------------------------

TEST(NetFeedback, RembBecomesTheSnapshotValue) {
    nimrtc::net_feedback::Collector collector;
    collector.open();

    ByteBuffer remb = make_remb(500'000);
    collector.on_rtcp_block(206, 15, ByteSpan{remb.data(), remb.size()}, at_ms(1000));

    const auto snap = collector.snapshot();
    ASSERT_TRUE(snap.remb_bps.has_value());
    EXPECT_EQ(*snap.remb_bps, 500'000u);
    EXPECT_EQ(snap.source, nimrtc::plugins::NetFeedbackSource::kRemb);
}

// ---------------------------------------------------------------------------
// transport-cc
// ---------------------------------------------------------------------------

TEST(NetFeedback, TransportCcYieldsAnArrivalSeries) {
    nimrtc::net_feedback::Collector collector;
    collector.open();

    // Three received packets with 8-bit deltas of 4, 8 and 12 ticks
    // (= 1, 2 and 3 milliseconds).
    ByteBuffer cc = make_transport_cc(1000, 3, {4, 8, 12});
    collector.on_rtcp_block(205, 15, ByteSpan{cc.data(), cc.size()}, at_ms(1000));

    const auto snap = collector.snapshot();
    EXPECT_TRUE(snap.has_transport_cc);
    ASSERT_EQ(snap.tc_arrival_deltas_ms.size(), 3u);
    EXPECT_DOUBLE_EQ(snap.tc_arrival_deltas_ms[0], 1.0);
    EXPECT_DOUBLE_EQ(snap.tc_arrival_deltas_ms[1], 2.0);
    EXPECT_DOUBLE_EQ(snap.tc_arrival_deltas_ms[2], 3.0);
    EXPECT_EQ(snap.tc_base_seq, 1000);
    EXPECT_EQ(snap.tc_packet_count, 3);
    // 3 packets spread over 6 ms -> 500 packets per second.
    EXPECT_DOUBLE_EQ(snap.tc_receive_rate_pps, 500.0);
}

TEST(NetFeedback, TransportCcAggregatesTheLostPackets) {
    nimrtc::net_feedback::Collector collector;
    collector.open();

    // A run of four "not received" packets (symbol 0).  Symbol 0 carries
    // no receive delta, so the message ends after the chunk -- padded to
    // a 32-bit word, as the wire format requires.
    ByteBuffer body;
    put_be16(body, static_cast<std::uint16_t>(4u & 0x1FFFu));

    const std::size_t total = 20u + body.size();
    const std::size_t pad = (4u - (total % 4u)) % 4u;
    const std::size_t padded = total + pad;

    ByteBuffer cc(padded, 0);
    cc[0] = static_cast<std::uint8_t>(0x80u | (pad ? 0x20u : 0x00u) | 15u);
    cc[1] = 205u;
    const std::uint16_t length_words = static_cast<std::uint16_t>(padded / 4u - 1u);
    cc[2] = static_cast<std::uint8_t>(length_words >> 8);
    cc[3] = static_cast<std::uint8_t>(length_words & 0xFFu);
    cc[12] = 0x01; cc[13] = 0x00;    // base sequence 256
    cc[14] = 0x00; cc[15] = 0x04;    // four packets
    cc[20] = static_cast<std::uint8_t>(body[0] >> 8);
    cc[21] = static_cast<std::uint8_t>(body[1] & 0xFFu);
    if (pad) {
        cc[padded - 1u] = static_cast<std::uint8_t>(pad);
    }

    collector.on_rtcp_block(205, 15, ByteSpan{cc.data(), cc.size()}, at_ms(1000));

    const auto snap = collector.snapshot();
    EXPECT_TRUE(snap.has_transport_cc);
    EXPECT_EQ(snap.tc_packets_lost, 4u);
    EXPECT_EQ(snap.tc_packets_received, 0u);
}

TEST(NetFeedback, TransportCcDrivesOnlyWhenThePeerNegotiatedIt) {
    nimrtc::net_feedback::Collector collector;
    collector.open();

    ByteBuffer rr = make_rr({.fraction_lost = 10});
    collector.on_rtcp_block(201, 1, ByteSpan{rr.data(), rr.size()}, at_ms(1000));
    EXPECT_EQ(collector.snapshot().source, nimrtc::plugins::NetFeedbackSource::kLossRtt);

    // The peer sends transport-cc, but it never advertised the
    // capability — so the feedback is not authoritative and the
    // loss/RTT path keeps driving (ADR-018 Decision 2).
    ByteBuffer cc = make_transport_cc(1, 1, {4});
    collector.on_rtcp_block(205, 15, ByteSpan{cc.data(), cc.size()}, at_ms(1100));
    EXPECT_EQ(collector.snapshot().source, nimrtc::plugins::NetFeedbackSource::kLossRtt);

    // Once the negotiation says the peer supports transport-cc, the
    // transport-cc path takes over.
    collector.set_peer_capabilities({.transport_cc = true});
    EXPECT_EQ(collector.snapshot().source, nimrtc::plugins::NetFeedbackSource::kTransportCc);
}

// ---------------------------------------------------------------------------
// The signal-selection policy (ADR-018 Decision 2)
// ---------------------------------------------------------------------------

TEST(NetFeedback, TheAutomaticDefaultFollowsTheNegotiation) {
    nimrtc::net_feedback::Collector collector;
    collector.open();

    // The peer advertised transport-cc and sends it: transport-cc drives.
    collector.set_peer_capabilities({.transport_cc = true});
    ByteBuffer cc = make_transport_cc(1, 1, {4});
    collector.on_rtcp_block(205, 15, ByteSpan{cc.data(), cc.size()}, at_ms(1000));
    EXPECT_EQ(collector.snapshot().source, nimrtc::plugins::NetFeedbackSource::kTransportCc);
}

TEST(NetFeedback, AStaleTransportCcPathFallsBackToLossRtt) {
    nimrtc::net_feedback::Collector collector;
    collector.open();
    collector.set_peer_capabilities({.transport_cc = true});

    // The timeout is 1 s.
    nimrtc::plugins::NetFeedbackConfig cfg;
    cfg.policy = nimrtc::plugins::NetFeedbackPolicy::kAuto;
    cfg.transport_cc_timeout = std::chrono::milliseconds{1000};
    collector.set_config(cfg);

    ByteBuffer cc = make_transport_cc(1, 1, {4});
    collector.on_rtcp_block(205, 15, ByteSpan{cc.data(), cc.size()}, at_ms(1000));
    EXPECT_EQ(collector.snapshot().source, nimrtc::plugins::NetFeedbackSource::kTransportCc);

    // A Receiver Report arrives 200 ms later — the transport-cc path is
    // still fresh, so it keeps driving.
    ByteBuffer rr = make_rr({.fraction_lost = 4});
    collector.on_rtcp_block(201, 1, ByteSpan{rr.data(), rr.size()}, at_ms(1200));
    EXPECT_EQ(collector.snapshot().source, nimrtc::plugins::NetFeedbackSource::kTransportCc);

    // Two seconds later the transport-cc feedback is stale: the policy
    // falls back to the loss/RTT path.  `evaluate()` is what detects it
    // — the collector has no clock of its own.
    collector.evaluate(at_ms(3000));
    EXPECT_EQ(collector.snapshot().source, nimrtc::plugins::NetFeedbackSource::kLossRtt);
}

TEST(NetFeedback, TheLossRttOverrideIgnoresTransportCc) {
    nimrtc::net_feedback::Collector collector;
    collector.open();
    collector.set_peer_capabilities({.transport_cc = true});

    nimrtc::plugins::NetFeedbackConfig cfg;
    cfg.policy = nimrtc::plugins::NetFeedbackPolicy::kLossRtt;
    collector.set_config(cfg);

    ByteBuffer cc = make_transport_cc(1, 1, {4});
    collector.on_rtcp_block(205, 15, ByteSpan{cc.data(), cc.size()}, at_ms(1000));
    EXPECT_EQ(collector.snapshot().source, nimrtc::plugins::NetFeedbackSource::kLossRtt);
    EXPECT_FALSE(collector.transport_cc_unavailable());
}

TEST(NetFeedback, TheRequiredTransportCcPolicyFailsLoudly) {
    nimrtc::net_feedback::Collector collector;
    collector.open();

    nimrtc::plugins::NetFeedbackConfig cfg;
    cfg.policy = nimrtc::plugins::NetFeedbackPolicy::kRequireTransportCc;
    collector.set_config(cfg);

    // The peer never advertised transport-cc: the path is reported as
    // unavailable instead of being papered over.
    EXPECT_TRUE(collector.transport_cc_unavailable());

    // The loss/RTT path still drives — a starved estimator would be a
    // worse failure than a degraded one.
    ByteBuffer rr = make_rr({.fraction_lost = 4});
    collector.on_rtcp_block(201, 1, ByteSpan{rr.data(), rr.size()}, at_ms(1000));
    EXPECT_EQ(collector.snapshot().source, nimrtc::plugins::NetFeedbackSource::kLossRtt);
    EXPECT_TRUE(collector.transport_cc_unavailable());

    // With the capability negotiated and the feedback arriving, the
    // path is available and drives the estimate.
    collector.set_peer_capabilities({.transport_cc = true});
    ByteBuffer cc = make_transport_cc(1, 1, {4});
    collector.on_rtcp_block(205, 15, ByteSpan{cc.data(), cc.size()}, at_ms(1100));
    EXPECT_EQ(collector.snapshot().source, nimrtc::plugins::NetFeedbackSource::kTransportCc);
    EXPECT_FALSE(collector.transport_cc_unavailable());
}

TEST(NetFeedback, ThePolicyConfigurationRoundTrips) {
    nimrtc::net_feedback::Collector collector;
    collector.open();

    nimrtc::plugins::NetFeedbackConfig cfg;
    cfg.policy = nimrtc::plugins::NetFeedbackPolicy::kRequireTransportCc;
    cfg.transport_cc_timeout = std::chrono::milliseconds{1500};
    collector.set_config(cfg);

    EXPECT_EQ(collector.config().policy,
              nimrtc::plugins::NetFeedbackPolicy::kRequireTransportCc);
    EXPECT_EQ(collector.config().transport_cc_timeout.count(), 1500);

    nimrtc::plugins::NetFeedbackCapabilities caps{.transport_cc = true};
    collector.set_peer_capabilities(caps);
    EXPECT_TRUE(collector.peer_capabilities().transport_cc);
    EXPECT_FALSE(collector.peer_capabilities().remb);
}

// ---------------------------------------------------------------------------
// Robustness
// ---------------------------------------------------------------------------

TEST(NetFeedback, AnUnknownPayloadTypeIsIgnored) {
    nimrtc::net_feedback::Collector collector;
    collector.open();

    ByteBuffer sr;
    put_u8(sr, 0x80u);
    put_u8(sr, 200u);
    put_be16(sr, 1);
    put_be32(sr, 0);

    collector.on_rtcp_block(200, 0, ByteSpan{sr.data(), sr.size()}, at_ms(1000));

    const auto snap = collector.snapshot();
    EXPECT_FALSE(snap.has_loss_rtt);
    EXPECT_FALSE(snap.has_transport_cc);
    EXPECT_FALSE(snap.remb_bps.has_value());
}

TEST(NetFeedback, ResetClearsTheSnapshot) {
    nimrtc::net_feedback::Collector collector;
    collector.open();

    ByteBuffer rr = make_rr({.fraction_lost = 64});
    collector.on_rtcp_block(201, 1, ByteSpan{rr.data(), rr.size()}, at_ms(1000));
    ASSERT_TRUE(collector.snapshot().has_loss_rtt);

    collector.reset();

    const auto snap = collector.snapshot();
    EXPECT_FALSE(snap.has_loss_rtt);
    EXPECT_DOUBLE_EQ(snap.loss_rate, 0.0);
}

// ---------------------------------------------------------------------------
// The windowed transport-cc loss ratio (RFC 8698 §5.1.2)
// ---------------------------------------------------------------------------
//
// The criterion the judgement belongs on is the loss ratio measured over
// an observation window and exponentially smoothed -- not the ratio of one
// feedback.  These cases pin the measurement; the estimator-side cases
// live in `src/modules/bwe/tests/test_bwe.cpp`.

namespace {

/// A window configuration with a 500 ms observation window and ALPHA 0.1
/// (the RFC 8698 §5.1.2 defaults).
nimrtc::plugins::NetFeedbackConfig windowed_config() {
    nimrtc::plugins::NetFeedbackConfig cfg;
    cfg.loss_observation_window = std::chrono::milliseconds{500};
    cfg.loss_smoothing_alpha = 0.1;
    return cfg;
}

/// `count` received packets.
std::vector<std::uint8_t> received_run(std::size_t count) {
    return std::vector<std::uint8_t>(count, 1u);
}

/// `count` lost packets.
std::vector<std::uint8_t> lost_run(std::size_t count) {
    return std::vector<std::uint8_t>(count, 0u);
}

}  // namespace

TEST(NetFeedback, TheLossRatioIsNotMeasuredBeforeTheWindowIsFull) {
    nimrtc::net_feedback::Collector collector;
    collector.open();
    collector.set_config(windowed_config());

    // One feedback with a single lost packet: the per-feedback ratio is
    // 100 %, and it is exactly the case the windowed ratio has to defuse.
    ByteBuffer cc = make_transport_cc_mixed(0, {0u});
    collector.on_rtcp_block(205, 15, ByteSpan{cc.data(), cc.size()}, at_ms(1000));

    const auto snap = collector.snapshot();
    EXPECT_EQ(snap.tc_packets_lost, 1u);
    // The window is not full yet: a ratio over one packet is either 0 %
    // or 100 %, and neither is comparable to a 2 % threshold.
    EXPECT_FALSE(snap.has_tc_loss_ratio);
}

TEST(NetFeedback, AWindowHoldingEnoughPacketsIsMeasured) {
    nimrtc::net_feedback::Collector collector;
    collector.open();
    collector.set_config(windowed_config());

    // 60 packets, one of them lost: 1/60 = 1.67 %, below the 2 %
    // threshold.  The window holds 50 packets, so the ratio is measured.
    std::vector<std::uint8_t> statuses = received_run(30);
    statuses.push_back(0u);                       // one loss
    const std::vector<std::uint8_t> rest = received_run(29);
    statuses.insert(statuses.end(), rest.begin(), rest.end());

    ByteBuffer cc = make_transport_cc_mixed(0, statuses);
    collector.on_rtcp_block(205, 15, ByteSpan{cc.data(), cc.size()}, at_ms(1000));

    const auto snap = collector.snapshot();
    EXPECT_TRUE(snap.has_tc_loss_ratio);
    EXPECT_NEAR(snap.tc_loss_ratio, 1.0 / 60.0, 1e-9);
}

TEST(NetFeedback, TheLossRatioIsSmoothedOverSuccessiveFeedbacks) {
    nimrtc::net_feedback::Collector collector;
    collector.open();
    collector.set_config(windowed_config());

    // A window with 10 % loss: 60 packets, 6 of them lost.
    std::vector<std::uint8_t> statuses = received_run(27);
    const std::vector<std::uint8_t> six_lost = lost_run(6);
    statuses.insert(statuses.end(), six_lost.begin(), six_lost.end());
    const std::vector<std::uint8_t> rest = received_run(27);
    statuses.insert(statuses.end(), rest.begin(), rest.end());

    ByteBuffer cc = make_transport_cc_mixed(0, statuses);
    collector.on_rtcp_block(205, 15, ByteSpan{cc.data(), cc.size()}, at_ms(1000));

    const double first = collector.snapshot().tc_loss_ratio;
    ASSERT_TRUE(collector.snapshot().has_tc_loss_ratio);
    EXPECT_NEAR(first, 0.1, 1e-9);

    // The second feedback reports the same 10 % loss.  The window now
    // holds both feedbacks: 120 packets, 12 lost -> still 10 %, so the
    // smoothed value is unchanged.
    ByteBuffer cc2 = make_transport_cc_mixed(60, statuses);
    collector.on_rtcp_block(205, 15, ByteSpan{cc2.data(), cc2.size()}, at_ms(1100));

    EXPECT_NEAR(collector.snapshot().tc_loss_ratio, 0.1, 1e-9);
}

TEST(NetFeedback, TheSmoothingFactorIsApplied) {
    nimrtc::net_feedback::Collector collector;
    collector.open();
    nimrtc::plugins::NetFeedbackConfig cfg = windowed_config();
    cfg.loss_smoothing_alpha = 0.5;
    collector.set_config(cfg);

    // First feedback: 20 % loss (12 of 60).
    std::vector<std::uint8_t> statuses = received_run(24);
    const std::vector<std::uint8_t> twelve_lost = lost_run(12);
    statuses.insert(statuses.end(), twelve_lost.begin(), twelve_lost.end());
    const std::vector<std::uint8_t> rest = received_run(24);
    statuses.insert(statuses.end(), rest.begin(), rest.end());

    ByteBuffer cc = make_transport_cc_mixed(0, statuses);
    collector.on_rtcp_block(205, 15, ByteSpan{cc.data(), cc.size()}, at_ms(1000));
    EXPECT_NEAR(collector.snapshot().tc_loss_ratio, 0.2, 1e-9);

    // Second feedback: a clean window of 60 packets.  The window now
    // holds 120 packets, 12 lost -> 10 % instantaneous.  With ALPHA 0.5:
    //     p = 0.5 * 0.1 + 0.5 * 0.2 = 0.15
    ByteBuffer cc2 = make_transport_cc_mixed(60, received_run(60));
    collector.on_rtcp_block(205, 15, ByteSpan{cc2.data(), cc2.size()}, at_ms(1100));
    EXPECT_NEAR(collector.snapshot().tc_loss_ratio, 0.15, 1e-9);
}

TEST(NetFeedback, AnOverlappingFeedbackIsNotCountedTwice) {
    nimrtc::net_feedback::Collector collector;
    collector.open();
    collector.set_config(windowed_config());

    // The first feedback reports 60 packets, one of them lost.
    std::vector<std::uint8_t> statuses = received_run(30);
    statuses.push_back(0u);
    const std::vector<std::uint8_t> rest = received_run(29);
    statuses.insert(statuses.end(), rest.begin(), rest.end());

    ByteBuffer cc = make_transport_cc_mixed(0, statuses);
    collector.on_rtcp_block(205, 15, ByteSpan{cc.data(), cc.size()}, at_ms(1000));
    ASSERT_TRUE(collector.snapshot().has_tc_loss_ratio);
    EXPECT_NEAR(collector.snapshot().tc_loss_ratio, 1.0 / 60.0, 1e-9);

    // The second feedback **overlaps** the first: it starts at sequence
    // 40 and carries 60 packets, so packets 40..59 (20 of them) appear
    // again -- and the draft requires them to be marked "not received"
    // this time.  If the overlap were counted, the window would hold
    // 120 packets with 21 losses (the one real loss plus 20 overlapping
    // ones marked as lost).
    //
    // The overlapping packets are marked *received* here, which is the
    // harder case for the de-duplication: a naive implementation that
    // re-counts the overlap would add 60 receipts to the window.
    std::vector<std::uint8_t> overlapping = received_run(60);
    ByteBuffer cc2 = make_transport_cc_mixed(40, overlapping);
    collector.on_rtcp_block(205, 15, ByteSpan{cc2.data(), cc2.size()}, at_ms(1100));

    const auto snap = collector.snapshot();
    // The window holds 100 packets (60 + 40 new), and exactly one loss.
    // The reported value is the *smoothed* one:
    //     p = 0.1 * (1/100) + 0.9 * (1/60)
    EXPECT_NEAR(snap.tc_loss_ratio,
                0.1 * (1.0 / 100.0) + 0.9 * (1.0 / 60.0), 1e-9);
    // Without the de-duplication the window would hold 120 packets and
    // the smoothed value would be 0.1 * (1/120) + 0.9 * (1/60), which is
    // measurably different -- so this assertion really does pin the
    // de-duplication.
    EXPECT_GT(snap.tc_loss_ratio, 0.1 * (1.0 / 120.0) + 0.9 * (1.0 / 60.0));
}

TEST(NetFeedback, AnOverlapMarkedNotReceivedIsNotCountedAsALoss) {
    nimrtc::net_feedback::Collector collector;
    collector.open();
    collector.set_config(windowed_config());

    // A clean first feedback: 60 received packets.
    ByteBuffer cc = make_transport_cc_mixed(0, received_run(60));
    collector.on_rtcp_block(205, 15, ByteSpan{cc.data(), cc.size()}, at_ms(1000));
    ASSERT_TRUE(collector.snapshot().has_tc_loss_ratio);
    EXPECT_NEAR(collector.snapshot().tc_loss_ratio, 0.0, 1e-9);

    // The second feedback overlaps and, as the draft requires, marks the
    // overlapping packets "not received".  If that were counted, the
    // window would hold 120 packets with 20 losses -- a 16.7 % loss out
    // of packets that all *arrived*.
    std::vector<std::uint8_t> overlapping = lost_run(20);
    const std::vector<std::uint8_t> rest = received_run(40);
    overlapping.insert(overlapping.end(), rest.begin(), rest.end());

    ByteBuffer cc2 = make_transport_cc_mixed(40, overlapping);
    collector.on_rtcp_block(205, 15, ByteSpan{cc2.data(), cc2.size()}, at_ms(1100));

    const auto snap = collector.snapshot();
    // The window holds 100 packets (60 + 40 new) and no loss at all.
    EXPECT_NEAR(snap.tc_loss_ratio, 0.0, 1e-9);
}

TEST(NetFeedback, TheWindowRollsAndForgetsOldFeedbacks) {    nimrtc::net_feedback::Collector collector;
    collector.open();
    collector.set_config(windowed_config());

    // A lossy feedback at t=0: 60 packets, 30 of them lost (50 %).
    std::vector<std::uint8_t> statuses = received_run(15);
    const std::vector<std::uint8_t> thirty_lost = lost_run(30);
    statuses.insert(statuses.end(), thirty_lost.begin(), thirty_lost.end());
    const std::vector<std::uint8_t> rest = received_run(15);
    statuses.insert(statuses.end(), rest.begin(), rest.end());

    ByteBuffer cc = make_transport_cc_mixed(0, statuses);
    collector.on_rtcp_block(205, 15, ByteSpan{cc.data(), cc.size()}, at_ms(1000));
    ASSERT_NEAR(collector.snapshot().tc_loss_ratio, 0.5, 1e-9);

    // A clean feedback well after the observation window (500 ms) has
    // passed.  The lossy feedback has rolled out of the window, so the
    // instantaneous ratio is 0 and the smoothed value decays.
    ByteBuffer cc2 = make_transport_cc_mixed(60, received_run(60));
    collector.on_rtcp_block(205, 15, ByteSpan{cc2.data(), cc2.size()}, at_ms(2000));

    const auto snap = collector.snapshot();
    // 0.1 * 0 + 0.9 * 0.5 = 0.45
    EXPECT_NEAR(snap.tc_loss_ratio, 0.45, 1e-9);
    EXPECT_TRUE(snap.has_tc_loss_ratio);
}

TEST(NetFeedback, ANonPositiveWindowDisablesTheWindowedRatio) {
    nimrtc::net_feedback::Collector collector;
    collector.open();
    nimrtc::plugins::NetFeedbackConfig cfg = windowed_config();
    cfg.loss_observation_window = std::chrono::milliseconds{0};
    collector.set_config(cfg);

    std::vector<std::uint8_t> statuses = received_run(30);
    statuses.push_back(0u);
    const std::vector<std::uint8_t> rest = received_run(29);
    statuses.insert(statuses.end(), rest.begin(), rest.end());

    ByteBuffer cc = make_transport_cc_mixed(0, statuses);
    collector.on_rtcp_block(205, 15, ByteSpan{cc.data(), cc.size()}, at_ms(1000));

    const auto snap = collector.snapshot();
    EXPECT_FALSE(snap.has_tc_loss_ratio);
    EXPECT_DOUBLE_EQ(snap.tc_loss_ratio, 0.0);
    // The window's counts are cleared with the ratio: there is no
    // window, so there is no count.
    EXPECT_EQ(snap.tc_window_packets_lost, 0u);
    EXPECT_EQ(snap.tc_window_packets_total, 0u);
    // The raw per-feedback counts are unchanged.
    EXPECT_EQ(snap.tc_packets_lost, 1u);
    EXPECT_EQ(snap.tc_packets_received, 59u);
}

// ---------------------------------------------------------------------------
// The window's counts (the resolution of the loss measurement)
// ---------------------------------------------------------------------------
//
// A ratio over N packets resolves to 1/N.  The estimator therefore
// cannot decide a congestion event on the ratio alone: one packet in
// twenty is 5 %, and twenty packets in a hundred is 20 %, and a
// threshold of 2 % crosses both.
//
// The **count** is what carries the information the ratio threw away,
// so the collector publishes the window's counts next to the ratio.

TEST(NetFeedback, TheWindowReportsItsLostPacketCount) {
    nimrtc::net_feedback::Collector collector;
    collector.open();
    collector.set_config(windowed_config());

    // 60 packets, one of them lost.
    std::vector<std::uint8_t> statuses = received_run(30);
    statuses.push_back(0u);                       // one loss
    const std::vector<std::uint8_t> rest = received_run(29);
    statuses.insert(statuses.end(), rest.begin(), rest.end());

    ByteBuffer cc = make_transport_cc_mixed(0, statuses);
    collector.on_rtcp_block(205, 15, ByteSpan{cc.data(), cc.size()}, at_ms(1000));

    const auto snap = collector.snapshot();
    ASSERT_TRUE(snap.has_tc_loss_ratio);
    // The count is the window's, and the total is the window's N.
    EXPECT_EQ(snap.tc_window_packets_lost, 1u);
    EXPECT_EQ(snap.tc_window_packets_total, 60u);
}

TEST(NetFeedback, TheWindowsCountsAreTheDeduplicatedOnes) {
    nimrtc::net_feedback::Collector collector;
    collector.open();
    collector.set_config(windowed_config());

    // The first feedback: 60 packets, one lost.
    std::vector<std::uint8_t> statuses = received_run(30);
    statuses.push_back(0u);
    const std::vector<std::uint8_t> rest = received_run(29);
    statuses.insert(statuses.end(), rest.begin(), rest.end());

    ByteBuffer cc = make_transport_cc_mixed(0, statuses);
    collector.on_rtcp_block(205, 15, ByteSpan{cc.data(), cc.size()}, at_ms(1000));
    ASSERT_TRUE(collector.snapshot().has_tc_loss_ratio);

    // The second feedback overlaps (it starts at sequence 40 and marks
    // the overlapping packets "not received"), and it also carries 40
    // *new* packets (sequences 60..99, received).  If the overlap were
    // counted, the window would hold 120 packets with 21 losses.  The
    // counts must describe the **de-duplicated** window — the same
    // population the ratio describes.
    std::vector<std::uint8_t> overlapping = lost_run(20);
    const std::vector<std::uint8_t> new_packets = received_run(40);
    overlapping.insert(overlapping.end(), new_packets.begin(),
                       new_packets.end());

    ByteBuffer cc2 = make_transport_cc_mixed(40, overlapping);
    collector.on_rtcp_block(205, 15, ByteSpan{cc2.data(), cc2.size()}, at_ms(1100));

    const auto snap = collector.snapshot();
    EXPECT_EQ(snap.tc_window_packets_total, 100u)
        << "the window holds 60 + 40 distinct packets, not 120";
    EXPECT_EQ(snap.tc_window_packets_lost, 1u)
        << "the 20 overlapping packets marked 'not received' were already "
           "accounted for";
}
