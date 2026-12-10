/**
 * @file nimrtc/net_feedback/net_feedback.hpp
 * @brief The receiver-side network-feedback collector (v1.2.0 M1, F2 + M2, F5).
 *
 * The module implements `plugins::INetFeedback`: it consumes the
 * receiver-side network signals of an inbound RTCP compound datagram —
 * the Receiver Report (loss, RTT, jitter), REMB (the receiver's own
 * bandwidth opinion) and transport-cc (the per-packet arrival series) —
 * and aggregates them into one `plugins::NetFeedbackSnapshot` the engine
 * can hand to the bandwidth estimator.
 *
 * It also owns the **signal-selection policy** (ADR-018 Decision 5): the
 * engine hands the collector the peer's negotiated capabilities and the
 * host's policy, and the collector resolves which signal is driving —
 * transport-cc when the peer negotiated it and its feedback is fresh,
 * loss/RTT otherwise.
 *
 * It owns no transport, opens no socket and sends nothing.  The wire
 * formats belong to the `rtp` module; this module only aggregates.
 *
 * The engine reaches it through the registry's net-feedback slot (the id
 * is "nimrtc_net_feedback"); it never includes this header, because the
 * engine may not depend on a concrete module (constraint L4).
 *
 * @see docs/adr/ADR-018-bandwidth-signal-policy.md
 * @see docs/plan/video-pipeline-v2-plan.md (Track F)
 */
#ifndef NIMRTC_NET_FEEDBACK_NET_FEEDBACK_HPP
#define NIMRTC_NET_FEEDBACK_NET_FEEDBACK_HPP

// Stability classification: NIMRTC_API_STABLE (visual marker;
// see ADR-015 / docs/plan/v0.13-plan.md).

#include <nimrtc/core/api_version.hpp>

#include <cstdint>
#include <array>
#include <deque>
#include <vector>

#include <nimrtc/core/bytes.hpp>
#include <nimrtc/core/time.hpp>
#include <nimrtc/plugins/net_feedback.hpp>

namespace nimrtc::net_feedback {

/** The built-in collector.
 *
 *  The collector is a pure aggregator: it holds the last snapshot it
 *  produced, the description of our own last Sender Report (needed to
 *  turn an LSR / DLSR pair into an RTT) and the RTP clock rate of
 *  the stream the feedback describes (needed to turn the report's jitter
 *  into milliseconds). */
class NIMRTC_API_STABLE Collector : public plugins::INetFeedback {
public:
    Collector();
    ~Collector() override;

    Collector(const Collector&) = delete;
    Collector& operator=(const Collector&) = delete;

    // IPlugin -----------------------------------------------------------
    const char* name() const noexcept override;
    plugins::Status open() noexcept override;
    void close() noexcept override;

    // Collector contract -------------------------------------------------

    void on_rtcp_block(std::uint8_t payload_type, std::uint8_t fmt,
                       core::ByteSpan block, core::TimePoint now) noexcept override;

    void on_local_sender_report(std::uint32_t lsr_mid32,
                                core::TimePoint sent_at) noexcept override;

    void set_stream_clock_rate(std::uint32_t hz) noexcept override;

    plugins::NetFeedbackSnapshot snapshot() const noexcept override;

    void reset() noexcept override;

    // ---- The policy (ADR-018 Decision 5) -------------------------------

    void set_config(const plugins::NetFeedbackConfig& config) noexcept override;
    plugins::NetFeedbackConfig config() const noexcept override;

    void set_peer_capabilities(const plugins::NetFeedbackCapabilities& caps) noexcept override;
    plugins::NetFeedbackCapabilities peer_capabilities() const noexcept override;

    bool transport_cc_unavailable() const noexcept override;

    void evaluate(core::TimePoint now) noexcept override;

private:
    void handle_receiver_report(core::ByteSpan block, core::TimePoint now) noexcept;
    void handle_remb(core::ByteSpan block, core::TimePoint now) noexcept;
    void handle_transport_cc(core::ByteSpan block, core::TimePoint now) noexcept;

    /** Recompute the snapshot's `source` from the signals seen so far. */
    void refresh_source(core::TimePoint now) noexcept;

    /** True when the last transport-cc feedback is older than the
     *  configured timeout (the freshness axis of the policy). */
    bool transport_cc_stale(core::TimePoint now) const noexcept;

    /** Fold one feedback's packet counts into the observation window and
     *  refresh the smoothed loss ratio.
     *
     *  RFC 8698 §5.1.2: the loss ratio is measured over an observation
     *  window (LOGWIN) and smoothed (ALPHA). */
    void update_loss_window(core::TimePoint now, std::uint32_t received,
                            std::uint32_t lost) noexcept;

    plugins::NetFeedbackSnapshot snap_{};

    /** The collector's configuration (policy + freshness timeout). */
    plugins::NetFeedbackConfig config_{};

    /** What the peer advertised (`a=rtcp-fb` of the remote description). */
    plugins::NetFeedbackCapabilities caps_{};

    /** True when the policy demands transport-cc but it is not usable. */
    bool transport_cc_unavailable_ = false;

    /** The RTP clock rate of the stream the feedback describes (0 = unknown). */
    std::uint32_t clock_rate_hz_ = 0;

    /** The middle 32 bits of the NTP timestamp of our last Sender Report. */
    std::uint32_t local_lsr_mid32_ = 0;

    /** When our last Sender Report went out. */
    core::TimePoint local_sr_sent_at_{};

    /** Whether a Sender Report has been announced at all. */
    bool has_local_sr_ = false;

    /** The cumulative loss of the previous Receiver Report, so the
     *  per-window loss count can be derived. */
    std::int32_t prev_cumulative_lost_ = 0;

    /** Whether `prev_cumulative_lost_` holds a real value. */
    bool has_prev_cumulative_lost_ = false;

    // ---- The windowed transport-cc loss ratio --------------------------
    //
    // RFC 8698 §5.1.2 measures the loss ratio over an observation window
    // (LOGWIN) and smooths it (ALPHA), because the ratio of a *single*
    // feedback is not a congestion event: one lost packet in a feedback
    // that carries two packets is a 50 % ratio and a single event.
    //
    // The window is measured on the feedback's arrival instants, because
    // the arrival-time series is relative to a sender-chosen reference
    // time and only the feedback's own arrival is an absolute instant
    // the receiver can observe.
    //
    // Each entry is one feedback's contribution, kept separately so the
    // window can roll: when a feedback falls out of the window, its
    // contribution is subtracted again.
    struct LossWindowEntry {
        /** When the feedback arrived. */
        core::TimePoint at{};
        /** The packets this feedback contributed to the window. */
        std::uint32_t received = 0;
        /** The packets this feedback contributed to the window as lost. */
        std::uint32_t lost = 0;
    };

    /** The contributions of the feedbacks inside the observation window. */
    std::deque<LossWindowEntry> loss_window_;

    /// Hard cap on loss-window entries. Time-based rolling alone is
    /// unbounded when feedback arrives faster than the window span;
    /// dropping oldest beyond the cap keeps memory and the O(n) sum
    /// bounded on long sessions. 4096 at 20 Hz = >200 s of feedback.
    static constexpr std::size_t kMaxLossWindowEntries = 4096;

    /** The smoothed loss ratio (RFC 8698 §5.1.2's p_loss). */
    double smoothed_loss_ratio_ = 0.0;

    /** Whether the smoothed ratio has been seeded by a first sample. */
    bool has_smoothed_loss_ratio_ = false;

    /** Whether the observation window has been filled at least once. */
    bool has_full_loss_window_ = false;

    // ---- The per-sequence-number accounting -----------------------------
    //
    // transport-cc feedbacks overlap: the draft says the base sequence
    // number "is not necessarily increased for every feedback; in the
    // case of reordering it may be decreased", and that "the status for
    // any packets previously reported as received must be marked as
    // 'Packet not received'".  So a packet that was already reported
    // appears again in the next feedback, this time as "not received".
    //
    // Counting that second appearance as another loss would double-count
    // every reordered packet, and counting it as a receipt would undo a
    // real loss.  Neither is right: the packet's fate was decided the
    // first time it was reported, so it is only counted once.
    //
    // ## Why a sliding window and not a scan
    //
    // The first implementation kept a vector of the accounted sequence
    // numbers and **scanned it** for every packet of every feedback.
    // That is quadratic in the feedback size, and the feedback size is
    // the number of packets the receiver has in flight: a few hundred
    // at a high bitrate.  A quadratic scan on the engine thread, at
    // transport-cc's 10-20 feedbacks a second, is a few million
    // comparisons a second doing nothing -- on the path that is
    // supposed to be the engine's cheapest.
    //
    // The transport-wide sequence number is 16 bits and moves forward,
    // so a packet can only reappear while the feedback windows still
    // overlap -- which is at most one feedback's worth of packets.  A
    // sliding window of sequence numbers, indexed by the sequence
    // number itself, therefore holds every entry that can still be
    // asked about, and the test is O(1).
    //
    // Each slot stores the sequence number it last held (*tagged*), so
    // a slot that has been recycled for a different sequence number is
    // recognised as a miss rather than as a false hit.  The window is
    // four times wider than the widest feedback the draft can describe
    // (a 16-bit packet-status vector), so a live entry is never
    // recycled while it can still be asked about.

    /** The width of the sliding window, in sequence numbers.
     *
     *  A feedback's packet-status vector is at most 65535 entries
     *  (the draft's `packet_status` length is 16 bits), and the
     *  overlap between two consecutive feedbacks is bounded by the
     *  feedback size.  4096 is comfortably wider than any real
     *  feedback, and it is a power of two so the index is a mask. */
    static constexpr std::size_t kSeqWindow = 4096;

    /** The sequence number each window slot last held. */
    std::array<std::uint16_t, kSeqWindow> accounted_seq_tags_{};

    /** The accounted-sequence bitmap, one bit per window slot. */
    std::array<std::uint64_t, kSeqWindow / 64> accounted_seq_bits_{};

    /** Account a transport-wide sequence number, if it is new.
     *
     * @return true when the sequence number had not been counted before.
     */
    bool account_sequence(std::uint16_t seq) noexcept;
};

/**
 * @brief Register the module's default plugins.
 *
 * Called by `core::register_all_default_plugins()` (through the registrar
 * table in `src/core/src/pal_default_registrars.cpp`).  It registers the
 * collector under the id "nimrtc_net_feedback" in the registry's
 * net-feedback category.
 *
 * Idempotent: the registration happens once, on the first call.
 */
void NIMRTC_API_STABLE register_default_plugins() noexcept;

} // namespace nimrtc::net_feedback
#endif // NIMRTC_NET_FEEDBACK_NET_FEEDBACK_HPP
