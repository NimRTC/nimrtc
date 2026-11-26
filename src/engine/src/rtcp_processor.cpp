/**
 * @file src/engine/src/rtcp_processor.cpp
 * @brief The engine's RTCP behaviour, in one place.
 *
 * Architecture remediation plan §4.3 (D1 — engine split) and ADR-025
 * Decision 4.  See `rtcp_processor.hpp` for the why; this file is the
 * *concrete* half — it is the only file that names the `rtp::` RTCP
 * types (`tools/check_engine_layering.py` enforces that).
 *
 * ## The division of labour
 *
 * The processor **decodes** (parses / builds / gates); the engine
 * **acts** (SRTCP + ICE send, plugin seams, post-send counters).  In
 * particular, every *post-send* state write — the XR / TMMBR cadence
 * stamps and the `sent` counters — stays in the engine stubs, so a
 * send failure never advances a cadence here.  The receiver report is
 * the one deliberate exception: its cadence stamp is consumed *before*
 * the bytes are built, which is exactly what the original
 * `maybe_send_receiver_report()` did (the report advances the clock
 * even when a later build / send step fails).
 */
#include "rtcp_processor.hpp"

#include <chrono>
#include <random>
#include <string>

#include <nimrtc/core/time.hpp>
#include <nimrtc/rtp/packet.hpp>
#include <nimrtc/rtp/rtcp.hpp>
#include <nimrtc/rtp/rtcp_tmmbr.hpp>
#include <nimrtc/rtp/rtcp_xr.hpp>
#include <nimrtc/rtp/timeline.hpp>

#include "engine_xr_state.hpp"

namespace nimrtc::engine::detail {

namespace {

/** RFC 3550 A.1 `MAX_DROPOUT` — a jump larger than this is treated as
 *  a stream restart rather than as a reordering. */
constexpr std::int32_t kMaxDropout = 3000;

/** RFC 3550 A.1 `MAX_MISORDER` — a jump smaller than this is treated
 *  as a reordering or a duplicate. */
constexpr std::int32_t kMaxMisorder = 100;

/** The receiver-report cadence (RFC 3550 §6.4.2), in microseconds.  The
 *  rationale that was written next to `engine_rtcp.cpp`'s old constant
 *  holds verbatim: Chrome derives its `inbound-rtp` loss and jitter from
 *  the reports it receives, so one report per second is what the WebRTC
 *  stack sends. */
constexpr std::int64_t kReceiverReportPeriodUs = 1000'000;

/** The cadence of the outbound XR report and of the TMMBR (RFC 3611
 *  §5.2 / RFC 5104 §4.2.1.3), in milliseconds — the same one-second
 *  cadence as the receiver report. */
constexpr std::int64_t kXrPeriodMs = 1000;

/** The refresh interval of an unchanged TMMBR (RFC 5104 §4.2.1.2):
 *  five RTCP intervals, which is the RFC 4585 §3.4 participant timeout.
 *  The rationale from the old `engine_rtcp_xr.cpp` holds verbatim. */
constexpr std::int64_t kTmmbrRefreshMs = 5 * kXrPeriodMs;

/** The monotonic clock, in microseconds.
 *
 *  This is the same reading the engine's `detail::steady_now_us()`
 *  returns, duplicated here (rather than shared) so this file never
 *  includes `engine_impl.hpp` — doing that would drag the engine's
 *  `Impl` state in and create an include cycle, since `engine_impl.hpp`
 *  includes this collaborator's header. */
std::int64_t steady_now_us() noexcept {
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

}  // namespace


struct RtcpProcessor::Impl {
    /** The reusable demultiplex scratch (RFC 3550 §6.1): the receive
     *  path performs no heap allocation per RTCP datagram. */
    std::vector<rtp::RtcpBlock> blocks;
    /** Stateless SR decoder. */
    rtp::Parser parser;
};


RtcpProcessor::RtcpProcessor()
    : impl_(std::make_unique<Impl>()) {}

RtcpProcessor::~RtcpProcessor() = default;


// ---------------------------------------------------------------------------
// The sequence bookkeeping (RFC 3550 Appendix A.1)
// ---------------------------------------------------------------------------

void RtcpProcessor::note_inbound_packet(std::uint32_t ssrc,
                                        std::uint16_t seq,
                                        std::uint32_t rtp_timestamp,
                                        std::int64_t arrival_us,
                                        std::uint32_t clock_rate) noexcept {
    if (ssrc == 0) return;

    RxState& rx = rx_;

    // A different source is a different sequence space: everything we
    // counted so far belongs to the old stream (RFC 3550 A.1 — the
    // counters are per source).
    const bool new_source = (rx.ssrc != ssrc);

    // `udelta` is the signed distance from the highest sequence number
    // we have seen, computed on the 16-bit sequence space (RFC 3550
    // A.1).  A negative value means the packet is older than the
    // highest one — a reordering, not a new packet.
    const std::int32_t udelta =
        static_cast<std::int32_t>(seq) -
        static_cast<std::int32_t>(static_cast<std::uint16_t>(rx.max_seq));

    // A very large jump means the sender restarted its sequence space.
    // RFC 3550 A.1 treats that as a new `base_seq`; we go one step
    // further and restart the counters with it, because the old
    // counters describe a sequence space that no longer exists (keeping
    // them would report a cumulative loss of −(the old packet count)).
    const bool restarted = !new_source &&
                           udelta > kMaxMisorder &&
                           udelta >= kMaxDropout;

    if (new_source || restarted) {
        rx.ssrc            = ssrc;
        rx.base_seq        = seq;
        rx.max_seq         = seq;
        rx.received        = 1;
        rx.expected_prior  = 1;
        rx.received_prior  = 1;
        rx.jitter          = 0;
        rx.have_transit    = false;
        rx.last_sr_lsr     = 0;
        rx.last_sr_recv_us = 0;
    } else {
        // The RFC A.1 `MAX_DROPOUT` branch is a *dead* else here:
        // `restarted` above is `udelta >= kMaxDropout`, so by the time
        // we reach this branch `udelta < kMaxDropout` always holds.
        // The inner wrap check therefore runs for every non-restart
        // packet, and a negative `udelta` (a duplicate or a reorder of
        // a packet already beyond the 16-bit window) wrap-bumps the
        // extended sequence number by one cycle.  That is the RFC's own
        // arithmetic, and it is preserved exactly (§实施发现 records it).
        if (static_cast<std::int32_t>(seq) <
            static_cast<std::int32_t>(static_cast<std::uint16_t>(rx.max_seq))) {
            rx.max_seq += 65536u;
        }
        rx.max_seq = (rx.max_seq & 0xFFFF0000u) | seq;
        ++rx.received;
    }

    // ---- Interarrival jitter (RFC 3550 §6.4.1) ------------------------
    //
    // The jitter is the EWMA of the absolute differences between the
    // *transit* times — the arrival time minus the RTP timestamp, both
    // expressed in the media clock's units.  The clock rate is the
    // negotiated one (48 kHz for Opus); the arrival instant is the
    // engine's monotonic clock, converted into the same units.
    const std::int64_t arrival_ticks =
        (arrival_us * static_cast<std::int64_t>(clock_rate)) / 1000000;

    // The transit time is modular over 2^32 (RFC 3550 A.1).
    const std::int32_t transit = static_cast<std::int32_t>(
        static_cast<std::uint32_t>(arrival_ticks -
                                    static_cast<std::int64_t>(rtp_timestamp)));

    if (rx.have_transit) {
        // The difference is taken modulo 2^32 as well: the transit time
        // wraps when the RTP timestamp does, and a wrap must not look
        // like a multi-second arrival gap.
        const std::int32_t d = static_cast<std::int32_t>(
            static_cast<std::uint32_t>(transit) -
            static_cast<std::uint32_t>(rx.last_transit));
        const std::int64_t magnitude =
            d < 0 ? -static_cast<std::int64_t>(d) : static_cast<std::int64_t>(d);
        // J += (|D| - J) / 16 — the smoothing factor RFC 3550 fixes.
        rx.jitter += static_cast<std::uint32_t>(
            (magnitude - static_cast<std::int64_t>(rx.jitter)) / 16);
    }
    rx.last_transit = transit;
    rx.have_transit  = true;
}


// ---------------------------------------------------------------------------
// The receiver report (RFC 3550 §6.4.2)
// ---------------------------------------------------------------------------

std::uint32_t RtcpProcessor::reporter_ssrc() noexcept {
    // Our own SSRC as the originator of the RTCP reports (RFC 3550
    // §6.1).  It is the *same* SSRC the receiver report, the XR report
    // and the TMMBR use: both identify us as the party making the
    // statement.  The media SSRCs identify the streams, not the reporter.
    if (reporter_ssrc_ == 0) {
        std::random_device rd;
        std::mt19937_64 mt(rd());
        reporter_ssrc_ = static_cast<std::uint32_t>(mt() & 0xFFFFFFFFu);
        if (reporter_ssrc_ == 0) reporter_ssrc_ = 1;
    }
    return reporter_ssrc_;
}


bool RtcpProcessor::build_receiver_report(std::int64_t now_us,
                                          core::ByteBuffer& out) noexcept {
    // No inbound audio yet: there is nothing to report about.
    if (rx_.ssrc == 0) return false;

    // RFC 3550 §6.4.2 cadence.  The stamp is consumed *before* the
    // bytes are built — the original consumed it the same way, so a
    // build / send failure after the gate still advances the clock.
    if (now_us - rr_last_sent_us_ < kReceiverReportPeriodUs) return false;
    rr_last_sent_us_ = now_us;

    // ---- The report block (RFC 3550 §6.4.1) ---------------------------
    //
    //   expected = max_seq − base_seq + 1   (the extended space)
    //   lost     = expected − received       (signed: a duplicate or
    //                                         a reordered packet makes
    //                                         it negative)
    const std::uint64_t expected =
        static_cast<std::uint64_t>(rx_.max_seq - rx_.base_seq) + 1u;
    const std::int64_t lost =
        static_cast<std::int64_t>(expected) - static_cast<std::int64_t>(rx_.received);

    // The fraction lost is a *rate over the interval* since the last
    // report (RFC 3550 A.3): the loss of the interval divided by the
    // expected number of packets in it.
    std::uint8_t fraction_lost = 0;
    if (expected > rx_.expected_prior) {
        const std::uint64_t expected_interval = expected - rx_.expected_prior;
        const std::int64_t received_interval =
            static_cast<std::int64_t>(rx_.received) -
            static_cast<std::int64_t>(rx_.received_prior);
        const std::int64_t lost_interval =
            static_cast<std::int64_t>(expected_interval) - received_interval;
        // A negative interval loss means the interval gained packets
        // (duplicates / reordering); it is reported as 0 % rather than
        // as a negative percentage.
        const std::int64_t clamped =
            lost_interval > 0 ? lost_interval : 0;
        fraction_lost = static_cast<std::uint8_t>(
            (clamped << 8) / static_cast<std::int64_t>(expected_interval));
    }
    rx_.expected_prior = expected;
    rx_.received_prior = rx_.received;

    rtp::ReportBlock rb{};
    rb.ssrc                    = rx_.ssrc;
    // The cumulative loss is a 24-bit signed field; the value is
    // sign-extended into the 32-bit carrier (RFC 3550 §6.4.1).
    rb.cumulative_packets_lost = static_cast<std::int32_t>(lost);
    rb.fraction_lost           = fraction_lost;
    rb.extended_highest_seq    = rx_.max_seq;
    rb.interarrival_jitter     = rx_.jitter;
    rb.last_sr_ntp             = rx_.last_sr_lsr;

    // The delay since the last Sender Report, in 1/65536 s units
    // (RFC 3550 §6.4.1).  Zero when no SR has been received — the
    // LSR field then says "no report" as well.
    if (rx_.last_sr_recv_us > 0) {
        const std::int64_t delta_us = now_us - rx_.last_sr_recv_us;
        if (delta_us > 0) {
            rb.delay_since_last_sr = static_cast<std::uint32_t>(
                (delta_us * 65536) / 1000000);
        }
    }

    // ---- Build ---------------------------------------------------------
    rtp::RrBuilder rr;
    rr.set_ssrc(reporter_ssrc());
    rr.add_report_block(rb);
    out = rr.build();
    return !out.empty();
}


// ---------------------------------------------------------------------------
// The inbound demux (RFC 3550 §6.1)
// ---------------------------------------------------------------------------

void RtcpProcessor::demux(core::ByteSpan packet) noexcept {
    actions_.clear();
    impl_->blocks.clear();
    rtp::demux_rtcp(packet, impl_->blocks);

    // Compound RTCP packets are a concatenation of sub-packets sharing
    // one header (RFC 3550 §6.1).  The walk lives in the `rtp` module
    // (`rtp::demux_rtcp`), which is forgiving: a sub-packet whose length
    // field does not fit ends the walk rather than throwing.
    for (const rtp::RtcpBlock& blk : impl_->blocks) {
        InboundAction a;
        a.fmt          = blk.fmt;
        a.payload_type = blk.payload_type;
        a.packet       = blk.packet;
        switch (blk.kind) {
            case rtp::RtcpBlockKind::kSenderReport: {
                auto sr = impl_->parser.parse_sr(blk.packet);
                if (!sr) continue;   // unparseable SR: nothing to distribute
                a.kind = InboundAction::Kind::kSenderReport;
                a.sr.ssrc                = sr.value().ssrc;
                a.sr.ntp_timestamp       = sr.value().ntp_timestamp;
                a.sr.rtp_timestamp       = sr.value().rtp_timestamp;
                a.sr.sender_packet_count = sr.value().sender_packet_count;
                a.sr.sender_octet_count  = sr.value().sender_octet_count;
                // The peer's Sender Report is the anchor of the receiver
                // report we send back: its middle 32 bits are the LSR
                // field and the instant we received it is the DLSR field
                // (RFC 3550 §6.4.1).  Recorded whether or not the
                // cross-end timeline is enabled — the peer's report is a
                // fact about the wire, not about our feature set.
                if (sr.value().ssrc == rx_.ssrc) {
                    rx_.last_sr_lsr     =
                        rtp::Ntp64{sr.value().ntp_timestamp}.mid_32();
                    rx_.last_sr_recv_us = steady_now_us();
                }
                break;
            }
            case rtp::RtcpBlockKind::kReceiverReport:
                a.kind = InboundAction::Kind::kReceiverReport;
                a.to_net_feedback = true;
                break;
            case rtp::RtcpBlockKind::kRtpFeedback:
                a.kind = InboundAction::Kind::kRtpFeedback;
                // A TMMBR (FMT 3) is the peer telling us how much we may
                // send, so it goes to the TMMBR path rather than to the
                // bandwidth collector (RFC 5104 §4.2.1).  Everything
                // else (NACK, transport-cc) is the collector's business.
                a.to_net_feedback = (blk.fmt != 3);
                break;
            case rtp::RtcpBlockKind::kPayloadSpecificFeedback:
                a.kind = InboundAction::Kind::kPayloadSpecificFeedback;
                a.to_net_feedback = true;
                break;
            case rtp::RtcpBlockKind::kExtendedReport:
                a.kind = InboundAction::Kind::kExtendedReport;
                break;
            default:
                // SDES, BYE, APP and anything this build does not know
                // about: not ours.
                a.kind = InboundAction::Kind::kOther;
                break;
        }
        actions_.push_back(a);
    }
}


// ---------------------------------------------------------------------------
// The extended report (RFC 3611 §4.4 / §4.5)
// ---------------------------------------------------------------------------

std::size_t RtcpProcessor::build_extended_report(std::int64_t now_us,
                                                 XrState& xr,
                                                 core::ByteBuffer& out) noexcept {
    // ---- The negotiated gate (RFC 3611 §5.1 / §5.2) --------------------
    //
    // "When the 'rtcp-xr' attribute is present, participants SHOULD NOT
    // send XR blocks other than the ones indicated by the parameters."
    // So each block is gated on the peer having named the format that
    // authorises it (see the old `engine_rtcp_xr.cpp` for the full
    // rationale of the three-way split).
    const bool may_send_rrtr = xr.peer_xr_rcvr_rtt;
    const bool may_send_dlrr = xr.local_xr_rcvr_rtt &&
                               xr.peer_rr_ssrc != 0;
    const bool may_send_stat = xr.peer_xr_stat_summary &&
                               rx_.ssrc != 0;

    if (!may_send_rrtr && !may_send_dlrr && !may_send_stat) return 0;

    const auto now =
        core::SteadyClock::time_point(std::chrono::microseconds(now_us));
    const std::int64_t elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(now - xr.xr_last_sent)
            .count();
    if (elapsed_ms < kXrPeriodMs) return 0;
    xr.xr_last_sent = now;

    std::vector<rtp::XrBlock> blocks;

    // The Receiver Reference Time block (RFC 3611 §4.4): the wall-clock
    // instant at which the report was sent.  It is what makes the DLRR
    // exchange possible at all.
    if (may_send_rrtr) {
        rtp::XrBlock block;
        block.type = rtp::XrBlockType::kReceiverReferenceTime;
        block.receiver_reference_time.ntp_timestamp =
            rtp::ntp64_from_system_clock().value;
        blocks.push_back(block);
    }

    // The DLRR block (RFC 3611 §4.5): one sub-block per Receiver
    // Reference Time Report we received.  The sub-block's SSRC is the
    // originator SSRC of the peer's report, and the delay is the time
    // since we received it, in 1/65536 s units.
    if (may_send_dlrr) {
        rtp::XrDlrrSubReport sub;
        sub.ssrc    = xr.peer_rr_ssrc;
        sub.last_rr = xr.peer_rr_mid_32;
        const std::int64_t delta_us = now_us - xr.peer_rr_recv_us;
        if (delta_us > 0) {
            sub.dlrr = static_cast<std::uint32_t>(
                (delta_us * 65536) / 1000000);
        }

        rtp::XrBlock block;
        block.type = rtp::XrBlockType::kDlrr;
        block.dlrr.sub_reports.push_back(sub);
        blocks.push_back(block);
    }

    // The Statistics Summary block (RFC 3611 §4.6): it describes the
    // *inbound* stream we receive, so the numbers come from the same
    // bookkeeping the receiver report carries.
    if (may_send_stat) {
        const std::uint64_t expected =
            static_cast<std::uint64_t>(rx_.max_seq - rx_.base_seq) + 1u;
        const std::int64_t lost =
            static_cast<std::int64_t>(expected) -
            static_cast<std::int64_t>(rx_.received);

        // RFC 3611 §5.1: the "stat-summary" parameter lists the fields
        // that SHOULD be included, so the L / J flag bits follow the
        // peer's list.
        const std::string& flags = xr.peer_xr_stat_summary_flags;
        const bool want_loss   = flags.find("loss") != std::string::npos;
        const bool want_jitter = flags.find("jitt") != std::string::npos;

        rtp::XrStatisticsSummary summary;
        summary.ssrc           = rx_.ssrc;
        summary.begin_seq      = static_cast<std::uint16_t>(rx_.base_seq);
        // RFC 3611 §4.1: "end_seq: The last sequence number that this
        // block reports on plus one."  The addition wraps with the
        // 16-bit sequence space, which is the RFC's own arithmetic.
        summary.end_seq        = static_cast<std::uint16_t>(rx_.max_seq + 1u);
        summary.has_loss       = want_loss;
        summary.lost_packets   = lost > 0 ? static_cast<std::uint32_t>(lost) : 0u;
        summary.has_jitter     = want_jitter;
        if (want_jitter) {
            summary.min_jitter  = rx_.jitter;
            summary.max_jitter  = rx_.jitter;
            summary.mean_jitter = rx_.jitter;
            summary.dev_jitter  = 0;
        }

        rtp::XrBlock block;
        block.type = rtp::XrBlockType::kStatisticsSummary;
        block.statistics_summary = summary;
        blocks.push_back(block);
    }

    out = rtp::build_xr(reporter_ssrc(), blocks);
    if (out.empty()) return 0;
    return blocks.size();
}


// ---------------------------------------------------------------------------
// The TMMBR / TMMBN (RFC 5104 §4.2)
// ---------------------------------------------------------------------------

bool RtcpProcessor::build_tmmbr(std::int64_t now_us,
                                std::uint32_t target_bps,
                                XrState& xr,
                                core::ByteBuffer& out) noexcept {
    // The rate we report is the rate we are *using*: a TMMBR that
    // announces a limit the sender does not obey is worse than no
    // TMMBR at all.  Reporting "0" would tell the peer to stop sending
    // entirely, which is not what "no estimate yet" means.
    if (target_bps == 0) return false;

    // Two cadences (RFC 5104 §4.2.1.2): a *changed* rate is reported at
    // the next RTCP slot, an *unchanged* one only on the refresh
    // interval — the peer may have missed the previous one, but
    // repeating it every slot would be pure overhead.  The cadence is
    // gated but *not* consumed here: the engine stamps
    // `tmmbr_last_sent` / `last_tmmbr_bps` only after the send succeeds,
    // so a send failure does not advance the clock.
    const auto now =
        core::SteadyClock::time_point(std::chrono::microseconds(now_us));
    const std::int64_t elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(now - xr.tmmbr_last_sent)
            .count();
    const bool rate_changed = (target_bps != xr.last_tmmbr_bps);
    const std::int64_t gate_ms = rate_changed ? kXrPeriodMs : kTmmbrRefreshMs;
    if (elapsed_ms < gate_ms) return false;

    // The FCI entry names the *media* sender the tuple applies to (RFC
    // 5104 §4.2.1.2) — the peer's stream, whose SSRC we learn from the
    // inbound RTP header.  Until we have seen a packet there is no
    // media source to name.
    if (rx_.ssrc == 0) return false;

    rtp::TmmbrEntry entry;
    entry.ssrc        = rx_.ssrc;
    entry.bitrate_bps = target_bps;

    out = rtp::build_tmmbr(reporter_ssrc(), {entry});
    return !out.empty();
}


bool RtcpProcessor::build_tmmbn(const XrState& xr,
                                core::ByteBuffer& out) noexcept {
    // The bounding set: the tuple the peer asked for, owned by *us*
    // (RFC 5104 §4.2.2.1).  The owner of the limit the peer asked us to
    // obey is the peer itself — the TMMBR's sender SSRC.
    rtp::TmmbrEntry entry;
    entry.ssrc        = xr.tmmbr_peer_ssrc;
    entry.bitrate_bps = xr.peer_tmmbr_limit_bps;

    out = rtp::build_tmmbn(reporter_ssrc(), {entry});
    return !out.empty();
}


std::uint32_t RtcpProcessor::parse_tmmbr_message(core::ByteSpan packet,
                                                 std::vector<TmmbrEntry>& out) noexcept {
    out.clear();
    auto msg = rtp::parse_tmmbr_message(packet);
    if (!msg) return 0;

    // Every FCI entry is a tuple about a media sender (RFC 5104
    // §4.2.1.1); a message may carry several of them, so each is
    // reported on its own.
    out.reserve(msg.value().entries.size());
    for (const rtp::TmmbrEntry& e : msg.value().entries) {
        TmmbrEntry t;
        t.ssrc        = e.ssrc;
        t.bitrate_bps = e.bitrate_bps;
        out.push_back(t);
    }
    return msg.value().sender_ssrc;
}


// ---------------------------------------------------------------------------
// The peer's Receiver Reference Time report (RFC 3611 §4.4)
// ---------------------------------------------------------------------------

void RtcpProcessor::note_peer_reference_time(core::ByteSpan packet,
                                             XrState& xr) noexcept {
    // A malformed XR packet is ignored: the XR consumer has already
    // counted it, and the DLRR we would build from it would be
    // meaningless.
    auto parsed = rtp::parse_xr_packet(packet);
    if (!parsed) return;

    const rtp::XrPacket& xrp = parsed.value();

    // Find the Receiver Reference Time block (BT = 4).  Its NTP
    // timestamp is what the peer will match against the DLRR we send
    // back (RFC 3611 §4.5).
    for (const rtp::XrBlock& block : xrp.blocks) {
        if (block.type != rtp::XrBlockType::kReceiverReferenceTime) continue;

        xr.peer_rr_ssrc   = xrp.ssrc;
        xr.peer_rr_mid_32 =
            rtp::Ntp64{block.receiver_reference_time.ntp_timestamp}.mid_32();
        xr.peer_rr_recv_us = steady_now_us();
        return;
    }
}


// ---------------------------------------------------------------------------
// The video feedback queue (v1.3 plan Q4 / video plan T2)
// ---------------------------------------------------------------------------

FeedbackGuard::QueueResult RtcpProcessor::queue_video_feedback(
    const plugins::VideoFeedbackReport& report, FeedbackSource source) {
    return feedback_guard_.queue(report, source);
}


bool RtcpProcessor::take_video_feedback(plugins::VideoFeedbackReport& out) {
    return feedback_guard_.take(out);
}

}  // namespace nimrtc::engine::detail
