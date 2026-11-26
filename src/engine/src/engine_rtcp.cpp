/**
 * @file src/engine/src/engine_rtcp.cpp
 * @brief The RTCP receiver report for the inbound audio stream.
 *
 * v1.2.0 (audio pipeline, WP-8; spec B-12 / B-13).
 *
 * v1-rtcp-processor-collaborator: the sequence / jitter bookkeeping
 * (RFC 3550 A.1) and the receiver-report build (RFC 3550 §6.4.2) moved
 * into the `detail::RtcpProcessor` collaborator.  What remains here are
 * the engine's own members as forwarding stubs: the inbound-audio note
 * that mirrors the stream SSRC back into `AudioState::audio_rx`, the
 * per-source accounting, and the transport-gated report send.
 *
 * The browser's `inbound-rtp` statistics — the loss and the jitter a
 * host sees in `chrome://webrtc-internals` — are derived from the
 * RTCP Receiver Reports the *receiver* sends.  The report itself is a
 * statement about the transport, and the transport is the engine's
 * business — so the send stays here; the arithmetic lives in the
 * processor.
 */
#include "engine_impl.hpp"

namespace nimrtc::engine {

// ---------------------------------------------------------------------------
// The sequence bookkeeping (RFC 3550 Appendix A.1)
// ---------------------------------------------------------------------------

void NimRTCEngine::note_inbound_audio_packet(std::uint32_t ssrc,
                                              std::uint16_t seq,
                                              std::uint32_t rtp_timestamp,
                                              std::int64_t arrival_us) noexcept {
    if (ssrc == 0) return;

    // The bookkeeping lives in the RtcpProcessor collaborator; the
    // clock rate is the negotiated one (48 kHz for Opus).
    const std::uint32_t clock_rate =
        config_.audio_codec.clock_rate != 0
            ? static_cast<std::uint32_t>(config_.audio_codec.clock_rate)
            : 48000u;
    impl_->rtcp_processor.note_inbound_packet(ssrc, seq, rtp_timestamp,
                                              arrival_us, clock_rate);
    // Mirror the stream's SSRC back into AudioState::audio_rx: the
    // read-only collaborators that consume it (audio frames, video
    // streams) keep working unchanged.
    impl_->audio_state.audio_rx.ssrc = impl_->rtcp_processor.rx_state().ssrc;
}


// ---------------------------------------------------------------------------
// The per-source inbound accounting (plan Track S / S2)
// ---------------------------------------------------------------------------
//
// This function is the single place that counts an inbound packet
// against its source.  It is *not* part of the RTCP move — it feeds
// `inbound_state`, and it stays here untouched.

void NimRTCEngine::note_inbound_packet(std::uint32_t ssrc,
                                       std::uint8_t payload_type,
                                       std::size_t packet_bytes,
                                       std::string_view kind) noexcept {
    if (impl_ == nullptr || ssrc == 0) return;

    impl_->inbound_state.note_packet(ssrc, payload_type, packet_bytes, kind);
}


// ---------------------------------------------------------------------------
// The receiver report (RFC 3550 §6.4.2)
// ---------------------------------------------------------------------------

void NimRTCEngine::maybe_send_receiver_report() noexcept {
    if (!ice_t_ || !is_ice_connected()) return;

    // The report's bookkeeping and bytes are built in the RtcpProcessor
    // collaborator; this member only gates on the transport and sends
    // (SRTCP + ICE — see send_rtcp_packet()).
    core::ByteBuffer rr_bytes;
    const std::int64_t now_us = detail::steady_now_us();
    if (!impl_->rtcp_processor.build_receiver_report(now_us, rr_bytes)) return;

    const std::uint32_t ssrc = impl_->rtcp_processor.reporter_ssrc();
    (void)send_rtcp_packet(ssrc, rr_bytes);
}

}  // namespace nimrtc::engine
