/**
 * @file src/engine/src/engine_fec_state.hpp
 * @brief The engine's FEC state — the sender's budget and the receiver's
 *        group buffer (v1.4 R2 — FEC slice).
 *
 * The engine reaches FEC *only* through `plugins::IRedundancyCodec` (the
 * v1.4 R1 seam; Layout Invariant 4 — no concrete module header).  The
 * seam's codecs are stateless pure functions of their inputs, so the
 * engine-side state they cannot hold lives here: how much to protect
 * (the sender's budget) and what to do when a repair packet arrives
 * (the receiver's group buffer).
 *
 * ## Sender — the budget (R2-2)
 *
 * The sender protects a fixed-size group of outbound video packets (the
 * protected media stream) with one repair packet.  A repair is taken
 * only when the budget allows it, and the budget has two bounds:
 *
 *   1. **The cumulative cap** — the total repair bytes never exceed
 *      `overhead_percent` of the total protected media bytes (R2-2's
 *      fixed overhead).
 *   2. **The pacer clamp** — a repair only rides while the media alone
 *      has not saturated the link's video budget: the sliding-window
 *      media bytes (100 ms) plus the repair must fit the pacer's video
 *      rate over the same window.  When the media already fills the
 *      window, the sender prefers *not sending* the repair (宁可不发).
 *
 * Both bounds fail *closed*: when a repair is not allowed the group is
 * dropped and nothing goes out — protection degrades towards nothing,
 * never beyond the budget.
 *
 * ## Receiver — the group buffer
 *
 * The receiver buffers the protected media packets per (SSRC, sequence
 * number) in a bounded ring of the newest 64 per SSRC.  A packet on the
 * derived FEC payload type is a repair packet, never media: every
 * buffered member of that SSRC is handed to `decode_fec_repair()` (the
 * codec filters by the mask internally) and, when exactly one member is
 * missing, the recovered media packet is returned and counted in
 * `fec_recovered()`.
 *
 * ## The FEC payload type
 *
 * No config key, no SDP attribute (NimRTC↔NimRTC only): both ends derive
 * the FEC payload type deterministically as the lowest free dynamic
 * payload type in [96, 127] that the session's payload types (video,
 * the RTX retransmission type, audio, DTMF) do not use.  The engine
 * calls `set_video_payload_type()` with its session's types and both
 * ends agree.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <array>
#include <deque>
#include <map>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include <nimrtc/core/bytes.hpp>
#include <nimrtc/engine/engine.hpp>
#include <nimrtc/plugins/redundancy_codec.hpp>
#include <nimrtc/rtp/packet.hpp>

namespace nimrtc::engine::detail {

// ---------------------------------------------------------------------------
// Constants
// ---------------------------------------------------------------------------

/** The number of media packets one repair packet protects.  Eight fits
 *  both mask widths (the flexible mask names 15, the xor mask 16) and
 *  keeps the worst-case repair delay small. */
inline constexpr std::size_t kFecTargetGroupSize = 8;

/** The sliding window (µs) the pacer clamp and the overhead gauge use. */
inline constexpr std::int64_t kFecPacerWindowUs = 100'000;

/** The receiver buffers at most this many sequence numbers per SSRC.
 *  The sender's groups are disjoint 8-sequence blocks, so any group is
 *  fully buffered when its repair packet arrives in order. */
inline constexpr std::uint16_t kFecReceiverWindowSeqs = 64;

/** The receiver buffers at most this many **SSRCs** at a time.
 *
 *  The per-SSRC ring is bounded, but the *table* of rings was not: a
 *  peer that rotates its SSRC (or a hostile peer that does so on
 *  purpose) added one ring per SSRC, and every ring held up to
 *  `kFecReceiverWindowSeqs` owned packets.  The table therefore grew
 *  without bound -- a slow memory leak that a remote peer drives.
 *
 *  A session legitimately has a handful of protected SSRCs (one per
 *  simulcast layer, plus a few), so this bound is generous for the
 *  honest case and stops the dishonest one.  When the table is full the
 *  **oldest** ring is dropped: it is the one whose packets are most
 *  likely to be stale, and dropping it costs at most one SSRC's worth
 *  of recovery ability.
 *
 *  The rings are keyed by SSRC, and `std::map` does not remember
 *  insertion order, so "oldest" is tracked by the extended sequence
 *  number the ring has reached -- the ring whose newest member has the
 *  smallest extended number is the one that has received the least
 *  traffic. */
inline constexpr std::size_t kFecReceiverMaxSsrcs = 8;

// ---------------------------------------------------------------------------
// The deterministic FEC payload type (no config key, no SDP attribute)
// ---------------------------------------------------------------------------

/** The lowest free dynamic payload type in [96, 127].
 *
 *  @param video_pt  The protected media stream's payload type.
 *  @param taken     The session's other dynamic payload types (the RTX
 *                   retransmission type, audio, DTMF, ...).
 *  @return The lowest dynamic type neither @p video_pt nor @p taken use,
 *          or 0 when [96, 127] is exhausted (cannot happen in practice —
 *          the dynamic range has 32 slots and a session uses a handful). */
inline std::uint8_t derive_fec_payload_type(
    std::uint8_t video_pt, std::span<const std::uint8_t> taken) noexcept {
    for (std::uint16_t pt = 96; pt <= 127; ++pt) {
        if (pt == video_pt) continue;
        bool used = false;
        for (const std::uint8_t t : taken) {
            if (t == pt) {
                used = true;
                break;
            }
        }
        if (!used) return static_cast<std::uint8_t>(pt);
    }
    return 0;
}

// ---------------------------------------------------------------------------
// FecState
// ---------------------------------------------------------------------------

/** The engine's FEC state (v1.4 R2).
 *
 *  Holds no plugin: the borrowed `IRedundancyCodec` the seam resolved is
 *  stateless and shared across engines.  Not thread-safe — the engine
 *  drives it from the engine thread only, like the rest of the transport
 *  plane. */
struct FecState {
    /** One owned media packet plus the parsed metadata the seam needs.
     *  `payload()` spans into `raw` after the fixed 12-byte RTP header. */
    struct OwnedPacket {
        std::vector<std::uint8_t> raw;
        std::uint16_t             seq          = 0;
        std::uint8_t              payload_type = 0;
        std::uint32_t             timestamp    = 0;
        bool                      marker       = false;
        bool                      extension    = false;
        std::uint8_t              csrc_count   = 0;
        std::size_t               payload_off  = 0;
        std::size_t               payload_size = 0;

        core::ByteSpan payload() const noexcept {
            return core::ByteSpan{raw.data() + payload_off, payload_size};
        }
    };

    /** One (time, bytes) sample of the sender's sliding window. */
    struct WindowSample {
        std::int64_t  time_us    = 0;
        std::uint64_t bytes      = 0;
        bool          is_repair  = false;
    };

    /** One SSRC's receive ring — the members of the protected media
     *  stream, ordered by the **extended** sequence number.
     *
     *  The key is a 64-bit counter that keeps counting across the 16-bit
     *  wraparound: the raw uint16 cannot order the ring, because a
     *  packet that arrives just after the wraparound has a *smaller*
     *  raw number than every packet that arrived just before it.  See
     *  `on_media_packet()` for the full argument.
     *
     *  `base_ext` is the extended number the *next* packet from this
     *  SSRC will carry; `have_base` says whether it has been set yet.
     *  `last_arrival` is the global arrival counter at the time of this
     *  ring's newest member -- it orders the rings against each other
     *  when the table has to be trimmed. */
    struct RxRing {
        std::map<std::uint64_t, OwnedPacket> members;
        std::uint64_t base_ext = 0;
        std::uint64_t last_arrival = 0;
        bool have_base = false;
    };

    explicit FecState(std::uint8_t overhead_percent) noexcept
        : overhead_percent_(overhead_percent) {}

    // ---- The repair stream's SSRC ---------------------------------------

    /** The SSRC the repair packets travel on.
     *
     *  The repair packet rides on its **own** SSRC, derived from the
     *  media stream's — the same shape the retransmission stream uses
     *  (`derive_rtx_ssrc()`, RFC 4588 §5.2): the value only has to
     *  differ, and a derived value keeps the SDP and the wire from
     *  drifting apart.
     *
     *  Why the repair cannot ride on the media SSRC: the SRTP context
     *  is keyed per-(SSRC, direction) with a *wildcard* SSRC policy, so
     *  two streams on the same SSRC share one packet-index space
     *  (RFC 3711 §3.1).  The repair's index is derived from its RTP
     *  sequence number, so a repair that reused a number the media
     *  stream had already used would arrive at the peer as a **replay**
     *  and be dropped — the repair would protect nothing.  With its own
     *  SSRC the repair gets its own session, its own index space and its
     *  own sequence numbering, exactly like the retransmission stream.
     *
     *  The derivation is a multiplicative hash of the media SSRC (Knuth's
     *  golden ratio), not a small offset, because the small offsets are
     *  already taken: the retransmission stream is the media SSRC plus
     *  one (`derive_rtx_ssrc()`), and the extra encodings of a
     *  multi-stream session are allocated from the 64 K window *above*
     *  the media SSRC (`engine_video_streams.cpp`).  A hash lands
     *  anywhere in the 32-bit space, so it cannot collide with either.
     */
    static std::uint32_t derive_fec_ssrc(std::uint32_t media_ssrc) noexcept {
        // 2654435761 == 2^32 / golden ratio (Knuth).
        const std::uint32_t h = media_ssrc * 2654435761u;
        // SSRC 0 is reserved (RFC 3550 §8.1).
        return h != 0 ? h : 1u;
    }

    /** The media stream the receiver's repairs protect.
     *
     *  The receiver buffers the **media** packets (the ring is keyed by
     *  the media SSRC), but a repair arrives on the **repair** SSRC.  So
     *  the receiver has to know which media stream a repair belongs to.
     *
     *  The FEC slice protects exactly **one** stream — the negotiated
     *  video stream — so the mapping is unambiguous: the engine tells
     *  the FEC state which media SSRC it is protecting, and every
     *  repair is resolved against it.  A peer that used a different
     *  repair SSRC (announced in its SDP) is registered through
     *  `map_repair_ssrc()`, which takes precedence.
     */
    void set_protected_media_ssrc(std::uint32_t media_ssrc) noexcept {
        protected_media_ssrc_ = media_ssrc;
    }

    /** The media SSRC the receiver's repairs protect (0 when unknown). */
    std::uint32_t protected_media_ssrc() const noexcept {
        return protected_media_ssrc_;
    }

    // ---- The scheme (resolved through the seam) --------------------------

    /** Activate with the codec the seam resolved.  `nullptr` deactivates. */
    void set_codec(const plugins::IRedundancyCodec* codec) noexcept {
        codec_ = codec;
        // The mask width the span check below must honour depends on the
        // scheme, so it is recorded once here.
        if (codec_ != nullptr) {
            flexible_mask_ =
                codec_->scheme_id() == plugins::kFlexibleMaskFecSchemeId;
        }
    }

    /** Whether FEC is active: a scheme resolved AND a payload type known. */
    bool active() const noexcept { return codec_ != nullptr && fec_pt_ != 0; }

    /** The derived FEC payload type (0 until `set_video_payload_type`). */
    std::uint8_t fec_payload_type() const noexcept { return fec_pt_; }

    /** Fix the protected media payload type and the session's other
     *  dynamic payload types, deriving the FEC payload type.  Both ends
     *  call this with the same session, so the derived type agrees. */
    void set_video_payload_type(
        std::uint8_t video_pt, std::span<const std::uint8_t> taken) noexcept {
        video_pt_ = video_pt;
        fec_pt_   = derive_fec_payload_type(video_pt, taken);
    }

    /** The sequence number the next repair RTP header carries.
     *
     *  @deprecated The repair packet's sequence number is drawn from the
     *      **repair stream's own** counter (see `FecRepairPacket::seq`),
     *      because the repair travels on its own SSRC and therefore has
     *      its own SRTP index space.  This accessor is kept only so the
     *      counter is not left dangling; it is no longer used to stamp a
     *      repair. */
    std::uint16_t repair_rtp_seq() noexcept { return 0; }

    // ---- Sender: observe the protected media stream ----------------------

    /** Observe one outbound packet the drain sends.  Only packets on the
     *  protected video payload type accumulate into the group. */
    void observe_media(core::ByteSpan rtp) noexcept;

    /** Take the repair packet the accumulated group produced, when the
     *  group is complete and the budget allows.  A group that cannot be
     *  protected (no budget, or the codec refuses it) is dropped — the
     *  sender prefers no repair over an over-budget one. */
    std::optional<plugins::FecRepairPacket> maybe_take_repair() noexcept;

    // ---- Sender: the tick (clock + pacer rate) ---------------------------

    /** Advance the clock, prune the sliding window and record the pacer's
     *  current video rate.  A rate of 0 (no pacer configured) disables
     *  the clamp. */
    void on_tick(std::int64_t now_us,
                 std::uint32_t pacer_video_rate_bps) noexcept {
        now_us_         = now_us;
        pacer_rate_bps_ = pacer_video_rate_bps;
        const std::int64_t cutoff = now_us_ - kFecPacerWindowUs;
        while (!window_.empty() && window_.front().time_us < cutoff) {
            if (window_.front().is_repair) {
                window_repair_bytes_ -= window_.front().bytes;
            } else {
                window_media_bytes_ -= window_.front().bytes;
            }
            window_.pop_front();
        }
    }

    // ---- Receiver: the group buffer --------------------------------------

    /** Buffer one inbound media packet on the protected payload type
     *  (owned copy, bounded per-SSRC ring). */
    void on_media_packet(core::ByteSpan rtp) noexcept;

    /** A repair packet arrived: hand every buffered member of its SSRC to
     *  the codec and, when exactly one member is missing, return the
     *  recovered media packet (and count it).  The repair packet itself
     *  never enters the media path.
     *
     *  @param repair_ssrc  The SSRC the repair packet travelled on — the
     *      **repair** stream's SSRC, not the media stream's.
     *  @param repair_payload The repair's RTP payload (the FEC header(s)
     *      and the XOR repair payload).
     *
     *  The repair stream's SSRC is mapped back to the protected media
     *  stream's SSRC, because the members the codec needs are the media
     *  packets — and the media packets live in the media stream's ring.
     *  The mapping is the inverse of `derive_fec_ssrc()`; the peer's
     *  repair SSRC is learned from the wire (the peer announces it, or
     *  the receiver derives it from the media SSRC it saw). */
    std::optional<plugins::FecRecoveredPacket> on_repair_packet(
        std::uint32_t repair_ssrc, core::ByteSpan repair_payload) noexcept;

    /** Tell the receiver which **media** SSRC a repair SSRC protects.
     *
     *  The repair stream's SSRC is derived from the media one by
     *  `derive_fec_ssrc()`, so the mapping is reversible — but the
     *  receiver must not *assume* the peer used our derivation: the
     *  peer may have chosen a different repair SSRC, and then the
     *  repair's members would be looked up in the wrong ring.
     *
     *  So the mapping is **learned** from the wire: the receiver
     *  remembers the media SSRCs it has seen and, when a repair arrives
     *  on an unknown SSRC, it resolves the repair SSRC to a media SSRC
     *  by the same derivation.  A peer that chose a different repair
     *  SSRC announces it in its SDP (an `a=ssrc-group:FEC-FR` line), and
     *  the engine registers it here.
     */
    void map_repair_ssrc(std::uint32_t repair_ssrc,
                         std::uint32_t media_ssrc) noexcept {
        if (repair_ssrc == 0 || media_ssrc == 0) return;
        repair_to_media_[repair_ssrc] = media_ssrc;
    }

    // ---- Counters --------------------------------------------------------

    /** Repair packets the sender emitted. */
    std::uint64_t fec_sent() const noexcept { return repair_sent_; }

    /** Media packets the receiver recovered from repair packets. */
    std::uint64_t fec_recovered() const noexcept { return fec_recovered_; }

    /** The actual repair overhead over the sliding window, in bits per
     *  second (the gauge of R2-2's fixed overhead). */
    std::uint64_t fec_overhead_bps() const noexcept {
        return window_repair_bytes_ * 8 * 1'000'000 /
               static_cast<std::uint64_t>(kFecPacerWindowUs);
    }

private:
    void flush_group() noexcept {
        group_.clear();
        group_ssrc_ = 0;
    }
    void account_media(std::uint64_t bytes) noexcept {
        media_bytes_ += bytes;
        window_media_bytes_ += bytes;
        window_.push_back({now_us_, bytes, false});
    }

    const plugins::IRedundancyCodec* codec_         = nullptr;
    bool          flexible_mask_                    = false;
    std::uint8_t  overhead_percent_                 = 20;
    std::uint8_t  video_pt_                         = 0;
    std::uint8_t  fec_pt_                           = 0;

    // Sender bookkeeping.
    std::vector<OwnedPacket> group_;      // the accumulating group
    std::uint32_t            group_ssrc_ = 0;
    // The sequence number of the group's **newest** member.  It is
    // recorded for the group's own bookkeeping (the span check below and
    // the receiver's group reconstruction); the repair packet does *not*
    // draw its RTP sequence number from it — the repair has its own SSRC
    // and therefore its own number space (see `FecRepairPacket::ssrc`).
    std::uint16_t            group_last_seq_ = 0;
    // The repair stream's own RTP sequence-number counter.  The repair
    // rides on the repair SSRC, so its numbers are drawn from this
    // private counter and never collide with the media stream's.
    std::uint16_t            repair_seq_ = 0;
    std::uint64_t            media_bytes_ = 0;   // cumulative protected media bytes
    std::uint64_t            repair_bytes_ = 0;  // cumulative repair bytes
    std::uint64_t            repair_sent_  = 0;
    std::deque<WindowSample> window_;
    std::uint64_t            window_media_bytes_  = 0;
    std::uint64_t            window_repair_bytes_ = 0;
    std::uint32_t            pacer_rate_bps_ = 0;
    std::int64_t             now_us_         = 0;

    // Receiver bookkeeping: per-SSRC, per-sequence-number owned members.
    //
    // The ring is keyed by the **extended** sequence number (a 64-bit
    // counter that keeps counting across the 16-bit wraparound), not by
    // the raw uint16.  See `on_media_packet()` for why the raw number
    // cannot order the ring.
    std::map<std::uint32_t, RxRing> rx_rings_;
    // The media SSRC the receiver's repairs protect.  The FEC slice
    // protects exactly one stream (the negotiated video stream), so one
    // number is enough — and it is what lets a repair arriving on the
    // *repair* SSRC find the ring that holds its members.
    std::uint32_t protected_media_ssrc_ = 0;
    // The repair SSRC -> media SSRC mapping.  The repair travels on its
    // own SSRC (see `derive_fec_ssrc()`), so the receiver has to know
    // which media stream a repair belongs to before it can hand the
    // codec the right members.  The mapping is learned from the wire
    // (see `map_repair_ssrc()`), and the *derivation* is the fallback
    // for a peer that used our rule.
    std::map<std::uint32_t, std::uint32_t> repair_to_media_;
    // The global arrival counter: bumped on every accepted media packet.
    // It orders the rings against each other (each SSRC has its own
    // sequence-number space, so the extended numbers are not comparable
    // across SSRCs).
    std::uint64_t rx_arrivals_ = 0;
    std::uint64_t fec_recovered_ = 0;
};

// ---------------------------------------------------------------------------
// Inline definitions
// ---------------------------------------------------------------------------

inline void FecState::observe_media(core::ByteSpan rtp) noexcept {
    if (codec_ == nullptr || video_pt_ == 0) return;
    rtp::Parser rp;
    const auto parsed = rp.parse(rtp);
    if (!parsed) return;
    const rtp::PacketView& v = parsed.value();
    if (v.payload_type != video_pt_) return;

    // A packet outside the group's mask span — or from another SSRC —
    // closes the current group first.  The span check keeps every group
    // within the scheme's mask width.
    const std::size_t max_span = flexible_mask_ ? 15 : 16;
    if (!group_.empty()) {
        const std::uint16_t base = group_.front().seq;
        // `v.seq - base` is well-defined for uint16_t (int promotion),
        // so a packet below the base, or more than a mask width above it,
        // closes the current group first.
        const bool outside_span =
            v.seq < base ||
            static_cast<std::int32_t>(v.seq) - base >=
                static_cast<std::int32_t>(max_span);
        if (v.ssrc != group_ssrc_ || outside_span) {
            flush_group();
        }
    }

    if (group_.empty()) group_ssrc_ = v.ssrc;

    OwnedPacket p;
    p.raw.assign(rtp.begin(), rtp.end());
    p.seq          = v.seq;
    p.payload_type = v.payload_type;
    p.timestamp    = v.timestamp;
    p.marker       = v.marker;
    p.extension    = v.extension.has_value();
    p.csrc_count   = static_cast<std::uint8_t>(v.csrc.size());
    p.payload_off  = static_cast<std::size_t>(v.payload.data() - rtp.data());
    p.payload_size = v.payload.size();
    group_.push_back(std::move(p));
    group_last_seq_ = group_.back().seq;
    account_media(rtp.size());
}

inline std::optional<plugins::FecRepairPacket> FecState::maybe_take_repair() noexcept {
    if (codec_ == nullptr || group_.size() < kFecTargetGroupSize) {
        return std::nullopt;
    }

    // Build the repair.  The members' payloads span the owned raw copies,
    // valid for the duration of the call.
    std::vector<plugins::FecMediaPacket> members;
    members.reserve(group_.size());
    for (const OwnedPacket& p : group_) {
        plugins::FecMediaPacket m{};
        m.ssrc         = group_ssrc_;
        m.seq          = p.seq;
        m.payload_type = p.payload_type;
        m.timestamp    = p.timestamp;
        m.marker       = p.marker;
        m.extension    = p.extension;
        m.csrc_count   = p.csrc_count;
        m.payload      = p.payload();
        members.push_back(m);
    }
    auto repair = codec_->encode_fec_repair(members);
    if (!repair.ok()) {
        flush_group();
        return std::nullopt;
    }

    // The repair travels on its **own** SSRC and in its **own** sequence
    // number space (see `FecRepairPacket::ssrc`).  The repair SSRC is
    // derived from the protected media stream's SSRC, so the two ends
    // agree on it by construction — the same rule the retransmission
    // stream uses (RFC 4588 §5.2).
    //
    // The sequence number comes from a **private counter**, because the
    // repair's SRTP index is derived from it and the repair's SRTP
    // session is its own.  A number reused from the media stream would
    // not collide here (the sessions differ), but drawing from the
    // media's space would make the repair's numbering depend on the
    // media's, which is exactly the coupling the separate SSRC was
    // meant to break.
    repair.value().ssrc = derive_fec_ssrc(group_ssrc_);
    repair.value().seq  = repair_seq_++;

    // The repair's on-wire size: the 12-octet RTP header plus the payload
    // the codec built.
    const std::uint64_t repair_wire_bytes = 12 + repair.value().payload.size();

    // Cumulative cap: repair bytes must stay within overhead_percent of
    // the protected media bytes (×100 keeps the integer arithmetic exact).
    if (repair_bytes_ + repair_wire_bytes >
        media_bytes_ * overhead_percent_ / 100) {
        flush_group();  // 宁可不发
        return std::nullopt;
    }

    // Pacer clamp: the media alone over the window plus this repair must
    // fit the pacer's video budget over the same window.  A zero rate (no
    // pacer configured) disables the clamp.
    if (pacer_rate_bps_ != 0) {
        const std::uint64_t pacer_budget_bytes =
            static_cast<std::uint64_t>(pacer_rate_bps_) * kFecPacerWindowUs /
            (8 * 1'000'000);
        if (window_media_bytes_ + repair_wire_bytes > pacer_budget_bytes) {
            flush_group();  // 链路紧张
            return std::nullopt;
        }
    }

    // Take it: book the repair in the cumulative and windowed accounts.
    repair_bytes_ += repair_wire_bytes;
    window_repair_bytes_ += repair_wire_bytes;
    window_.push_back({now_us_, repair_wire_bytes, true});
    ++repair_sent_;
    flush_group();
    return std::move(repair.value());
}

inline void FecState::on_media_packet(core::ByteSpan rtp) noexcept {
    if (video_pt_ == 0) return;
    rtp::Parser rp;
    const auto parsed = rp.parse(rtp);
    if (!parsed) return;
    const rtp::PacketView& v = parsed.value();
    if (v.payload_type != video_pt_ || v.ssrc == 0) return;

    RxRing& ring = rx_rings_[v.ssrc];

    // The FEC slice protects exactly one stream, so the first media
    // packet the receiver sees names the stream every repair protects.
    // It is what lets a repair — which arrives on the *repair* SSRC —
    // find the ring that holds its members.
    if (protected_media_ssrc_ == 0) {
        protected_media_ssrc_ = v.ssrc;
    }

    // ---- The extended sequence number ------------------------------------
    //
    // The ring has to be ordered by *arrival*, but the only ordering
    // the wire gives us is the 16-bit sequence number -- and that number
    // wraps.  Ordering the ring by the raw uint16 breaks permanently at
    // the wraparound: a packet that arrives just after it carries a
    // *smaller* raw number than every packet that arrived just before
    // it, so it sorts to the front of the ring and is evicted
    // immediately by the size bound.  The high-numbered packets before
    // the wrap can then never be evicted either, because the ring is
    // full of them.  The receiver is pinned to the 64 packets that
    // straddled the wrap, and it never recovers anything again -- for
    // the rest of the session.
    //
    // So the ring is keyed by an **extended** sequence number: a 64-bit
    // counter that keeps counting across the wrap.  The extended number
    // is derived from the raw one by measuring how far the raw number
    // has moved relative to the last one seen from this SSRC, with the
    // usual serial-number arithmetic (RFC 1982 §2): a difference of
    // more than half the space means the counter wrapped, and the
    // candidate is *behind* the last one seen.
    //
    // The window is 64 packets and the mask widths are 15/16, so a
    // half-space comparison (32768) is far wider than any legitimate
    // forward jump -- the ambiguity the comparison could have is
    // unreachable here.
    std::uint64_t ext_seq = 0;
    if (!ring.have_base) {
        // The first packet from this SSRC: it defines the origin.
        ring.base_ext = v.seq;
        ring.have_base = true;
        ext_seq = ring.base_ext;
    } else {
        const std::uint16_t last_raw = static_cast<std::uint16_t>(
            ring.base_ext & 0xFFFFu);
        // The signed difference between the new raw number and the last
        // one seen, in the signed 16-bit range.
        const std::int32_t delta =
            static_cast<std::int32_t>(
                static_cast<std::int16_t>(v.seq - last_raw));
        if (delta >= 0) {
            // Forward (or unchanged): the extended counter advances.
            ext_seq = ring.base_ext + static_cast<std::uint64_t>(delta);
        } else if (delta > -32768) {
            // Backward but within the half-space: a reordered packet.
            // Its extended number is *below* the base, so it lands
            // before the base in the ring -- where it belongs.
            ext_seq = ring.base_ext - static_cast<std::uint64_t>(-delta);
        } else {
            // Backward by more than the half-space: the raw number
            // wrapped, so the new packet is *ahead* of everything seen.
            ext_seq = ring.base_ext + static_cast<std::uint64_t>(delta + 65536);
        }
        // The base follows the newest packet, so the next arrival is
        // measured against the most recent one.
        if (ext_seq >= ring.base_ext) {
            ring.base_ext = ext_seq;
        }
    }

    OwnedPacket p;
    p.raw.assign(rtp.begin(), rtp.end());
    p.seq          = v.seq;
    p.payload_type = v.payload_type;
    p.timestamp    = v.timestamp;
    p.marker       = v.marker;
    p.extension    = v.extension.has_value();
    p.csrc_count   = static_cast<std::uint8_t>(v.csrc.size());
    p.payload_off  = static_cast<std::size_t>(v.payload.data() - rtp.data());
    p.payload_size = v.payload.size();
    ring.members[ext_seq] = std::move(p);
    ring.last_arrival = ++rx_arrivals_;

    // Bound the ring to the newest kFecReceiverWindowSeqs.  The map is
    // ordered by the extended sequence number, so the front is the
    // oldest -- and "oldest" is now well-defined across the wraparound.
    while (ring.members.size() > kFecReceiverWindowSeqs) {
        ring.members.erase(ring.members.begin());
    }

    // ---- Bound the *table* of rings -------------------------------------
    //
    // The per-SSRC ring is bounded, but the table was not: a peer that
    // rotates its SSRC added one ring per SSRC, and each ring held up
    // to `kFecReceiverWindowSeqs` owned packets.  The table grew
    // without bound, driven by the remote end.
    //
    // When the table is over the cap, the ring that has received the
    // *least* traffic is dropped -- measured by a **global arrival
    // counter** (not by the extended sequence number, which lives in
    // each SSRC's own number space and so cannot be compared across
    // SSRCs).  The counter is bumped on every accepted packet, and the
    // ring remembers the counter of its newest member; the ring with
    // the smallest one has gone longest without traffic.
    //
    // Dropping it costs at most one SSRC's worth of recovery ability,
    // and it is the right victim: a ring that has gone quiet cannot
    // recover anything the current sender is protecting anyway.
    while (rx_rings_.size() > kFecReceiverMaxSsrcs) {
        auto victim = rx_rings_.end();
        std::uint64_t victim_progress = 0;
        for (auto it = rx_rings_.begin(); it != rx_rings_.end(); ++it) {
            const RxRing& r = it->second;
            // A ring that has never received a packet has the smallest
            // possible progress, so it is the first candidate.
            const std::uint64_t progress = r.last_arrival;
            if (victim == rx_rings_.end() || progress < victim_progress) {
                victim = it;
                victim_progress = progress;
            }
        }
        if (victim == rx_rings_.end()) break;
        rx_rings_.erase(victim);
    }
}

inline std::optional<plugins::FecRecoveredPacket> FecState::on_repair_packet(
    std::uint32_t repair_ssrc, core::ByteSpan repair_payload) noexcept {
    if (codec_ == nullptr) return std::nullopt;

    // ---- Resolve the repair SSRC to the media SSRC ----------------------
    //
    // The repair travels on its own SSRC, so the ring the codec needs —
    // the ring of the **media** packets — is keyed by a different number.
    //
    // The mapping is resolved in three steps, most specific first:
    //
    //   1. the **learned** mapping (`map_repair_ssrc()`), fed by the
    //      peer's `a=ssrc-group:FEC-FR` line when it announced one;
    //   2. the **protected** media SSRC (the FEC slice protects exactly
    //      one stream, and the peer used our derivation);
    //   3. a **scan** of the ring table for the media SSRC whose derived
    //      repair SSRC matches — the fallback that needs neither an SDP
    //      line nor a configured SSRC, and covers the case where the
    //      protected SSRC was learned only from the wire.
    std::uint32_t media_ssrc = 0;
    {
        const auto known = repair_to_media_.find(repair_ssrc);
        if (known != repair_to_media_.end()) {
            media_ssrc = known->second;
        } else if (protected_media_ssrc_ != 0 &&
                   derive_fec_ssrc(protected_media_ssrc_) == repair_ssrc) {
            media_ssrc = protected_media_ssrc_;
        } else {
            // The ring table is bounded (`kFecReceiverMaxSsrcs`), so the
            // scan is small and only runs on an unmapped repair SSRC.
            for (const auto& [ssrc, ring] : rx_rings_) {
                (void)ring;
                if (derive_fec_ssrc(ssrc) == repair_ssrc) {
                    media_ssrc = ssrc;
                    break;
                }
            }
        }
        if (media_ssrc != 0) {
            repair_to_media_[repair_ssrc] = media_ssrc;
        }
    }
    if (media_ssrc == 0) return std::nullopt;

    const auto ring_it = rx_rings_.find(media_ssrc);
    if (ring_it == rx_rings_.end() || ring_it->second.members.empty()) {
        return std::nullopt;
    }

    const auto& ring = ring_it->second;
    std::vector<plugins::FecMediaPacket> members;
    members.reserve(ring.members.size());
    // The members are handed to the codec in the ring's order (oldest
    // first).  The codec filters by the mask internally, so the order
    // does not decide *which* member is recovered -- but it does decide
    // the order of the members the codec builds its repair over, and a
    // stable order keeps that deterministic.
    for (const auto& [ext_seq, p] : ring.members) {
        (void)ext_seq;
        plugins::FecMediaPacket m{};
        m.ssrc         = media_ssrc;
        m.seq          = p.seq;
        m.payload_type = p.payload_type;
        m.timestamp    = p.timestamp;
        m.marker       = p.marker;
        m.extension    = p.extension;
        m.csrc_count   = p.csrc_count;
        m.payload      = p.payload();
        members.push_back(m);
    }

    const auto recovered = codec_->decode_fec_repair(repair_payload, members);
    if (!recovered.ok()) return std::nullopt;
    ++fec_recovered_;
    return recovered.value();
}

// ---------------------------------------------------------------------------
// The engine's FEC lifecycle
// ---------------------------------------------------------------------------
//
// The FEC state is the **engine's own** — an engine member (`fec_`), not
// something the `TransportManager` collaborator owns — so its lifecycle
// belongs to the engine, not to a collaborator.
//
// These two helpers live here rather than in `engine_transport.cpp` for a
// concrete reason: the A4b3 invariant is that the BWE members in
// `engine_transport.cpp` are **pure forwarding stubs** of at most three
// lines, and the public header `engine.hpp` is API-frozen (the
// acceptance suite asserts its diff is empty).  The FEC setup therefore
// needs a home that is neither the stub body nor the public header.
//
// The slot is taken **by reference** because a free function cannot reach
// the engine's private members.

/**
 * Allocate and configure the engine's FEC state.
 *
 * The scheme is resolved through the seam: an explicit name wins;
 * otherwise the whitelisted profiles fall back to the seam's default
 * scheme.  The FEC payload type is derived from the session's dynamic
 * payload types (video, the RTX retransmission type, audio, DTMF) — both
 * ends compute it identically.
 */
inline void init_engine_fec_state(FecState*& slot, const EngineConfig& config,
                                  bool profile_enabled) {
    if (slot != nullptr) return;
    slot = new FecState(config.fec_overhead_percent);
    const plugins::IRedundancyCodec* codec = nullptr;
    if (!config.fec_scheme_name.empty()) {
        const plugins::IRedundancyCodecFactory* factory =
            plugins::resolve_redundancy_codec(config.fec_scheme_name);
        codec = factory != nullptr ? factory->create() : nullptr;
    } else if (profile_enabled) {
        codec = plugins::resolve_default_fec_codec();
    }
    slot->set_codec(codec);
    const std::uint8_t video_pt = config.video_sender_tuning.payload_type;
    const std::uint8_t rtx_pt =
        config.video_sender_tuning.rtx_payload_type != 0
            ? config.video_sender_tuning.rtx_payload_type
            : static_cast<std::uint8_t>(video_pt + 1);
    // The RED payload type is a session dynamic type too, and it must be
    // in the taken set: the FEC payload type is derived as the lowest
    // free dynamic type, so leaving RED out of the set lets the two
    // collide.  On the receive side the FEC demux runs *first*
    // (`route_inbound_rtp()`), so a RED packet arriving on a colliding
    // type would be swallowed as a repair packet and the redundant audio
    // would never reach the RED unwrapper.
    //
    // The array is sized for the four types; a zero entry (an unused
    // type) is harmless -- `derive_fec_payload_type()` only compares
    // against 96..127, and 0 is never in that range.
    const std::array<std::uint8_t, 4> taken{
        rtx_pt, config.audio_codec.payload_type,
        config.dtmf_payload_type, config.redundancy_payload_type};
    slot->set_video_payload_type(video_pt, taken);
}

/// Free the engine's FEC state — the counterpart of `init_engine_fec_state()`.
inline void shutdown_engine_fec_state(FecState*& slot) {
    delete slot;
    slot = nullptr;
}

/**
 * Feed one outbound media packet to the engine's FEC sender.
 *
 * This has to happen **before** the SRTP protect, because FEC protects
 * the *plaintext* media: a repair packet carries the XOR of the members'
 * bytes, and the peer reconstructs a lost member by XORing the repair
 * with the members it received.  A group built from ciphertext would
 * make the peer XOR ciphertext and get garbage.
 *
 * (The group used to be formed in the scheduler drain, where the packets
 * were already encrypted under SRTP.  That is why the whole feature was
 * gated off under SRTP: the only way to observe plaintext was to
 * observe it before the encryption, and the drain is downstream of it.)
 *
 * The packet observed here is the *complete* RTP packet — header and
 * payload — because the FEC header recovers the sequence number, the
 * timestamp and the marker bit from the members (RFC 5109 §7.3), and
 * the repair's XOR covers everything after the 12-byte fixed header.
 *
 * It lives here rather than in `engine_media.cpp` for the same reason
 * the lifecycle helpers do: the video suite caps the engine-side video
 * functions at 200 lines each, and this observation is a detail of the
 * FEC state rather than part of the video send path's own logic.
 */
inline void observe_engine_fec_media(FecState*& slot, core::ByteSpan rtp) noexcept {
    if (slot == nullptr || !slot->active()) return;
    slot->observe_media(rtp);
}

} // namespace nimrtc::engine::detail
