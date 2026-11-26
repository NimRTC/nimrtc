/**
 * @file src/engine/src/rtcp_processor.hpp
 * @brief PRIVATE engine collaborator: the RTCP encoder / decoder.
 *
 * Architecture remediation plan §4.3 (D1 — engine split) and ADR-025
 * Decision 4: the `rtp::` usage for RTCP is *concentrated* into this
 * one place, so the engine's exemption from Layering Invariant 4 has a
 * visible boundary instead of being spread over five files.
 *
 * ## Why this exists
 *
 * Before this collaborator the engine named concrete `rtp::` RTCP types
 * (`rtp::RrBuilder`, `rtp::demux_rtcp`, `rtp::RtcpBlock`,
 * `rtp::XrBlock`, `rtp::TmmbrEntry`, …) in `engine_rtcp.cpp`,
 * `engine_rtcp_xr.cpp` and inside `engine_media.cpp`'s `handle_rtcp()`.
 * All of that behaviour — the receiver-side sequence / jitter
 * bookkeeping (RFC 3550 A.1), the receiver report (RFC 3550 §6.4.2),
 * the inbound demux, the XR / TMMBR encoders (RFC 3611 / RFC 5104) and
 * the video feedback queue (v1.3 plan Q4 / video plan T2) — now lives
 * here, and the engine's own members are forwarding stubs.
 *
 * The header below deliberately contains **no** `rtp::` type.  The
 * collaborator speaks in plain scalars and byte spans, so the header
 * can be included by the engine's own internal headers without
 * dragging the concrete RTP module in with it.  The concrete `rtp::`
 * RTCP types live in `rtcp_processor.cpp` and nowhere else (enforced
 * by `tools/check_engine_layering.py`).
 *
 * This header is PRIVATE: it is not installed and no public header
 * includes it (Layout Invariant 4).
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <nimrtc/core/bytes.hpp>

#include "engine_feedback_guard.hpp"

namespace nimrtc::engine::detail {

struct XrState;

/**
 * @brief The engine's RTCP behaviour, in one place.
 *
 * Not thread-safe: the engine's tick loop is the only writer and the
 * RTCP path the only reader, on the same thread.
 *
 * The division of labour is the spec's "the processor decodes, the
 * engine acts": this class parses / builds / gates, and the `NimRTCEngine`
 * members feed the transport (SRTCP + ICE) and the plugin seams
 * (`video_sender_`, `net_feedback_`, `xr_report_`).  In particular the
 * *post-send* state writes (the XR / TMMBR cadence stamps and the
 * `sent` counters) stay in the engine stubs, so a send failure never
 * advances a cadence here — except for the receiver report, whose
 * cadence the original consumed before building (RFC 3550 §6.4.2).
 */
class RtcpProcessor {
public:
    RtcpProcessor();
    ~RtcpProcessor();

    // ---- Receiver-side sequence bookkeeping (RFC 3550 A.1) -------------

    /** The RTCP-relevant subset of the inbound audio stream's state.
     *
     *  Plain scalars only — no `rtp::` type appears here, so the header
     *  stays independent of the concrete RTP module. */
    struct RxState {
        std::uint32_t ssrc              = 0;
        std::uint16_t base_seq          = 0;
        std::uint32_t max_seq           = 0;
        std::uint64_t received          = 0;
        std::uint64_t expected_prior    = 0;
        std::uint64_t received_prior    = 0;
        std::uint32_t jitter            = 0;
        std::int32_t  last_transit      = 0;
        bool          have_transit      = false;
        std::uint32_t last_sr_lsr       = 0;
        std::int64_t  last_sr_recv_us   = 0;
    };

    /** Count one inbound media packet against the stream (RFC 3550 A.1).
     *
     *  @param ssrc          The packet's SSRC; 0 is ignored.
     *  @param seq           The 16-bit RTP sequence number.
     *  @param rtp_timestamp The RTP timestamp (jitter transit time).
     *  @param arrival_us    The monotonic arrival instant, microseconds.
     *  @param clock_rate    The media clock rate (Hz) that turns
     *                       `arrival_us` into media-clock units. */
    void note_inbound_packet(std::uint32_t ssrc, std::uint16_t seq,
                             std::uint32_t rtp_timestamp,
                             std::int64_t arrival_us,
                             std::uint32_t clock_rate) noexcept;

    /** The inbound stream's bookkeeping (RFC 3550 A.1).
     *
     *  The engine mirrors `ssrc` back into `AudioState::audio_rx` so the
     *  read-only collaborators that consume it keep working. */
    const RxState& rx_state() const noexcept { return rx_; }

    // ---- Receiver report (RFC 3550 §6.4.2) ------------------------------

    /** The engine's own RTCP reporter SSRC (RFC 3550 §6.1), lazily
     *  generated once.  It is distinct from the media SSRCs. */
    std::uint32_t reporter_ssrc() noexcept;

    /** Build the next receiver report, under the one-second cadence.
     *
     *  The cadence stamp is consumed *here*, before the bytes are built
     *  — the original consumed it the same way, so a build / send
     *  failure after the gate still advances the clock.
     *
     *  @param now_us The monotonic instant (microseconds) of this tick.
     *  @param out    Receives the RR bytes when one is due.
     *  @return True when `out` was filled. */
    bool build_receiver_report(std::int64_t now_us,
                               core::ByteBuffer& out) noexcept;

    // ---- Inbound demux ---------------------------------------------------

    /** What one demultiplexed RTCP sub-packet means to the engine.
     *
     *  Pure scalars + a span — the processor has already decoded the
     *  concrete `rtp::` block, so the engine never sees one. */
    struct InboundAction {
        enum class Kind : std::uint8_t {
            kSenderReport,
            kReceiverReport,
            kRtpFeedback,
            kPayloadSpecificFeedback,
            kExtendedReport,
            kOther,
        };

        /** The Sender Report's scalar fields (RFC 3550 §6.4.1).  The
         *  engine rebuilds its own `rtp::SenderReport` from these to
         *  feed the cross-end timeline tracker. */
        struct Sr {
            std::uint32_t ssrc                = 0;
            std::uint64_t ntp_timestamp       = 0;
            std::uint32_t rtp_timestamp       = 0;
            std::uint32_t sender_packet_count = 0;
            std::uint32_t sender_octet_count  = 0;
        };

        Kind kind = Kind::kOther;
        std::uint8_t fmt          = 0;
        std::uint8_t payload_type = 0;

        /** Whether the engine should forward this block to the
         *  `net_feedback_` collector: every Receiver Report, every
         *  Payload-Specific Feedback, and every RTP Feedback except a
         *  TMMBR (FMT 3), which is the engine's own business. */
        bool to_net_feedback = false;

        /** The whole sub-packet, header included. */
        core::ByteSpan packet{};

        /** The decoded Sender Report (engaged when `kind` is
         *  `kSenderReport`). */
        Sr sr{};
    };

    /** Demultiplex one compound RTCP datagram (RFC 3550 §6.1).
     *
     *  The result is reused across calls (`actions()`), so the receive
     *  path performs no heap allocation per datagram — the same rule
     *  the old `engine_scratch.hpp` scratch buffer existed for. */
    void demux(core::ByteSpan packet) noexcept;

    /** The actions of the last `demux()`, in wire order. */
    const std::vector<InboundAction>& actions() const noexcept {
        return actions_;
    }

    // ---- Extended report / TMMBR (RFC 3611 / RFC 5104) ------------------

    /** Build the next extended report, under the one-second cadence.
     *
     *  The negotiated gate (RFC 3611 §5.1 / §5.2) and the cadence
     *  stamp live here; the *post-send* counter (`xr_reports_sent`)
     *  stays in the engine stub.
     *
     *  @param now_us The monotonic instant (microseconds) of this tick.
     *  @param xr     The negotiated XR state and the peer's Reference
     *                Time report it answers.
     *  @param out    Receives the XR bytes when one is due.
     *  @return The number of blocks built; 0 means nothing was due. */
    std::size_t build_extended_report(std::int64_t now_us, XrState& xr,
                                      core::ByteBuffer& out) noexcept;

    /** Build a TMMBR for the current estimate (RFC 5104 §4.2.1).
     *
     *  The cadence (changed rate → next RTCP slot, unchanged → refresh)
     *  is gated here but *not* consumed — the engine stamps
     *  `tmmbr_last_sent` / `last_tmmbr_bps` only after the send
     *  succeeds, exactly as the original did.
     *
     *  @param now_us     The monotonic instant (microseconds) of this tick.
     *  @param target_bps The estimate the request reports.
     *  @param xr         The TMMBR negotiation state.
     *  @param out        Receives the TMMBR bytes when one is due.
     *  @return True when `out` was filled. */
    bool build_tmmbr(std::int64_t now_us, std::uint32_t target_bps,
                     XrState& xr, core::ByteBuffer& out) noexcept;

    /** Build the TMMBN that answers an inbound TMMBR (RFC 5104 §4.2.2).
     *
     *  The engine clears `pending_tmmbn` before calling, so a send
     *  failure does not leave a stale pending flag (RFC 5104 §4.2.2.2).
     *
     *  @param xr  The TMMBR state (the bound the TMMBN acknowledges).
     *  @param out Receives the TMMBN bytes.
     *  @return True when `out` was filled. */
    bool build_tmmbn(const XrState& xr, core::ByteBuffer& out) noexcept;

    /** The scalar carrier for one TMMBR / TMMBN FCI entry. */
    struct TmmbrEntry {
        std::uint32_t ssrc        = 0;
        std::uint64_t bitrate_bps = 0;
    };

    /** Decode an inbound TMMBR message.
     *
     *  @param packet The sub-packet to decode.
     *  @param out    Receives the FCI entries (cleared first).
     *  @return The message's sender SSRC, or 0 when malformed. */
    std::uint32_t parse_tmmbr_message(core::ByteSpan packet,
                                      std::vector<TmmbrEntry>& out) noexcept;

    /** Remember the peer's Receiver Reference Time report (RFC 3611 §4.4)
     *  so the next DLRR can answer it.
     *
     *  @param packet The XR sub-packet to scan.
     *  @param xr     The state the peer's reference time lands in. */
    void note_peer_reference_time(core::ByteSpan packet, XrState& xr) noexcept;

    // ---- Video feedback queue (v1.3 plan Q4 / video plan T2) ------------

    /** Fold a report into the pending one, under the bound.  The
     *  mechanism is the same `FeedbackGuard` the engine used before; it
     *  now lives here.  @see FeedbackGuard::queue */
    FeedbackGuard::QueueResult queue_video_feedback(
        const plugins::VideoFeedbackReport& report, FeedbackSource source);

    /** Take the pending report, if it is fresh enough to send.
     *  @see FeedbackGuard::take */
    bool take_video_feedback(plugins::VideoFeedbackReport& out);

    /** Replace the feedback bound's bounds.  @see FeedbackGuard::set_config */
    void set_feedback_config(const FeedbackGuard::Config& cfg) noexcept {
        feedback_guard_.set_config(cfg);
    }

    /** What the feedback bound counted.  @see FeedbackGuard::counters */
    const FeedbackGuard::Counters& feedback_counters() const noexcept {
        return feedback_guard_.counters();
    }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    RxState rx_;
    std::uint32_t reporter_ssrc_  = 0;
    std::int64_t  rr_last_sent_us_ = 0;
    std::vector<InboundAction> actions_;
    FeedbackGuard feedback_guard_;
};

}  // namespace nimrtc::engine::detail
