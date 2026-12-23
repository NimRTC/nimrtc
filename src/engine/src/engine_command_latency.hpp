/**
 * @file src/engine/src/engine_command_latency.hpp
 * @brief PRIVATE engine collaborator: the command -> display latency.
 *
 * ## What it measures
 *
 * The remote-desktop product promise is that a command acts on the
 * picture the operator was looking at.  The *binding* says which frame
 * that was (the `ref_frame` id); this collaborator says how long the
 * round took: from the instant the command went out to the instant a
 * frame that reflects it was displayed.
 *
 * ## The pairing rule
 *
 * It is the same heuristic the QoE seam uses for the input-to-photon
 * metric (`engine_qoe_seam.hpp`), stated once here so the two cannot
 * drift:
 *
 *   - the command carries the id of the frame the operator acted on;
 *   - the frames that come back carry **increasing** ids in the same
 *     space;
 *   - so the first displayed frame whose id is **strictly greater**
 *     than the command's id is the frame that reflects it.
 *
 * A command that was not bound to a frame (nothing was displayed yet)
 * is paired with the **next** displayed frame -- the best the engine
 * can do without a binding.
 *
 * ## Why the engine owns this and not the QoE module
 *
 * The QoE collector computes percentiles *when a collector is
 * configured*.  This metric must exist without one: it is the number the
 * teleop host reads to decide whether the link is still usable, and it
 * is published on the engine's own statistics.  The rule above is the
 * only policy involved, and it lives in one place.
 *
 * ## Determinism
 *
 * The state never reads a clock: the caller passes both instants.  So a
 * test can inject a known latency and assert on the resulting
 * mean / max / p99 exactly.
 *
 * This header is PRIVATE: it is not installed and no public header
 * includes it (Layout Invariant 4).
 */

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <vector>

namespace nimrtc::engine::detail {

/** One in-flight command, waiting for the frame that reflects it. */
struct PendingCommand {
    /** When the command went out, in microseconds on the engine clock. */
    std::int64_t sent_ts_us = 0;
    /** The frame the operator acted on; empty when nothing was displayed. */
    std::optional<std::uint64_t> ref_frame_id;
};

/**
 * @brief The command -> display latency samples.
 *
 * The samples are kept in a fixed-capacity ring (the same bounded-reservoir
 * trade-off the QoE estimator makes: the percentiles describe the recent
 * window, the maximum covers the whole session).  The pending commands are
 * bounded too -- a command whose reflecting frame never arrives must not
 * pin an entry forever.
 */
class CommandLatencyState {
public:
    /** How many samples the percentile estimator retains. */
    static constexpr std::size_t kCapacity = 1024;

    /** How many commands may wait for their frame at once. */
    static constexpr std::size_t kMaxPending = 256;

    /** Record a command that went out.
     *
     *  @param sent_ts_us    the send instant (engine clock, microseconds).
     *  @param ref_frame_id  the frame the operator acted on, or empty.
     */
    void note_command(std::int64_t sent_ts_us,
                      std::optional<std::uint64_t> ref_frame_id) noexcept {
        PendingCommand p;
        p.sent_ts_us = sent_ts_us;
        p.ref_frame_id = ref_frame_id;
        pending_.push_back(p);
        // The bound: the oldest command is forgotten rather than pinning
        // an entry forever.  It is *counted*, so the loss is visible.
        while (pending_.size() > kMaxPending) {
            pending_.pop_front();
            ++unmatched_;
        }
    }

    /** Record a displayed frame and pair it with every command it
     *  reflects.
     *
     *  A command that carries a frame id is paired when the displayed id is
     *  strictly greater (the frame reflects every command sent before it).
     *  A command with no binding can only be paired with the *next*
     *  displayed frame -- one command per frame, the oldest first.  Pairing
     *  all of them with the same frame would attribute one frame's latency
     *  to every unbound command in flight and hide the real wait of the
     *  rest.
     *
     *  @param displayed_ts_us  the display instant (engine clock).
     *  @param ref_frame_id     the displayed frame's id, or empty when the
     *                          frame could not be resolved.
     */
    void note_displayed(std::int64_t displayed_ts_us,
                        std::optional<std::uint64_t> ref_frame_id) noexcept {
        bool unbound_paired = false;
        for (auto it = pending_.begin(); it != pending_.end();) {
            bool reflects = false;
            if (it->ref_frame_id.has_value()) {
                reflects = ref_frame_id.has_value() &&
                           *ref_frame_id > *it->ref_frame_id;
            } else if (!unbound_paired) {
                reflects = true;
                unbound_paired = true;
            }
            if (!reflects) {
                ++it;
                continue;
            }
            add_sample(displayed_ts_us - it->sent_ts_us);
            it = pending_.erase(it);
        }
    }

    /** The number of commands that were paired with a displayed frame. */
    [[nodiscard]] std::uint64_t matched() const noexcept { return total_; }

    /** The commands that were forgotten before their frame arrived. */
    [[nodiscard]] std::uint64_t unmatched() const noexcept { return unmatched_; }

    /** The commands still waiting for their frame. */
    [[nodiscard]] std::size_t pending() const noexcept { return pending_.size(); }

    /** The mean of every sample ever recorded, in microseconds. */
    [[nodiscard]] std::int64_t mean_us() const noexcept {
        if (total_ == 0) return 0;
        return static_cast<std::int64_t>(sum_ / static_cast<double>(total_) + 0.5);
    }

    /** The worst latency ever observed, in microseconds. */
    [[nodiscard]] std::int64_t max_us() const noexcept { return max_; }

    /** The 99th percentile of the retained samples (nearest rank). */
    [[nodiscard]] std::int64_t p99_us() const {
        if (samples_.empty()) return 0;
        std::vector<std::int64_t> sorted{samples_.begin(), samples_.end()};
        std::sort(sorted.begin(), sorted.end());
        const std::size_t rank = static_cast<std::size_t>(
            static_cast<double>(sorted.size()) * 0.99 + 0.999999);
        const std::size_t index = rank == 0 ? 0 : std::min(rank - 1, sorted.size() - 1);
        return sorted[index];
    }

    /** Forget everything (a session reset). */
    void reset() noexcept {
        pending_.clear();
        samples_.clear();
        next_ = 0;
        total_ = 0;
        sum_ = 0.0;
        max_ = 0;
        unmatched_ = 0;
    }

private:
    void add_sample(std::int64_t latency_us) noexcept {
        if (latency_us < 0) latency_us = 0;  // a clock that went backwards
        if (samples_.size() < kCapacity) {
            samples_.push_back(latency_us);
        } else {
            samples_[next_] = latency_us;
        }
        next_ = (next_ + 1) % kCapacity;
        ++total_;
        sum_ += static_cast<double>(latency_us);
        if (latency_us > max_) max_ = latency_us;
    }

    /// The commands waiting for their reflecting frame, in send order.
    std::deque<PendingCommand> pending_;

    /// The bounded sample reservoir.
    std::vector<std::int64_t> samples_;
    std::size_t   next_ = 0;
    std::uint64_t total_ = 0;
    double        sum_ = 0.0;
    std::int64_t  max_ = 0;
    std::uint64_t unmatched_ = 0;
};

}  // namespace nimrtc::engine::detail
