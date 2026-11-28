/**
 * @file src/engine/src/engine_rtcp_xr.cpp
 * @brief The outbound RTCP Extended Report and the TMMBR / TMMBN plane.
 *
 * v1.2.0 (session capability plan X2 / X4 / X5).
 *
 * v1-rtcp-processor-collaborator: the XR / TMMBR *encoding* (RFC 3611
 * blocks, RFC 5104 tuples), the cadence gates and the inbound TMMBR /
 * Receiver-Reference-Time decoding moved into the `detail::RtcpProcessor`
 * collaborator.  What remains here is the engine's own members:
 *
 *   1. `send_rtcp_packet()` — the SRTCP + ICE send path, unchanged;
 *   2. the transport-gated stubs that call into the processor and then
 *      apply the *post-send* state (the XR / TMMBR cadence stamps and
 *      the `sent` counters) only after `send_rtcp_packet()` succeeds;
 *   3. `on_tmmbr_received()` and the observability accessors, unchanged
 *      — the tightest-limit application reads our own outbound
 *      `audio_ssrc`, which the processor must not reach.
 *
 * @see docs/plan/session-capability-plan.md (Track X)
 */
#include "engine_impl.hpp"

namespace nimrtc::engine {

// ---------------------------------------------------------------------------
// The reporter SSRC
// ---------------------------------------------------------------------------

std::uint32_t NimRTCEngine::rtcp_reporter_ssrc() noexcept {
    // Our own SSRC as the originator of the RTCP reports (RFC 3550
    // §6.1).  The lazy generation lives in the RtcpProcessor
    // collaborator; this member is a forwarding stub.
    return impl_->rtcp_processor.reporter_ssrc();
}


// ---------------------------------------------------------------------------
// The outbound send path (SRTCP + ICE)
// ---------------------------------------------------------------------------

bool NimRTCEngine::send_rtcp_packet(std::uint32_t ssrc,
                                    const core::ByteBuffer& bytes) noexcept {
    if (bytes.empty()) return false;

    core::ByteSpan out(bytes.data(), bytes.size());
    std::vector<std::uint8_t> enc;
    // RTCP leaves the engine as SRTCP (RFC 3711 §3.4) once SRTP is
    // keyed — a *different* crypto context from SRTP, so
    // `protect_rtp()` would produce a packet the peer's
    // `unprotect_rtcp()` rejects.
    //
    // The session is keyed by the SSRC the packet is sent under: for a
    // report it is the engine's own RTCP SSRC (RFC 3550 §6.1); for a
    // feedback message it is the SSRC of the *media* sender the message
    // is about (RFC 4585 §6.1).
    if (impl_->security.srtp_installed && impl_->srtp) {
        auto* sess = impl_->srtp->get_session(ssrc, /*outgoing=*/true);
        if (!sess) return false;   // SRTP installed but no keying yet — skip.
        auto r = sess->protect_rtcp(out);
        if (!r) {
            core::log::Logger::instance().warn(
                "engine[rtcp]: protect_rtcp failed; RTCP packet dropped");
            return false;
        }
        enc.assign(r.value().data(), r.value().data() + r.value().size());
        out = core::ByteSpan(enc.data(), enc.size());
    }

    plugins::BufferView bv{out.data(), out.size()};
    if (ice_t_->send(bv, {}) != plugins::kOk) {
        core::log::Logger::instance().warn(
            "engine[rtcp]: RTCP send failed");
        return false;
    }
    return true;
}


// ---------------------------------------------------------------------------
// The extended report (RFC 3611 §4.4 / §4.5)
// ---------------------------------------------------------------------------

void NimRTCEngine::maybe_send_extended_report() noexcept {
    if (!config_.rtcp_xr_enabled) return;
    if (!ice_t_ || !is_ice_connected()) return;

    // The negotiated gate (RFC 3611 §5.1 / §5.2), the one-second
    // cadence and the block build all live in the RtcpProcessor
    // collaborator; this member only gates on the transport, sends and
    // counts the *post-send* counter (a failed send advances nothing).
    core::ByteBuffer packet;
    const std::int64_t now_us = detail::steady_now_us();
    const std::size_t block_count =
        impl_->rtcp_processor.build_extended_report(now_us, impl_->xr, packet);
    if (block_count == 0) return;

    const std::uint32_t sender_ssrc = impl_->rtcp_processor.reporter_ssrc();
    if (!send_rtcp_packet(sender_ssrc, packet)) return;

    ++impl_->xr.xr_reports_sent;

    core::log::Logger::instance().debug(
        "engine[xr]: extended report sent (" +
        std::to_string(block_count) + " block(s))");
}


// ---------------------------------------------------------------------------
// The TMMBR (RFC 5104 §4.2.1)
// ---------------------------------------------------------------------------

void NimRTCEngine::maybe_send_tmmbr() noexcept {
    // The feature is opt-in (EngineConfig::tmmbr_enabled), and
    // `disable_tmmbr` overrides it in either direction.
    if (!config_.tmmbr_enabled || config_.disable_tmmbr) return;
    if (!ice_t_ || !is_ice_connected()) return;

    // RFC 5104 §7.2: "both offerer and answerer MUST NOT use any
    // feedback messages other than what both sides have explicitly
    // indicated as being supported."  So the peer's description must
    // have carried the "ccm tmmbr" parameter for a TMMBR to be legal.
    if (!impl_->xr.peer_tmmbr_negotiated) return;

    // The rate we report is the rate we are *using*.  A TMMBR that
    // announces a limit the sender does not obey is worse than no
    // TMMBR at all (RFC 5104 §4.2.1.2).
    if (!bwe_) return;
    const std::uint32_t target_bps = bwe_->estimate().target_bitrate_bps;

    // The cadence and the FCI build live in the RtcpProcessor
    // collaborator.  The cadence stamps are applied *here*, after the
    // send succeeds — so a send failure does not advance the clock
    // (exactly as the original did).
    core::ByteBuffer packet;
    const std::int64_t now_us = detail::steady_now_us();
    if (!impl_->rtcp_processor.build_tmmbr(now_us, target_bps, impl_->xr,
                                           packet)) {
        return;
    }

    // The feedback sender's SSRC is the engine's own RTCP SSRC: the
    // TMMBR is a statement *we* make (RFC 4585 §6.1).
    const std::uint32_t feedback_ssrc = impl_->rtcp_processor.reporter_ssrc();
    if (!send_rtcp_packet(feedback_ssrc, packet)) return;

    impl_->xr.tmmbr_last_sent = core::SteadyClock::time_point(
        std::chrono::microseconds(now_us));
    impl_->xr.last_tmmbr_bps  = target_bps;
    ++impl_->xr.tmmbr_sent;

    core::log::Logger::instance().info(
        "engine[tmmbr]: TMMBR sent, limit=" + std::to_string(target_bps) + " bps");
}


// ---------------------------------------------------------------------------
// The TMMBN (RFC 5104 §4.2.2)
// ---------------------------------------------------------------------------

void NimRTCEngine::flush_tmmbn() noexcept {
    if (!impl_->xr.pending_tmmbn) return;
    if (!ice_t_ || !is_ice_connected()) return;

    // RFC 5104 §4.2.2.3: the acknowledgement should go out as soon as
    // the timing rules allow, so there is deliberately *no* time gate
    // here — unlike the XR report and the outbound TMMBR.
    //
    // Only one TMMBN is sent even if several TMMBRs arrived in
    // between (RFC 5104 §4.2.2.2) — so the pending flag is cleared
    // *before* the send, and a send failure does not leave a stale
    // pending flag behind.
    impl_->xr.pending_tmmbn = false;

    // The bounding set: the tuple the peer asked for, owned by *us*
    // (RFC 5104 §4.2.2.1 — the owner is the TMMBR's sender SSRC).
    core::ByteBuffer packet;
    if (!impl_->rtcp_processor.build_tmmbn(impl_->xr, packet)) return;

    const std::uint32_t feedback_ssrc = impl_->rtcp_processor.reporter_ssrc();
    if (!send_rtcp_packet(feedback_ssrc, packet)) return;

    ++impl_->xr.tmmbn_sent;

    core::log::Logger::instance().info(
        "engine[tmmbr]: TMMBN sent, limit=" +
        std::to_string(impl_->xr.peer_tmmbr_limit_bps) + " bps");
}


// ---------------------------------------------------------------------------
// The inbound TMMBR (RFC 5104 §4.2.1.2, from the media-sender's side)
// ---------------------------------------------------------------------------

void NimRTCEngine::handle_inbound_tmmbr(core::ByteSpan packet) noexcept {
    // A malformed TMMBR is counted, not fatal: one broken packet from
    // the peer must not take the read path down.  The decode lives in
    // the RtcpProcessor collaborator.
    std::vector<detail::RtcpProcessor::TmmbrEntry> entries;
    const std::uint32_t sender_ssrc =
        impl_->rtcp_processor.parse_tmmbr_message(packet, entries);
    if (sender_ssrc == 0) {
        core::log::Logger::instance().warn(
            "engine[tmmbr]: malformed inbound TMMBR ignored");
        return;
    }

    // Every FCI entry is a tuple about a media sender (RFC 5104
    // §4.2.1.1).  A message may carry several of them — the multicast
    // and translator topologies need that — so each is handled on its
    // own.
    for (const detail::RtcpProcessor::TmmbrEntry& entry : entries) {
        on_tmmbr_received(sender_ssrc, entry.ssrc,
                          static_cast<std::uint32_t>(
                              entry.bitrate_bps > 0xFFFFFFFFull
                                  ? 0xFFFFFFFFull
                                  : entry.bitrate_bps));
    }
}


void NimRTCEngine::on_tmmbr_received(std::uint32_t sender_ssrc,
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
    if (media_ssrc != 0 && media_ssrc != impl_->audio_state.audio_ssrc) {
        core::log::Logger::instance().debug(
            "engine[tmmbr]: inbound TMMBR names a foreign media source; ignored");
        return;
    }

    if (bitrate_bps == 0) {
        // "No limit" — nothing to apply.
        return;
    }

    if (impl_->xr.peer_tmmbr_limit_bps == 0 ||
        bitrate_bps < impl_->xr.peer_tmmbr_limit_bps) {
        impl_->xr.peer_tmmbr_limit_bps = bitrate_bps;
    }

    impl_->xr.tmmbr_peer_ssrc = sender_ssrc;
    ++impl_->xr.tmmbr_received;

    // A TMMBN is owed for every TMMBR we receive (RFC 5104 §4.2.2.2).
    impl_->xr.pending_tmmbn = true;

    core::log::Logger::instance().info(
        "engine[tmmbr]: inbound TMMBR, limit now " +
        std::to_string(impl_->xr.peer_tmmbr_limit_bps) + " bps");
}


// ---------------------------------------------------------------------------
// The peer's Receiver Reference Time report (RFC 3611 §4.4)
// ---------------------------------------------------------------------------

void NimRTCEngine::note_peer_reference_time(core::ByteSpan packet) noexcept {
    // The decode lives in the RtcpProcessor collaborator; the state it
    // remembers lands in `impl_->xr`.
    impl_->rtcp_processor.note_peer_reference_time(packet, impl_->xr);
}


// ---------------------------------------------------------------------------
// The observability accessors
// ---------------------------------------------------------------------------
std::uint32_t NimRTCEngine::peer_tmmbr_limit_bps() const noexcept {
    return impl_->xr.peer_tmmbr_limit_bps;
}

std::uint32_t NimRTCEngine::last_tmmbr_bps() const noexcept {
    return impl_->xr.last_tmmbr_bps;
}

std::uint64_t NimRTCEngine::tmmbr_sent_count() const noexcept {
    return impl_->xr.tmmbr_sent + impl_->xr.tmmbn_sent;
}

std::uint64_t NimRTCEngine::tmmbr_received_count() const noexcept {
    return impl_->xr.tmmbr_received;
}

std::uint64_t NimRTCEngine::xr_reports_sent_count() const noexcept {
    return impl_->xr.xr_reports_sent;
}

}  // namespace nimrtc::engine
