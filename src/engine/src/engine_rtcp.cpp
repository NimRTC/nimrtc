/**
 * @file src/engine/src/engine_rtcp.cpp
 * @brief The engine's RTCP plane — the engine-side wiring.
 *
 * v1.2.0 (audio pipeline, WP-8; spec B-12 / B-13) originally owned the
 * RTCP receiver report for the inbound audio stream.  v1.2.0 (session
 * capability plan X2 / X4 / X5) owned the RTCP Extended Report and the
 * TMMBR / TMMBN plane in a second file, `engine_rtcp_xr.cpp`.
 *
 * v1.4 plan A3 moved the *behaviour* into `detail::RtcpProcessor`
 * (`rtcp_processor.hpp` / `rtcp_processor.cpp`), which now owns the
 * whole RTCP plane: the parsing, the Sender Report, the Receiver
 * Report, the Extended Report and the feedback loop.  With the
 * behaviour gone, `engine_rtcp_xr.cpp` had nothing left that was not
 * already here, so it was folded into this file: the RTCP plane now
 * has **one** engine-side owner, not two.
 *
 * What is left here is the *wiring*: installing the plane's outbound
 * sink, its SRTCP protector, its clock and its downstream consumers;
 * the **engine-level gates** that only the engine can evaluate (the
 * feature switches, the ICE-connected gate, the bandwidth estimate the
 * TMMBR reports); forwarding the engine's inbound packet bookkeeping
 * into it; and the observability accessors the public header declares.
 *
 * ## The two things this file used to own
 *
 *   1. `note_inbound_audio_packet()` — the *sequence* bookkeeping of
 *      the inbound audio stream (RFC 3550 Appendix A.1): the extended
 *      highest sequence number, the cumulative loss and the
 *      interarrival jitter (RFC 3550 §6.4.1).  This is now the
 *      collaborator's state, because only the RTCP plane ever read it.
 *
 *   2. `maybe_send_receiver_report()` — the report itself, sent
 *      through the same SRTCP path as every other RTCP packet the
 *      engine emits.  Also the collaborator's now.
 */
#include "engine_impl.hpp"
#include "engine_rtcp_adapters.hpp"

namespace nimrtc::engine {

// ---------------------------------------------------------------------------
// The wiring
// ---------------------------------------------------------------------------

void NimRTCEngine::install_rtcp_plane() noexcept {
    // ---- The outbound sink --------------------------------------------
    //
    // The plane's finished (already protected) RTCP packet goes to the
    // transport.  The engine owns the transport; the plane does not
    // know what a transport is.
    impl_->rtcp.set_sink([this](std::uint32_t /*ssrc*/,
                                 core::ByteSpan packet) noexcept -> bool {
        if (!ice_t_) return false;
        plugins::BufferView bv{packet.data(), packet.size()};
        return ice_t_->send(bv, {}) == plugins::kOk;
    });

    // ---- The SRTCP protector (RFC 3711 §3.4) --------------------------
    //
    // RTCP leaves under a *different* crypto context than SRTP, so
    // `protect_rtp()` would produce a packet the peer's
    // `unprotect_rtcp()` rejects — and the report would vanish
    // silently.  The protector is therefore its own seam.
    impl_->rtcp.set_protector(
        [this](std::uint32_t ssrc, core::ByteSpan in,
               core::ByteBuffer& out) noexcept -> bool {
            if (!impl_->security.srtp_installed || !impl_->srtp) {
                // SRTP is not keyed yet: the packet goes out in the
                // clear, which is what the pre-v1.4 code did too (the
                // protector is simply not installed).
                out.assign(in.begin(), in.end());
                return true;
            }
            auto* sess = impl_->srtp->get_session(ssrc, /*outgoing=*/true);
            if (!sess) return false;   // keyed but no session — skip.
            auto r = sess->protect_rtcp(in);
            if (!r) return false;
            out.assign(r.value().begin(), r.value().end());
            return true;
        });

    // ---- The clock ----------------------------------------------------
    //
    // The report cadence, the DLSR field and the XR timestamps are all
    // functions of the engine's monotonic clock.
    impl_->rtcp.set_clock([]() noexcept -> std::int64_t {
        return detail::steady_now_us();
    });

    // ---- The downstream consumers -------------------------------------
    //
    // The net-feedback collector and the XR consumer are plugin seams;
    // the adapters present them through the plane's narrow interfaces.
    impl_->rtcp_adapters.net_feedback.attach(net_feedback_.get());
    impl_->rtcp.set_net_feedback(&impl_->rtcp_adapters.net_feedback);

    impl_->rtcp_adapters.xr_report.attach(xr_report_.get());
    impl_->rtcp.set_xr_report(&impl_->rtcp_adapters.xr_report);

    // The key-frame request is the engine's answer to a PLI / FIR.
    impl_->rtcp_adapters.keyframe.attach(
        this,
        [](void* self) noexcept {
            static_cast<NimRTCEngine*>(self)->notify_video_keyframe_requested();
        });
    impl_->rtcp.set_video_feedback(&impl_->rtcp_adapters.keyframe);
}

// ---------------------------------------------------------------------------
// The outbound path (a message built elsewhere)
// ---------------------------------------------------------------------------

bool NimRTCEngine::send_rtcp_packet(std::uint32_t ssrc,
                                     const core::ByteBuffer& bytes) noexcept {
    // The plane owns the SRTCP protection and the transport hop; the
    // *vocabulary* of the message built by the caller is its own.
    return impl_->rtcp.send_raw_rtcp(ssrc, bytes);
}

std::uint32_t NimRTCEngine::rtcp_reporter_ssrc() noexcept {
    // Our own SSRC as the originator of the RTCP reports (RFC 3550
    // §6.1).  It is the *same* SSRC the receiver report uses: both
    // identify us as the party making the statement.  The media SSRCs
    // identify the streams, not the reporter.
    return impl_->rtcp.reporter_ssrc();
}

// ---------------------------------------------------------------------------
// The inbound audio packet (RFC 3550 Appendix A.1)
// ---------------------------------------------------------------------------

void NimRTCEngine::note_inbound_audio_packet(std::uint32_t ssrc,
                                              std::uint16_t seq,
                                              std::uint32_t rtp_timestamp,
                                              std::int64_t arrival_us) noexcept {
    // The clock rate is the negotiated one (48 kHz for Opus); the RTCP
    // plane needs it to turn the arrival instant into the media clock's
    // units (RFC 3550 A.1 — the jitter is an EWMA of the transit-time
    // differences, and a transit time mixes the two clocks).
    const std::uint32_t clock_rate =
        config_.audio_codec.clock_rate != 0
            ? static_cast<std::uint32_t>(config_.audio_codec.clock_rate)
            : 48000u;

    impl_->rtcp.note_inbound_audio_packet(ssrc, seq, rtp_timestamp,
                                           arrival_us, clock_rate);
}


// ---------------------------------------------------------------------------
// The per-source inbound accounting (plan Track S / S2)
// ---------------------------------------------------------------------------
//
// The flat `Stats` counters mix every inbound stream into one set of
// numbers.  That is the right shape for a single peer stream and the
// wrong one for anything else: a peer that sends **simulcast**
// (RFC 5956 — several encodings of the same picture on different
// SSRCs) puts three different qualities into one counter, and a host
// that wants "how many packets arrived on SSRC X" — the question a
// loss investigation actually asks — has no way to ask it.
//
// The SSRC is the only thing on the wire that identifies a *source*.
// The payload type says how to *decode* a packet, not who sent it.
//
// This function is the single place that counts an inbound packet
// against its source.  The packet is counted here rather than in the
// pipelines because the engine sees every inbound packet on the RTP
// path, whatever the plane it is routed to.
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
    impl_->rtcp.maybe_send_receiver_report();
}


// ---------------------------------------------------------------------------
// The extended report (RFC 3611 §4.4 / §4.5)
// ---------------------------------------------------------------------------
//
// v1.2.0 (session capability plan X2 / X4 / X5) owned the outbound RTCP
// Extended Report and the TMMBR / TMMBN plane in `engine_rtcp_xr.cpp`.
// v1.4 plan A3 moved the *behaviour* into `detail::RtcpProcessor`; what
// is left here is the *engine-level* half — the things only the engine
// knows:
//
//   - the **feature gates** (`EngineConfig::rtcp_xr_enabled`,
//     `tmmbr_enabled`, `disable_tmmbr`);
//   - the **transport gate** (ICE connected);
//   - the **bandwidth estimate** the TMMBR reports (the BWE plugin);
//   - the **observability accessors** the public header declares.
//
// The three outbound messages:
//
//   1. `maybe_send_extended_report()` — the RFC 3611 extended report.
//      It carries the **Receiver Reference Time** block (BT = 4) that
//      stamps the sending instant, and the **DLRR** block (BT = 5) that
//      answers the peer's own Receiver Reference Time report (RFC 3611
//      §4.5).  The DLRR is only meaningful once the peer's report has
//      been received — before that there is nothing to answer.
//
//   2. `maybe_send_tmmbr()` — the RFC 5104 TMMBR, the "you may not
//      send me more than this" request.  The rate it reports is the
//      bandwidth estimate the engine is *currently* using, so the peer
//      throttles to a number we actually honour.
//
//   3. `flush_tmmbn()` — the RFC 5104 TMMBN, the answer to an inbound
//      TMMBR.  RFC 5104 §4.2.2.2 requires exactly one TMMBN per
//      batch of TMMBRs, and it must be sent even when the new tuple
//      is *not* accepted into the bounding set — that is what lets a
//      participant that missed the last TMMBR recover the state.
//
// They share one cadence (the RTCP interval) and one send path
// (SRTCP-protected RTCP over ICE), and — more importantly — they
// answer the same question from the two sides: "what bit rate is this
// session actually running at".  The XR report tells the peer what we
// *measured*; the TMMBR tells it what it *may send*.
//
// @see docs/plan/session-capability-plan.md (Track X)

void NimRTCEngine::maybe_send_extended_report() noexcept {
    // The feature is opt-in (`EngineConfig::rtcp_xr_enabled`).
    if (!config_.rtcp_xr_enabled) return;
    if (!ice_t_ || !is_ice_connected()) return;

    impl_->rtcp.maybe_send_extended_report();
}


// ---------------------------------------------------------------------------
// The TMMBR (RFC 5104 §4.2.1)
// ---------------------------------------------------------------------------

void NimRTCEngine::maybe_send_tmmbr() noexcept {
    // The feature is opt-in (EngineConfig::tmmbr_enabled), and
    // `disable_tmmbr` overrides it in either direction.
    if (!config_.tmmbr_enabled || config_.disable_tmmbr) return;
    if (!ice_t_ || !is_ice_connected()) return;

    // The rate we report is the rate we are *using*.  A TMMBR that
    // announces a limit the sender does not obey is worse than no
    // TMMBR at all — the peer would throttle to a number we are not
    // honouring (RFC 5104 §4.2.1.2).
    if (!bwe_) return;
    const std::uint32_t target_bps = bwe_->estimate().target_bitrate_bps;
    if (target_bps == 0) {
        // No estimate yet: the estimator has not heard from the
        // network.  Reporting "0" would tell the peer to stop sending
        // entirely, which is not what "no opinion" means.
        return;
    }

    impl_->rtcp.maybe_send_tmmbr(target_bps);
}


// ---------------------------------------------------------------------------
// The simulcast layer selection (r4-simulcast-negotiation)
// ---------------------------------------------------------------------------
//
// Two engine-private steps, both driven off the same BWE estimate the
// TMMBR path reads:
//
//   1. `ensure_simulcast_negotiation()` — the lazy one-time init of the
//      negotiation state, from `EngineConfig::video_encodings` and the
//      stream the host added.  It runs on the first send / tick that
//      needs it (the engine's own offer/answer cannot write the
//      restricted-id attributes yet — the SDP module round-trips them,
//      and the negotiation state is the engine's side of that contract).
//
//   2. `maybe_hint_simulcast_switch()` — the receive-side layer
//      selection: the current selection's band crossed (with the
//      hysteresis band) moves the selection one layer.  Switching is a
//      *state* change — the rid whose SSRC is decoded — so it never
//      touches the SDP and never waits for a renegotiation.
//
// The loopback coupling: the sender's full-rate set mirrors our own
// selection (the rid our answer would request).  In a real two-party
// session the answer's requested rid drives it; the single-engine tests
// this slice ships agree by construction.

void NimRTCEngine::ensure_simulcast_negotiation() noexcept {
    if (impl_ == nullptr) return;
    auto& n = impl_->video_state.simulcast;
    if (!config_.simulcast_enabled || n.enabled) return;

    // The simulcast stream is the one the host's extra encodings name.
    // It must have been added before the first send / tick.
    detail::VideoStream* stream = nullptr;
    for (const auto& entry : config_.video_encodings) {
        if (entry.rid.empty()) continue;
        stream = impl_->video_state.video_streams.find(entry.stream_id);
        if (stream != nullptr) break;
    }
    if (stream == nullptr) return;

    n.enabled = true;
    n.stream_id = stream->id;
    n.hysteresis_bps = config_.simulcast_hysteresis_bps;

    std::vector<detail::SimulcastLayerInput> inputs;
    for (const auto& enc : stream->encodings) {
        if (enc.rid.empty()) continue;
        n.offer_rids.push_back(enc.rid);
        inputs.push_back(
            detail::SimulcastLayerInput{enc.rid, enc.width, enc.height});
    }
    n.bands = detail::derive_simulcast_bands(inputs, config_.video_fps);

    // The initial selection: `simulcast_max_layer` names a rid; empty
    // means the highest layer (the last band, by construction).
    n.selected_rid = config_.simulcast_max_layer;
    bool known = false;
    for (const auto& b : n.bands) {
        if (b.rid == n.selected_rid) { known = true; break; }
    }
    if (!known) {
        n.selected_rid = n.bands.empty() ? std::string{}
                                         : n.bands.back().rid;
    }
    n.requested_rid = n.selected_rid;
    n.enabled_rids.assign(1, n.selected_rid);
}

void NimRTCEngine::maybe_hint_simulcast_switch() noexcept {
    if (!config_.simulcast_enabled) return;
    ensure_simulcast_negotiation();
    auto& n = impl_->video_state.simulcast;
    if (!n.enabled || n.bands.empty()) return;
    if (!bwe_) return;
    const std::uint32_t estimate = bwe_->estimate().target_bitrate_bps;
    if (estimate == 0) return;

    std::size_t current = 0;
    for (std::size_t i = 0; i < n.bands.size(); ++i) {
        if (n.bands[i].rid == n.selected_rid) { current = i; break; }
    }
    const std::size_t next = detail::decide_simulcast_switch(
        n.bands, current, estimate, n.hysteresis_bps);
    if (next == current) return;

    n.selected_rid = n.bands[next].rid;
    n.requested_rid = n.selected_rid;
    n.enabled_rids.assign(1, n.selected_rid);
}


// ---------------------------------------------------------------------------
// The TMMBN (RFC 5104 §4.2.2)
// ---------------------------------------------------------------------------

void NimRTCEngine::flush_tmmbn() noexcept {
    if (!ice_t_ || !is_ice_connected()) return;

    impl_->rtcp.flush_tmmbn();
}


// ---------------------------------------------------------------------------
// The observability accessors
// ---------------------------------------------------------------------------

std::uint32_t NimRTCEngine::peer_tmmbr_limit_bps() const noexcept {
    return impl_->rtcp.peer_tmmbr_limit_bps();
}

std::uint32_t NimRTCEngine::last_tmmbr_bps() const noexcept {
    return impl_->rtcp.last_tmmbr_bps();
}

std::uint64_t NimRTCEngine::tmmbr_sent_count() const noexcept {
    return impl_->rtcp.tmmbr_sent_count();
}

std::uint64_t NimRTCEngine::tmmbr_received_count() const noexcept {
    return impl_->rtcp.tmmbr_received_count();
}

std::uint64_t NimRTCEngine::xr_reports_sent_count() const noexcept {
    return impl_->rtcp.xr_reports_sent_count();
}

}  // namespace nimrtc::engine
