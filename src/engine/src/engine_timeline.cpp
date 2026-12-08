/**
 * @file src/engine/src/engine_timeline.cpp
 * @brief Engine Timeline plane (v1.1 R1). ADR-017 observe/handle path, Sender-Report emission, capture/skew accessors, ref_frame id <-> capture-ts map (T1/T2)..
 *
 * v1.1 R1 split of engine.cpp - mechanical move,
 * behaviour unchanged. Shares engine_impl.hpp.
 */
#include "engine_impl.hpp"

namespace nimrtc::engine {


void NimRTCEngine::maybe_send_sender_report() noexcept {
    // Cross-end timeline (ADR-017 §"Decision 5"). Gated so that with
    // `timeline_enabled = false` the engine emits *no* RTCP at all: the
    // flag must cost nothing on the wire when off.
    if (!config_.timeline_enabled || config_.sr_period_ms == 0) return;
    if (!ice_t_ || !is_ice_connected()) return;

    // The report itself lives in the RTCP collaborator (v1.4 plan A3);
    // the engine supplies the media position it describes:
    //
    //   - the *packet's* send instant (recorded when the packet was
    //     built and stamped with its abs-send-time, see
    //     `Impl::audio_last_send_unix_us`) — the report's NTP field
    //     describes *that* instant, not "now": the difference between
    //     them is up to a whole report period, and every receiver that
    //     reconstructs from the report inherits the gap;
    //   - the SSRC, the RTP timestamp and the counters of the stream.
    //
    // The collaborator owns the cadence check and the SRTCP protection.
    impl_->rtcp.maybe_send_sender_report(
        impl_->audio_state.audio_last_send_unix_us,
        impl_->audio_state.audio_ssrc,
        impl_->audio_state.audio_rtp_timestamp,
        impl_->audio_state.audio_packet_count,
        impl_->audio_state.audio_octet_count,
        static_cast<std::int64_t>(config_.sr_period_ms));
}


void NimRTCEngine::observe_timeline(const rtp::PacketView& pv) noexcept {
    // No negotiated id => the peer never advertised abs-send-time for its
    // sending direction, so there is no element to look for. Walking the
    // block to discover that on every packet would be wasted work, so
    // skip straight out.
    const std::uint16_t ext_id = impl_->timeline.remote_abs_send_time_id;
    if (ext_id == 0 || !pv.extension.has_value()) {
        return;
    }

    auto elem = rtp::find_extension_element(pv.extension->data,
                                            pv.extension->type,
                                            ext_id);
    if (!elem) {
        return;  // NotFound (peer sent no abs-send-time) or malformed.
    }
    const core::ByteSpan e = elem.value();
    if (e.size() < 3) {
        return;
    }

    // 24-bit big-endian sender send-instant counter, 65536 Hz.
    const std::uint32_t ast24 =
        (static_cast<std::uint32_t>(e[0]) << 16) |
        (static_cast<std::uint32_t>(e[1]) <<  8) |
         static_cast<std::uint32_t>(e[2]);

    // Two clocks, one instant: the monotonic reading is what the tracker
    // needs (it combines it with the monotonic origin to place our own
    // clock on the peer's wall-clock timeline), and the wall-clock
    // reading is what the one-way delay is computed from (arrival −
    // capture, both on the Unix timeline).  The wall-clock value is
    // derived from the monotonic one through the origin sampled at
    // open(), so the two never disagree by more than the sampling jitter.
    const std::int64_t steady_us = detail::steady_now_us();
    const std::int64_t unix_us = impl_->timeline.boot_epoch_offset_us + steady_us;

    // The 7-argument overload records the (rtp_ts, ast) observation itself
    // and refines the SR-based estimate per ADR-017 §"Decision 2". The
    // `true` is exact: we only reach this point after resolving the
    // negotiated element from the wire, so the packet really does carry it.
    // Without the flag the call would resolve to the 6-argument overload,
    // which ignores the field entirely — no observation recorded, no anchor
    // established, and the refinement silently dead.
    // clock_rate_hz = 0 => use the rate configured via set_ssrc_clock_rate()
    // for this SSRC (the engine wires that from the SDP rtpmap).
    //
    // The skew out-parameter is the inter-clock discrepancy in the
    // sense of RFC 3550 §8.1 (ADR-017 §"Decision 4").  It is only
    // meaningful when the engine set a monotonic origin — which it always
    // does at open() — so the value is captured and published rather than
    // discarded.
    std::int64_t skew_us = 0;
    auto cap = impl_->timeline.sr_tracker.capture_ts_us_for(
        pv.ssrc, pv.timestamp, ast24,
        /*has_abs_send_time=*/true,
        /*clock_rate_hz=*/0,
        steady_us,
        /*out_sender_recv_skew_us=*/&skew_us);
    if (!cap) {
        return;  // No SR for this SSRC yet, or the packet predates it.
    }

    impl_->timeline.capture_ts_us_by_ssrc[pv.ssrc] = *cap;
    impl_->timeline.arrival_us_by_ssrc[pv.ssrc]    = unix_us;
    impl_->timeline.skew_us_by_ssrc[pv.ssrc]       = skew_us;
    impl_->timeline.last_capture_us                = *cap;
    impl_->timeline.last_arrival_us                = unix_us;
    impl_->timeline.last_skew_us                   = skew_us;
}


void NimRTCEngine::observe_rtp_stream_id(const rtp::PacketView& pv) noexcept {
    // The peer's extension id: 0 means the peer never advertised the
    // RTP Stream Identifier, so there is nothing to look for.
    const std::uint16_t ext_id =
        impl_->video_state.remote_rid_ext_id.load(std::memory_order_acquire);
    if (ext_id == 0 || !pv.extension.has_value()) {
        return;
    }

    // An SSRC whose rid is already known never walks the block again:
    // the rid of a stream does not change (RFC 8852 §3 scopes the value
    // by source identifier and media session, not per packet).
    auto it = impl_->video_state.inbound_rid_by_ssrc.find(pv.ssrc);
    if (it != impl_->video_state.inbound_rid_by_ssrc.end()) {
        return;
    }

    auto elem = rtp::find_extension_element(pv.extension->data,
                                            pv.extension->type,
                                            ext_id);
    if (!elem) {
        return;  // NotFound (the peer sent no stream id) or malformed.
    }

    // The payload is the rid itself: ASCII encoded and *not* null
    // terminated (RFC 8852 §3.3).  RFC 8852 §3 constrains the value to
    // alphanumerics, and the one-byte header form caps the element data
    // at 16 bytes (RFC 8285 §4.2) — the same limit the RFC 8851 §10
    // rid grammar implies.
    const core::ByteSpan e = elem.value();
    if (e.empty() || e.size() > rtp::kRtpStreamIdMaxLen) {
        return;
    }
    // Only alphanumerics are accepted (RFC 8852 §3: "the only allowed
    // byte values for these IDs are decimal 48 through 57, 65 through 90,
    // and 97 through 122").  A value with anything else in it is not a
    // stream id, and recording it would put a non-rid into the stats.
    for (const std::uint8_t c : e) {
        const bool alnum = (c >= '0' && c <= '9') ||
                           (c >= 'A' && c <= 'Z') ||
                           (c >= 'a' && c <= 'z');
        if (!alnum) return;
    }

    const std::string rid(reinterpret_cast<const char*>(e.data()), e.size());
    impl_->video_state.inbound_rid_by_ssrc.emplace(pv.ssrc, rid);
    impl_->video_state.inbound_rids.push_back(rid);
    core::log::Logger::instance().info(
        "engine[simulcast]: ssrc " + std::to_string(pv.ssrc) +
        " carries the stream id '" + rid + "'");
}


void NimRTCEngine::handle_rtp(const rtp::PacketView& pv) noexcept {
    // ---- The RTP Stream Identifier (RFC 8852 §3.3) ----------------------
    //
    // RFC 8853 §5.5: the simulcast layers are related on the RTP level
    // *only* through this element — the `a=rid` / `a=simulcast` lines
    // name the layers, but the packet says which layer it belongs to.
    //
    // The observation is cheap and bounded: the element is looked for
    // once per SSRC, and after that the SSRC's rid is known and the
    // lookup is skipped.  (The per-SSRC map is the gate: an SSRC that
    // is already mapped never walks the extension block again.)
    //
    // The extension id is the one the *peer* advertised (RFC 5285 §6
    // negotiates it per direction); 0 means it was never negotiated, and
    // then there is nothing to look for.
    observe_rtp_stream_id(pv);

    // ---- Cross-end timeline capture reconstruction (ADR-017) -----------
    //
    // Runs before the media demux below and independently of it: both the
    // audio and the video path need the reconstructed capture instant,
    // and neither knows about the seam. Doing it here means a host that
    // only pulls RTP (no decoded frames) still gets timestamps.
    if (config_.timeline_enabled) {
        // Pin this SSRC's media clock rate before anything can ask the
        // tracker for a capture instant — the reconstruction depends on
        // it, and the tracker has no way to learn it from the wire.
        //
        // The rate is a property of the codec the *peer* sends with, so
        // the peer's own `a=rtpmap:` line is the authoritative source
        // (RFC 3550 §6.4.1: the Sender Report does not carry it).  It
        // was collected in `process_remote_sdp()` into
        // `remote_clock_rate_hz`; the fallbacks below only apply when
        // the peer did not declare the payload type.
        //
        // `SenderReportTracker` falls back to 90 kHz when an SSRC has no
        // configured rate, which is correct for video (RFC 6184 H.264) and
        // ~2x wrong for Opus at 48 kHz — the reconstructed capture instant
        // would drift by 87.5% of the media duration.
        //
        // The gate is an explicit per-SSRC set rather than `state_for()`: the
        // tracker returns nullopt until the first SR arrives, so using it here
        // would re-enter this branch on every packet for the whole pre-SR
        // window — the exact hot path this is trying to stay off. The set also
        // keeps a second SSRC on the same PT (RFC 5956 simulcast) on its own
        // entry, so each gets configured once.
        std::uint32_t clock_rate = 0;
        {
            // The negotiated video payload type (C9 / C11) is the one
            // the peer actually sends video on; the locally configured
            // number is only the fallback for a host that never
            // negotiated.
            const std::uint8_t negotiated_vpt =
                impl_->video_state.negotiated_video_pt.load(std::memory_order_relaxed);
            const std::uint8_t local_video_pt =
                impl_->video_state.video_payload_type != 0
                    ? impl_->video_state.video_payload_type
                    : config_.video_receiver_tuning.payload_type;
            auto rit = impl_->timeline.remote_clock_rate_hz.find(pv.payload_type);
            if (rit != impl_->timeline.remote_clock_rate_hz.end()) {
                clock_rate = rit->second;
            } else if (pv.payload_type == local_video_pt ||
                       (negotiated_vpt != 0 && pv.payload_type == negotiated_vpt)) {
                clock_rate = 90000;                    // RFC 6184 §5.6 H.264
            } else {
                clock_rate = config_.audio_codec.clock_rate;  // 48 kHz for Opus
            }
        }
        if (clock_rate != 0 &&
            impl_->timeline.clock_rate_pinned_ssrcs.insert(pv.ssrc).second) {
            impl_->timeline.sr_tracker.set_ssrc_clock_rate(pv.ssrc, clock_rate);
        }

        // The abs-send-time refinement only applies when the peer actually
        // negotiated the extension; `observe_timeline()` re-checks that and
        // returns immediately when it did not.
        observe_timeline(pv);
    }

    // ---- DTMF (RFC 4733) -------------------------------------------------
    //
    // A telephone-event payload is *not* audio: it is a four-byte event
    // header that rides on the audio m-line (RFC 4733 §2.1).  It
    // therefore has an exit of its own, next to the audio routing
    // table (the session capability plan, D1) — handing it to an
    // `IAudioDecoder` would push four bytes of event header into an
    // Opus decoder.
    //
    // The branch sits *before* the unknown-payload-type check, and that
    // placement is the whole of decision D4:
    //
    //   * DTMF negotiated — the payload is decoded and reported to the
    //     host, and it is *not* counted as an unknown audio payload
    //     type;
    //   * DTMF not negotiated — the payload type is in no routing table,
    //     so the check below counts it as unknown and drops it, exactly
    //     as it did before DTMF existed.
    //
    // The packet is still *noted* as a received packet of the audio
    // stream: RFC 4733 §2.1 puts the event packets in the audio
    // stream's sequence space, so skipping them in the bookkeeping
    // would report the key presses as lost audio.
    if (impl_->audio_state.pt_routing_active && negotiated_dtmf_pt_ != 0 &&
        pv.payload_type == negotiated_dtmf_pt_) {
        const auto dtmf_recv_ts_us = plugins::TimestampUs{
            static_cast<std::int64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(
                    core::SteadyClock::now().time_since_epoch()).count())};
        // Plan Track S / S2: a telephone-event packet rides on the
        // audio source's sequence space (RFC 4733 §2.1), so it counts
        // against that source like any other audio packet.
        note_inbound_packet(pv.ssrc, pv.payload_type, pv.raw.size(), "audio");
        note_inbound_audio_packet(pv.ssrc, pv.seq, pv.timestamp,
                                  dtmf_recv_ts_us);
        handle_dtmf_payload(pv.ssrc, pv.payload);
        return;
    }

    // ---- Payload-type routing (B-4) --------------------------------------
    //
    // The routing table comes from the peer's SDP: only the payload
    // types the peer declared on the matching m-line are ours.  A
    // payload type in neither table is an anomaly — it is counted and
    // dropped with `kAudioPayloadTypeUnknown`, never decoded.  The old
    // rule ("anything that is not the video payload type is audio")
    // pushed telephone-event, RED and unsupported-codec packets into
    // the audio pipeline (defect F-8).
    //
    // Before a remote description has been processed the table is empty
    // and the demux keeps its historical behaviour, so a host that
    // drives the engine without an SDP exchange — the test seams, the
    // loopback harness — is unaffected.
    bool route_to_video = false;
    bool route_to_audio = false;

    // ---- The RFC 4588 retransmission stream (v1.3 plan Q3) ------------
    //
    // A retransmission arrives on the *retransmission* payload type,
    // with the retransmission stream's own sequence number, and its
    // payload is the two-octet OSN header followed by the original
    // packet's payload (RFC 4588 §4.1).
    //
    // It must NOT reach the decoder: the decoder expects a codec
    // payload, and an OSN header in front of it would decode to
    // garbage.  It must reach the *unwrapper*, which restores the
    // original's sequence number and puts the payload back where it
    // belongs.
    //
    // The branch sits *before* the routing table check, because the
    // retransmission payload type is a payload type the peer declared
    // on the video m-line — the table has it, but the *meaning* of a
    // packet on it is different.
    //
    // Two conditions have to hold:
    //
    //   * the payload type is the negotiated retransmission one; and
    //   * the SSRC is the peer's retransmission SSRC — when the peer
    //     advertised one (RFC 5576 §4.2).  A peer that multiplexes its
    //     retransmissions onto the media SSRC sends them on the media
    //     SSRC, and then the payload type alone decides.
    if (impl_->video_state.rtx_negotiated &&
        impl_->video_state.rtx_payload_type != 0 &&
        pv.payload_type == impl_->video_state.rtx_payload_type &&
        video_receiver_ && !impl_->video_state.video_rx_disabled) {
        const std::uint32_t remote_rtx_ssrc = impl_->video_state.remote_rtx_ssrc;
        const bool ssrc_ok = (remote_rtx_ssrc == 0) || (pv.ssrc == remote_rtx_ssrc);

        if (ssrc_ok) {
            plugins::VideoRtpPacket vp;
            vp.ssrc          = pv.ssrc;
            vp.seq           = pv.seq;
            vp.rtp_timestamp = pv.timestamp;
            vp.payload_type  = pv.payload_type;
            vp.marker        = pv.marker;
            vp.recv_ts_us    = plugins::TimestampUs{
                static_cast<std::int64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(
                        core::SteadyClock::now().time_since_epoch()).count())};
            vp.payload       = pv.payload;

            const plugins::Status rc =
                video_receiver_->push_rtp_rtx(vp, vp.recv_ts_us);
            if (rc == plugins::kOk) {
                ++impl_->video_state.rtx_packets_received;
                // The retransmission lands in the frame it belongs to, so
                // the tick has to run — the frame may now be complete.
                video_receiver_->tick(vp.recv_ts_us);
                return;
            }
            // A malformed retransmission (a payload too short to carry
            // the OSN header) is counted by the receiver and dropped
            // here.  It is NOT an unknown payload type: the payload type
            // is one we negotiated, so the "unknown" bookkeeping below
            // would be a lie.
            core::log::Logger::instance().warn(
                "engine[rtx]: a retransmission packet could not be unwrapped");
            return;
        }
    }

    if (impl_->audio_state.pt_routing_active) {
        route_to_audio = impl_->audio_state.negotiated_audio_pt != 0 &&
                         pv.payload_type == impl_->audio_state.negotiated_audio_pt;
        // Video: only the *negotiated* payload type may reach the video
        // pipeline.  The old rule — "any payload type the peer declared
        // on its video m-line" — let a peer send VP8 on a payload type
        // we never agreed to have it decoded as H.264 (C11).  When no
        // description exchange happened the historical rule still
        // applies, so a host that drives the engine without SDP is
        // unaffected.
        const std::uint8_t negotiated_vpt =
            impl_->video_state.negotiated_video_pt.load(std::memory_order_relaxed);
        route_to_video = video_receiver_ && !impl_->video_state.video_rx_disabled &&
                         (negotiated_vpt != 0
                              ? pv.payload_type == negotiated_vpt
                              : impl_->video_state.video_pt_routes.count(pv.payload_type) > 0);
        if (!route_to_audio && !route_to_video) {
            ++impl_->audio_state.audio_pt_unknown_count;
            // Spec Part D: per-packet errors are counted but not
            // reported individually — the first occurrence and every
            // 50th one are.  Reporting each drop would flood the host
            // when a peer keeps sending a stream we never negotiated.
            if (impl_->audio_state.audio_pt_unknown_count == 1 ||
                impl_->audio_state.audio_pt_unknown_count %
                    detail::kAudioPayloadTypeReportInterval == 0) {
                if (on_error_) {
                    on_error_(core::kAudioPayloadTypeUnknown,
                              "inbound RTP payload type " +
                              std::to_string(pv.payload_type) +
                              " is not in the negotiated routing table");
                }
            }
            return;
        }
    } else {
        const std::uint8_t negotiated_vpt =
            impl_->video_state.negotiated_video_pt.load(std::memory_order_relaxed);
        const std::uint8_t local_video_pt =
            impl_->video_state.video_payload_type != 0
                ? impl_->video_state.video_payload_type
                : config_.video_receiver_tuning.payload_type;
        route_to_video = video_receiver_ &&
                         (pv.payload_type == local_video_pt ||
                          (negotiated_vpt != 0 &&
                           pv.payload_type == negotiated_vpt));
        route_to_audio = !route_to_video;
    }

    if (route_to_video) {
        // Remember the peer's video SSRC: the NACK / PLI we send must
        // name the media source it is about (RFC 4585 §6.2.1).  The peer
        // picks its own SSRC, so it can only be learned from the wire.
        impl_->video_state.remote_video_ssrc_ = pv.ssrc;

        // Plan Track S / S2: the per-source inbound accounting.  The
        // packet is counted against the SSRC it arrived on, so a host
        // can tell one source from another (simulcast, RFC 5956).
        note_inbound_packet(pv.ssrc, pv.payload_type,
                            pv.raw.size(), "video");

        plugins::VideoRtpPacket vp;
        vp.ssrc          = pv.ssrc;
        vp.seq           = pv.seq;
        vp.rtp_timestamp = pv.timestamp;
        vp.payload_type  = pv.payload_type;
        vp.marker        = pv.marker;
        vp.recv_ts_us    = plugins::TimestampUs{
            static_cast<std::int64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(
                    core::SteadyClock::now().time_since_epoch()).count())};
        // BufferView = core::ByteSpan = std::span<const uint8_t>
        vp.payload       = pv.payload;
        video_receiver_->push_rtp(vp, vp.recv_ts_us);
        video_receiver_->tick(vp.recv_ts_us);
        return;
    }

    // ---- Audio path (v1.2.0, audio pipeline WP-7) -----------------------
    //
    // The engine owns neither a jitter buffer nor a decoder: the whole
    // receive pipeline is a *plugin* (spec B-2 / B-11), so the inbound
    // packet goes straight into it and the decoded frames come back
    // through the frame callback.
    //
    // The old path pushed the packet into an engine-owned
    // `jb::JitterBuffer` and then reinterpreted the RTP payload as raw
    // float PCM — it never decoded anything (defect F-1: "the receive
    // path has no decoding at all").  What the host receives now is the
    // *decoded* signal, which is also what the 3A render reference must
    // be (spec A-10).
    if (!audio_receiver_ || impl_->audio_state.audio_rx_disabled) {
        // The audio track is off: either the host disabled it
        // (`audio_receiver_name == ""`), the negotiation found nothing
        // decodable, or the pipeline could not be created (a hard error
        // that was already reported through `on_error_`).  The packets
        // are counted and dropped — they are never decoded.
        ++impl_->audio_state.audio_rx_dropped_packets;
        // Plan Track S / S2: the packet still counts against its
        // source.  A host asking "did anything arrive on this SSRC?"
        // deserves the truth even when the track is muted.
        note_inbound_packet(pv.ssrc, pv.payload_type,
                            pv.raw.size(), "audio");
        return;
    }

    const auto recv_ts_us = plugins::TimestampUs{
        static_cast<std::int64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                core::SteadyClock::now().time_since_epoch()).count())};

    // Plan Track S / S2: the per-source inbound accounting, before the
    // packet is handed to the pipeline.
    note_inbound_packet(pv.ssrc, pv.payload_type, pv.raw.size(), "audio");

    // The RTCP receiver report needs the *sequence* bookkeeping of the
    // inbound audio stream (RFC 3550 §6.4.2) — the extended highest
    // sequence number, the cumulative loss and the interarrival
    // jitter.  The pipeline counts packets but does not track the
    // sequence numbers, so the engine does that here (spec B-12).
    note_inbound_audio_packet(pv.ssrc, pv.seq, pv.timestamp, recv_ts_us);

    // The per-stream entry (plan Track S / S4): the engine sees every
    // inbound packet on the audio path, so it counts them where it
    // routes them.  The encoding name comes from the negotiated routing
    // table, so the entry names the encoding the payload type maps to.
    {
        std::string encoding = config_.audio_codec.encoding;
        std::uint32_t clock_rate = config_.audio_codec.clock_rate;
        std::uint8_t channels = config_.audio_codec.channels;
        const auto route = impl_->audio_state.audio_pt_routes.find(pv.payload_type);
        if (route != impl_->audio_state.audio_pt_routes.end()) {
            encoding   = route->second.encoding;
            clock_rate = route->second.clock_rate != 0
                             ? route->second.clock_rate : clock_rate;
            channels   = route->second.channels != 0
                             ? route->second.channels : channels;
        }
        // The byte figure is the *whole* packet on the wire (header +
        // payload), because that is what the host's bandwidth arithmetic
        // needs.
        impl_->audio_state.audio_streams.note_inbound_packet(
            pv.ssrc, pv.payload_type, pv.raw.size(), encoding);
        auto& src = impl_->audio_state.audio_streams.source_for(pv.ssrc);
        src.clock_rate_hz = clock_rate;
        src.channels = channels;
    }

    audio_receiver_->push(pv.payload.data(), pv.payload.size(),
                          pv.timestamp, pv.seq, pv.ssrc, recv_ts_us);
    // The pipeline is clock-driven (spec A-1): pushing the packet only
    // fills the jitter buffer; the playout happens on `tick()`.  We tick
    // here as well so a host that only receives packets (no tick loop)
    // still gets audio, and so the pipeline's playout clock advances in
    // step with the arrival of the media.
    audio_receiver_->tick(recv_ts_us);
}


// -----------------------------------------------------------------------------
// Ref-frame timeline map (v1.1 T1/T2, UNSTABLE)
// -----------------------------------------------------------------------------
//
// Local frame-id <-> capture-ts registry. ref_frame id == frame_seq
// (reusing the STABLE field avoids any ABI break on VideoSourceFrame).
// Same benign single-threaded pattern as the ADR-017 accessors above.

void NimRTCEngine::record_video_ref_frame(std::uint64_t ref_frame_id,
                                          std::int64_t capture_ts_us) noexcept {
    // The table owns the eviction policy: it is bounded, so when the
    // registry is full the oldest id falls out to make room for the
    // newest one.  Recording an id that is already present refreshes it
    // in place (last-writer-wins, insertion order unchanged).
    impl_->video_state.ref_frames.record(ref_frame_id, capture_ts_us);
}


std::optional<std::int64_t> NimRTCEngine::ref_frame_to_capture_ts(
   std::uint64_t ref_frame_id) const noexcept {
    if (impl_ == nullptr) return std::nullopt;
    std::int64_t capture_ts_us = 0;
    if (!impl_->video_state.ref_frames.lookup(ref_frame_id, capture_ts_us)) {
        return std::nullopt;
    }
    return capture_ts_us;
}


std::optional<std::uint64_t> NimRTCEngine::capture_ts_to_ref_frame(
    std::int64_t capture_ts_us) const noexcept {
    if (impl_ == nullptr) return std::nullopt;
    // The registry used to be a `std::map`, so a timestamp shared by
    // several ids resolved to the *smallest* id.  The table is
    // unordered, so the smallest match is selected explicitly to keep
    // the observable behaviour identical.
    return impl_->video_state.ref_frames.find_smallest_with_timestamp(capture_ts_us);
}


std::optional<std::int64_t> NimRTCEngine::data_message_frame_age_us(
    std::uint64_t ref_frame_id) const noexcept {
    const auto ts = ref_frame_to_capture_ts(ref_frame_id);
    if (!ts.has_value()) return std::nullopt;
    const std::int64_t now_us = static_cast<std::int64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            core::SteadyClock::now().time_since_epoch()).count());
    return now_us - *ts;
}


// -----------------------------------------------------------------------------
// Cross-end timeline (ADR-017)
// -----------------------------------------------------------------------------
//
// The engine side of the timeline seam. The reconstruction arithmetic is
// `nimrtc::rtp::SenderReportTracker`; what lives here is the wiring that
// feeds it (inbound RTCP SRs + inbound abs-send-time elements) and the
// read-only diagnostics the public API exposes.
//
// Note on thread safety: the transport callbacks that feed the tracker
// (`handle_inbound` / `handle_rtp`) are already serialised by the
// transport layer onto a single thread, so the tracker itself is only
// ever touched from that one thread. The read-only accessors below read
// the cached `last_*` fields without locking; they are the same benign
// racy-read pattern the rest of this file already uses for diagnostics
// (`stats()`, `last_open_rc()`), and every field they expose is a
// `std::optional<std::int64_t>` written as a single aligned store.
// -----------------------------------------------------------------------------
//
// Absent a negotiated `a=extmap` id for abs-send-time (peer never
// advertised it), the extension is not read and no capture instant is
// reconstructed — `remote_abs_send_time_id` stays 0 and every
// accessor returns `std::nullopt`. That is the correct pre-negotiation
// state, not an error.
// -----------------------------------------------------------------------------

std::uint16_t NimRTCEngine::abs_send_time_ext_id() const noexcept {
    return impl_->timeline.local_abs_send_time_id;
}


std::uint16_t NimRTCEngine::remote_abs_send_time_ext_id() const noexcept {
    return impl_->timeline.remote_abs_send_time_id;
}


std::optional<std::int64_t> NimRTCEngine::last_capture_ts_us() const noexcept {
    return impl_->timeline.last_capture_us;
}

std::optional<std::int64_t>

NimRTCEngine::capture_ts_us_for_ssrc(std::uint32_t ssrc) const noexcept {
    auto it = impl_->timeline.capture_ts_us_by_ssrc.find(ssrc);
    if (it != impl_->timeline.capture_ts_us_by_ssrc.end()) {
        return it->second;
    }
    return std::nullopt;
}


std::optional<std::int64_t> NimRTCEngine::last_one_way_delay_us() const noexcept {
    if (!impl_->timeline.last_capture_us || !impl_->timeline.last_arrival_us) {
        return std::nullopt;
    }
    // arrival − capture, i.e. elapsed time between the sender's capture
    // instant and our receipt of the packet. This is the sign that makes
    // the value usable as a latency budget: positive when the packet took
    // time to reach us, zero at the theoretical floor, negative only if
    // the two clocks disagree (which is itself worth surfacing).
    //
    // The previous order (capture − arrival) reported the negation, so a
    // 4 s transit came back as −4 s — a number no consumer of a latency
    // metric can act on.
    return *impl_->timeline.last_arrival_us - *impl_->timeline.last_capture_us;
}

std::optional<std::int64_t>

NimRTCEngine::last_sender_recv_skew_us() const noexcept {
    return impl_->timeline.last_skew_us;
}

std::optional<std::int64_t>

NimRTCEngine::sender_recv_skew_us_for_ssrc(std::uint32_t ssrc) const noexcept {
    auto it = impl_->timeline.skew_us_by_ssrc.find(ssrc);
    if (it != impl_->timeline.skew_us_by_ssrc.end()) {
        return it->second;
    }
    return std::nullopt;
}

}  // namespace nimrtc::engine
