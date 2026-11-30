/**
 * @file src/engine/src/rtcp_processor.cpp
 * @brief The engine's RTCP plane — the implementation.
 *
 * The counterpart of `rtcp_processor.hpp`.  This is the ONE engine file
 * that names the concrete RTCP vocabulary of the `rtp` module on the
 * *receive* side (`rtp::demux_rtcp`, `rtp::RtcpBlockKind`,
 * `rtp::RrBuilder`, `rtp::SrBuilder`, the RFC 3611 / RFC 5104 builders
 * and parsers), just as `rtp_packetizer.cpp` is the one file that names
 * it on the *send* side.
 *
 * The behaviour here is the behaviour that used to be spread over
 * `engine_media.cpp` (`handle_rtcp()`), `engine_rtcp.cpp` (the
 * receiver report), `engine_rtcp_xr.cpp` (the RFC 3611 / RFC 5104
 * plane) and `engine_timeline.cpp` (the sender report).  It was moved,
 * not rewritten: the order of the checks, the order of the side
 * effects and the bytes on the wire are the same.
 */
#include "rtcp_processor.hpp"

#include <algorithm>
#include <random>

#include <nimrtc/core/log.hpp>
#include <nimrtc/rtp/packet.hpp>
#include <nimrtc/rtp/rtcp.hpp>
#include <nimrtc/rtp/rtcp_tmmbr.hpp>
#include <nimrtc/rtp/rtcp_xr.hpp>
#include <nimrtc/rtp/timeline.hpp>

namespace nimrtc::engine::detail {

namespace {

// ---------------------------------------------------------------------------
// The cadences
// ---------------------------------------------------------------------------

/** The receiver-report cadence.
 *
 *  RFC 3550 §6.4.2 recommends one report every 5–10 s, but that
 *  recommendation predates the browsers' statistics: Chrome derives
 *  its `inbound-rtp` loss and jitter figures from the reports it
 *  receives, so a report only every 10 s would make the numbers in
 *  `webrtc-internals` lag by ten seconds.  One second is what the
 *  WebRTC stack sends. */
constexpr std::int64_t kReceiverReportPeriodMs = 1000;

/** The cadence of the outbound XR report and of the TMMBR.
 *
 *  RFC 3611 §5.2: an XR packet is sent no more often than the RTCP
 *  reporting interval — the XR packet rides along with the regular
 *  RTCP traffic rather than forming a stream of its own.  The same
 *  cadence serves the TMMBR: RFC 5104 §4.2.1.3 says a repeated
 *  request uses the regular RTCP mode for its transmission timing.
 *
 *  The value matches the receiver report's one-second cadence (see
 *  `kReceiverReportPeriodMs`): a peer that never hears from us thinks
 *  the session died. */
constexpr std::int64_t kXrPeriodMs = 1000;

/** The cadence of a *repeated* TMMBR whose rate has not changed.
 *
 *  RFC 5104 §4.2.1.3: the application MAY send a TMMBR message each
 *  time it sends an RTCP packet, unless the rate specified in the
 *  previous message has not changed, in which case the application
 *  MAY send a TMMBR message at a lower rate, but MUST NOT send
 *  subsequent TMMBR messages at a rate lower than that specified in
 *  the initial message. */
constexpr std::int64_t kTmmbrRefreshMs = 5000;

/** RFC 3550 A.1 `MAX_DROPOUT` — a jump larger than this is treated as
 *  a stream restart rather than as a reordering. */
constexpr std::int32_t kMaxDropout = 3000;

/** RFC 3550 A.1 `MAX_MISORDER` — a jump smaller than this is treated
 *  as a reordering or a duplicate. */
constexpr std::int32_t kMaxMisorder = 100;

}  // namespace


// ---------------------------------------------------------------------------
// The clock
// ---------------------------------------------------------------------------

namespace {

/** The processor's clock, in microseconds.
 *
 *  The injected clock is authoritative; the real monotonic clock is the
 *  fallback for a processor that was never given one. */
std::int64_t fallback_now_us() noexcept {
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

}  // namespace


// ---------------------------------------------------------------------------
// The negotiated capabilities
// ---------------------------------------------------------------------------

// (set_negotiated is inline in the header.)


// ---------------------------------------------------------------------------
// Our own SSRC as the reporter (RFC 3550 §6.1)
// ---------------------------------------------------------------------------

std::uint32_t RtcpProcessor::reporter_ssrc() noexcept {
    // Our own SSRC as the originator of the RTCP reports (RFC 3550
    // §6.1).  It is the *same* SSRC the receiver report uses: both
    // identify us as the party making the statement.  The media SSRCs
    // identify the streams, not the reporter.
    if (reporter_ssrc_ == 0) {
        std::random_device rd;
        std::mt19937_64 mt(rd());
        reporter_ssrc_ = static_cast<std::uint32_t>(mt() & 0xFFFFFFFFu);
        if (reporter_ssrc_ == 0) reporter_ssrc_ = 1;
    }
    return reporter_ssrc_;
}


// ---------------------------------------------------------------------------
// The outbound path (SRTCP + the transport)
// ---------------------------------------------------------------------------

bool RtcpProcessor::send_raw_rtcp(std::uint32_t ssrc,
                                   const core::ByteBuffer& bytes) noexcept {
    return send_rtcp_packet(ssrc, bytes);
}

bool RtcpProcessor::send_rtcp_packet(std::uint32_t ssrc,
                                      const core::ByteBuffer& bytes) noexcept {
    if (bytes.empty()) return false;
    if (!sink_) return false;

    core::ByteSpan out(bytes.data(), bytes.size());

    // RTCP leaves the engine as SRTCP (RFC 3711 §3.4) once SRTP is
    // keyed — a *different* crypto context from SRTP, so
    // `protect_rtp()` would produce a packet the peer's
    // `unprotect_rtcp()` rejects.
    //
    // The session is keyed by the SSRC the packet is sent under: for a
    // report it is the engine's own RTCP SSRC (RFC 3550 §6.1); for a
    // feedback message it is the SSRC of the *media* sender the message
    // is about (RFC 4585 §6.1).
    //
    // `enc` is declared *outside* the `if` on purpose.  `out` is a
    // non-owning `ByteSpan`, so it may only point at storage that
    // outlives the call to the sink.  When `enc` was scoped to the
    // `if`-block, the buffer was freed at the closing brace and `out`
    // dangled into it — the sink then read freed memory, and the
    // RTCP packet that went on the wire was whatever the allocator
    // had put there (an SRTP-protected video RTP packet, in the
    // reproduction).  The symptom was a rare, timing-dependent
    // corruption: the TMMBN went out with the wrong bytes, so the
    // peer's TMMBN acknowledgement never arrived.
    core::ByteBuffer enc;
    if (protector_) {
        if (!protector_(ssrc, out, enc)) {
            core::log::Logger::instance().warn(
                "engine[rtcp]: protect_rtcp failed; RTCP packet dropped");
            return false;
        }
        out = core::ByteSpan(enc.data(), enc.size());
    }

    if (!sink_(ssrc, out)) {
        core::log::Logger::instance().warn("engine[rtcp]: RTCP send failed");
        return false;
    }
    return true;
}


// ---------------------------------------------------------------------------
// The sequence bookkeeping (RFC 3550 Appendix A.1)
// ---------------------------------------------------------------------------

void RtcpProcessor::note_inbound_audio_packet(std::uint32_t ssrc,
                                               std::uint16_t seq,
                                               std::uint32_t rtp_timestamp,
                                               std::int64_t arrival_us,
                                               std::uint32_t clock_rate_hz) noexcept {
    if (ssrc == 0) return;

    AudioRxState& rx = audio_rx_;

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
        if (udelta < kMaxDropout) {
            // In order (or a small reorder).  A wrap of the 16-bit
            // sequence space bumps the cycle counter, which is what
            // makes the extended highest sequence number monotonic.
            if (static_cast<std::int32_t>(seq) <
                static_cast<std::int32_t>(static_cast<std::uint16_t>(rx.max_seq))) {
                rx.max_seq += 65536u;
            }
            rx.max_seq = (rx.max_seq & 0xFFFF0000u) | seq;
        } else {
            // A duplicate or a modest reordering: it does not move the
            // highest sequence number, but it *is* a received packet.
        }
        ++rx.received;
    }

    // ---- Interarrival jitter (RFC 3550 §6.4.1) ------------------------
    //
    // The jitter is the EWMA of the absolute differences between the
    // *transit* times — the arrival time minus the RTP timestamp, both
    // expressed in the media clock's units.  The clock rate is the
    // negotiated one (48 kHz for Opus); the arrival instant is the
    // engine's monotonic clock, converted into the same units.
    const std::uint32_t clock_rate =
        clock_rate_hz != 0 ? clock_rate_hz : 48000u;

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

bool RtcpProcessor::maybe_send_receiver_report() noexcept {
    AudioRxState& rx = audio_rx_;

    // No inbound audio yet: there is nothing to report about.
    if (rx.ssrc == 0) return false;

    const std::int64_t now_us_v = clock_ ? clock_() : fallback_now_us();
    if (now_us_v - rr_last_sent_us_ <
        kReceiverReportPeriodMs * 1000) {
        return false;
    }
    rr_last_sent_us_ = now_us_v;

    // ---- The report block (RFC 3550 §6.4.1) ---------------------------
    //
    //   expected = max_seq − base_seq + 1   (the extended space)
    //   lost     = expected − received       (signed: a duplicate or
    //                                         a reordered packet makes
    //                                         it negative)
    const std::uint64_t expected =
        static_cast<std::uint64_t>(rx.max_seq - rx.base_seq) + 1u;
    const std::int64_t lost =
        static_cast<std::int64_t>(expected) - static_cast<std::int64_t>(rx.received);

    // The fraction lost is a *rate over the interval* since the last
    // report (RFC 3550 A.3): the loss of the interval divided by the
    // expected number of packets in it.
    std::uint8_t fraction_lost = 0;
    if (expected > rx.expected_prior) {
        const std::uint64_t expected_interval = expected - rx.expected_prior;
        const std::int64_t received_interval =
            static_cast<std::int64_t>(rx.received) -
            static_cast<std::int64_t>(rx.received_prior);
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
    rx.expected_prior = expected;
    rx.received_prior = rx.received;

    rtp::ReportBlock rb{};
    rb.ssrc = rx.ssrc;
    // The cumulative loss is a 24-bit signed field; the value is
    // sign-extended into the 32-bit carrier (RFC 3550 §6.4.1).
    rb.cumulative_packets_lost = static_cast<std::int32_t>(lost);
    rb.fraction_lost          = fraction_lost;
    rb.extended_highest_seq   = rx.max_seq;
    rb.interarrival_jitter    = rx.jitter;
    rb.last_sr_ntp            = rx.last_sr_lsr;

    // The delay since the last Sender Report, in 1/65536 s units
    // (RFC 3550 §6.4.1).  Zero when no SR has been received — the
    // LSR field then says "no report" as well.
    if (rx.last_sr_recv_us > 0) {
        const std::int64_t delta_us = now_us_v - rx.last_sr_recv_us;
        if (delta_us > 0) {
            rb.delay_since_last_sr = static_cast<std::uint32_t>(
                (delta_us * 65536) / 1000000);
        }
    }

    // ---- Build and send ------------------------------------------------
    //
    // Our own RTCP SSRC identifies us as the reporter (RFC 3550 §6.1);
    // it is distinct from the media SSRCs, which identify the streams.
    const std::uint32_t ssrc = reporter_ssrc();

    rtp::RrBuilder rr;
    rr.set_ssrc(ssrc);
    rr.add_report_block(rb);
    const core::ByteBuffer rr_bytes = rr.build();
    if (rr_bytes.empty()) return false;

    return send_rtcp_packet(ssrc, rr_bytes);
}


// ---------------------------------------------------------------------------
// The sender report (RFC 3550 §6.4.1)
// ---------------------------------------------------------------------------

bool RtcpProcessor::maybe_send_sender_report(std::int64_t send_unix_us,
                                              std::uint32_t media_ssrc,
                                              std::uint32_t rtp_timestamp,
                                              std::uint32_t packet_count,
                                              std::uint32_t octet_count,
                                              std::int64_t period_ms) noexcept {
    // A period of zero disables the report entirely: ADR-017
    // §"Decision 5" — with the timeline off the engine emits *no*
    // RTCP at all, so the flag must cost nothing on the wire.
    if (period_ms <= 0) return false;

    // No audio has gone out yet — an SR with a zero RTP timestamp and a
    // zero packet count describes no media position, and would poison
    // the peer's extrapolation anchor.  Wait for the first frame
    // instead.
    if (packet_count == 0) return false;

    const std::int64_t now_us_v = clock_ ? clock_() : fallback_now_us();
    if (now_us_v - sr_last_sent_us_ < period_ms * 1000) return false;
    sr_last_sent_us_ = now_us_v;

    // RFC 3550 §6.4.1: the SR pairs the sender's wall-clock instant
    // with the RTP timestamp of the media it describes.
    //
    // The two must denote the *same* instant, or the pair is
    // internally inconsistent and every receiver that reconstructs
    // from it inherits the gap.  RFC 3550 words the NTP field as "the
    // wallclock time when the report was sent" while the RTP
    // timestamp is that of the last packet sent — two different
    // moments, and the difference between them (up to a whole report
    // period) is the bias.
    //
    // The engine therefore uses the *packet's* send instant, recorded
    // when the packet was built and stamped with its abs-send-time.
    // That is the same instant the abs-send-time field encodes, so the
    // peer's reconstruction has no report-cadence bias: the one-way
    // delay it reports is the wire, not the report schedule.
    //
    // Falling back to "now" would only be correct if no packet had
    // been sent yet — but that case is already excluded above (a
    // report with a zero packet count describes no media position).
    if (send_unix_us <= 0) return false;

    const rtp::Ntp64 sr_ntp = rtp::ntp64_from(
        std::chrono::system_clock::time_point{
            std::chrono::microseconds{send_unix_us}});

    rtp::SrBuilder sr;
    sr.set_ssrc(media_ssrc)
      .set_ntp_timestamp(sr_ntp.value)
      .set_rtp_timestamp(rtp_timestamp)
      .set_sender_packet_count(packet_count)
      .set_sender_octet_count(octet_count);
    const core::ByteBuffer sr_bytes = sr.build();
    if (sr_bytes.empty()) return false;

    // The packet goes out under the SSRC that names it in its own header
    // — the *media* source the report describes.  That is also the SSRC
    // its SRTCP context is keyed by (RFC 3711 §3.4): the receiver
    // picks the decryption context by the packet's SSRC, so protecting
    // under a different one would produce a packet the peer cannot
    // decrypt.
    //
    // (The Receiver Report is different: *it* is a statement about the
    // inbound stream, made by us as the reporter, so its SSRC is the
    // reporter's own.)
    if (!send_rtcp_packet(media_ssrc, sr_bytes)) return false;

    // ---- Tell the feedback collector about our own Sender Report -------
    //
    // The Receiver Report the peer sends back describes *our* stream,
    // and its LSR / DLSR pair only becomes a round-trip time when the
    // collector knows when that report left (RFC 3550 §6.4.1).  The
    // middle 32 bits of the NTP timestamp we put on the wire are what
    // the peer will echo back as its LSR, so the collector matches the
    // two.
    if (net_feedback_) {
        net_feedback_->on_local_sender_report(sr_ntp.mid_32(),
                                               core::SteadyClock::now());
    }

    return true;
}


// ---------------------------------------------------------------------------
// The inbound datagram (RFC 3550 §6.1)
// ---------------------------------------------------------------------------

void RtcpProcessor::on_rtcp_datagram(
    core::ByteSpan view,
    std::uint32_t audio_ssrc,
    bool timeline_enabled,
    const std::function<void(const void*, std::int64_t)>& on_sender_report,
    VideoFeedbackObservation& out) noexcept {
    // Compound RTCP packets are a concatenation of sub-packets sharing
    // one header (RFC 3550 §6.1).  Walk them so an SR that follows an
    // RR in the same compound datagram is not missed, and so each
    // sub-packet reaches *its* consumer: the Sender Report to the
    // cross-end timeline, the receiver-side network feedback (RR /
    // REMB / transport-cc) to the net-feedback collector.
    //
    // The walk itself lives in the `rtp` module (`rtp::demux_rtcp`),
    // which is forgiving: a sub-packet whose length field does not fit
    // ends the walk rather than throwing — the rest of the datagram is
    // unparseable, but that is not an error worth failing the read path
    // for, and the well-formed head of the datagram must not be thrown
    // away.
    std::vector<rtp::RtcpBlock> blocks;
    rtp::demux_rtcp(view, blocks);
    const core::TimePoint now = core::SteadyClock::now();

    for (const rtp::RtcpBlock& blk : blocks) {
        switch (blk.kind) {
            case rtp::RtcpBlockKind::kSenderReport: {
                rtp::Parser rp;
                auto sr = rp.parse_sr(blk.packet);
                if (sr) {
                    // The peer's Sender Report is the anchor of the
                    // receiver report we send back: its middle 32 bits
                    // are the LSR field, and the instant we received it
                    // is the DLSR field (RFC 3550 §6.4.1).  This is
                    // recorded whether or not the cross-end timeline
                    // is enabled — the peer's report is a fact about
                    // the wire, not about our feature set.
                    if (sr.value().ssrc == audio_ssrc) {
                        audio_rx_.last_sr_lsr =
                            rtp::Ntp64{sr.value().ntp_timestamp}.mid_32();
                        audio_rx_.last_sr_recv_us =
                            clock_ ? clock_() : fallback_now_us();
                    }

                    if (!timeline_enabled) {
                        break;  // no anchor to maintain — nothing to feed
                    }

                    // The tracker wants our *monotonic* clock reading at
                    // receipt: it combines it with the monotonic origin
                    // to place our own clock on the peer's wall-clock
                    // timeline (ADR-017 §"Decision 4").  Passing a
                    // wall-clock reading here would double-count the
                    // epoch and make the skew meaningless.
                    if (on_sender_report) {
                        on_sender_report(&sr.value(),
                                         clock_ ? clock_() : fallback_now_us());
                    }
                }
                break;
            }

            case rtp::RtcpBlockKind::kReceiverReport:
                // The receiver-side network feedback goes to the
                // collector, which aggregates it into one snapshot
                // (v1.2.0 M1, F1/F2).  The collector decides what it
                // understands — the payload type and the FMT are handed
                // over so it can tell a REMB from a PLI and a
                // transport-cc from a NACK.
                if (net_feedback_ &&
                    net_feedback_->on_rtcp_block(blk.payload_type, blk.fmt,
                                                 blk.packet, now)) {
                    ++out.net_feedback_blocks;
                }
                break;

            case rtp::RtcpBlockKind::kRtpFeedback:
                // The RTPFB packet type carries several feedback
                // messages, told apart by the FMT (RFC 4585 §6.4):
                // NACK (1), TMMBR (3), TMMBN (4), transport-cc (15).
                //
                // A TMMBR is *not* receiver-side network feedback: it
                // is the peer telling us how much we may send, so it
                // goes to the TMMBR path (v1.2.0, session plan X5)
                // rather than to the bandwidth collector.  Everything
                // else (NACK, transport-cc) is the collector's
                // business.
                if (blk.fmt == 3) {   // TMMBR — RFC 5104 §4.2.1
                    handle_inbound_tmmbr(blk.packet);
                    break;
                }
                // Phase 4.2 / D2: a NACK (RFC 4585 §6.2.1) is the peer
                // asking us to retransmit packets it lost.  The
                // feedback describes the **outbound** stream (what we
                // sent), so it is recorded on the outbound sink — the
                // inbound sink would say the *peer's* receive quality
                // is bad, which is not what a NACK tells us.
                if (blk.fmt == 1) {
                    ++out.nack;
                } else if (blk.fmt == 15) {
                    // A transport-cc message
                    // (draft-holmer-rmcat-transport-wide-cc-extensions-01)
                    // is the peer's *congestion* signal: it reports the
                    // arrival times of our packets, so it says how much
                    // of the path is actually usable right now.  It is
                    // counted separately from a NACK because the two
                    // call for different fixes: a NACK says "these
                    // specific packets are missing", a transport-cc
                    // says "the path is congested".
                    ++out.transport_cc;
                }
                if (net_feedback_ &&
                    net_feedback_->on_rtcp_block(blk.payload_type, blk.fmt,
                                                 blk.packet, now)) {
                    ++out.net_feedback_blocks;
                }
                break;

            case rtp::RtcpBlockKind::kPayloadSpecificFeedback:
                // The receiver-side network feedback goes to the
                // collector, which aggregates it into one snapshot
                // (v1.2.0 M1, F1/F2).  The collector decides what it
                // understands — the payload type and the FMT are handed
                // over so it can tell a REMB from a PLI and a
                // transport-cc from a NACK.
                //
                // Phase 4.2 / D2: a PLI (FMT 1) or a FIR (FMT 4) is the
                // peer saying "I lost picture data, send me a key
                // frame".  It describes the **outbound** stream (what
                // we sent), so it is recorded on the outbound sink: the
                // peer could not decode our stream because a reference
                // frame was lost on the way to it.
                if (blk.fmt == 1) {   // PLI — RFC 4585 §6.3.1
                    ++out.pli;
                    // The rate controller's third input (v1.2 plan E6).
                    //
                    // A peer that asks for a keyframe is a peer that
                    // cannot decode what it is getting.  The usual
                    // cause is a geometry change whose parameter sets
                    // did not travel with the frame, and the remedy is
                    // to give the peer a *smaller* picture — which is
                    // exactly what `on_keyframe_requested()` does: it
                    // steps the ladder down (video plan B7).
                    //
                    // This is the third of the controller's three
                    // inputs, and the only one the engine never fed
                    // it: `on_bandwidth_estimate()` (the link's
                    // opinion) and `on_measured_bitrate()` (the
                    // encoder's opinion) were the other two, and the
                    // third was simply absent.
                    if (video_feedback_) video_feedback_->on_keyframe_requested();
                } else if (blk.fmt == 4) {   // FIR — RFC 5104 §4.3.1
                    ++out.fir;
                    // A FIR says the same thing a PLI does, and more
                    // insistently (it names the sequence number it
                    // wants the IDR at).  The controller's remedy is
                    // the same one.
                    if (video_feedback_) video_feedback_->on_keyframe_requested();
                } else if (blk.fmt == 15) {
                    // A REMB (draft-alvestrand-rmcat-remb-03) is the
                    // peer's *bandwidth estimate*, not a complaint about
                    // a frame: it says how much it thinks the path can
                    // carry.  It is counted separately so a host can
                    // tell "the peer needs less bandwidth" from "the
                    // peer lost a frame" — the two call for different
                    // fixes.
                    ++out.remb;
                }
                if (net_feedback_ &&
                    net_feedback_->on_rtcp_block(blk.payload_type, blk.fmt,
                                                 blk.packet, now)) {
                    ++out.net_feedback_blocks;
                }
                break;

            case rtp::RtcpBlockKind::kExtendedReport:
                // The RFC 3611 extended report goes to the XR consumer,
                // which decodes the report blocks for the host (v1.2.0,
                // session capability plan X1).  The consumer decides
                // what it understands — a PT that is not 207 is never
                // its business.
                if (xr_report_ &&
                    xr_report_->on_xr_block(blk.payload_type, blk.packet, now)) {
                    ++out.xr_report_blocks;
                }
                // The Receiver Reference Time block (BT = 4) is the
                // one block that needs the *plane's* attention: our
                // next DLRR answers it (RFC 3611 §4.5).  The consumer
                // decodes it for the host; the plane remembers it so
                // the DLRR can carry the right LRR / DLRR pair.
                note_peer_reference_time(blk.packet);
                break;

            default:
                // SDES, BYE, APP and anything this build does not know
                // about: not ours.
                break;
        }
    }
}


// ---------------------------------------------------------------------------
// The peer's Receiver Reference Time report (RFC 3611 §4.4)
// ---------------------------------------------------------------------------

void RtcpProcessor::note_peer_reference_time(core::ByteSpan packet) noexcept {
    // A malformed XR packet is ignored: the XR consumer has already
    // counted it, and the DLRR we would build from it would be
    // meaningless.
    auto parsed = rtp::parse_xr_packet(packet);
    if (!parsed) return;

    const rtp::XrPacket& xr = parsed.value();

    // Find the Receiver Reference Time block (BT = 4).  Its NTP
    // timestamp is what the peer will match against the DLRR we send
    // back (RFC 3611 §4.5).
    for (const rtp::XrBlock& block : xr.blocks) {
        if (block.type != rtp::XrBlockType::kReceiverReferenceTime) continue;

        peer_rr_.ssrc = xr.ssrc;
        peer_rr_.mid_32 =
            rtp::Ntp64{block.receiver_reference_time.ntp_timestamp}.mid_32();
        peer_rr_.recv_us = clock_ ? clock_() : fallback_now_us();
        return;
    }
}


// ---------------------------------------------------------------------------
// The extended report (RFC 3611)
// ---------------------------------------------------------------------------

bool RtcpProcessor::maybe_send_extended_report() noexcept {
    // The "rcvr-rtt" format is *collaborative* (RFC 3611 §5.1): each
    // side's declaration authorises a *different* half of the
    // exchange.
    //
    //   * the peer's "rcvr-rtt" declares that it is prepared to
    //     receive a Receiver Reference Time Report and to reply to it
    //     with a DLRR — so it authorises us to send the RRTR;
    //   * *our* "rcvr-rtt" declares that *we* are prepared to receive
    //     an initiator and to reply to it — so it authorises us to send
    //     the DLRR.
    //
    // The "stat-summary" is *unilateral*: the peer's "stat-summary"
    // is a request for *us* to send it.
    const bool may_send_rrtr = negotiated_.peer_xr_rcvr_rtt;
    const bool may_send_dlrr = negotiated_.local_xr_rcvr_rtt &&
                               peer_rr_.ssrc != 0;
    const bool may_send_stat = negotiated_.peer_xr_stat_summary &&
                               audio_rx_.ssrc != 0;

    if (!may_send_rrtr && !may_send_dlrr && !may_send_stat) return false;

    const std::int64_t now_us_v = clock_ ? clock_() : fallback_now_us();
    if (now_us_v - xr_last_sent_us_ < kXrPeriodMs * 1000) return false;
    xr_last_sent_us_ = now_us_v;

    const std::uint32_t sender_ssrc = reporter_ssrc();

    std::vector<rtp::XrBlock> blocks;

    // ---- The Receiver Reference Time block (RFC 3611 §4.4) --------------
    //
    // It carries the wall-clock instant at which the report was sent.
    // It is what makes the DLRR exchange possible at all: the peer
    // echoes our timestamp back in its own DLRR, and the difference
    // between the two is the round-trip time.
    if (may_send_rrtr) {
        rtp::XrBlock block;
        block.type = rtp::XrBlockType::kReceiverReferenceTime;
        block.receiver_reference_time.ntp_timestamp =
            rtp::ntp64_from_system_clock().value;
        blocks.push_back(block);
    }

    // ---- The DLRR block (RFC 3611 §4.5) ---------------------------------
    //
    // One sub-block per Receiver Reference Time Report we received.
    // Without one there is nothing to answer, so the block is omitted
    // entirely — an empty DLRR would tell the peer nothing and would
    // only cost bytes.
    //
    // The sub-block's SSRC is the SSRC of the *receiver* whose report
    // is being answered.  RFC 3611 §4.5 names the field "SSRC of first
    // receiver" and the peer computes its own round-trip time by
    // matching the sub-block against its own reports — so the value
    // here is the originator SSRC of the peer's Receiver Reference
    // Time Report, which is exactly `peer_rr_ssrc`.
    if (may_send_dlrr) {
        rtp::XrDlrrSubReport sub;
        sub.ssrc = peer_rr_.ssrc;
        // The middle 32 bits of the NTP timestamp from that report
        // (RFC 3611 §4.5 — the "last RR" field).
        sub.last_rr = peer_rr_.mid_32;
        // The delay since that report, in 1/65536 s units.  Zero when
        // the report has just arrived (or the clock went backwards).
        const std::int64_t delta_us = now_us_v - peer_rr_.recv_us;
        if (delta_us > 0) {
            sub.dlrr = static_cast<std::uint32_t>(
                (delta_us * 65536) / 1000000);
        }

        rtp::XrBlock block;
        block.type = rtp::XrBlockType::kDlrr;
        block.dlrr.sub_reports.push_back(sub);
        blocks.push_back(block);
    }

    // ---- The Statistics Summary block (RFC 3611 §4.6) -------------------
    //
    // The summary describes the *inbound* stream we receive, so it is
    // only meaningful once the peer has actually sent us media.  The
    // fields come from the receiver report's own bookkeeping (the
    // sequence space, the cumulative loss and the jitter), so the
    // numbers the peer sees in the summary are the same ones the
    // receiver report carries.
    if (may_send_stat) {
        const AudioRxState& rx = audio_rx_;

        // The interval is the sequence space since the last summary
        // (RFC 3611 §4.6 — begin_seq / end_seq bracket the reported
        // interval).  The engine reports the whole space it has seen
        // so far; the sequence numbers are 16-bit and wrap, which is
        // exactly what the field is defined as (RFC 3550 A.1).
        //
        // RFC 3611 §4.1 defines the two fields as:
        //
        //     begin_seq: "The first sequence number that this block
        //                  reports on."
        //     end_seq:   "The last sequence number that this block
        //                  reports on *plus one*."
        //
        // So `end_seq` is the *exclusive* upper bound of the interval,
        // not the last sequence number itself.  The number of packets
        // the interval covers is therefore `end_seq − begin_seq`, which
        // is exactly the `expected` computed below — the two agree only
        // if `end_seq` carries the +1.
        const std::uint64_t expected =
            static_cast<std::uint64_t>(rx.max_seq - rx.base_seq) + 1u;
        const std::int64_t lost =
            static_cast<std::int64_t>(expected) -
            static_cast<std::int64_t>(rx.received);

        // RFC 3611 §5.1: the "stat-summary" parameter lists the fields
        // that SHOULD be included in the blocks that are sent.  So the
        // L / J flag bits follow the peer's list: a peer that asked for
        // "loss" only gets the loss flag set, and the jitter group is
        // reported as absent (its fields MUST then be zero — RFC 3611
        // §4.6).
        const std::string& flags = negotiated_.peer_xr_stat_summary_flags;
        const bool want_loss   = flags.find("loss") != std::string::npos;
        const bool want_jitter = flags.find("jitt") != std::string::npos;

        rtp::XrStatisticsSummary summary;
        summary.ssrc           = rx.ssrc;
        summary.begin_seq      = static_cast<std::uint16_t>(rx.base_seq);
        // RFC 3611 §4.1: "end_seq: The last sequence number that this
        // block reports on plus one."  The field is the *exclusive* end
        // of the interval, so it is the highest sequence number seen
        // plus one.
        summary.end_seq        = static_cast<std::uint16_t>(rx.max_seq + 1);
        if (want_loss) {
            summary.has_loss = true;
            summary.lost_packets = lost > 0
                ? static_cast<std::uint32_t>(lost) : 0u;
        }
        if (want_jitter) {
            summary.has_jitter = true;
            summary.min_jitter = rx.jitter;
            summary.max_jitter = rx.jitter;
            summary.mean_jitter = rx.jitter;
            summary.dev_jitter  = 0;
        }

        rtp::XrBlock block;
        block.type = rtp::XrBlockType::kStatisticsSummary;
        block.statistics_summary = summary;
        blocks.push_back(block);
    }

    const core::ByteBuffer packet = rtp::build_xr(sender_ssrc, blocks);
    if (packet.empty()) return false;

    if (!send_rtcp_packet(sender_ssrc, packet)) return false;

    ++xr_reports_sent_;
    return true;
}


// ---------------------------------------------------------------------------
// The TMMBR / TMMBN exchange (RFC 5104)
// ---------------------------------------------------------------------------

bool RtcpProcessor::maybe_send_tmmbr(std::uint32_t target_bps) noexcept {
    // RFC 5104 §7.2: "both offerer and answerer MUST NOT use any
    // feedback messages other than what both sides have explicitly
    // indicated as being supported".  So a TMMBR is only sent when the
    // peer advertised the "ccm tmmbr" parameter.
    if (!negotiated_.peer_tmmbr_negotiated) return false;

    // The tuple applies to a *media* sender, and the peer is the one
    // sending us media, so the tuple applies to the peer's stream —
    // whose SSRC we learn from the inbound RTP header.  Until we have
    // seen a packet there is no media source to name, and a tuple about
    // an unknown source would be meaningless to the peer.
    if (audio_rx_.ssrc == 0) return false;

    // Two cadences (RFC 5104 §4.2.1.3):
    //
    //   * a *changed* rate is reported at the next RTCP slot — it is
    //     new information and the peer should have it as soon as the
    //     regular feedback cadence allows;
    //   * an *unchanged* rate is repeated only occasionally, because
    //     the peer may have missed the previous one.  Repeating it at
    //     every RTCP interval would be pure overhead.
    const std::int64_t now_us_v = clock_ ? clock_() : fallback_now_us();
    const bool rate_changed = (target_bps != last_tmmbr_bps_);
    const std::int64_t gate_us =
        (rate_changed ? kXrPeriodMs : kTmmbrRefreshMs) * 1000;
    if (now_us_v - tmmbr_last_sent_us_ < gate_us) return false;

    rtp::TmmbrEntry entry;
    entry.ssrc = audio_rx_.ssrc;
    entry.bitrate_bps = target_bps;

    // The feedback sender's SSRC is the engine's own RTCP SSRC: the
    // TMMBR is a statement *we* make (RFC 4585 §6.1 — the "SSRC of
    // packet sender" field indicates the source of the request).
    const std::uint32_t feedback_ssrc = reporter_ssrc();

    const core::ByteBuffer packet = rtp::build_tmmbr(feedback_ssrc, {entry});
    if (packet.empty()) return false;

    if (!send_rtcp_packet(feedback_ssrc, packet)) return false;

    tmmbr_last_sent_us_ = now_us_v;
    last_tmmbr_bps_ = target_bps;
    ++tmmbr_sent_;

    core::log::Logger::instance().info(
        "engine[tmmbr]: TMMBR sent, limit=" + std::to_string(target_bps) + " bps");
    return true;
}


bool RtcpProcessor::flush_tmmbn() noexcept {
    if (!pending_tmmbn_) return false;

    // RFC 5104 §4.2.2.3: "The TMMBN acknowledgement SHOULD be sent as
    // soon as allowed by the applied timing rules for the session.
    // Immediate or early feedback mode SHOULD be used for these
    // messages."
    //
    // So there is deliberately *no* time gate here — unlike the XR
    // report and the outbound TMMBR, which ride the receiver-report
    // cadence.  The acknowledgement goes out on the very next tick, so
    // a peer that asked us to throttle learns that we are honouring the
    // limit without waiting for the next RTCP slot.
    //
    // Only one TMMBN is sent even if several TMMBRs arrived in
    // between (RFC 5104 §4.2.2.2) — so the pending flag is cleared
    // *before* the send, and a send failure does not leave a stale
    // pending flag behind.
    pending_tmmbn_ = false;

    // The bounding set: the tuple the peer asked for, owned by *us*.
    // RFC 5104 §4.2.2.1 — the TMMBN FCI entry gives the **owner** of
    // the tuple, and the owner of the limit the peer asked us to obey
    // is the peer itself (it is the receiver whose limitation we are
    // honouring).  In the unicast case (RFC 5104 §4.2.2.2) the
    // receiver becomes the owner as soon as it has issued its first
    // TMMBR, so the owner is the TMMBR's sender SSRC.
    rtp::TmmbrEntry entry;
    entry.ssrc = tmmbr_peer_ssrc_;
    entry.bitrate_bps = peer_tmmbr_limit_bps_;

    const std::uint32_t feedback_ssrc = reporter_ssrc();

    const core::ByteBuffer packet = rtp::build_tmmbn(feedback_ssrc, {entry});
    if (packet.empty()) return false;

    if (!send_rtcp_packet(feedback_ssrc, packet)) return false;

    ++tmmbn_sent_;

    core::log::Logger::instance().info(
        "engine[tmmbr]: TMMBN sent, limit=" +
        std::to_string(peer_tmmbr_limit_bps_) + " bps");
    return true;
}


// ---------------------------------------------------------------------------
// The inbound TMMBR (RFC 5104 §4.2.1.2, from the media-sender's side)
// ---------------------------------------------------------------------------

void RtcpProcessor::handle_inbound_tmmbr(core::ByteSpan packet) noexcept {
    // A malformed TMMBR is counted, not fatal: one broken packet from
    // the peer must not take the read path down.
    auto msg = rtp::parse_tmmbr_message(packet);
    if (!msg) {
        core::log::Logger::instance().warn(
            "engine[tmmbr]: malformed inbound TMMBR ignored");
        return;
    }

    // Every FCI entry is a tuple about a media sender (RFC 5104
    // §4.2.1.1).  A message may carry several of them — the multicast
    // and translator topologies need that — so each is handled on its
    // own.
    for (const rtp::TmmbrEntry& entry : msg.value().entries) {
        on_tmmbr_received(msg.value().sender_ssrc, entry.ssrc,
                          static_cast<std::uint32_t>(
                              entry.bitrate_bps > 0xFFFFFFFFull
                                  ? 0xFFFFFFFFull
                                  : entry.bitrate_bps));
    }
}


void RtcpProcessor::on_tmmbr_received(std::uint32_t sender_ssrc,
                                      std::uint32_t media_ssrc,
                                      std::uint32_t bitrate_bps) noexcept {
    // The peer's request applies to *our* outbound streams.  The
    // tightest limit wins: two receivers, one sender, and the sender
    // has to satisfy both (RFC 5104 §3.5.4.2 — the bounding set is the
    // tightest constraint).
    //
    // A tuple that names a media source we do not send is not ours to
    // honour: the peer is asking some *other* sender to throttle.  The
    // engine only sends audio (and video), so a tuple about an unknown
    // SSRC is recorded but not applied.
    if (media_ssrc != 0 && media_ssrc != outbound_media_ssrc_) {
        core::log::Logger::instance().debug(
            "engine[tmmbr]: inbound TMMBR names a foreign media source; ignored");
        return;
    }

    if (bitrate_bps == 0) {
        // "No limit" — nothing to apply.
        return;
    }

    if (peer_tmmbr_limit_bps_ == 0 ||
        bitrate_bps < peer_tmmbr_limit_bps_) {
        peer_tmmbr_limit_bps_ = bitrate_bps;
    }

    tmmbr_peer_ssrc_ = sender_ssrc;
    ++tmmbr_received_;

    // A TMMBN is owed for every TMMBR we receive (RFC 5104 §4.2.2.2).
    pending_tmmbn_ = true;

    core::log::Logger::instance().info(
        "engine[tmmbr]: inbound TMMBR, limit now " +
        std::to_string(peer_tmmbr_limit_bps_) + " bps");
}


// ---------------------------------------------------------------------------
// The session reset
// ---------------------------------------------------------------------------

void RtcpProcessor::reset() noexcept {
    reporter_ssrc_ = 0;
    rr_last_sent_us_ = 0;
    sr_last_sent_us_ = 0;
    xr_last_sent_us_ = 0;
    tmmbr_last_sent_us_ = 0;
    audio_rx_ = AudioRxState{};
    negotiated_ = Negotiated{};
    peer_rr_ = PeerReferenceTime{};
    peer_tmmbr_limit_bps_ = 0;
    tmmbr_peer_ssrc_ = 0;
    pending_tmmbn_ = false;
    last_tmmbr_bps_ = 0;
    tmmbr_received_ = 0;
    tmmbr_sent_ = 0;
    tmmbn_sent_ = 0;
    xr_reports_sent_ = 0;
}

}  // namespace nimrtc::engine::detail
