/**
 * @file src/engine/src/rtcp_processor.hpp
 * @brief PRIVATE engine collaborator: the **RTCP plane** — parsing,
 *        Sender Reports, Receiver Reports and the feedback loop.
 *
 * Architecture remediation plan §4.3 (D1 — engine split) and
 * `docs/plan/v1.4-plan.md` §11.4.1 **A3**: the RTCP behaviour used to
 * be spread over four engine translation units — `engine_media.cpp`
 * (the compound-packet demultiplex), `engine_rtcp.cpp` (the receiver
 * report), `engine_rtcp_xr.cpp` (the RFC 3611 / RFC 5104 plane) and
 * `engine_timeline.cpp` (the sender report) — with no named owner.
 *
 * This header is PRIVATE: it is not installed and no public header
 * includes it (Layout Invariant 4).
 *
 * ## What this owns
 *
 * The whole RTCP plane, in four parts:
 *
 *   1. **the receive side** — demultiplexing a compound RTCP datagram
 *      (RFC 3550 §6.1) and routing each sub-packet to whoever should
 *      see it;
 *   2. **the receiver report** — the RFC 3550 Appendix A.1 sequence
 *      bookkeeping and the RFC 3550 §6.4.2 report itself;
 *   3. **the sender report** — the RFC 3550 §6.4.1 report;
 *   4. **the extended plane** — the RFC 3611 extended report and the
 *      RFC 5104 TMMBR / TMMBN exchange.
 *
 * ## Why the dependencies are injected
 *
 * The collaborator does **not** know about the engine.  It has no
 * `NimRTCEngine`, no `Impl`, no ICE handle and no SRTP context; those
 * arrive as narrow things:
 *
 *   - a **sink** that puts a finished RTCP packet on the wire;
 *   - a **protector** that turns plaintext RTCP into SRTCP
 *     (RFC 3711 §3.4 — RTCP leaves under a *different* crypto context
 *     than SRTP, so `protect_rtp()` would produce a packet the peer's
 *     `unprotect_rtcp()` rejects);
 *   - a **clock**, because the report cadence, the DLSR field and the
 *     XR timestamps are all functions of time;
 *   - the **downstream consumers**, which decide what they understand.
 *
 * That is what makes the plane *testable*: the unit tests drive this
 * class directly, with no ICE, no DTLS and no SRTP in the picture.
 *
 * ## Threading
 *
 * Not thread-safe: the engine's tick loop is the only driver of the
 * outbound reports and the RTCP receive path the only driver of the
 * inbound side, on the same thread.  The clock is injected precisely so
 * the cadence rules can be tested with a virtual clock.
 *
 * ## The state it owns
 *
 * The XR / TMMBR negotiated flags (RFC 3611 §5.1, RFC 5104 §7.2) and
 * the inbound audio stream's sequence bookkeeping (RFC 3550 A.1) used
 * to live in `engine_xr_state.hpp` and `engine_audio_state.hpp`.  They
 * live here now, because they are only ever read by this plane.
 */
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <nimrtc/core/bytes.hpp>
#include <nimrtc/core/time.hpp>
#include <nimrtc/plugins/base.hpp>

namespace nimrtc::engine::detail {

// ---------------------------------------------------------------------------
// The injected pieces
// ---------------------------------------------------------------------------

/** The RTCP plane's outbound sink.
 *
 *  Called with the finished (already protected) RTCP packet and the
 *  SSRC it is sent under.  Returns false when the transport refused
 *  the packet. */
using RtcpSink = std::function<bool(std::uint32_t ssrc, core::ByteSpan)>;

/** The SRTCP protector.
 *
 *  Turns a plaintext RTCP packet into its SRTCP form.  Returns false
 *  when the packet could not be protected, in which case it is dropped
 *  rather than sent in the clear. */
using RtcpProtector =
    std::function<bool(std::uint32_t ssrc, core::ByteSpan, core::ByteBuffer&)>;

/** The engine's monotonic clock, in microseconds. */
using RtcpClock = std::function<std::int64_t()>;

/** The downstream consumer of the receiver-side network feedback.
 *
 *  The collector decides what it understands: the payload type and the
 *  FMT are handed over so it can tell a REMB from a PLI and a
 *  transport-cc from a NACK. */
class NetFeedbackSink {
public:
    virtual ~NetFeedbackSink() = default;

    /** One inbound RTCP block, with the instant it arrived.
     *
     *  @return true when the block reached a consumer; false when there
     *          is none, so the caller does not count a block nobody
     *          wanted. */
    virtual bool on_rtcp_block(std::uint8_t payload_type,
                               std::uint8_t fmt,
                               core::ByteSpan block,
                               core::TimePoint now) noexcept = 0;

    /** Tell the collector about *our* last Sender Report.
     *
     *  The Receiver Report a peer sends describes *our* stream, and its
     *  LSR / DLSR pair only becomes an RTT when the collector knows
     *  when that Sender Report left (RFC 3550 §6.4.1). */
    virtual void on_local_sender_report(std::uint32_t lsr_mid32,
                                        core::TimePoint sent_at) noexcept = 0;
};

/** The downstream consumer of the RFC 3611 extended reports.
 *
 *  The consumer decodes the report blocks for the host; the engine only
 *  routes them. */
class XrReportSink {
public:
    virtual ~XrReportSink() = default;

    /** One inbound XR block, with the instant it arrived.
     *
     *  @return true when the block reached a consumer; false when there
     *          is none. */
    virtual bool on_xr_block(std::uint8_t payload_type,
                             core::ByteSpan block,
                             core::TimePoint now) noexcept = 0;
};

/** The consumer of the *video* feedback the plane saw.
 *
 *  The plane does not own the video counters — the `video_stats` module
 *  does — so it reports *what kind* of feedback it saw and leaves the
 *  counting to the owner.  It also owns the "the peer wants a key
 *  frame" decision, because that decision is an RTCP-plane decision
 *  (the peer sent a PLI or a FIR). */
class VideoFeedbackSink {
public:
    virtual ~VideoFeedbackSink() = default;

    /** The peer asked for a key frame (a PLI or a FIR arrived). */
    virtual void on_keyframe_requested() noexcept = 0;
};

/** What the RTCP plane observed about the feedback it routed.
 *
 *  These are the counters the engine publishes, handed over so the
 *  plane stays free of the engine's own state. */
struct VideoFeedbackObservation {
    /** How many NACKs (RFC 4585 §6.2.1) the peer sent. */
    std::uint64_t nack = 0;

    /** How many PLIs (RFC 4585 §6.3.1) the peer sent. */
    std::uint64_t pli = 0;

    /** How many FIRs (RFC 5104 §4.3.1) the peer sent. */
    std::uint64_t fir = 0;

    /** How many REMBs (draft-alvestrand-rmcat-remb-03) the peer sent. */
    std::uint64_t remb = 0;

    /** How many transport-cc messages the peer sent. */
    std::uint64_t transport_cc = 0;

    /** How many RTCP blocks reached the network-feedback collector. */
    std::uint64_t net_feedback_blocks = 0;

    /** How many XR blocks reached the XR consumer. */
    std::uint64_t xr_report_blocks = 0;
};

// ---------------------------------------------------------------------------
// The RTCP plane
// ---------------------------------------------------------------------------

/**
 * @brief The engine's RTCP plane.
 *
 * The class owns the RTCP *behaviour* and the state that behaviour
 * needs.  The engine drives it; it never drives the engine.
 */
class RtcpProcessor {
public:
    RtcpProcessor() = default;

    RtcpProcessor(const RtcpProcessor&)            = delete;
    RtcpProcessor& operator=(const RtcpProcessor&) = delete;

    // ---- The injected dependencies ------------------------------------

    /** Install the outbound sink (the transport's send path). */
    void set_sink(RtcpSink sink) noexcept { sink_ = std::move(sink); }

    /** Install the SRTCP protector. */
    void set_protector(RtcpProtector protector) noexcept {
        protector_ = std::move(protector);
    }

    /** Install the clock. */
    void set_clock(RtcpClock clock) noexcept { clock_ = std::move(clock); }

    /** Install the receiver-side network-feedback consumer. */
    void set_net_feedback(NetFeedbackSink* sink) noexcept {
        net_feedback_ = sink;
    }

    /** Install the RFC 3611 extended-report consumer. */
    void set_xr_report(XrReportSink* sink) noexcept { xr_report_ = sink; }

    /** Install the video-feedback consumer (the key-frame request). */
    void set_video_feedback(VideoFeedbackSink* sink) noexcept {
        video_feedback_ = sink;
    }

    /**
     * @brief Tell the plane which outbound media source we send.
     *
     * The inbound TMMBR's tuple names the media source it applies to
     * (RFC 5104 §4.2.1.2).  A tuple about a source *we* do not send is
     * somebody else's problem, so the plane needs to know our own
     * outbound SSRC to tell the two apart.
     */
    void set_outbound_media_ssrc(std::uint32_t ssrc) noexcept {
        outbound_media_ssrc_ = ssrc;
    }

    // ---- The negotiated capabilities ----------------------------------

    /** The XR / TMMBR capabilities the peer advertised.
     *
     *  RFC 3611 §5.1 and RFC 5104 §7.2 both make the *negotiated*
     *  description the authority on what may be sent, so the engine
     *  resolves the SDP and hands the result over here. */
    struct Negotiated {
        /** The peer's description named the "rcvr-rtt" format, so we
         *  may send the Receiver Reference Time initiator. */
        bool peer_xr_rcvr_rtt = false;

        /** *Our* description named the "rcvr-rtt" format, so we may
         *  send the DLRR answer. */
        bool local_xr_rcvr_rtt = false;

        /** The peer's description named the "stat-summary" format, so
         *  we may send the Statistics Summary blocks. */
        bool peer_xr_stat_summary = false;

        /** The field indicators the peer asked for, already narrowed
         *  to the ones this engine produces ("loss" and "jitt"). */
        std::string peer_xr_stat_summary_flags;

        /** The peer advertised "ccm tmmbr" and the engine supports it. */
        bool peer_tmmbr_negotiated = false;
    };

    /** Record the negotiated capabilities (a new remote description). */
    void set_negotiated(const Negotiated& negotiated) noexcept {
        negotiated_ = negotiated;
    }

    /** The negotiated capabilities in force. */
    const Negotiated& negotiated() const noexcept { return negotiated_; }

    /** Note that *our* description named the "rcvr-rtt" format.
     *
     *  The flag authorises the DLRR half of the exchange
     *  (RFC 3611 §5.1).  It is set while the local description is
     *  built, which is why it is a setter and not a mutable
     *  reference into the negotiated record. */
    void set_local_xr_rcvr_rtt(bool value) noexcept {
        negotiated_.local_xr_rcvr_rtt = value;
    }

    // ---- The inbound side ----------------------------------------------

    /**
     * @brief Feed one inbound RTCP datagram.
     *
     * The datagram is demultiplexed (RFC 3550 §6.1) and each
     * sub-packet is routed to its consumer.  A malformed datagram is
     * counted, not fatal: one broken packet from the peer must not
     * take the read path down.
     *
     * @param view         the datagram's bytes.
     * @param audio_ssrc   the SSRC of the inbound audio stream, so the
     *                    peer's Sender Report can be matched to it.
     * @param timeline_enabled whether the cross-end timeline seam is
     *                    on; off means the peer's report is recorded
     *                    but no anchor is maintained (ADR-017
     *                    §"Decision 5").
     * @param on_sender_report called with the peer's parsed Sender
     *                    Report and the instant it was received.  The
     *                    callback takes the report as an opaque pointer
     *                    so this header stays free of the concrete
     *                    `rtp::` types.
     * @param out          receives what the plane observed.
     */
    void on_rtcp_datagram(
        core::ByteSpan view,
        std::uint32_t audio_ssrc,
        bool timeline_enabled,
        const std::function<void(const void*, std::int64_t)>& on_sender_report,
        VideoFeedbackObservation& out) noexcept;

    /**
     * @brief Record one inbound audio packet (RFC 3550 Appendix A.1).
     *
     * The sequence bookkeeping this maintains is what the receiver
     * report is built from.
     */
    void note_inbound_audio_packet(std::uint32_t ssrc,
                                   std::uint16_t seq,
                                   std::uint32_t rtp_timestamp,
                                   std::int64_t arrival_us,
                                   std::uint32_t clock_rate_hz) noexcept;

    // ---- The outbound side ---------------------------------------------

    /**
     * @brief Send the receiver report, if one is due (RFC 3550 §6.4.2).
     *
     * @return true when a report was sent.
     */
    bool maybe_send_receiver_report() noexcept;

    /**
     * @brief Send the sender report, if one is due (RFC 3550 §6.4.1).
     *
     * @param send_unix_us the wall-clock instant (µs since the Unix
     *        epoch) of the last media packet we sent.  The report's
     *        NTP field describes *that* instant, not "now": the
     *        difference between them is up to a whole report period,
     *        and every receiver that reconstructs from the report
     *        inherits the gap.
     * @param media_ssrc   the SSRC of the stream the report describes.
     * @param rtp_timestamp the RTP timestamp of the last packet sent.
     * @param packet_count the number of packets sent.
     * @param octet_count  the number of payload bytes sent.
     * @param period_ms    the configured report period; 0 disables the
     *        report entirely (ADR-017 §"Decision 5": with the timeline
     *        off the engine emits *no* RTCP at all).
     * @return true when a report was sent.
     */
    bool maybe_send_sender_report(std::int64_t send_unix_us,
                                  std::uint32_t media_ssrc,
                                  std::uint32_t rtp_timestamp,
                                  std::uint32_t packet_count,
                                  std::uint32_t octet_count,
                                  std::int64_t period_ms) noexcept;

    /**
     * @brief Send the RFC 3611 extended report, if one is due.
     *
     * @return true when a report was sent.
     */
    bool maybe_send_extended_report() noexcept;

    /**
     * @brief Send the RFC 5104 TMMBR, if one is due.
     *
     * @param target_bps the bit rate the engine is currently using; the
     *        message must reflect the *live* estimate, not a stale
     *        number.
     * @return true when a message was sent.
     */
    bool maybe_send_tmmbr(std::uint32_t target_bps) noexcept;

    /**
     * @brief Send the RFC 5104 TMMBN that answers an inbound TMMBR.
     *
     * RFC 5104 §4.2.2.3 wants the acknowledgement out as soon as the
     * timing rules allow, so there is deliberately *no* time gate here.
     *
     * @return true when a message was sent.
     */
    bool flush_tmmbn() noexcept;

    // ---- The inbound TMMBR ---------------------------------------------

    /**
     * @brief Apply an inbound TMMBR (RFC 5104 §4.2.1.2).
     *
     * The tightest limit wins: two receivers, one sender, and the
     * sender has to satisfy both (RFC 5104 §3.5.4.2).
     *
     * @param media_ssrc the media source the tuple applies to; a tuple
     *        about a source this engine does not send is recorded but
     *        not applied.
     */
    void on_tmmbr_received(std::uint32_t sender_ssrc,
                           std::uint32_t media_ssrc,
                           std::uint32_t bitrate_bps) noexcept;

    // ---- The accessors -------------------------------------------------

    /** The SSRC of the inbound audio stream; 0 when nothing was seen. */
    [[nodiscard]] std::uint32_t inbound_audio_ssrc() const noexcept {
        return audio_rx_.ssrc;
    }

    /** Our own SSRC as the sender of the RTCP reports (RFC 3550 §6.1). */
    [[nodiscard]] std::uint32_t reporter_ssrc() noexcept;

    /** The bit rate the peer imposed on us; 0 = no limit received. */
    [[nodiscard]] std::uint32_t peer_tmmbr_limit_bps() const noexcept {
        return peer_tmmbr_limit_bps_;
    }

    /** The bit rate the last outbound TMMBR reported. */
    [[nodiscard]] std::uint32_t last_tmmbr_bps() const noexcept {
        return last_tmmbr_bps_;
    }

    /** The number of outbound TMMBR / TMMBN messages sent. */
    [[nodiscard]] std::uint64_t tmmbr_sent_count() const noexcept {
        return tmmbr_sent_ + tmmbn_sent_;
    }

    /** The number of inbound TMMBR messages honoured. */
    [[nodiscard]] std::uint64_t tmmbr_received_count() const noexcept {
        return tmmbr_received_;
    }

    /** The number of outbound RFC 3611 extended reports sent. */
    [[nodiscard]] std::uint64_t xr_reports_sent_count() const noexcept {
        return xr_reports_sent_;
    }

    /** Forget the per-session state (a re-open() starts from scratch). */
    void reset() noexcept;

    /**
     * @brief Send an already-built RTCP packet.
     *
     * The RTCP plane owns the *vocabulary*; some messages are built
     * elsewhere (the region-refresh message comes from the video
     * sender plugin) and only need the plane's send path — the
     * SRTCP protection and the transport hop.
     *
     * @param ssrc  the SSRC the packet is sent under; it also selects
     *        the SRTCP context.
     * @param bytes the cleartext RTCP packet.
     * @return true when the packet reached the transport.
     */
    bool send_raw_rtcp(std::uint32_t ssrc,
                       const core::ByteBuffer& bytes) noexcept;

private:
    /** The clock, in microseconds (the injected one, or the fallback). */
    [[nodiscard]] std::int64_t now_us() const noexcept;

    /**
     * @brief Build and send one RTCP packet (SRTCP, then the transport).
     *
     * @return true when the packet reached the transport.
     */
    bool send_rtcp_packet(std::uint32_t ssrc,
                          const core::ByteBuffer& bytes) noexcept;

    /** Apply an inbound TMMBR message (RFC 5104 §4.2.1.2). */
    void handle_inbound_tmmbr(core::ByteSpan packet) noexcept;

    /**
     * @brief Record the peer's Receiver Reference Time report.
     *
     * RFC 3611 §4.4 — the block whose NTP timestamp our next DLRR
     * answers.
     */
    void note_peer_reference_time(core::ByteSpan packet) noexcept;

    /** The inbound audio stream's sequence bookkeeping (RFC 3550 A.1). */
    struct AudioRxState {
        /** The SSRC of the inbound audio stream; 0 = nothing seen yet. */
        std::uint32_t ssrc = 0;

        /** The first sequence number of the current sequence space
         *  (RFC 3550's `base_seq`). */
        std::uint16_t base_seq = 0;

        /** The extended highest sequence number received
         *  (RFC 3550's `max_seq`): cycles in the high 16 bits. */
        std::uint32_t max_seq = 0;

        /** The number of packets received in the current sequence space. */
        std::uint64_t received = 0;

        /** The `expected` / `received` counters as of the last report
         *  (RFC 3550 A.3) — the fraction-lost computation is a
         *  *difference* between two intervals, so the previous values
         *  have to be remembered. */
        std::uint64_t expected_prior = 0;
        std::uint64_t received_prior = 0;

        /** Interarrival jitter, in RTP timestamp units (RFC 3550 §6.4.1). */
        std::uint32_t jitter = 0;

        /** The transit time (arrival − RTP timestamp) the last packet
         *  produced.  The jitter estimate is the EWMA of the
         *  *differences* of the transit times.
         *
         *  The value is a *signed* 32-bit number because the transit
         *  time is modular over 2^32 (RFC 3550 A.1): the difference
         *  between two transit times has to be taken modulo 2^32 as
         *  well, or a wrap of the RTP timestamp would look like a
         *  multi-second arrival gap. */
        std::int32_t last_transit = 0;
        bool have_transit = false;

        /** The middle 32 bits of the NTP timestamp of the last Sender
         *  Report received for this SSRC (the RR's LSR field), and
         *  the instant we received it (the DLSR field). */
        std::uint32_t last_sr_lsr = 0;
        std::int64_t last_sr_recv_us = 0;
    };

    /** The peer's Receiver Reference Time report (RFC 3611 §4.4/§4.5). */
    struct PeerReferenceTime {
        std::uint32_t ssrc = 0;
        std::uint32_t mid_32 = 0;
        std::int64_t recv_us = 0;
    };

    /** Our own SSRC as the sender of the RTCP reports (RFC 3550 §6.1). */
    std::uint32_t reporter_ssrc_ = 0;

    /** When the last receiver report went out. */
    std::int64_t rr_last_sent_us_ = 0;

    /** When the last sender report went out. */
    std::int64_t sr_last_sent_us_ = 0;

    /** When the last extended report went out. */
    std::int64_t xr_last_sent_us_ = 0;

    /** When the last TMMBR went out. */
    std::int64_t tmmbr_last_sent_us_ = 0;

    /** The inbound audio stream's sequence bookkeeping. */
    AudioRxState audio_rx_{};

    /** Our own outbound media SSRC (the source the peer's TMMBR
     *  tuples may apply to). */
    std::uint32_t outbound_media_ssrc_ = 0;

    /** The negotiated capabilities. */
    Negotiated negotiated_{};

    /** The peer's Receiver Reference Time report, which our next DLRR
     *  answers (RFC 3611 §4.5). */
    PeerReferenceTime peer_rr_{};

    /** The bit rate the peer imposed on us (0 = none). */
    std::uint32_t peer_tmmbr_limit_bps_ = 0;

    /** The SSRC of the peer that sent the last TMMBR — the *owner* of
     *  the bounding tuple the TMMBN reports (RFC 5104 §4.2.2.1). */
    std::uint32_t tmmbr_peer_ssrc_ = 0;

    /** A TMMBN is pending: the peer asked us to confirm the bounding
     *  set (RFC 5104 §4.2.2.2). */
    bool pending_tmmbn_ = false;

    /** The bit rate the last outbound TMMBR reported. */
    std::uint32_t last_tmmbr_bps_ = 0;

    std::uint64_t tmmbr_received_ = 0;
    std::uint64_t tmmbr_sent_ = 0;
    std::uint64_t tmmbn_sent_ = 0;
    std::uint64_t xr_reports_sent_ = 0;

    // ---- The injected dependencies -------------------------------------
    RtcpSink         sink_{};
    RtcpProtector    protector_{};
    RtcpClock        clock_{};
    NetFeedbackSink* net_feedback_ = nullptr;
    XrReportSink*    xr_report_ = nullptr;
    VideoFeedbackSink* video_feedback_ = nullptr;
};

}  // namespace nimrtc::engine::detail
