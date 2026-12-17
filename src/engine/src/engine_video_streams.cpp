/**
 * @file src/engine/src/engine_video_streams.cpp
 * @brief The multi-stream video plane (remote-desktop plan H1 / H2 / H4).
 *
 * ## What this file is
 *
 * The engine used to hold **exactly one** of each video plugin
 * (`video_source_ / video_sink_ / video_receiver_ / video_sender_ /
 * video_codec_`).  A remote-desktop product needs more than one video
 * stream: the screen, the camera, and often a low-resolution thumbnail
 * of the screen.
 *
 * Plan H1 asks for a "stream set keyed by a stable stream id (SSRC +
 * mid)"; H2 asks that "each stream owns its own encoder, sender,
 * receiver, decoder and sink, resolved through the registry by id"; H4
 * asks that "the stats snapshot returns a **list** of per-stream
 * entries".
 *
 * ## The design: a hybrid, additive refactor
 *
 * The refactor is **incremental and revertible** (the plan's R-3 risk
 * row):
 *
 *   - the **default stream** (id `"default"`) keeps using the engine's
 *     own plugin members.  Those members are read by ~160 call sites
 *     across six translation units; migrating them into the set in one
 *     step would be a large, risky diff.
 *   - **every additional stream** owns its own plugin instances, which
 *     the set resolves through the registry exactly like the default
 *     stream does.
 *
 * The set therefore *tracks* every stream (the default one included) so
 * that iteration, statistics and routing have a single view, while the
 * default stream's plugins stay where they were.
 *
 * ## What is *not* here yet
 *
 * **H3 (simulcast) is deferred.**  The model leaves the room for it —
 * see the `VideoStream` doc comment in `video_stream_set.hpp` — but the
 * engine does not implement it: a stream carries exactly **one**
 * encoding today.  The thumbnail case the plan mentions is served by an
 * **independent low-resolution capture**, i.e. a second stream, which is
 * what this set supports.
 *
 * This file is PRIVATE: it is not installed and no public header
 * includes it (Layout Invariant 4).
 *
 * @see video_stream_set.hpp — the per-stream state.
 * @see docs/plan/remote-desktop-plan.md §Track H.
 */
#include "nimrtc/engine/engine.hpp"

#include "engine_impl.hpp"
#include "engine_video_params.hpp"
#include "engine_video_staging.hpp"
#include "video_stream_set.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <nimrtc/core/log.hpp>
#include <nimrtc/engine/pal/engine_plugin_resolver.hpp>

// ADR-025 Decision 4: the RTP packet building is concentrated in the
// `detail::RtpPacketizer` collaborator, so this file never names a
// concrete `rtp::` type.
#include "rtp_packetizer.hpp"

namespace nimrtc::engine {

namespace {

/** Size of the SRTP authentication tag (RFC 3711 §3.5 — the default
 *  AES_CM_128_HMAC_SHA1_80 profile appends a 10-byte tag).
 *
 *  Used as the capacity hint when acquiring an outbound packet buffer
 *  from the scheduler's pool, so the protected packet fits without a
 *  reallocation. */
constexpr std::size_t kSrtpAuthTagBytes = 10;

/** The FNV-1a hash of a string (64-bit).
 *
 *  The extra streams' SSRCs and payload types are derived from the
 *  stream id rather than handed out from a counter, so the *same* id
 *  always maps to the same wire identity — across a reconfiguration, and
 *  across two engines that were configured from the same profile.
 *
 *  The hash is not a cryptographic one: it only has to spread the ids
 *  over the SSRC space.  The collision check below turns a hash
 *  collision into a linear probe, so a collision can never produce two
 *  streams with the same identity. */
std::uint64_t fnv1a(std::string_view text) noexcept {
    std::uint64_t h = 1469598103934665603ull;
    for (const char c : text) {
        h ^= static_cast<std::uint64_t>(static_cast<unsigned char>(c));
        h *= 1099511628211ull;
    }
    return h;
}

/** The default stream's payload type — the *effective* one.
 *
 *  It is the negotiated number when the description exchange settled on
 *  one, and the locally resolved number otherwise. */
std::uint8_t default_payload_type(const detail::VideoState& vstate,
                                  std::uint8_t configured) noexcept {
    const std::uint8_t negotiated =
        vstate.negotiated_video_pt.load(std::memory_order_relaxed);
    if (negotiated != 0) return negotiated;
    if (vstate.video_payload_type != 0) return vstate.video_payload_type;
    return configured;
}

/** The average bitrate of a byte counter over a time window.
 *
 *  The per-stream bitrate is "bytes since the stream started, divided
 *  by the time since then".  It is well defined from the first frame
 *  on, and it needs no window buffer — which matters because the
 *  per-stream counters live in the stream itself, not in a shared
 *  statistics sink. */
std::uint32_t average_bitrate_bps(std::uint64_t bytes,
                                   std::int64_t elapsed_us) noexcept {
    if (elapsed_us <= 0) return 0;
    const std::uint64_t bits = bytes * 8ull;
    const std::uint64_t bps = bits / static_cast<std::uint64_t>(elapsed_us);
    return bps > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<std::uint32_t>(bps);
}

/** The average keyframe rate of a keyframe counter over a time window. */
std::uint32_t average_keyframe_rate_hz(std::uint64_t keyframes,
                                        std::int64_t elapsed_us) noexcept {
    if (elapsed_us <= 0) return 0;
    const std::uint64_t hz =
        keyframes * 1'000'000ull / static_cast<std::uint64_t>(elapsed_us);
    return hz > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<std::uint32_t>(hz);
}

/** Resolve and open one video encoder for a stream's codec (R3).
 *
 *  Shared by the primary encoding and every extra encoding: each
 *  encoding is an **independent encoder instance** (the plan's R3
 *  mechanism — "an encoding is an encoder instance plus a share").  The
 *  split slot is tried first; a host that registered only the deprecated
 *  combined factory falls back to it (the combined instance serves both
 *  directions). */
std::shared_ptr<plugins::IVideoEncoder> create_encoding_encoder(
    const std::string& codec_id, const plugins::VideoCodecConfig& cfg) noexcept {
    const auto* encoder_factory = pal::resolve_video_encoder(codec_id);
    std::shared_ptr<plugins::IVideoEncoder> encoder;
    if (encoder_factory != nullptr) {
        encoder.reset(encoder_factory->create_encoder(cfg));
        if (encoder && encoder->open() != plugins::kOk) {
            encoder->close();
            encoder.reset();
        }
    }
    if (!encoder) {
        const auto* combined_factory = pal::resolve_video_codec(codec_id);
        if (combined_factory != nullptr) {
            std::shared_ptr<plugins::IVideoCodec> combined{
                combined_factory->create(cfg)};
            if (combined) {
                if (combined->open() != plugins::kOk) {
                    combined->close();
                    combined.reset();
                } else {
                    encoder = combined;
                }
            }
        }
    }
    return encoder;
}

/** Find an encoding of a stream by its stable id (nullptr when none). */
detail::VideoEncoding* find_encoding(detail::VideoStream& stream,
                                     std::string_view encoding_id) noexcept {
    for (auto& enc : stream.encodings) {
        if (enc.id == encoding_id) return &enc;
    }
    return nullptr;
}

}  // namespace

// ---------------------------------------------------------------------------
// The stream views
// ---------------------------------------------------------------------------

NimRTCEngine::StreamView NimRTCEngine::default_stream_view() const noexcept {
    StreamView v;
    v.id           = std::string(detail::kDefaultVideoStreamId);
    v.ssrc         = config_.video_sender_tuning.ssrc;
    v.payload_type = impl_ != nullptr
        ? default_payload_type(impl_->video_state,
                               config_.video_sender_tuning.payload_type)
        : config_.video_sender_tuning.payload_type;
    v.mid          = impl_ != nullptr ? impl_->session_state.base_video_mid
                                      : std::string();
    v.codec_name   = config_.video_codec_name;
    v.backend_id   = impl_ != nullptr
        ? std::string{video_encoder_ ? video_encoder_->backend_id() : "unknown"}
        : std::string("unknown");
    v.codec      = video_codec_view_ ? video_codec_view_.get() : nullptr;
    v.sender     = video_sender_.get();
    v.receiver   = video_receiver_.get();
    v.sink       = video_sink_.get();
    v.source     = video_source_.get();
    v.controller = video_bitrate_controller_.get();
    return v;
}

bool NimRTCEngine::stream_view(std::string_view stream_id,
                               StreamView& out) const noexcept {
    if (impl_ == nullptr) return false;

    if (stream_id == detail::kDefaultVideoStreamId) {
        out = default_stream_view();
        return true;
    }

    const detail::VideoStream* s = impl_->video_state.video_streams.find(stream_id);
    if (s == nullptr) return false;

    out.id           = s->id;
    out.ssrc         = s->ssrc;
    out.payload_type = s->payload_type;
    out.mid          = s->mid;
    out.codec_name   = s->codec_name;
    out.backend_id   = s->backend_id;
    out.codec        = s->codec_view ? s->codec_view.get() : nullptr;
    out.sender       = s->sender;
    out.receiver     = s->receiver.get();
    out.sink         = s->sink.get();
    out.source       = s->source.get();
    out.controller   = s->controller.get();
    return true;
}

// ---------------------------------------------------------------------------
// The RTP send path (the per-stream packet callback)
// ---------------------------------------------------------------------------

void NimRTCEngine::wire_stream_sender(detail::VideoStream* s,
                                      detail::VideoEncoding* enc) noexcept {
    if (s == nullptr || enc == nullptr || !enc->sender) return;

    enc->sender->set_packet_callback(
        [this, s, enc](plugins::BufferView payload,
                       std::uint32_t rtp_ts,
                       std::uint16_t seq,
                       bool marker) {
            // ---- The DTLS gate -------------------------------------------
            //
            // The same gate the default stream's send path has (see
            // `send_video_rtp_packet()` in `engine_media.cpp`), and for
            // the same reason: ICE completes before DTLS, so without it
            // a per-stream sender ships the first frames of the session
            // as plaintext RTP, which pollutes the peer's sequence space
            // and makes the peer count frames it never saw as decoder
            // failures.
            //
            // A stack with no DTLS session at all (the raw-udp-arq
            // profile, the shell) sends plaintext media on purpose, so
            // only an *existing* DTLS session that has not reached
            // `Connected` blocks the send.
            auto d_gate = impl_->dtls.lock();
            if (d_gate && !d_gate->is_connected()) return;

            // Q5: the transport gate.  A per-stream video sender rides
            // the same 5-tuple as the audio and the default stream, so a
            // transport that refuses them refuses this too.
            update_ice_send_gate();
            if (impl_->session_state.ice_send_blocked.load(
                    std::memory_order_acquire)) return;

            detail::RtpPacketSpec spec;
            spec.ssrc         = enc->ssrc;
            spec.seq          = seq;
            spec.timestamp    = rtp_ts;
            spec.payload_type = enc->payload_type;
            spec.marker       = marker;

            // ---- The RTP Stream Identifier (RFC 8852 §3.3) --------------
            //
            // RFC 8853 §5.5 requires the simulcast layers to be related
            // on the RTP level through this identifier: the `a=rid` lines
            // name the layers, but only the element on the packet binds a
            // packet to one of them.  Without it the peer sees the layer
            // names and cannot tell which packets belong to which layer.
            //
            // The extension id is the one *we* advertised (RFC 5285 §6
            // negotiates it per direction), and 0 means it was never
            // negotiated — then the element is simply absent.
            if (!enc->rid.empty()) {
                spec.rid = enc->rid;
                spec.rid_ext_id = impl_->video_state.local_rid_ext_id.load(
                    std::memory_order_acquire);
            }

            // The abs-send-time extension (ADR-017) — the same seam the
            // default stream's callback stamps.
            if (config_.timeline_enabled) {
                const std::int64_t steady_us =
                    std::chrono::duration_cast<std::chrono::microseconds>(
                        core::SteadyClock::now().time_since_epoch()).count();
                if (impl_->timeline.local_abs_send_time_id != 0) {
                    spec.abs_send_time_ext_id = impl_->timeline.local_abs_send_time_id;
                    spec.abs_send_time_24mhz = detail::RtpPacketizer::encode_abs_send_time_24(
                        std::chrono::microseconds{steady_us},
                        impl_->timeline.boot_epoch_offset_us);
                }
            }

            spec.payload = core::ByteSpan(payload.data(), payload.size());

            const std::size_t built_size = detail::RtpPacketizer::compute_size(spec);
            if (enc->rtp_scratch.size() < built_size) {
                enc->rtp_scratch.resize(built_size);
            }
            const std::size_t built_written =
                detail::RtpPacketizer::build_into(spec, enc->rtp_scratch.data(),
                                                  enc->rtp_scratch.size());
            if (built_written == 0) return;

            std::vector<std::uint8_t>& rtp_pkt = enc->pkt_scratch;
            if (scheduler_) {
                rtp_pkt = scheduler_->acquire_packet_buffer(
                    built_written + kSrtpAuthTagBytes);
            }
            rtp_pkt.assign(enc->rtp_scratch.begin(),
                           enc->rtp_scratch.begin() +
                               static_cast<std::ptrdiff_t>(built_written));

            // ---- SRTP protect (per SSRC) ----------------------------------
            if (impl_->security.srtp_installed && impl_->srtp) {
                auto* sess = impl_->srtp->get_session(enc->ssrc,
                                                       /*outgoing=*/true);
                if (!sess) return;
                core::ByteSpan span(rtp_pkt.data(), rtp_pkt.size());
                auto enc_res = sess->protect_rtp(span, enc->ssrc, rtp_ts);
                if (!enc_res) return;
                rtp_pkt.assign(enc_res.value().data(),
                               enc_res.value().data() + enc_res.value().size());
            }

            // ---- The counters ---------------------------------------------
            // The encoding's own counters and the stream's aggregate both
            // advance: the single-encoding path *is* the list of length
            // one, so for it the two are the same number.
            ++enc->packets_sent;
            enc->bytes_sent += rtp_pkt.size();
            ++s->packets_sent;
            s->bytes_sent += rtp_pkt.size();

            // ---- Enqueue ----------------------------------------------------
            plugins::Priority prio = plugins::Priority::kVideo;
            if (marker && enc->keyframe_pending) {
                prio = plugins::Priority::kVideoKeyframe;
                enc->keyframe_pending = false;
            }
            if (scheduler_) {
                scheduler_->enqueue_owned(prio, std::move(rtp_pkt),
                                          plugins::Addr{});
            } else if (ice_t_) {
                plugins::BufferView bv{rtp_pkt.data(), rtp_pkt.size()};
                ice_t_->send(bv, {});
            }
        });
}

// ---------------------------------------------------------------------------
// H1 — creating and destroying a stream
// ---------------------------------------------------------------------------

bool NimRTCEngine::add_video_stream(std::string_view stream_id,
                                    std::string_view codec_name) noexcept {
    if (impl_ == nullptr) return false;
    if (stream_id.empty()) return false;

    // The default stream already exists (it is the engine's own plugin
    // members), so it cannot be "added" — but it *can* be addressed by
    // its id, and the call is idempotent rather than an error.
    if (stream_id == detail::kDefaultVideoStreamId) {
        return true;
    }

    auto& set = impl_->video_state.video_streams;
    if (set.find(stream_id) != nullptr) return false;   // already there

    const std::string codec_id =
        codec_name.empty() ? config_.video_codec_name : std::string(codec_name);
    if (codec_id.empty()) return false;

    // The codec seam is split (remote-desktop plan B1): the stream
    // resolves an *encoder* and a *decoder* factory, not the combined
    // one.  The encoder is the mandatory half — a stream that cannot
    // encode has no picture to send.
    //
    // The **combined fallback**: the split slots are additional, not
    // replacements.  A host that registered only the deprecated
    // combined factory (which the seam still promises to support) has
    // no split slot to resolve, so the stream falls back to it — and
    // the combined instance serves both directions, because
    // `IVideoCodec` derives from `IVideoEncoder` *and* `IVideoDecoder`.
    const auto* encoder_factory = pal::resolve_video_encoder(codec_id);
    const auto* combined_factory = pal::resolve_video_codec(codec_id);
    if (encoder_factory == nullptr && combined_factory == nullptr) {
        core::log::Logger::instance().error(
            "engine[video]: no video encoder plugin named '" + codec_id +
            "' — the stream was not created");
        return false;
    }

    // ---- The stream's own state ----------------------------------------
    auto stream = std::make_unique<detail::VideoStream>();
    stream->id           = std::string(stream_id);
    stream->codec_name   = codec_id;
    stream->codec_family = detail::codec_family_from_plugin_id(codec_id);
    stream->created_us   = detail::steady_now_us();

    // Remote-desktop plan D5: the profile may *declare* this stream's
    // share.  The declaration is the stream's starting weight, not a
    // lock — `set_video_stream_weight()` overrides it afterwards.
    //
    // A declaration for a stream the session never creates is inert (it
    // is not an error), and a stream the profile does not mention keeps
    // the default weight of 1 (an even split).
    {
        const auto declared = config_.video_stream_weights.find(
            std::string(stream_id));
        if (declared != config_.video_stream_weights.end()) {
            stream->weight = declared->second;
        }
    }

    // ---- The identity allocations ---------------------------------------
    //
    // The identity is derived from the *id* (a hash), not from a
    // counter: the same id always maps to the same SSRC / payload
    // type, so a reconfiguration does not renumber the streams and two
    // engines configured from the same profile agree on the wire
    // identity.  A hash collision is resolved by a linear probe, so two
    // streams can never share an identity.
    {
        const std::uint64_t h = fnv1a(stream_id);
        const std::uint32_t default_ssrc = config_.video_sender_tuning.ssrc;

        // ---- The SSRC ---------------------------------------------------
        std::uint32_t candidate =
            default_ssrc + 1u + static_cast<std::uint32_t>(h % 0xFFFFu);
        for (std::uint32_t probe = 0; probe < 0xFFFFu; ++probe) {
            if (candidate == 0) { ++candidate; continue; }   // SSRC 0 is reserved
            if (candidate != default_ssrc && !set.ssrc_in_use(candidate)) break;
            ++candidate;
        }
        stream->ssrc = candidate;

        // ---- The payload type -------------------------------------------
        //
        // The dynamic range is 96..127 (RFC 3551 §4.2).  The default
        // stream's payload type is outside it (H.264 is 102), so the
        // extra streams start above the *configured* number and are
        // clamped into the dynamic range.
        std::uint32_t pt = config_.video_sender_tuning.payload_type + 1u +
                           static_cast<std::uint32_t>((h >> 16) % 16u);
        if (pt < 96u) pt = 96u;
        if (pt > 127u) pt = 127u;
        for (std::uint32_t probe = 0; probe < 32u; ++probe) {
            const auto ptc = static_cast<std::uint8_t>(pt);
            if (ptc != default_payload_type(impl_->video_state,
                                            config_.video_sender_tuning.payload_type)
                && !set.payload_type_in_use(ptc)) {
                stream->payload_type = ptc;
                break;
            }
            pt = (pt >= 127u) ? 96u : (pt + 1u);
        }
        if (stream->payload_type == 0) {
            core::log::Logger::instance().error(
                "engine[video]: the dynamic payload-type range is "
                "exhausted — the stream was not created");
            return false;
        }
    }

    // ---- The stream's codec ---------------------------------------------
    {
        plugins::VideoCodecConfig cfg{};
        cfg.width  = config_.video_width;
        cfg.height = config_.video_height;
        cfg.fps    = config_.video_fps;
        cfg.bitrate_bps = config_.video_start_bitrate_bps > 0
                              ? config_.video_start_bitrate_bps
                              : 1'000'000;
        cfg.keyframe_interval = 60;
        cfg.pixel_format = plugins::VideoPixelFormat::kI420;
        cfg.codec = detail::codec_kind_of(stream->codec_family);
        cfg.payload_type = stream->payload_type;
        cfg.name = codec_id;

        // The codec seam is split (remote-desktop plan B1): the stream
        // owns an encoder and a decoder, not one combined object.
        //
        // The **combined fallback** keeps a host that registered only
        // the deprecated combined factory working: the combined instance
        // serves both directions (`IVideoCodec` derives from both
        // halves), and the two `shared_ptr`s below share one control
        // block over it.
        std::shared_ptr<plugins::IVideoEncoder> encoder;
        std::shared_ptr<plugins::IVideoDecoder> decoder;

        if (encoder_factory != nullptr) {
            encoder.reset(encoder_factory->create_encoder(cfg));
            if (encoder && encoder->open() != plugins::kOk) {
                encoder->close();
                encoder.reset();
            }
        }

        const auto* decoder_factory = pal::resolve_video_decoder(codec_id);
        if (decoder_factory != nullptr) {
            decoder.reset(decoder_factory->create_decoder(cfg));
            if (decoder && decoder->open() != plugins::kOk) {
                decoder->close();
                decoder.reset();
            }
        }

        if (!encoder && combined_factory != nullptr) {
            std::shared_ptr<plugins::IVideoCodec> combined{
                combined_factory->create(cfg)};
            if (combined) {
                if (combined->open() != plugins::kOk) {
                    core::log::Logger::instance().error(
                        "engine[video]: the codec plugin '" + codec_id +
                        "' could not be opened — the stream was not created");
                    return false;
                }
                encoder = combined;
                decoder = combined;
            }
        }

        if (!encoder) {
            core::log::Logger::instance().error(
                "engine[video]: no usable video encoder for '" + codec_id +
                "' — the stream was not created");
            return false;
        }

        stream->encoder = std::move(encoder);
        stream->decoder = std::move(decoder);

        // The borrowed combined view over the two halves.
        stream->codec_view = std::make_unique<plugins::VideoCodecView>(
            stream->encoder.get(), stream->decoder.get(), cfg);

        stream->codec_cfg = cfg;
        stream->backend_id = std::string{stream->encoder->backend_id()};
    }

    // ---- The stream's encoding list (R3 — the layering model) ------------
    //
    // The primary encoding (`encodings[0]`, id "default") owns the
    // stream's own SSRC / payload type and the encoder the stream
    // resolved above; its packetizer is the stream's RTP sender.  The
    // configured extra encodings (`EngineConfig::video_encodings`) join
    // the list, each with its own SSRC, payload type, encoder and
    // packetizer — so a multi-encoding stream emits one independent RTP
    // sequence per encoding (R3-1: an encoding does not share the
    // stream's SSRC).
    //
    // The single-encoding path *is* this list of length one; the
    // mirrors below (`stream->ssrc` / `payload_type` / `encoder` /
    // `sender`) read `encodings[0]`, so there is no separate
    // single-encoding state to drift.
    {
        // ---- The primary encoding ----------------------------------------
        detail::VideoEncoding primary;
        primary.id           = detail::kDefaultVideoStreamId;  // "default"
        primary.ssrc         = stream->ssrc;
        primary.payload_type = stream->payload_type;
        primary.width        = stream->codec_cfg.width;
        primary.height       = stream->codec_cfg.height;
        primary.encoder      = stream->encoder;  // the mirror shares it

        const auto* sender_factory =
            pal::resolve_video_sender(config_.video_sender_name);
        if (sender_factory != nullptr) {
            plugins::VideoSenderConfig cfg{};
            cfg.codec = detail::codec_kind_of(stream->codec_family);
            cfg.ssrc = stream->ssrc;
            cfg.payload_type = stream->payload_type;
            cfg.mtu = config_.video_sender_tuning.mtu;
            cfg.initial_seq = config_.video_sender_tuning.initial_seq;
            cfg.packetization_mode =
                plugins::VideoPacketizationMode::kNonInterleaved;

            plugins::IVideoSender* sender = sender_factory->create(cfg);
            if (sender != nullptr && sender->open() == plugins::kOk) {
                primary.sender.reset(sender);
                stream->sender_cfg = cfg;
            } else if (sender != nullptr) {
                sender->close();
                delete sender;
            }
        }
        stream->encodings.push_back(std::move(primary));

        // ---- The configured extra encodings ------------------------------
        const std::uint32_t default_ssrc = config_.video_sender_tuning.ssrc;
        const auto ssrc_taken = [&](std::uint32_t candidate) {
            if (candidate == default_ssrc || candidate == stream->ssrc) return true;
            if (set.ssrc_in_use(candidate)) return true;
            for (const auto& e : stream->encodings) {
                if (e.ssrc == candidate) return true;
            }
            return false;
        };
        const auto pt_taken = [&](std::uint8_t candidate) {
            if (candidate == default_payload_type(
                    impl_->video_state, config_.video_sender_tuning.payload_type)
                || candidate == stream->payload_type) return true;
            if (set.payload_type_in_use(candidate)) return true;
            for (const auto& e : stream->encodings) {
                if (e.payload_type == candidate) return true;
            }
            return false;
        };

        for (const auto& entry : config_.video_encodings) {
            if (entry.stream_id != stream_id) continue;

            detail::VideoEncoding enc;
            enc.id           = entry.encoding_id;
            enc.rid          = entry.rid;
            enc.width        = entry.width;
            enc.height       = entry.height;
            enc.target_share = entry.target_share;
            enc.resolution_floor = entry.encoding_resolution_floor;

            // The extra encoding's identity is derived from the stream id
            // and the encoding id (the same stable FNV-1a rule the stream
            // identity uses) and is linearly probed against every stream's
            // and every encoding's identity.
            const std::uint64_t h = fnv1a(
                std::string(stream_id) + "/" + entry.encoding_id);
            std::uint32_t candidate = default_ssrc + 1u +
                static_cast<std::uint32_t>(h % 0xFFFFu);
            for (std::uint32_t probe = 0; probe < 0xFFFFu; ++probe) {
                if (candidate == 0) { ++candidate; continue; }  // SSRC 0 reserved
                if (!ssrc_taken(candidate)) break;
                ++candidate;
            }
            enc.ssrc = candidate;

            std::uint32_t pt = config_.video_sender_tuning.payload_type + 1u +
                static_cast<std::uint32_t>((h >> 16) % 16u);
            if (pt < 96u) pt = 96u;
            if (pt > 127u) pt = 127u;
            for (std::uint32_t probe = 0; probe < 32u; ++probe) {
                const auto ptc = static_cast<std::uint8_t>(pt);
                if (!pt_taken(ptc)) {
                    enc.payload_type = ptc;
                    break;
                }
                pt = (pt >= 127u) ? 96u : (pt + 1u);
            }
            if (enc.payload_type == 0) continue;  // dynamic range is full

            // Each encoding is an independent encoder instance (the plan's
            // R3 mechanism — "an encoding is an encoder instance plus a
            // share"), fed by the host; the resolution comes from the
            // entry, the codec is the stream's.
            plugins::VideoCodecConfig ecfg = stream->codec_cfg;
            ecfg.width  = enc.width;
            ecfg.height = enc.height;
            ecfg.payload_type = enc.payload_type;
            enc.encoder = create_encoding_encoder(codec_id, ecfg);
            if (!enc.encoder) continue;  // no encoder for this codec

            if (sender_factory != nullptr) {
                plugins::VideoSenderConfig scfg{};
                scfg.codec = detail::codec_kind_of(stream->codec_family);
                scfg.ssrc = enc.ssrc;
                scfg.payload_type = enc.payload_type;
                scfg.mtu = config_.video_sender_tuning.mtu;
                scfg.initial_seq = config_.video_sender_tuning.initial_seq;
                scfg.packetization_mode =
                    plugins::VideoPacketizationMode::kNonInterleaved;
                plugins::IVideoSender* sender = sender_factory->create(scfg);
                if (sender != nullptr && sender->open() == plugins::kOk) {
                    enc.sender.reset(sender);
                } else if (sender != nullptr) {
                    sender->close();
                    delete sender;
                }
            }
            stream->encodings.push_back(std::move(enc));
        }

        // The mirrors: `stream->ssrc` / `payload_type` / `encoder` were
        // already the primary's; `sender` is the raw mirror of the primary
        // encoding's packetizer.
        stream->sender = stream->encodings[0].sender.get();

        // ---- The RTP Stream Identifier extension id ----------------------
        //
        // RFC 5285 §6: the extension id is negotiated per direction, so
        // the id we stamp our *own* outbound packets with is the id we
        // advertise in our offer.  It is fixed here, at stream creation,
        // rather than at offer time: the packets have to carry the
        // element whenever the host sends a frame, and the offer is not
        // the only path into the send path (a host may push frames
        // before it ever calls `create_offer()`).
        //
        // The id is only published when the stream actually has simulcast
        // layers — a stream with no rid has nothing to identify, and an
        // extension nobody advertised would be malformed on the wire.
        if (config_.simulcast_enabled) {
            bool has_rid = false;
            for (const auto& e : stream->encodings) {
                if (!e.rid.empty()) { has_rid = true; break; }
            }
            if (has_rid) {
                impl_->video_state.local_rid_ext_id.store(
                    rtp::kRtpStreamIdDefaultLocalId,
                    std::memory_order_release);
            }
        }
    }
    {
        const auto* receiver_factory =
            pal::resolve_video_receiver(config_.video_receiver_name);
        if (receiver_factory != nullptr) {
            plugins::VideoReceiverConfig cfg{};
            cfg.codec = detail::codec_kind_of(stream->codec_family);
            cfg.ssrc = config_.video_receiver_tuning.ssrc;
            cfg.payload_type = stream->payload_type;
            cfg.expect_fu_a = config_.video_receiver_tuning.expect_fu_a;
            cfg.max_inflight_frames =
                config_.video_receiver_tuning.max_inflight_frames;
            cfg.max_jitter_buffer_ms =
                config_.video_receiver_tuning.max_jitter_buffer_ms;
            cfg.initial_jitter_buffer_ms =
                config_.video_receiver_tuning.initial_jitter_buffer_ms;
            cfg.emit_nacks = config_.video_receiver_tuning.emit_nacks;
            cfg.adaptive_playout =
                config_.video_receiver_tuning.adaptive_playout;
            cfg.h264_bare_nalus =
                config_.video_receiver_tuning.h264_bare_nalus;

            plugins::IVideoReceiver* receiver = receiver_factory->create(cfg);
            if (receiver != nullptr && receiver->open() == plugins::kOk) {
                stream->receiver.reset(receiver);
                stream->receiver_cfg = cfg;
            } else if (receiver != nullptr) {
                receiver->close();
                delete receiver;
            }
        }
    }

    // ---- The stream's sink ----------------------------------------------
    {
        const auto* sink_factory =
            pal::resolve_video_sink(config_.video_sink_name);
        if (sink_factory != nullptr) {
            plugins::VideoSinkConfig cfg = resolve_sink_config();
            plugins::IVideoSink* sink = sink_factory->create(cfg);
            if (sink != nullptr && sink->open() == plugins::kOk) {
                stream->sink.reset(sink);
            } else if (sink != nullptr) {
                sink->close();
                delete sink;
            }
        }
    }

    // ---- The stream's source ---------------------------------------------
    {
        const auto* source_factory =
            pal::resolve_video_source(config_.video_source_name);
        if (source_factory != nullptr) {
            plugins::VideoSourceConfig cfg{};
            cfg.width  = config_.video_width;
            cfg.height = config_.video_height;
            cfg.fps    = config_.video_fps;
            cfg.ssrc   = stream->ssrc;

            plugins::IVideoSource* source = source_factory->create(cfg);
            if (source != nullptr && source->open() == plugins::kOk) {
                stream->source.reset(source);
            } else if (source != nullptr) {
                source->close();
                delete source;
            }
        }
    }

    // ---- The stream's rate controller (plan D1) ---------------------------
    if (!config_.video_bitrate_controller_name.empty()) {
        const auto* controller_factory =
            pal::resolve_video_bitrate_controller(
                config_.video_bitrate_controller_name);
        if (controller_factory != nullptr) {
            plugins::VideoBitrateControllerConfig bcfg{};
            bcfg.mode          = config_.video_ladder_mode;
            bcfg.source_width  = config_.video_width;
            bcfg.source_height = config_.video_height;
            bcfg.source_fps    = config_.video_fps;
            bcfg.min_height    = config_.video_resolution_floor_height;
            if (config_.video_start_bitrate_bps > 0) {
                bcfg.source_bitrate_bps = config_.video_start_bitrate_bps;
            }
            plugins::IVideoBitrateController* controller =
                controller_factory->create(bcfg);
            if (controller != nullptr) {
                stream->controller.reset(controller);
            }
        }
    }

    // ---- The stream's RTP send path --------------------------------------
    //
    // Every encoding owns its own packetizer, so every encoding needs
    // its own packet callback: the RTP header carries *this* encoding's
    // SSRC and payload type, and the SRTP session is the one for that
    // SSRC.  The default stream's callback lives in `engine_media.cpp`
    // (it was there first and it carries the pre-H1 behaviour verbatim);
    // this one is the same shape for the extra streams, one per encoding.
    for (auto& enc : stream->encodings) {
        wire_stream_sender(stream.get(), &enc);
    }

    core::log::Logger::instance().info(
        "engine[video]: the stream '" + stream->id + "' was created "
        "(ssrc=" + std::to_string(stream->ssrc) +
        ", payload type=" + std::to_string(stream->payload_type) +
        ", codec='" + stream->codec_name + "')");

    set.streams.push_back(std::move(stream));
    return true;
}

bool NimRTCEngine::remove_video_stream(std::string_view stream_id) noexcept {
    if (impl_ == nullptr) return false;

    // The default stream *is* the legacy single-stream path: removing it
    // would break every existing call site, so it is refused.
    if (stream_id == detail::kDefaultVideoStreamId) return false;

    auto& set = impl_->video_state.video_streams;
    for (auto it = set.streams.begin(); it != set.streams.end(); ++it) {
        if ((*it)->id != stream_id) continue;

        // The plugins are closed before they are released, so a device
        // that owns an OS handle (a capture device, a presentation
        // surface) gets a chance to clean up.  The senders go first:
        // their packet callbacks capture the stream, so they must not
        // fire after the stream is gone.  R3: each encoding owns its own
        // sender and encoder, so the close is a loop over the list.
        if ((*it)->source) { (*it)->source->stop(); (*it)->source->close(); }
        for (auto& enc : (*it)->encodings) {
            if (enc.sender)  enc.sender->close();
            if (enc.encoder) enc.encoder->close();
        }
        if ((*it)->sink)       (*it)->sink->close();
        if ((*it)->receiver)   (*it)->receiver->close();
        if ((*it)->decoder)    (*it)->decoder->close();
        if ((*it)->controller) (*it)->controller->close();

        core::log::Logger::instance().info(
            "engine[video]: the stream '" + (*it)->id + "' was removed");
        set.streams.erase(it);
        return true;
    }
    return false;
}

std::vector<std::string> NimRTCEngine::video_stream_ids() const noexcept {
    std::vector<std::string> out;
    if (impl_ == nullptr) return out;
    for (const auto& id : impl_->video_state.video_streams.ids()) {
        out.emplace_back(id);
    }
    return out;
}

// ---------------------------------------------------------------------------
// D5 — the per-stream bandwidth shares
// ---------------------------------------------------------------------------
//
// The weight is the stream's *claim* on the elastic pool: the pool (what
// the reserved audio did not take) is divided between the video streams
// in proportion to the weights.  The rule itself lives in
// `bandwidth_allocation.hpp` — the very same rule the audio path uses —
// so there is one split rule in the codebase, not two.

bool NimRTCEngine::set_video_stream_weight(std::string_view stream_id,
                                           std::uint32_t weight) noexcept {
    if (impl_ == nullptr) return false;

    auto& set = impl_->video_state.video_streams;

    // The default stream is not in `streams` (its plugin instances live
    // in the engine's own members), so it gets its own branch.
    if (stream_id == detail::kDefaultVideoStreamId) {
        // A weight of 0 would take the session's primary video path out
        // of the split entirely.  That is a foot-gun, not a feature: the
        // default stream is the session's video, and a host that wants
        // a stream to sit out must remove it, not mute it.
        if (weight == 0) return false;
        set.default_weight = weight;
        return true;
    }

    detail::VideoStream* stream = set.find(stream_id);
    if (stream == nullptr) return false;
    stream->weight = weight;
    return true;
}

std::uint32_t NimRTCEngine::video_stream_weight(
    std::string_view stream_id) const noexcept {
    if (impl_ == nullptr) return 0;
    const auto& set = impl_->video_state.video_streams;

    if (stream_id == detail::kDefaultVideoStreamId) return set.default_weight;

    const detail::VideoStream* stream = set.find(stream_id);
    return stream != nullptr ? stream->weight : 0u;
}

std::uint32_t NimRTCEngine::video_stream_share_bps(
    std::string_view stream_id) const noexcept {
    if (impl_ == nullptr) return 0;
    const auto& set = impl_->video_state.video_streams;

    if (stream_id == detail::kDefaultVideoStreamId) {
        return set.default_share_bps;
    }

    const detail::VideoStream* stream = set.find(stream_id);
    return stream != nullptr ? stream->share_bps : 0u;
}

void NimRTCEngine::shutdown_extra_video_streams() noexcept {
    if (impl_ == nullptr) return;
    auto& set = impl_->video_state.video_streams;
    for (auto& s : set.streams) {
        if (s->source)     { s->source->stop();    s->source->close(); }
        if (s->sender)     s->sender->close();
        if (s->sink)       s->sink->close();
        if (s->receiver)   s->receiver->close();
        if (s->encoder)    s->encoder->close();
        if (s->decoder)    s->decoder->close();
        if (s->controller) s->controller->close();
    }
    set.streams.clear();
}

// ---------------------------------------------------------------------------
// H2 — replacing a stream's plugins
// ---------------------------------------------------------------------------

plugins::Status NimRTCEngine::set_video_codec(std::string_view stream_id,
                                              std::string_view codec_name) noexcept {
    if (impl_ == nullptr) return plugins::kErrNotReady;
    if (!is_open()) return plugins::kErrNotReady;

    StreamView view;
    if (!stream_view(stream_id, view)) return plugins::kErrInvalidParam;

    const std::string codec_id =
        codec_name.empty() ? config_.video_codec_name : std::string(codec_name);

    plugins::VideoCodecConfig cfg{};
    cfg.width  = config_.video_width;
    cfg.height = config_.video_height;
    cfg.fps    = config_.video_fps;
    cfg.bitrate_bps = config_.video_start_bitrate_bps > 0
                          ? config_.video_start_bitrate_bps
                          : 1'000'000;
    cfg.keyframe_interval = 60;
    cfg.pixel_format = plugins::VideoPixelFormat::kI420;
    cfg.codec = detail::codec_kind_of(detail::codec_family_from_plugin_id(codec_id));
    cfg.payload_type = view.payload_type;
    cfg.name = codec_id;

    // The codec seam is split (remote-desktop plan B1): the engine
    // resolves an encoder and a decoder separately.
    //
    // The **combined fallback**: a host that registered only the
    // deprecated combined factory has no split slot, so the combined
    // instance serves both directions (`IVideoCodec` derives from both
    // halves) and the two `shared_ptr`s share one control block.
    const auto* encoder_factory = pal::resolve_video_encoder(codec_id);
    const auto* decoder_factory = pal::resolve_video_decoder(codec_id);
    const auto* combined_factory = pal::resolve_video_codec(codec_id);
    if (encoder_factory == nullptr && combined_factory == nullptr) {
        return plugins::kErrInternal;
    }

    std::shared_ptr<plugins::IVideoEncoder> encoder;
    std::shared_ptr<plugins::IVideoDecoder> decoder;

    if (encoder_factory != nullptr) {
        encoder.reset(encoder_factory->create_encoder(cfg));
        if (encoder && encoder->open() != plugins::kOk) {
            encoder->close();
            encoder.reset();
        }
    }

    if (decoder_factory != nullptr) {
        decoder.reset(decoder_factory->create_decoder(cfg));
        if (decoder && decoder->open() != plugins::kOk) {
            decoder->close();
            decoder.reset();
        }
    }

    if (!encoder && combined_factory != nullptr) {
        std::shared_ptr<plugins::IVideoCodec> combined{
            combined_factory->create(cfg)};
        if (combined) {
            if (combined->open() != plugins::kOk) return plugins::kErrInternal;
            encoder = combined;
            decoder = combined;
        }
    }

    if (!encoder) return plugins::kErrInternal;

    if (stream_id == detail::kDefaultVideoStreamId) {
        if (video_encoder_) {
            video_encoder_->close();
            video_encoder_.reset();
        }
        if (video_decoder_) {
            video_decoder_->close();
            video_decoder_.reset();
        }
        video_encoder_ = std::move(encoder);
        video_decoder_ = std::move(decoder);
        video_codec_view_ = std::make_unique<plugins::VideoCodecView>(
            video_encoder_.get(), video_decoder_.get(), cfg);
        // The codec's own `kind()` is authoritative (the plugin id is
        // only a lookup hint) — see `video_codec_config.hpp`.
        impl_->video_state.video_codec_family =
            detail::codec_family_from_codec_kind(video_encoder_->kind());
        if (impl_->video_state.video_codec_family ==
            detail::VideoCodecFamily::kUnknown) {
            impl_->video_state.video_codec_family =
                detail::codec_family_from_plugin_id(codec_id);
        }
        impl_->video_state.video_encoder_params_set = false;

        // The packetizer is codec-aware (the H.264 / H.265 paths
        // differ), so a family change means the default stream's sender
        // has to be rebuilt with the new kind.  Its SSRC and payload
        // type stay the same: the stream's identity on the wire does not
        // change when the host reconfigures the codec.
        if (video_sender_) {
            const auto* sender_factory =
                pal::resolve_video_sender(config_.video_sender_name);
            if (sender_factory != nullptr) {
                plugins::VideoSenderConfig scfg{};
                scfg.codec = detail::codec_kind_of(
                    impl_->video_state.video_codec_family);
                scfg.ssrc = config_.video_sender_tuning.ssrc;
                scfg.payload_type = view.payload_type;
                scfg.mtu = config_.video_sender_tuning.mtu;
                scfg.initial_seq = config_.video_sender_tuning.initial_seq;
                scfg.packetization_mode =
                    plugins::VideoPacketizationMode::kNonInterleaved;
                plugins::IVideoSender* sender = sender_factory->create(scfg);
                if (sender != nullptr && sender->open() == plugins::kOk) {
                    video_sender_->close();
                    video_sender_.reset(sender);
                    // The rebuilt packetizer needs the very same packet
                    // callback the original had -- otherwise the stream
                    // would go silent after a codec swap.
                    wire_default_sender();
                } else if (sender != nullptr) {
                    sender->close();
                    delete sender;
                }
            }
        }
        return plugins::kOk;
    }

    detail::VideoStream* s =
        impl_->video_state.video_streams.find(stream_id);
    if (s == nullptr) {
        if (encoder) encoder->close();
        if (decoder) decoder->close();
        return plugins::kErrInvalidParam;
    }
    // ---- The encoders -----------------------------------------------------
    //
    // R3: each encoding owns its own encoder instance, so a codec change
    // rebuilds them all.  The primary encoding shares the stream's own
    // encoder (the `s->encoder` mirror); every extra encoding resolves
    // its own at its own resolution.
    s->decoder = std::move(decoder);
    s->encoder = std::move(encoder);
    s->codec_view = std::make_unique<plugins::VideoCodecView>(
        s->encoder.get(), s->decoder.get(), cfg);
    s->codec_name = codec_id;
    // The codec's own `kind()` is the authoritative source of the family
    // (the plugin id is only a lookup hint) — see `video_codec_config.hpp`.
    s->codec_family = detail::codec_family_from_codec_kind(s->encoder->kind());
    if (s->codec_family == detail::VideoCodecFamily::kUnknown) {
        s->codec_family = detail::codec_family_from_plugin_id(codec_id);
    }
    s->codec_cfg = cfg;
    s->backend_id = std::string{s->encoder->backend_id()};
    s->encoder_params_set = false;

    // The per-encoding encoder handles follow the stream's.  The old
    // primary encoder is closed here (it was the old shared handle), and
    // the primary encoding is re-pointed at the new shared instance.
    for (std::size_t i = 0; i < s->encodings.size(); ++i) {
        auto& enc = s->encodings[i];
        if (enc.encoder) {
            enc.encoder->close();
            enc.encoder.reset();
        }
        if (i == 0) {
            enc.encoder = s->encoder;
        } else {
            plugins::VideoCodecConfig ecfg = cfg;
            ecfg.width  = enc.width;
            ecfg.height = enc.height;
            ecfg.payload_type = enc.payload_type;
            enc.encoder = create_encoding_encoder(codec_id, ecfg);
        }
    }

    // The packetizer is codec-aware (the H.264 / H.265 paths differ), so
    // a family change means every encoding's sender has to be rebuilt
    // with the new kind.  The SSRC and the payload type stay the same:
    // each encoding's identity on the wire does not change when the host
    // reconfigures the codec.
    const auto* sender_factory =
        pal::resolve_video_sender(config_.video_sender_name);
    if (sender_factory != nullptr) {
        for (auto& enc : s->encodings) {
            if (!enc.sender) continue;
            plugins::VideoSenderConfig scfg{};
            scfg.codec = detail::codec_kind_of(s->codec_family);
            scfg.ssrc = enc.ssrc;
            scfg.payload_type = enc.payload_type;
            scfg.mtu = config_.video_sender_tuning.mtu;
            scfg.initial_seq = config_.video_sender_tuning.initial_seq;
            scfg.packetization_mode =
                plugins::VideoPacketizationMode::kNonInterleaved;
            plugins::IVideoSender* sender = sender_factory->create(scfg);
            if (sender != nullptr && sender->open() == plugins::kOk) {
                enc.sender->close();
                enc.sender.reset(sender);
                if (&enc == &s->encodings[0]) {
                    s->sender_cfg = scfg;
                    s->sender = enc.sender.get();
                }
                wire_stream_sender(s, &enc);
            } else if (sender != nullptr) {
                sender->close();
                delete sender;
            }
        }
    }
    return plugins::kOk;
}

plugins::Status NimRTCEngine::set_video_source(std::string_view stream_id,
                                               std::string_view source_name) noexcept {
    if (impl_ == nullptr) return plugins::kErrNotReady;
    if (!is_open()) return plugins::kErrNotReady;

    StreamView view;
    if (!stream_view(stream_id, view)) return plugins::kErrInvalidParam;

    const auto* factory = pal::resolve_video_source(source_name);
    if (factory == nullptr) return plugins::kErrInvalidParam;

    plugins::VideoSourceConfig cfg{};
    cfg.width  = config_.video_width;
    cfg.height = config_.video_height;
    cfg.fps    = config_.video_fps;
    cfg.ssrc   = view.ssrc;

    plugins::IVideoSource* source = factory->create(cfg);
    if (source == nullptr) return plugins::kErrInternal;
    if (source->open() != plugins::kOk) {
        source->close();
        delete source;
        return plugins::kErrInternal;
    }

    if (stream_id == detail::kDefaultVideoStreamId) {
        if (video_source_) {
            video_source_->stop();
            video_source_->close();
            video_source_.reset();
        }
        video_source_.reset(source);
        return plugins::kOk;
    }

    detail::VideoStream* s =
        impl_->video_state.video_streams.find(stream_id);
    if (s == nullptr) {
        source->close();
        delete source;
        return plugins::kErrInvalidParam;
    }
    if (s->source) {
        s->source->stop();
        s->source->close();
        s->source.reset();
    }
    s->source.reset(source);
    return plugins::kOk;
}

plugins::Status NimRTCEngine::set_video_sink(std::string_view stream_id,
                                             std::string_view sink_name) noexcept {
    if (impl_ == nullptr) return plugins::kErrNotReady;
    if (!is_open()) return plugins::kErrNotReady;

    StreamView view;
    if (!stream_view(stream_id, view)) return plugins::kErrInvalidParam;

    const auto* factory = pal::resolve_video_sink(sink_name);
    if (factory == nullptr) return plugins::kErrInvalidParam;

    plugins::VideoSinkConfig cfg = resolve_sink_config();
    plugins::IVideoSink* sink = factory->create(cfg);
    if (sink == nullptr) return plugins::kErrInternal;
    if (sink->open() != plugins::kOk) {
        sink->close();
        delete sink;
        return plugins::kErrInternal;
    }

    if (stream_id == detail::kDefaultVideoStreamId) {
        if (video_sink_) {
            video_sink_->close();
            video_sink_.reset();
        }
        video_sink_.reset(sink);
        return plugins::kOk;
    }

    detail::VideoStream* s =
        impl_->video_state.video_streams.find(stream_id);
    if (s == nullptr) {
        sink->close();
        delete sink;
        return plugins::kErrInvalidParam;
    }
    if (s->sink) {
        s->sink->close();
        s->sink.reset();
    }
    s->sink.reset(sink);
    return plugins::kOk;
}

// ---------------------------------------------------------------------------
// R6 — the SVC receive gate (r6-svc-receive-vp9)
// ---------------------------------------------------------------------------

plugins::Status NimRTCEngine::set_video_receive_max_layer(
        std::string_view stream_id, std::uint32_t max_layer) noexcept {
    if (impl_ == nullptr) return plugins::kErrNotReady;
    if (!is_open()) return plugins::kErrNotReady;

    StreamView view;
    if (!stream_view(stream_id, view)) return plugins::kErrInvalidParam;
    if (view.receiver == nullptr) return plugins::kErrInvalidParam;

    auto& svc = impl_->video_state.svc_receive;
    svc.max_layer = max_layer;

    // Arm the gate once (idempotent): replace the receiver's frame
    // callback with the gating wrapper.  The pre-arm wiring
    // (`VideoPipeline::wire_callbacks`, `video_pipeline.cpp`) forwards
    // every assembled frame to `on_assembled_frame`; the wrapper makes
    // the same call — the decode + render + NAL path is untouched — but
    // only after the spatial-layer gate, and it accounts for the
    // accepted / rejected frames in `SvcReceiveState`.  With
    // `svc_receive_enabled` off the wrapper forwards verbatim, so today's
    // behaviour is preserved bit-for-bit.
    if (!svc.armed) {
        svc.armed = true;
        view.receiver->set_frame_callback(
            [this](const plugins::EncodedVideoFrame& enc,
                   plugins::TimestampUs /*now_us*/) {
                auto& s = impl_->video_state.svc_receive;
                if (!config_.svc_receive_enabled) {
                    impl_->video_pipeline.on_assembled_frame(enc);
                    return;
                }
                const std::optional<std::uint8_t> sid =
                    detail::svc_spatial_layer_of(enc.payload);
                const std::uint8_t layer = sid.value_or(0);
                if (sid.has_value()) {
                    // `highest_sid_seen` starts at the 0xFF sentinel, so
                    // the first layer-info octet (even for layer 0) must
                    // write the value unconditionally — a bare `layer >
                    // highest` comparison would leave the sentinel in
                    // place and the per-layer stats array at size 0.
                    if (!s.saw_layer_info || layer > s.highest_sid_seen) {
                        s.highest_sid_seen = layer;
                    }
                    s.saw_layer_info = true;
                }
                // The dependency closure of the request: a frame at or
                // below the requested layer decodes, a higher one is
                // pure waste and is dropped before the decode.
                if (!detail::svc_decode_allows(s.max_layer, layer)) {
                    ++s.frames_rejected;
                    return;
                }
                ++s.decoded_per_layer[layer];
                impl_->video_pipeline.on_assembled_frame(enc);
            });
    }
    return plugins::kOk;
}

// ---------------------------------------------------------------------------
// The outbound path (H1 — `send_video(stream_id, frame)`)
// ---------------------------------------------------------------------------

plugins::Status NimRTCEngine::send_video(std::string_view stream_id,
                                          const plugins::VideoSourceFrame& frame) noexcept {
    if (!is_open()) return plugins::kErrNotReady;

    // The default stream is the legacy single-stream path: it is served
    // by `encode_and_send_video_frame()`, the very function the
    // pre-H1 `send_video(frame)` calls.  Delegating (rather than
    // re-implementing the path) is what guarantees the two are
    // byte-for-byte identical — the counters, the ref-frame record, the
    // staging, the pacing priority and the SRTP session all stay the
    // ones the existing tests assert.
    if (stream_id == detail::kDefaultVideoStreamId) {
        return encode_and_send_video_frame(frame);
    }

    detail::VideoStream* s =
        impl_->video_state.video_streams.find(stream_id);
    if (s == nullptr || s->encodings.empty()) return plugins::kErrInvalidParam;

    // `send_video(stream_id, frame)` drives the stream's **primary**
    // encoding — the list of length one *is* `encodings[0]`, not a
    // separate single-encoding branch (R3).
    return encode_and_send_video_frame_for(frame, s, &s->encodings[0]);
}

plugins::Status NimRTCEngine::send_video_encoding(
        std::string_view stream_id, std::string_view encoding_id,
        const plugins::VideoSourceFrame& frame) noexcept {
    if (!is_open()) return plugins::kErrNotReady;

    // The primary encoding's id is "default", so
    // `send_video_encoding(stream_id, "default", frame)` is exactly
    // `send_video(stream_id, frame)`.
    if (encoding_id == detail::kDefaultVideoStreamId) {
        return send_video(stream_id, frame);
    }

    // The default stream carries exactly one encoding (the primary), so
    // an unknown encoding id on it is an invalid parameter — the default
    // stream is not in the set and `find` returns nullptr.
    detail::VideoStream* s =
        impl_->video_state.video_streams.find(stream_id);
    if (s == nullptr || s->encodings.empty()) return plugins::kErrInvalidParam;

    detail::VideoEncoding* enc = find_encoding(*s, encoding_id);
    if (enc == nullptr) return plugins::kErrInvalidParam;

    return encode_and_send_video_frame_for(frame, s, enc);
}

plugins::Status NimRTCEngine::encode_and_send_video_frame_for(
        const plugins::VideoSourceFrame& frame,
        detail::VideoStream* s,
        detail::VideoEncoding* enc) noexcept {
    if (s == nullptr || enc == nullptr || !enc->sender) {
        return plugins::kErrNotReady;
    }

    // ---- R4: the simulcast send-rate reduction ---------------------------
    //
    // A layer the peer did not request is sent at a *reduced* frame rate
    // (kSimulcastReducedRatePercent), not stopped — stopping would make
    // the layer look dead to the receiver, and the whole point of
    // simulcast is that the receiver can switch without waiting for a
    // renegotiation.  The decimation counters live in the negotiation
    // state (VideoEncoding is not writable in this slice).
    ensure_simulcast_negotiation();
    {
        auto& sim = impl_->video_state.simulcast;
        if (sim.enabled && s->id == sim.stream_id && !enc->rid.empty() &&
            !detail::is_enabled_rid(sim.enabled_rids, enc->rid)) {
            auto& tick = sim.decimation_tick[enc->id];
            if ((tick++ % detail::kSimulcastDecimationEveryNFrames) != 0) {
                return plugins::kOk;  // frame intentionally dropped
            }
        }
    }

    // ---- R5: the second-level split (r5-ladder-split §设计) -------------
    //
    // The stream's share, divided among its encodings by the *very same*
    // rule the session split uses — `allocate_bandwidth`, one level down
    // ("one rule, not two").  The results are persisted on the encodings
    // (the per-encoding share fields) and the encoding's own share caps
    // its encoder's bitrate below: as the share tightens, the encoding
    // whose rung can no longer be afforded drops first (high → low).
    // A single-encoding stream has no split to run, and the split is
    // opt-in — `encoding_split_enabled` defaults to today's behaviour.
    if (config_.encoding_split_enabled && s->encodings.size() > 1) {
        const auto shares = detail::allocate_encoding_shares(
            s->share_bps, s->encodings, config_.video_fps);
        for (std::size_t i = 0; i < shares.size() && i < s->encodings.size();
             ++i) {
            s->encodings[i].allocated_bps = shares[i].allocated_bps;
            s->encodings[i].ladder_level  = shares[i].ladder_level;
        }
    }

    // ---- The parameter set (plan B12 / B13) -----------------------------
    //
    // The same rule the default stream follows: the parameters are
    // computed in ONE place and pushed only when they actually change.
    // A geometry change is a parameter-set change, so the encoder must
    // restart and emit the new parameter sets with the frame.
    //
    // R3: the parameters go to the *encoding's* encoder.  For the
    // primary encoding that is the stream's own shared encoder, so the
    // single-encoding path computes and pushes exactly what it always
    // did.  The stream-level cache records the last pushed set — a
    // redundant set_params call for an extra encoding is harmless (its
    // encoder holds its creation config), never a wrong one.
    {
        detail::VideoEncoderParamInputs in;
        in.width  = config_.video_width;
        in.height = config_.video_height;
        in.fps    = config_.video_fps;
        in.bitrate_bps = enc->encoder ? enc->encoder->config().bitrate_bps : 0;
        in.keyframe_interval = 60;
        in.pixel_format = enc->encoder ? enc->encoder->config().pixel_format
                                       : plugins::VideoPixelFormat::kI420;
        in.content_hint = config_.video_content_hint;
        in.color = frame.color;
        in.roi = config_.video_roi;
        in.capture_width = frame.width;
        in.capture_height = frame.height;
        if (frame.width != 0 && frame.height != 0) {
            in.width  = frame.width;
            in.height = frame.height;
        }

        // The rate controller's level (plan D4) — the *stream's own*
        // controller, so two streams can sit on different rungs.
        if (s->controller != nullptr) {
            const plugins::VideoLadderLevel level =
                s->controller->current_level();
            if (level.bitrate_bps > 0) in.bitrate_bps = level.bitrate_bps;
            if (level.fps > 0) in.fps = level.fps;
        }

        // R5: the encoding's own share caps the encoder's target — this is
        // where "who drops first" reaches the wire: an encoding whose
        // share cannot afford its rung is driven down before the lower
        // ones.  A share of 0 (no estimate yet, or a zero-weight encoding)
        // leaves the controller's level in force.
        if (config_.encoding_split_enabled && enc->allocated_bps > 0 &&
            enc->allocated_bps < in.bitrate_bps) {
            in.bitrate_bps = enc->allocated_bps;
        }

        const plugins::VideoEncoderParams wanted =
            detail::compute_video_encoder_params(in);

        const bool unchanged =
            s->encoder_params_set &&
            s->encoder_params.width  == wanted.width  &&
            s->encoder_params.height == wanted.height &&
            s->encoder_params.fps == wanted.fps &&
            s->encoder_params.bitrate_bps == wanted.bitrate_bps &&
            s->encoder_params.keyframe_interval == wanted.keyframe_interval &&
            s->encoder_params.pixel_format == wanted.pixel_format &&
            s->encoder_params.content_hint == wanted.content_hint;

        if (!unchanged) {
            if (enc->encoder) (void)enc->encoder->set_params(wanted);
            s->encoder_params = wanted;
            s->encoder_params_set = true;
        }
    }

    // ---- Stage the pixels ------------------------------------------------
    //
    // The plugin-level `VideoSourceFrame` is a *view* into the producer's
    // own storage; the codec seam wants a refcounted buffer that stays
    // alive across `encode()`.  The staging rule is the shared one (see
    // `engine_video_staging.hpp`) — the default stream and every extra
    // stream use the *same* colour-space rule, so they cannot drift.
    plugins::VideoFrame raw{};
    raw.info.capture_ts_us = frame.capture_ts_us;
    raw.info.frame_seq     = frame.frame_seq;
    raw.info.rtp_timestamp = frame.rtp_timestamp;

    detail::ConversionKind conv_kind = detail::ConversionKind::kNone;
    raw.buffer = detail::stage_source_frame(
        frame, enc->encoder->config().pixel_format,
        impl_->scratch.video_frame_pool, &conv_kind);
    if (raw.buffer) {
        if (conv_kind == detail::ConversionKind::kConvert) {
            ++impl_->video_state.video_format_conversions;
        } else if (conv_kind == detail::ConversionKind::kCopy) {
            ++impl_->video_state.video_format_copies;
        }
    }

    // ---- Encode -----------------------------------------------------------
    //
    // The encoder's output buffer is the *encoding's own* (the default
    // stream has its own in the engine's scratch), so two encodings never
    // write into the same storage.  The *staged* pixel buffer, on the
    // other hand, comes from the engine's shared frame pool — that is
    // safe because the pool hands out a distinct refcounted buffer per
    // acquisition, and the buffer stays alive across `encode()`.
    constexpr std::size_t kInitialVideoEncCap = 64 * 1024;
    if (enc->enc_buf.capacity() < kInitialVideoEncCap) {
        enc->enc_buf.reserve(kInitialVideoEncCap);
    }
    enc->enc_buf.resize(enc->enc_buf.capacity());

    plugins::EncodedVideoFrame encoded{};
    plugins::Status enc_rc = enc->encoder->encode(raw, enc->enc_buf.data(),
                                                  enc->enc_buf.size(), encoded);
    if (enc_rc == plugins::kErrTryAgain) {
        // Async encoder has no packet ready yet (normal pipeline fill):
        // surface it as-is instead of flattening it into kErrInternal.
        return plugins::kErrTryAgain;
    }
    if (enc_rc != plugins::kOk) {
        // The codec refused the frame.  A software stub codec ignores
        // the pixels and encodes a synthetic frame; a hardware codec
        // needs them and reports the failure through this path.
        return plugins::kErrInternal;
    }

    if (encoded.is_keyframe) {
        enc->keyframe_pending = true;
    }

    // ---- Packetize ---------------------------------------------------------
    const plugins::Status push_rc =
        enc->sender->push_frame(encoded, frame.rtp_timestamp);
    if (push_rc != plugins::kOk) return push_rc;

    // ---- The counters ------------------------------------------------------
    // The encoding's own counters and the stream's aggregate both
    // advance: the single-encoding path *is* the list of length one,
    // so for it the two are the same number.
    ++enc->frames_sent;
    ++enc->frames_encoded;
    if (encoded.is_keyframe) ++enc->keyframes_sent;
    ++s->frames_sent;
    ++s->frames_encoded;
    if (encoded.is_keyframe) ++s->keyframes_sent;
    return plugins::kOk;
}

// ---------------------------------------------------------------------------
// H4 — the per-stream statistics
// ---------------------------------------------------------------------------

void NimRTCEngine::append_video_stream_stats(
        std::vector<VideoStreamStats>& out) const noexcept {
    if (impl_ == nullptr) return;

    const auto& set = impl_->video_state.video_streams;
    const std::int64_t now_us = detail::steady_now_us();
    const std::int64_t session_start_us =
        set.started_us != 0 ? set.started_us : now_us;
    const std::int64_t session_elapsed_us = now_us - session_start_us;

    // ---- The default stream ---------------------------------------------
    //
    // The flat `Stats::video_*` fields describe the default stream, so
    // the list's first entry carries the same numbers.  A host that
    // never touches the multi-stream API sees exactly what it saw
    // before.
    {
        VideoStreamStats s;
        s.stream_id    = std::string(detail::kDefaultVideoStreamId);
        s.ssrc         = config_.video_sender_tuning.ssrc;
        s.payload_type = default_payload_type(impl_->video_state,
                                              config_.video_sender_tuning.payload_type);
        s.mid          = impl_->session_state.base_video_mid;
        s.codec_name   = config_.video_codec_name;
        s.backend_id   = video_encoder_ ? std::string{video_encoder_->backend_id()}
                                       : std::string("unknown");
        s.ladder_level = video_bitrate_controller_
            ? video_bitrate_controller_->stats().level_index : 0u;
        s.bandwidth_share_bps = set.default_share_bps;
        s.bandwidth_weight    = set.default_weight;
        s.bitrate_bps = average_bitrate_bps(impl_->video_state.video_bytes_sent,
                                             session_elapsed_us);
        s.keyframe_rate_hz = average_keyframe_rate_hz(
            video_encoder_ ? video_encoder_->stats().keyframes_encoded : 0ull,
            session_elapsed_us);
        s.frames_sent    = impl_->video_state.video_frames_sent;
        s.frames_received = impl_->video_state.video_frames_received;
        s.frames_encoded  = impl_->video_state.video_frames_sent;
        s.packets_sent  = impl_->video_state.video_packets_sent;
        s.bytes_sent    = impl_->video_state.video_bytes_sent;
        s.keyframes_sent = video_encoder_ ? video_encoder_->stats().keyframes_encoded
                                         : 0ull;

        // R6: the SVC receive fields.  The receive path feeds the default
        // stream's receiver, so only this entry reports them.  Empty when
        // SVC receive is off or no layer-info octet was seen (a
        // single-layer stream stays on today's shape).
        const auto& svc = impl_->video_state.svc_receive;
        if (config_.svc_receive_enabled && svc.saw_layer_info) {
            if (svc.decoded_total() > 0) {
                // The actual decoded layer: the request, capped by the
                // highest spatial layer the stream actually carries
                // (what a request beyond the stream's top would claim
                // is never decoded).
                const std::uint8_t actual = (svc.max_layer <= svc.highest_sid_seen)
                    ? static_cast<std::uint8_t>(svc.max_layer)
                    : svc.highest_sid_seen;
                s.decoded_layer = detail::svc_spatial_layer_name(actual);
            }
            const std::size_t layers = (svc.highest_sid_seen == 0xFF)
                ? 0u
                : static_cast<std::size_t>(svc.highest_sid_seen) + 1u;
            s.decoded_frames_per_spatial_layer.resize(layers);
            for (std::size_t i = 0; i < layers; ++i) {
                s.decoded_frames_per_spatial_layer[i] =
                    svc.decoded_per_layer[i];
            }
        }
        out.push_back(std::move(s));
    }

    // ---- The extra streams ------------------------------------------------
    for (const auto& stream : set.streams) {
        VideoStreamStats s;
        s.stream_id    = stream->id;
        s.ssrc         = stream->ssrc;
        s.payload_type = stream->payload_type;
        s.mid          = stream->mid;
        s.codec_name   = stream->codec_name;
        s.backend_id   = stream->backend_id;
        s.ladder_level = stream->controller
            ? stream->controller->stats().level_index : 0u;
        s.bandwidth_share_bps = stream->share_bps;
        s.bandwidth_weight    = stream->weight;
        const std::int64_t elapsed_us = now_us - stream->created_us;
        s.bitrate_bps = average_bitrate_bps(stream->bytes_sent, elapsed_us);
        s.keyframe_rate_hz =
            average_keyframe_rate_hz(stream->keyframes_sent, elapsed_us);
        s.frames_sent    = stream->frames_sent;
        s.frames_received = stream->frames_received;
        s.frames_encoded  = stream->frames_encoded;
        s.packets_sent  = stream->packets_sent;
        s.bytes_sent    = stream->bytes_sent;
        s.keyframes_sent = stream->keyframes_sent;

        // R4: the simulcast fields.  Only the simulcast stream's stats
        // carry a selection; every other stream keeps today's empty
        // strings (the single-encoding path reports `active_rid` = "").
        const bool is_simulcast =
            impl_->video_state.simulcast.enabled &&
            stream->id == impl_->video_state.simulcast.stream_id;
        if (is_simulcast) {
            s.active_rid = impl_->video_state.simulcast.selected_rid;
            for (const auto& enc : stream->encodings) {
                if (enc.rid == impl_->video_state.simulcast.selected_rid) {
                    s.active_encoding_id = enc.id;
                    break;
                }
            }
        }

        // R3: the per-encoding entries.  A single-encoding stream leaves
        // the list empty (today's shape); a multi-encoding stream lists
        // every encoding — the primary (`encodings[0]`) included — so a
        // host can attribute the stream's aggregate to the encodings.
        if (stream->encodings.size() > 1) {
            // R5: the second-level split, computed fresh so the stats
            // reflect the stream's *current* share even before any frame
            // was sent.  Same rule as the stream split — one level down.
            std::vector<detail::EncodingShareResult> shares;
            if (config_.encoding_split_enabled) {
                shares = detail::allocate_encoding_shares(
                    stream->share_bps, stream->encodings,
                    config_.video_fps);
            }
            s.encodings.reserve(stream->encodings.size());
            for (std::size_t ei = 0; ei < stream->encodings.size(); ++ei) {
                const auto& enc = stream->encodings[ei];
                VideoEncodingStats e;
                e.encoding_id = enc.id;
                e.rid         = enc.rid;
                e.ssrc        = enc.ssrc;
                e.payload_type = enc.payload_type;
                e.width  = enc.width;
                e.height = enc.height;
                e.bitrate_bps =
                    average_bitrate_bps(enc.bytes_sent, elapsed_us);
                e.frames_sent    = enc.frames_sent;
                e.frames_encoded = enc.frames_encoded;
                e.packets_sent   = enc.packets_sent;
                e.bytes_sent     = enc.bytes_sent;
                e.keyframes_sent = enc.keyframes_sent;
                // R4: which layer is live, and at what send rate.  The
                // primary encoding (rid "") is not a simulcast layer, so
                // it reports is_active = false and 100 %.
                e.is_active = is_simulcast &&
                    enc.rid == impl_->video_state.simulcast.selected_rid;
                e.send_rate_percent = is_simulcast
                    ? detail::send_rate_percent_of(
                          impl_->video_state.simulcast, enc.rid)
                    : 100;
                // R5: the share this encoding was allocated by the
                // second-level split, and the rung that share affords.
                // Both stay at their defaults when the split is off
                // (today's behaviour).
                if (config_.encoding_split_enabled && ei < shares.size()) {
                    e.allocated_bps = shares[ei].allocated_bps;
                    e.ladder_level  = shares[ei].ladder_level;
                }
                s.encodings.push_back(std::move(e));
            }
        }
        out.push_back(std::move(s));
    }
}


// ---------------------------------------------------------------------------
// The per-source inbound entries (plan Track S / S2)
// ---------------------------------------------------------------------------
//
// The receive-side counterpart of the per-stream list above.
//
// The loss and the jitter figures come from the *receive pipelines*,
// which are the only parties that see a source's sequence space: the
// engine does not track the video sequence numbers, and the audio
// pipeline owns its own jitter estimate.  The pipelines publish a
// single aggregate each (there is one video receiver and one audio
// receiver), so the figure is attributed to the source the pipeline
// is actually working on -- the peer's video SSRC, and the inbound
// audio SSRC.

void NimRTCEngine::append_inbound_rtp_stats(
        std::vector<InboundRtpStats>& out) const noexcept {
    if (impl_ == nullptr) return;

    const auto& sources = impl_->inbound_state.sources();
    if (sources.empty()) return;

    // The video receiver's loss figure, and the audio receiver's.
    std::uint64_t video_packets_lost = 0;
    std::uint64_t video_frames_incomplete = 0;
    if (video_receiver_) {
        const auto rx = video_receiver_->stats();
        video_packets_lost = rx.sequence_gaps_seen;
        video_frames_incomplete = rx.frames_incomplete;
    }

    std::uint64_t audio_packets_lost = 0;
    std::uint32_t audio_jitter_ms = 0;
    std::uint32_t audio_delay_ms = 0;
    if (audio_receiver_) {
        const auto rx = audio_receiver_->stats();
        audio_packets_lost = rx.packets_lost;
        audio_jitter_ms = rx.jitter_ms;
        audio_delay_ms = rx.current_delay_ms;
    }

    const std::uint32_t video_ssrc = impl_->video_state.remote_video_ssrc_;
    const std::uint32_t audio_ssrc = impl_->rtcp.inbound_audio_ssrc();

    out.reserve(out.size() + sources.size());
    for (const auto& [ssrc, src] : sources) {
        InboundRtpStats entry;
        entry.ssrc = src.ssrc;
        entry.payload_type = src.payload_type;
        entry.kind = src.kind;
        entry.packets_received = src.packets_received;
        entry.bytes_received = src.bytes_received;
        entry.nacks_sent = src.nacks_sent;
        entry.frames_received = src.frames_received;

        // The loss and the jitter belong to the pipeline that owns the
        // source's sequence space.  A source the pipeline is not
        // working on reports zero rather than the other plane's
        // figure -- a wrong number is worse than no number.
        if (ssrc == video_ssrc) {
            entry.packets_lost = video_packets_lost;
            entry.frames_incomplete = video_frames_incomplete;
        } else if (ssrc == audio_ssrc) {
            entry.packets_lost = audio_packets_lost;
            entry.jitter_ms = audio_jitter_ms;
            entry.playout_delay_ms = audio_delay_ms;
        }

        // The RTP Stream Identifier (RFC 8852 §3.3) — the layer this
        // source's packets belong to (RFC 8853 §5.5).  Empty when the
        // peer never advertised the extension.
        {
            const auto rit =
                impl_->video_state.inbound_rid_by_ssrc.find(ssrc);
            if (rit != impl_->video_state.inbound_rid_by_ssrc.end()) {
                entry.rid = rit->second;
            }
        }

        out.push_back(std::move(entry));
    }
}

}  // namespace nimrtc::engine
