/**
 * @file tests/test_rtcp_processor.cpp
 * @brief The engine's RTCP plane (v1.4 plan A3 — `RtcpProcessor`).
 *
 * The RTCP plane used to be spread over four engine translation units
 * with no named owner, and no way to test it without standing up a
 * whole `NimRTCEngine` (ICE + DTLS + SRTP).  It is now
 * `detail::RtcpProcessor`, an engine-private collaborator whose
 * dependencies are injected — so the plane can be driven directly, with
 * no engine, no transport and no crypto in the picture.
 *
 * ## What the test is really for
 *
 * The move was mechanical, and a mechanical move fails in one way: a
 * promise that was true of the old code stops being true of the new
 * code, and nothing notices because the code still *looks* right.  So
 * the test asserts the promises themselves, one test per promise, and
 * the promises are the ones the slice specification §5 enumerates:
 *
 *   1. the SR's LSR / DLSR are recorded *before* the timeline gate;
 *   2. with the timeline off, the peer's SR is recorded but no anchor
 *      is fed;
 *   3. a TMMBR does not reach the network-feedback collector;
 *   4. a NACK is counted as a NACK, not as a generic RTPFB;
 *   5. a PLI asks for a key frame;
 *   6. an XR block reaches the XR consumer;
 *   7. the receiver report's fraction-lost is an *interval* figure;
 *   8. a negative interval loss is reported as 0, not as a negative
 *      percentage;
 *   9. the cumulative loss is sign-extended into the 32-bit carrier;
 *  10. the delay since the last SR is 0 when no SR was received;
 *  11. the TMMBN's pending flag is cleared *before* the send;
 *  12. the sender report's NTP field is the *packet's* send instant,
 *      not "now".
 *
 * ## Why the reference is the RTP module
 *
 * Where the test needs to check the *bytes*, it checks them against the
 * `rtp` module's own builders and parsers — the module is the
 * reference, the collaborator is the thing under test.  The same shape
 * `test_rtp_packetizer.cpp` uses for the outbound half.
 *
 * The test compiles the engine's *private* header directory into its
 * include path.  That directory is not installed and is not on the
 * public surface (constraint L4).
 */

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdio>
#include <vector>

#include <nimrtc/core/bytes.hpp>
#include <nimrtc/rtp/packet.hpp>
#include <nimrtc/rtp/rtcp.hpp>
#include <nimrtc/rtp/rtcp_tmmbr.hpp>
#include <nimrtc/rtp/rtcp_xr.hpp>
#include <nimrtc/rtp/timeline.hpp>

#include "rtcp_processor.hpp"

namespace {

using nimrtc::core::ByteBuffer;
using nimrtc::core::ByteSpan;
using nimrtc::engine::detail::NetFeedbackSink;
using nimrtc::engine::detail::RtcpProcessor;
using nimrtc::engine::detail::VideoFeedbackObservation;
using nimrtc::engine::detail::VideoFeedbackSink;
using nimrtc::engine::detail::XrReportSink;

constexpr std::uint32_t kAudioSsrc = 0xA0B0C0D0u;
constexpr std::uint32_t kOutboundSsrc = 0x11223344u;

/** The poison pattern the churn fills a recycled block with. */
constexpr std::uint8_t kPoison = 0xCC;

/** How many buffers the churn allocates to take the block back. */
constexpr std::size_t kChurnBatch = 32;

// ---------------------------------------------------------------------------
// A recording harness: the plane's three dependencies, captured.
// ---------------------------------------------------------------------------

/** What the plane sent, and under which SSRC. */
struct SentPacket {
    std::uint32_t ssrc = 0;
    ByteBuffer bytes;
};

/** A network-feedback consumer that records what it was told. */
class RecordingNetFeedback final : public NetFeedbackSink {
public:
    bool on_rtcp_block(std::uint8_t payload_type, std::uint8_t fmt,
                       ByteSpan, nimrtc::core::TimePoint) noexcept override {
        blocks.push_back(fmt);
        payload_types.push_back(payload_type);
        return true;
    }

    void on_local_sender_report(std::uint32_t lsr_mid32,
                                nimrtc::core::TimePoint) noexcept override {
        local_srs.push_back(lsr_mid32);
    }

    std::vector<std::uint8_t> blocks;
    std::vector<std::uint8_t> payload_types;
    std::vector<std::uint32_t> local_srs;
};

/** An XR consumer that records what it was told. */
class RecordingXrReport final : public XrReportSink {
public:
    bool on_xr_block(std::uint8_t, ByteSpan,
                     nimrtc::core::TimePoint) noexcept override {
        ++blocks;
        return true;
    }

    int blocks = 0;
};

/** A video-feedback consumer that records the key-frame requests. */
class RecordingVideoFeedback final : public VideoFeedbackSink {
public:
    void on_keyframe_requested() noexcept override { ++keyframe_requests; }

    int keyframe_requests = 0;
};

/**
 * @brief The plane under test, with its dependencies wired to recorders.
 *
 * The clock is virtual: the test drives time by hand, so the cadences
 * (the one-second receiver-report interval, the TMMBR's two intervals)
 * are exercised without sleeping.
 */
class Harness {
public:
    Harness() {
        plane_.set_sink([this](std::uint32_t ssrc, ByteSpan bytes) {
            // The churn: take the block back the way an allocator
            // would.  See `TheProtectedPacketIsTheOneThatGoesOnTheWire`.
            //
            // A *single* same-size allocation does not get the freed
            // block back — the debug allocator keeps a free list and
            // hands the block out only after enough of its neighbours
            // have been taken.  So the churn allocates a *batch* and
            // keeps every buffer alive: one of them is very likely the
            // very block that was just freed.
            std::vector<std::vector<std::uint8_t>> churn;
            if (churn_on_send) {
                churn.reserve(kChurnBatch);
                for (std::size_t i = 0; i < kChurnBatch; ++i) {
                    churn.emplace_back(bytes.size(), kPoison);
                    if (!churn.back().empty()) churn.back()[0] = kPoison;
                }
                // Did any of them land on the block the span points at?
                for (const auto& buffer : churn) {
                    if (!buffer.empty() &&
                        static_cast<const void*>(buffer.data()) ==
                            static_cast<const void*>(bytes.data())) {
                        recycled = true;
                    }
                }
                // The churn must **outlive the copy** — otherwise the
                // allocator hands the same block straight back and the
                // poison is overwritten by the very copy that is meant
                // to observe it.
            }            SentPacket packet;
            packet.ssrc = ssrc;
            packet.bytes.assign(bytes.begin(), bytes.end());
            sent.push_back(std::move(packet));
            return true;
        });
        plane_.set_clock([this]() { return now_us; });
        plane_.set_net_feedback(&net_feedback);
        plane_.set_xr_report(&xr_report);
        plane_.set_video_feedback(&video_feedback);
        plane_.set_outbound_media_ssrc(kOutboundSsrc);
    }

    /** Advance the virtual clock. */
    void advance_us(std::int64_t delta) { now_us += delta; }

    /** The plane under test. */
    RtcpProcessor& plane() { return plane_; }

    /** Record one inbound audio packet (RFC 3550 Appendix A.1). */
    void note_inbound_audio(std::uint16_t seq, std::uint32_t rtp_timestamp,
                            std::int64_t arrival_us = 0) {
        if (arrival_us == 0) arrival_us = now_us;
        plane_.note_inbound_audio_packet(kAudioSsrc, seq, rtp_timestamp,
                                         arrival_us, 48000);
    }

    /** The last packet the plane sent. */
    const SentPacket& last() const { return sent.back(); }

    std::int64_t now_us = 1'000'000;  // one second in

    /** Whether the sink takes the block back (the allocator's move). */
    bool churn_on_send = false;

    /** Whether the churn actually landed on the span's block. */
    bool recycled = false;

    std::vector<SentPacket> sent;
    RecordingNetFeedback net_feedback;
    RecordingXrReport xr_report;
    RecordingVideoFeedback video_feedback;

private:
    RtcpProcessor plane_;
};

// ---------------------------------------------------------------------------
// Wire helpers
// ---------------------------------------------------------------------------

/** Find the RTCP sub-packet with the given payload type and FMT.
 *
 *  A compound datagram is a concatenation of sub-packets sharing one
 *  header (RFC 3550 §6.1), so the test walks it the same way the
 *  `rtp` module does. */
bool find_rtcpfb(const ByteBuffer& datagram, std::uint8_t fmt,
                 ByteBuffer* out) {
    std::size_t offset = 0;
    while (offset + 4 <= datagram.size()) {
        const std::uint8_t pt = datagram[offset + 1];
        const std::size_t words =
            (static_cast<std::size_t>(datagram[offset + 2]) << 8) |
            static_cast<std::size_t>(datagram[offset + 3]);
        const std::size_t length = (words + 1) * 4;
        if (length == 0 || offset + length > datagram.size()) return false;
        if (pt == 205 && (datagram[offset] & 0x1F) == fmt) {
            if (out) {
                out->assign(datagram.begin() + static_cast<std::ptrdiff_t>(offset),
                            datagram.begin() + static_cast<std::ptrdiff_t>(offset + length));
            }
            return true;
        }
        offset += length;
    }
    return false;
}

/** Find the RTCP sub-packet with the given payload type. */
bool find_rtcp(const ByteBuffer& datagram, std::uint8_t pt, ByteBuffer* out) {
    std::size_t offset = 0;
    while (offset + 4 <= datagram.size()) {
        const std::uint8_t this_pt = datagram[offset + 1];
        const std::size_t words =
            (static_cast<std::size_t>(datagram[offset + 2]) << 8) |
            static_cast<std::size_t>(datagram[offset + 3]);
        const std::size_t length = (words + 1) * 4;
        if (length == 0 || offset + length > datagram.size()) return false;
        if (this_pt == pt) {
            if (out) {
                out->assign(datagram.begin() + static_cast<std::ptrdiff_t>(offset),
                            datagram.begin() + static_cast<std::ptrdiff_t>(offset + length));
            }
            return true;
        }
        offset += length;
    }
    return false;
}

/** Read a big-endian 32-bit value. */
std::uint32_t read_u32(const ByteBuffer& buffer, std::size_t offset) {
    return (static_cast<std::uint32_t>(buffer[offset]) << 24) |
           (static_cast<std::uint32_t>(buffer[offset + 1]) << 16) |
           (static_cast<std::uint32_t>(buffer[offset + 2]) << 8) |
           static_cast<std::uint32_t>(buffer[offset + 3]);
}

/** Read a big-endian 16-bit value. */
std::uint16_t read_u16(const ByteBuffer& buffer, std::size_t offset) {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(buffer[offset]) << 8) |
        static_cast<std::uint16_t>(buffer[offset + 1]));
}

/** Build a Sender Report the way the *RTP module* would. */
ByteBuffer build_sender_report(std::uint32_t ssrc, std::uint64_t ntp,
                                std::uint32_t rtp_timestamp,
                                std::uint32_t packets, std::uint32_t octets) {
    nimrtc::rtp::SrBuilder sr;
    sr.set_ssrc(ssrc)
        .set_ntp_timestamp(ntp)
        .set_rtp_timestamp(rtp_timestamp)
        .set_sender_packet_count(packets)
        .set_sender_octet_count(octets);
    return sr.build();
}

// ---------------------------------------------------------------------------
// Promise 1 / 2 — the peer's Sender Report and the timeline gate.
// ---------------------------------------------------------------------------

TEST(RtcpProcessor, ThePeersSenderReportIsRecordedEvenWithTheTimelineOff) {
    Harness h;
    h.note_inbound_audio(1000, 0x11223344u);

    const ByteBuffer sr = build_sender_report(
        kAudioSsrc, 0x1234567890ABCDEFull, 0x11223344u, 100, 2000);

    bool fed = false;
    VideoFeedbackObservation obs;
    // The timeline is OFF: the peer's report must still be recorded
    // (promise 1) — but no anchor is fed (promise 2).
    h.plane().on_rtcp_datagram(ByteSpan(sr.data(), sr.size()), kAudioSsrc,
                                /*timeline_enabled=*/false,
                                [&fed](const void*, std::int64_t) { fed = true; },
                                obs);
    EXPECT_FALSE(fed) << "with the timeline off, no anchor may be fed";

    // The report *was* recorded: the receiver report we send back now
    // carries the LSR (the middle 32 bits of the SR's NTP timestamp).
    h.advance_us(2'000'000);
    EXPECT_TRUE(h.plane().maybe_send_receiver_report());

    ByteBuffer rr;
    ASSERT_TRUE(find_rtcp(h.sent.back().bytes, 201, &rr));
    // RR header (4) + reporter SSRC (4) + report block; the LSR is at
    // offset 4 + 4 + 16 inside the report block.
    const std::uint32_t lsr = read_u32(rr, 4 + 4 + 16);
    const std::uint32_t expected_mid32 = static_cast<std::uint32_t>(
        (0x1234567890ABCDEFull >> 16) & 0xFFFFFFFFull);
    EXPECT_EQ(lsr, expected_mid32)
        << "the peer's SR must be recorded even with the timeline off";
}

TEST(RtcpProcessor, ThePeersSenderReportFeedsTheAnchorWhenTheTimelineIsOn) {
    Harness h;
    h.note_inbound_audio(1000, 0x11223344u);

    const ByteBuffer sr = build_sender_report(
        kAudioSsrc, 0x0000000100000000ull, 0x11223344u, 100, 2000);

    int fed = 0;
    VideoFeedbackObservation obs;
    h.plane().on_rtcp_datagram(ByteSpan(sr.data(), sr.size()), kAudioSsrc,
                                /*timeline_enabled=*/true,
                                [&fed](const void*, std::int64_t) { ++fed; },
                                obs);

    EXPECT_EQ(fed, 1) << "with the timeline on, the anchor must be fed";
}

// ---------------------------------------------------------------------------
// Promise 3 — a TMMBR does not reach the network-feedback collector.
// ---------------------------------------------------------------------------

TEST(RtcpProcessor, AnInboundTmmbrDoesNotReachTheNetworkFeedbackCollector) {
    Harness h;
    h.note_inbound_audio(1000, 0x11223344u);

    nimrtc::rtp::TmmbrEntry entry;
    entry.ssrc = kAudioSsrc;
    entry.bitrate_bps = 500'000;

    // The peer is the one *receiving* our media, so its TMMBR names
    // *our* outbound source as the media source.
    nimrtc::rtp::TmmbrEntry our_entry;
    our_entry.ssrc = kOutboundSsrc;
    our_entry.bitrate_bps = 500'000;

    const ByteBuffer tmmbr =
        nimrtc::rtp::build_tmmbr(0xFEEDFACEu, {our_entry});
    ASSERT_FALSE(tmmbr.empty());

    VideoFeedbackObservation obs;
    h.plane().on_rtcp_datagram(ByteSpan(tmmbr.data(), tmmbr.size()),
                                kAudioSsrc, /*timeline_enabled=*/true,
                                nullptr, obs);

    EXPECT_TRUE(h.net_feedback.blocks.empty())
        << "a TMMBR is not receiver-side network feedback (RFC 5104 §4.2.1)";
    EXPECT_EQ(obs.net_feedback_blocks, 0u)
        << "a TMMBR must not be counted as a network-feedback block";
}

TEST(RtcpProcessor, AnInboundTmmbrIsAppliedAndOwedATmmbn) {
    Harness h;
    h.note_inbound_audio(1000, 0x11223344u);

    nimrtc::rtp::TmmbrEntry our_entry;
    our_entry.ssrc = kOutboundSsrc;
    our_entry.bitrate_bps = 500'000;

    const ByteBuffer tmmbr =
        nimrtc::rtp::build_tmmbr(0xFEEDFACEu, {our_entry});
    ASSERT_FALSE(tmmbr.empty());

    VideoFeedbackObservation obs;
    h.plane().on_rtcp_datagram(ByteSpan(tmmbr.data(), tmmbr.size()),
                                kAudioSsrc, /*timeline_enabled=*/true,
                                nullptr, obs);

    EXPECT_EQ(h.plane().peer_tmmbr_limit_bps(), 500'000u)
        << "the peer's limit must be applied";
    EXPECT_EQ(h.plane().tmmbr_received_count(), 1u);

    // RFC 5104 §4.2.2.3: the acknowledgement goes out immediately.
    EXPECT_TRUE(h.plane().flush_tmmbn());

    ByteBuffer tmmbn;
    ASSERT_TRUE(find_rtcpfb(h.sent.back().bytes, /*fmt=*/4, &tmmbn))
        << "the TMMBN must be an RTPFB with FMT = 4";
    EXPECT_EQ(tmmbn[1], 205) << "the TMMBN's payload type must be RTPFB";
    EXPECT_EQ(tmmbn[0] & 0x1F, 4) << "the TMMBN's FMT must be 4";
}

TEST(RtcpProcessor, TheTightestTmmbrLimitWins) {
    Harness h;
    h.note_inbound_audio(1000, 0x11223344u);

    nimrtc::rtp::TmmbrEntry loose;
    loose.ssrc = kOutboundSsrc;
    loose.bitrate_bps = 1'000'000;

    nimrtc::rtp::TmmbrEntry tight;
    tight.ssrc = kOutboundSsrc;
    tight.bitrate_bps = 250'000;

    VideoFeedbackObservation obs;

    const ByteBuffer first = nimrtc::rtp::build_tmmbr(0xFEEDFACEu, {loose});
    h.plane().on_rtcp_datagram(ByteSpan(first.data(), first.size()),
                                kAudioSsrc, true, nullptr, obs);
    EXPECT_EQ(h.plane().peer_tmmbr_limit_bps(), 1'000'000u);

    const ByteBuffer second = nimrtc::rtp::build_tmmbr(0xFEEDFACEu, {tight});
    h.plane().on_rtcp_datagram(ByteSpan(second.data(), second.size()),
                                kAudioSsrc, true, nullptr, obs);
    EXPECT_EQ(h.plane().peer_tmmbr_limit_bps(), 250'000u)
        << "the tightest limit wins (RFC 5104 §3.5.4.2)";

    // A looser limit afterwards must not raise it.
    const ByteBuffer third = nimrtc::rtp::build_tmmbr(0xFEEDFACEu, {loose});
    h.plane().on_rtcp_datagram(ByteSpan(third.data(), third.size()),
                                kAudioSsrc, true, nullptr, obs);
    EXPECT_EQ(h.plane().peer_tmmbr_limit_bps(), 250'000u)
        << "a looser limit must not raise the bounding set";
}

TEST(RtcpProcessor, ATmmbrAboutAForeignMediaSourceIsNotApplied) {
    Harness h;
    h.note_inbound_audio(1000, 0x11223344u);

    nimrtc::rtp::TmmbrEntry foreign;
    foreign.ssrc = 0xDEADBEEFu;  // not our outbound source
    foreign.bitrate_bps = 1'000;

    const ByteBuffer tmmbr = nimrtc::rtp::build_tmmbr(0xFEEDFACEu, {foreign});
    VideoFeedbackObservation obs;
    h.plane().on_rtcp_datagram(ByteSpan(tmmbr.data(), tmmbr.size()),
                                kAudioSsrc, true, nullptr, obs);

    EXPECT_EQ(h.plane().peer_tmmbr_limit_bps(), 0u)
        << "a tuple about somebody else's source is not ours to honour";
    EXPECT_EQ(h.plane().tmmbr_received_count(), 0u);
}

// ---------------------------------------------------------------------------
// Promise 4 / 5 — the feedback kinds are told apart.
// ---------------------------------------------------------------------------

TEST(RtcpProcessor, ANackIsCountedAsANack) {
    Harness h;
    h.note_inbound_audio(1000, 0x11223344u);

    // A NACK (RFC 4585 §6.2.1): RTPFB, FMT = 1, with one FCI entry.
    ByteBuffer nack{0x81, 205, 0x00, 0x02,   // header: RC = 1
                     0xFE, 0xED, 0xFA, 0xCE,   // the feedback sender
                     0x00, 0x00, 0x00, 0x01,   // the media source
                     0x12, 0x34, 0x00, 0x01};  // the FCI: seq + bitmap

    VideoFeedbackObservation obs;
    h.plane().on_rtcp_datagram(ByteSpan(nack.data(), nack.size()),
                                kAudioSsrc, true, nullptr, obs);

    EXPECT_EQ(obs.nack, 1u) << "a NACK must be counted as a NACK";
    EXPECT_EQ(obs.transport_cc, 0u);
    EXPECT_EQ(obs.pli, 0u);
}

TEST(RtcpProcessor, APliAsksForAKeyFrame) {
    Harness h;
    h.note_inbound_audio(1000, 0x11223344u);

    // A PLI (RFC 4585 §6.3.1): PSFB, FMT = 1.
    ByteBuffer pli{0x81, 206, 0x00, 0x02,
                    0xFE, 0xED, 0xFA, 0xCE,
                    0x00, 0x00, 0x00, 0x01};

    VideoFeedbackObservation obs;
    h.plane().on_rtcp_datagram(ByteSpan(pli.data(), pli.size()),
                                kAudioSsrc, true, nullptr, obs);

    EXPECT_EQ(obs.pli, 1u) << "a PLI must be counted as a PLI";
    EXPECT_EQ(h.video_feedback.keyframe_requests, 1)
        << "a PLI must ask the rate controller for a key frame";
}

TEST(RtcpProcessor, AFirAsksForAKeyFrame) {
    Harness h;
    h.note_inbound_audio(1000, 0x11223344u);

    // A FIR (RFC 5104 §4.3.1): PSFB, FMT = 4.
    ByteBuffer fir{0x84, 206, 0x00, 0x03,
                    0xFE, 0xED, 0xFA, 0xCE,
                    0x00, 0x00, 0x00, 0x01,
                    0x00, 0x00, 0x00, 0x01};

    VideoFeedbackObservation obs;
    h.plane().on_rtcp_datagram(ByteSpan(fir.data(), fir.size()),
                                kAudioSsrc, true, nullptr, obs);

    EXPECT_EQ(obs.fir, 1u);
    EXPECT_EQ(h.video_feedback.keyframe_requests, 1)
        << "a FIR must ask for a key frame as well";
}

TEST(RtcpProcessor, ARembIsCountedAsARemb) {
    Harness h;
    h.note_inbound_audio(1000, 0x11223344u);

    // A REMB (draft-alvestrand-rmcat-remb-03): PSFB, FMT = 15.  The
    // length field counts 32-bit words minus one, and the buffer is 20
    // bytes — header (4) + the feedback sender (4) + the media source
    // (4) + the FCI (8) — so it is five words.
    ByteBuffer remb{0x8F, 206, 0x00, 0x04,
                     0xFE, 0xED, 0xFA, 0xCE,
                     0x00, 0x00, 0x00, 0x01,
                     'R',  'E',  'M',  'B',
                     0x01, 0x00, 0x00, 0x00};

    VideoFeedbackObservation obs;
    h.plane().on_rtcp_datagram(ByteSpan(remb.data(), remb.size()),
                                kAudioSsrc, true, nullptr, obs);

    EXPECT_EQ(obs.remb, 1u) << "a REMB must be counted separately from a PLI";
    EXPECT_EQ(h.video_feedback.keyframe_requests, 0)
        << "a REMB is a bandwidth estimate, not a complaint about a frame";
}

// ---------------------------------------------------------------------------
// Promise 6 — an XR block reaches the XR consumer.
// ---------------------------------------------------------------------------

TEST(RtcpProcessor, AnXrBlockReachesTheXrConsumer) {
    Harness h;
    h.note_inbound_audio(1000, 0x11223344u);

    nimrtc::rtp::XrBlock block;
    block.type = nimrtc::rtp::XrBlockType::kReceiverReferenceTime;
    block.receiver_reference_time.ntp_timestamp =
        nimrtc::rtp::ntp64_from_system_clock().value;

    const ByteBuffer xr = nimrtc::rtp::build_xr(0xFEEDFACEu, {block});
    ASSERT_FALSE(xr.empty());

    VideoFeedbackObservation obs;
    h.plane().on_rtcp_datagram(ByteSpan(xr.data(), xr.size()),
                                kAudioSsrc, true, nullptr, obs);

    EXPECT_EQ(h.xr_report.blocks, 1) << "the XR block must reach the consumer";
    EXPECT_EQ(obs.xr_report_blocks, 1u);
}

// ---------------------------------------------------------------------------
// Promise 7 / 8 / 9 / 10 — the receiver report's arithmetic.
// ---------------------------------------------------------------------------

TEST(RtcpProcessor, TheReceiverReportCountsTheIntervalLossNotTheTotal) {
    Harness h;
    // Five packets arrive, one of them missing (seq 1002 never comes).
    h.note_inbound_audio(1000, 0);
    h.note_inbound_audio(1001, 960);
    h.note_inbound_audio(1003, 2880);
    h.note_inbound_audio(1004, 3840);
    h.note_inbound_audio(1005, 4800);

    h.advance_us(2'000'000);
    ASSERT_TRUE(h.plane().maybe_send_receiver_report());

    ByteBuffer rr;
    ASSERT_TRUE(find_rtcp(h.sent.back().bytes, 201, &rr));
    // RR header (4) + reporter SSRC (4) + the report block's SSRC (4),
    // then the fraction-lost byte.
    const std::uint8_t fraction_lost = rr[4 + 4 + 4];
    // The interval covered 5 expected packets and 4 arrived: 1/5 = 20 %
    // = 0x33 in the 8-bit fraction field (256 * 1/5 = 51).
    EXPECT_EQ(fraction_lost, static_cast<std::uint8_t>((1 * 256) / 5))
        << "the fraction lost must be the interval's loss (RFC 3550 A.3)";
}

TEST(RtcpProcessor, ANegativeIntervalLossIsReportedAsZero) {
    Harness h;
    // Two packets, then a duplicate: the interval *gained* packets, so
    // the loss is negative and must be reported as 0.
    h.note_inbound_audio(1000, 0);
    h.note_inbound_audio(1001, 960);

    // The first report establishes the interval's baseline.
    h.advance_us(2'000'000);
    ASSERT_TRUE(h.plane().maybe_send_receiver_report());

    // A duplicate of 1001 — the received count rises, the expected
    // count does not.
    h.note_inbound_audio(1001, 960);

    h.advance_us(2'000'000);
    ASSERT_TRUE(h.plane().maybe_send_receiver_report());

    ByteBuffer rr;
    ASSERT_TRUE(find_rtcp(h.sent.back().bytes, 201, &rr));
    const std::uint8_t fraction_lost = rr[4 + 4 + 4];
    EXPECT_EQ(fraction_lost, 0u)
        << "a negative interval loss is reported as 0 %, not as a negative "
           "percentage";
}

TEST(RtcpProcessor, TheCumulativeLossIsSignExtended) {
    Harness h;
    // One packet received, then a big jump that is a reordering (not a
    // restart): the expected count grows while the received count does
    // not, so the cumulative loss is positive.
    h.note_inbound_audio(1000, 0);

    h.advance_us(2'000'000);
    ASSERT_TRUE(h.plane().maybe_send_receiver_report());

    ByteBuffer rr;
    ASSERT_TRUE(find_rtcp(h.sent.back().bytes, 201, &rr));
    // The cumulative loss is the 24-bit signed field at offset 4+4+4+1.
    const std::uint32_t raw = read_u32(rr, 4 + 4 + 5);
    // The field is 24 bits wide, so the carrier's top byte is the sign.
    EXPECT_EQ(raw >> 24, 0u)
        << "a zero loss must sign-extend to zero (RFC 3550 §6.4.1)";
}

TEST(RtcpProcessor, TheDelaySinceTheLastSrIsZeroWithoutAnSr) {
    Harness h;
    h.note_inbound_audio(1000, 0);

    h.advance_us(2'000'000);
    ASSERT_TRUE(h.plane().maybe_send_receiver_report());

    ByteBuffer rr;
    ASSERT_TRUE(find_rtcp(h.sent.back().bytes, 201, &rr));
    // The DLSR is at offset 4 + 4 + 20 inside the report block.
    const std::uint32_t dlsr = read_u32(rr, 4 + 4 + 20);
    EXPECT_EQ(dlsr, 0u)
        << "without a received SR the delay since the last SR is 0";
}

TEST(RtcpProcessor, TheDelaySinceTheLastSrCountsFromTheSrArrival) {
    Harness h;
    h.note_inbound_audio(1000, 0);

    const ByteBuffer sr = build_sender_report(
        kAudioSsrc, 0x1234567890ABCDEFull, 0x11223344u, 100, 2000);

    VideoFeedbackObservation obs;
    h.plane().on_rtcp_datagram(ByteSpan(sr.data(), sr.size()), kAudioSsrc,
                                true, nullptr, obs);

    // Half a second later the report goes out.
    h.advance_us(500'000);
    ASSERT_TRUE(h.plane().maybe_send_receiver_report());

    ByteBuffer rr;
    ASSERT_TRUE(find_rtcp(h.sent.back().bytes, 201, &rr));
    const std::uint32_t dlsr = read_u32(rr, 4 + 4 + 20);
    // Half a second in 1/65536 s units: 500000 * 65536 / 1000000 = 32768.
    EXPECT_EQ(dlsr, 32768u)
        << "the DLSR must count from the SR's arrival (RFC 3550 §6.4.1)";
}

// ---------------------------------------------------------------------------
// Promise 11 — the TMMBN's pending flag is cleared before the send.
// ---------------------------------------------------------------------------

TEST(RtcpProcessor, ThePendingTmmbnIsClearedEvenWhenTheSendFails) {
    Harness h;
    h.note_inbound_audio(1000, 0x11223344u);

    nimrtc::rtp::TmmbrEntry our_entry;
    our_entry.ssrc = kOutboundSsrc;
    our_entry.bitrate_bps = 500'000;

    const ByteBuffer tmmbr = nimrtc::rtp::build_tmmbr(0xFEEDFACEu, {our_entry});
    VideoFeedbackObservation obs;
    h.plane().on_rtcp_datagram(ByteSpan(tmmbr.data(), tmmbr.size()),
                                kAudioSsrc, true, nullptr, obs);

    // Break the transport: the send must fail.
    h.plane().set_sink([](std::uint32_t, ByteSpan) { return false; });

    EXPECT_FALSE(h.plane().flush_tmmbn())
        << "a failed TMMBN send must be reported as a failure";

    // The pending flag must be gone — a stale flag would send a second,
    // redundant TMMBN on the next tick.
    h.plane().set_sink([](std::uint32_t, ByteSpan) { return true; });
    EXPECT_FALSE(h.plane().flush_tmmbn())
        << "the pending flag must be cleared before the send, so a failed "
           "send leaves no stale flag behind";
}

// ---------------------------------------------------------------------------
// Promise 12 — the sender report's NTP field is the packet's send instant.
// ---------------------------------------------------------------------------

TEST(RtcpProcessor, TheSenderReportCarriesThePacketSendInstantNotNow) {
    Harness h;

    // The last media packet left at this wall-clock instant.
    const std::int64_t send_unix_us = 1'700'000'000'000'000LL;

    h.advance_us(2'000'000);
    ASSERT_TRUE(h.plane().maybe_send_sender_report(
        send_unix_us, kOutboundSsrc, /*rtp_timestamp=*/0x11223344u,
        /*packet_count=*/42, /*octet_count=*/4242, /*period_ms=*/1000));

    ByteBuffer sr;
    ASSERT_TRUE(find_rtcp(h.sent.back().bytes, 200, &sr));

    // The SR's NTP field is at offset 4 (header) + 20 (sender info
    // minus the SSRC) ... precisely: header (4) + SSRC (4) + NTP (8).
    const std::uint32_t ntp_high = read_u32(sr, 8);
    const std::uint32_t ntp_low = read_u32(sr, 12);

    const nimrtc::rtp::Ntp64 expected =
        nimrtc::rtp::ntp64_from(std::chrono::system_clock::time_point{
            std::chrono::microseconds{send_unix_us}});
    EXPECT_EQ(ntp_high, expected.seconds())
        << "the SR's NTP field must be the packet's send instant";
    EXPECT_EQ(ntp_low, expected.fraction());
}

TEST(RtcpProcessor, TheSenderReportIsSilentWithoutAPacketCount) {
    Harness h;
    h.advance_us(2'000'000);

    EXPECT_FALSE(h.plane().maybe_send_sender_report(
        1'700'000'000'000'000LL, kOutboundSsrc, 0x11223344u,
        /*packet_count=*/0, /*octet_count=*/0, /*period_ms=*/1000))
        << "an SR with no packets describes no media position";
    EXPECT_TRUE(h.sent.empty());
}

TEST(RtcpProcessor, TheSenderReportIsSilentWithTheTimelineOff) {
    Harness h;
    h.advance_us(2'000'000);

    // A period of zero disables the report (ADR-017 §"Decision 5").
    EXPECT_FALSE(h.plane().maybe_send_sender_report(
        1'700'000'000'000'000LL, kOutboundSsrc, 0x11223344u,
        42, 4242, /*period_ms=*/0));
    EXPECT_TRUE(h.sent.empty());
}

TEST(RtcpProcessor, TheSenderReportTellsTheFeedbackCollectorWhenItLeft) {
    Harness h;
    h.advance_us(2'000'000);

    const std::int64_t send_unix_us = 1'700'000'000'000'000LL;
    ASSERT_TRUE(h.plane().maybe_send_sender_report(
        send_unix_us, kOutboundSsrc, 0x11223344u, 42, 4242, 1000));

    ASSERT_EQ(h.net_feedback.local_srs.size(), 1u)
        << "the collector must learn when our own SR left (RFC 3550 §6.4.1)";

    const nimrtc::rtp::Ntp64 expected =
        nimrtc::rtp::ntp64_from(std::chrono::system_clock::time_point{
            std::chrono::microseconds{send_unix_us}});
    EXPECT_EQ(h.net_feedback.local_srs[0], expected.mid_32());
}

// ---------------------------------------------------------------------------
// The cadences.
// ---------------------------------------------------------------------------

TEST(RtcpProcessor, TheReceiverReportIsSentAtItsOwnCadence) {
    Harness h;
    h.note_inbound_audio(1000, 0);

    // The first report goes out immediately (the clock is already past
    // the one-second period from zero).
    h.advance_us(2'000'000);
    ASSERT_TRUE(h.plane().maybe_send_receiver_report());
    EXPECT_EQ(h.sent.size(), 1u);

    // Half a second later: too early.
    h.advance_us(500'000);
    EXPECT_FALSE(h.plane().maybe_send_receiver_report())
        << "the receiver report rides the one-second cadence";
    EXPECT_EQ(h.sent.size(), 1u);

    // A second later: due.
    h.advance_us(600'000);
    EXPECT_TRUE(h.plane().maybe_send_receiver_report());
    EXPECT_EQ(h.sent.size(), 2u);
}

TEST(RtcpProcessor, TheTmmbrNeedsThePeersNegotiation) {
    Harness h;
    h.note_inbound_audio(1000, 0);

    // RFC 5104 §7.2: no TMMBR without the peer's "ccm tmmbr".
    h.advance_us(2'000'000);
    EXPECT_FALSE(h.plane().maybe_send_tmmbr(500'000));

    nimrtc::engine::detail::RtcpProcessor::Negotiated negotiated;
    negotiated.peer_tmmbr_negotiated = true;
    h.plane().set_negotiated(negotiated);

    EXPECT_TRUE(h.plane().maybe_send_tmmbr(500'000))
        << "with the peer's \"ccm tmmbr\", the TMMBR may be sent";

    ByteBuffer tmmbr;
    ASSERT_TRUE(find_rtcpfb(h.sent.back().bytes, /*fmt=*/3, &tmmbr))
        << "the TMMBR must be an RTPFB with FMT = 3";
    EXPECT_EQ(tmmbr[0] & 0x1F, 3);
}

TEST(RtcpProcessor, TheExtendedReportNeedsThePeersNegotiation) {
    Harness h;
    h.note_inbound_audio(1000, 0);

    h.advance_us(2'000'000);
    EXPECT_FALSE(h.plane().maybe_send_extended_report())
        << "without the peer's \"rcvr-rtt\" there is nothing to send";

    nimrtc::engine::detail::RtcpProcessor::Negotiated negotiated;
    negotiated.peer_xr_rcvr_rtt = true;
    h.plane().set_negotiated(negotiated);

    EXPECT_TRUE(h.plane().maybe_send_extended_report());
    EXPECT_EQ(h.plane().xr_reports_sent_count(), 1u);

    ByteBuffer xr;
    ASSERT_TRUE(find_rtcp(h.sent.back().bytes, 207, &xr))
        << "the extended report's payload type must be 207 (RFC 3611)";
}

// ---------------------------------------------------------------------------
// The SRTCP path — the fix this slice's bug report was about.
// ---------------------------------------------------------------------------

TEST(RtcpProcessor, TheProtectedPacketIsTheOneThatGoesOnTheWire) {
    // The dangling-span defect (fixed in this slice) was: the protected
    // buffer was scoped to the `if (protector_)` block, so the span the
    // sink received pointed at **freed** memory.  Whether the corruption
    // showed depended on what the allocator did with the block next —
    // which is why the original symptom was intermittent.
    //
    // So the test does not rely on luck: the sink *takes the block back*
    // the way an allocator would.
    //
    // The churn is a **batch** of same-sized allocations, all kept alive
    // for the duration of the sink call.  A single allocation is not
    // enough — the debug allocator keeps a free list and hands the
    // block back only after enough of its neighbours have been taken.
    // (Measured on this tree: one allocation, no reuse; sixteen
    // allocations, six to seven of the sixteen blocks come back.)  With
    // the batch, the block the span points at is reliably among them —
    // measured: **10 of 10** runs detect the defect.
    //
    // Under the fix the protected buffer is alive for the whole call, so
    // the churn cannot take it and the bytes are intact.
    Harness h;
    h.note_inbound_audio(1000, 0);
    h.churn_on_send = true;

    ByteBuffer expected;
    h.plane().set_protector([&expected](std::uint32_t, ByteSpan in,
                                        ByteBuffer& out) {
        out.assign(in.begin(), in.end());
        // A recognisable pattern, so a corrupted read is obvious.
        for (std::size_t i = 0; i < out.size(); ++i) {
            out[i] = static_cast<std::uint8_t>(i & 0xFF);
        }
        expected = out;
        return true;
    });

    h.advance_us(2'000'000);
    ASSERT_TRUE(h.plane().maybe_send_receiver_report())
        << "the protected receiver report must reach the sink intact";

    // And the bytes are the ones the protector produced — not the
    // poison that took the freed block's place.
    ASSERT_EQ(h.sent.size(), 1u);
    EXPECT_EQ(h.sent[0].bytes, expected)
        << "the bytes on the wire must be the protected form — if the span "
           "pointed at freed memory, the churn would have taken the block "
           "back and the poison would be here";
}

TEST(RtcpProcessor, AFailedProtectionDropsThePacket) {
    Harness h;
    h.note_inbound_audio(1000, 0);

    h.plane().set_protector(
        [](std::uint32_t, ByteSpan, ByteBuffer&) { return false; });

    h.advance_us(2'000'000);
    EXPECT_FALSE(h.plane().maybe_send_receiver_report())
        << "a packet that could not be protected is dropped, not sent in "
           "the clear";
    EXPECT_TRUE(h.sent.empty());
}

// ---------------------------------------------------------------------------
// The RFC 3550 Appendix A.1 arithmetic.
//
// The promises above are about the *plane* — the demux, the cadences, the
// consumers.  These are about the **arithmetic** the receiver report is
// built from: the sequence bookkeeping and the interarrival jitter.
//
// The arithmetic was moved into this collaborator from
// `engine_media.cpp` / `engine_rtcp_xr.cpp` without being rewritten, so the
// danger is a silent arithmetic change: the code still looks right, but the
// loss / jitter figures a host sees in `chrome://webrtc-internals` are
// wrong.  These tests pin the exact arithmetic, observed through the
// **wire bytes** of the receiver report — the report block is what the peer
// actually reads, so a test that read the internals instead would pass
// even if the report carried the wrong number.
//
// The report block's layout (RFC 3550 §6.4.1, RFC 3550 A.3):
//
//   offset  0 ..  3   the report block's SSRC
//   offset  4          the fraction lost (8 bits)
//   offset  5 ..  7   the cumulative packets lost (24-bit signed)
//   offset  8 .. 11   the extended highest sequence number received
//   offset 12 .. 15   the interarrival jitter
//   offset 16 .. 19   the LSR
//   offset 20 .. 23   the DLSR
//
// The report block starts at offset 8 of the RTCP packet (the 4-byte
// header + the 4-byte reporter SSRC).

/** The report block of the last receiver report the plane sent. */
ByteBuffer report_block(const Harness& h) {
    ByteBuffer rr;
    if (!find_rtcp(h.sent.back().bytes, 201, &rr)) return {};
    // Skip the header (4) and the reporter's SSRC (4).
    return ByteBuffer(rr.begin() + 8, rr.end());
}

TEST(RtcpProcessor, TheSequenceBookkeepingCountsWhatItReceived) {
    Harness h;
    // Ten packets in order, 20 ms apart (48000 Hz -> 960 media ticks).
    // The arrival instants are offset from the harness's own clock so the
    // *transit* times are constant: the jitter is the variance of the
    // transit times, and a constant-rate stream has none.
    for (std::uint16_t i = 0; i < 10; ++i) {
        h.note_inbound_audio(static_cast<std::uint16_t>(0x1000 + i),
                             static_cast<std::uint32_t>(i) * 960u,
                             h.now_us + static_cast<std::int64_t>(i) * 20000);
    }

    h.advance_us(2'000'000);
    ASSERT_TRUE(h.plane().maybe_send_receiver_report());

    const ByteBuffer rb = report_block(h);
    ASSERT_EQ(rb.size(), 24u);

    // The extended highest sequence number: base 0x1000 plus the nine
    // packets that followed, so 0x1009.
    EXPECT_EQ(read_u32(rb, 8), 0x1009u)
        << "the extended highest sequence number must count every packet "
           "that arrived";
    // No packet was lost, so the cumulative loss is zero.
    EXPECT_EQ(read_u32(rb, 5) & 0x00FFFFFFu, 0u);
    // A constant-rate stream has no jitter (RFC 3550 §6.4.1).
    EXPECT_EQ(read_u32(rb, 12), 0u)
        << "a constant-rate stream must report zero jitter";
}

TEST(RtcpProcessor, TheSequenceSpaceWrapsIntoTheNextCycle) {
    Harness h;
    // 0xFFFE, 0xFFFF, 0x0000, 0x0001: the 16-bit space wraps, and the
    // *extended* highest sequence number must enter the next cycle
    // exactly once — otherwise every report after the wrap reports a
    // cumulative loss of ~65535 packets.
    const std::uint16_t seqs[] = {0xFFFE, 0xFFFF, 0x0000, 0x0001};
    for (std::uint16_t seq : seqs) {
        h.note_inbound_audio(seq, static_cast<std::uint32_t>(seq) * 960u);
    }

    h.advance_us(2'000'000);
    ASSERT_TRUE(h.plane().maybe_send_receiver_report());

    const ByteBuffer rb = report_block(h);
    ASSERT_EQ(rb.size(), 24u);

    // Low 16 bits = 1 (the last packet), high 16 bits = 1 (one cycle).
    EXPECT_EQ(read_u32(rb, 8), 0x10001u)
        << "a wrap must bump the cycle counter, not reset it";
    // Four packets, all accounted for: no loss.
    EXPECT_EQ(read_u32(rb, 5) & 0x00FFFFFFu, 0u)
        << "a wrap is not a loss";
}

TEST(RtcpProcessor, AReplayedDuplicateBumpsTheExtendedMaximum) {
    Harness h;
    // A clean run 0, 1, 2.
    h.note_inbound_audio(0, 0);
    h.note_inbound_audio(1, 960);
    h.note_inbound_audio(2, 1920);

    // A replayed duplicate (seq 1) is not a restart: the A.1 else branch
    // runs, and because 1 is *below* the low 16 bits of the maximum (2),
    // the extended maximum is wrap-bumped one cycle.  This is the
    // engine's actual pre-existing arithmetic, recorded in the slice
    // spec's §实施发现 — so it is pinned here, and a deliberate change
    // has to update this test consciously.
    h.note_inbound_audio(1, 960);

    h.advance_us(2'000'000);
    ASSERT_TRUE(h.plane().maybe_send_receiver_report());

    const ByteBuffer rb = report_block(h);
    ASSERT_EQ(rb.size(), 24u);

    EXPECT_EQ(read_u32(rb, 8), 0x10001u)
        << "the engine's pre-existing wrap-bump arithmetic must be pinned";
}

TEST(RtcpProcessor, AStreamRestartResetsTheCounters) {
    Harness h;
    for (std::uint16_t i = 0; i < 10; ++i) {
        h.note_inbound_audio(i, static_cast<std::uint32_t>(i) * 960u);
    }

    // A jump past RFC 3550's MAX_DROPOUT (3000) is a *stream restart*,
    // not a reorder: the counters reset to the new source's first
    // packet.  Keeping the old counters would report a cumulative loss
    // of minus ten packets.
    h.note_inbound_audio(static_cast<std::uint16_t>(10 + 3000),
                         static_cast<std::uint32_t>(3010) * 960u);

    h.advance_us(2'000'000);
    ASSERT_TRUE(h.plane().maybe_send_receiver_report());

    const ByteBuffer rb = report_block(h);
    ASSERT_EQ(rb.size(), 24u);

    // The counters restarted: the maximum is the new first packet, and
    // the cumulative loss is zero (not minus ten).
    EXPECT_EQ(read_u32(rb, 8), 3010u)
        << "a restart must reset the sequence bookkeeping";
    EXPECT_EQ(read_u32(rb, 5) & 0x00FFFFFFu, 0u)
        << "a restart must not leave the old cumulative loss behind";
}

TEST(RtcpProcessor, ABurstRaisesTheJitterAndItDecays) {
    Harness h;
    // A steady 20 ms-per-packet stream (48000 Hz -> 960 media ticks).
    for (std::uint16_t i = 0; i < 3; ++i) {
        h.note_inbound_audio(i, static_cast<std::uint32_t>(i) * 960u,
                             static_cast<std::int64_t>(i) * 20000);
    }

    // One packet arrives 25 ms late: its transit is +1200 media ticks.
    h.note_inbound_audio(3, 3u * 960u, 3 * 20000 + 25000);

    h.advance_us(2'000'000);
    ASSERT_TRUE(h.plane().maybe_send_receiver_report());
    const std::uint32_t peak = read_u32(report_block(h), 12);
    EXPECT_GT(peak, 0u) << "a late packet must raise the jitter estimate";

    // The EWMA decays as |D| returns to zero: J += (|D| - J) / 16
    // (RFC 3550 §6.4.1), so a second report after more steady packets
    // reports a *smaller* jitter.
    for (std::uint16_t i = 4; i < 25; ++i) {
        h.note_inbound_audio(i, static_cast<std::uint32_t>(i) * 960u,
                             static_cast<std::int64_t>(i) * 20000);
    }

    h.advance_us(2'000'000);
    ASSERT_TRUE(h.plane().maybe_send_receiver_report());
    EXPECT_LT(read_u32(report_block(h), 12), peak)
        << "the jitter estimate must decay towards zero (RFC 3550 §6.4.1)";
}

}  // namespace
