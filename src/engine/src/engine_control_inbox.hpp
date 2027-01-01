/**
 * @file src/engine/src/engine_control_inbox.hpp
 * @brief PRIVATE engine collaborator: the control channel's engine-side
 *        inbox (the lock + the pending-message queue).
 *
 * ## What this is
 *
 * The remote-desktop control channel (plan G1 / G2 / G6) is *framing*
 * and lives in the `rd_input` module (`engine_control_seam.hpp` is the
 * engine's adapter over it).  What the **engine** adds on top of it is
 * a small piece of plumbing with two parts:
 *
 *   1. **a lock** — `send_control_message()` is called from the host's
 *      thread while `flush_control_channel()` runs on the engine's tick
 *      thread, and the raw-UDP control path delivers on the ARQ
 *      thread.  So the channel's state needs a lock.  It is the *only*
 *      lock in the control path.
 *   2. **a pending queue** — the raw-UDP path delivers on the ARQ
 *      thread and the DTLS path on the engine's thread, so a message
 *      cannot be handed to the host from inside the receive callback:
 *      the host's callback would then run on an arbitrary thread, and
 *      (worse) under the channel lock.  So the receive path *queues* the
 *      message here and the engine's tick *drains* it — which means the
 *      host's callback always runs on the engine's thread, never under
 *      a lock.
 *
 * ## Why it is its own type
 *
 * The remediation plan §4.3 (D1 — engine split) puts "a member that
 * only one feature reads or writes" into that feature's collaborator.
 * The lock and the queue belong to the control channel and to nothing
 * else, so they live here rather than as loose `Impl` members — which
 * also keeps `engine_impl.hpp` under its line budget.
 *
 * This header is PRIVATE: it is not installed and no public header
 * includes it (Layout Invariant 4).
 *
 * @see engine_control_seam.hpp — the engine's adapter over the channel.
 * @see docs/plan/remote-desktop-plan.md §Track G (G1, G2, G6).
 */
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

#include <nimrtc/plugins/datachannel.hpp>

namespace nimrtc::engine::detail {

/**
 * @brief The engine-side inbox of the control channel.
 *
 * ## The queue is bounded here, not by the drain rate
 *
 * The receive path has no back pressure to lean on: the peer decides how
 * fast it sends, and a peer that floods the control channel would grow
 * this queue as fast as it could write.  The engine's tick drains the
 * queue, so "the queue is bounded by the tick's drain rate" was the old
 * comment and it was false in both directions — the tick has no fixed
 * rate, and a queue whose *only* limit is how fast the consumer drains it
 * has no limit at all while the producer is faster.
 *
 * So the queue carries its own limits, checked on every enqueue
 * (`push_message()`): `kMaxPendingMessages` entries and `kMaxPendingBytes`
 * bytes, with the **oldest** message evicted first.  Oldest-first is the
 * right policy for a control channel — a click that has been waiting
 * behind a flood is stale by definition, while the newest message is the
 * one that still describes what the user is looking at.
 *
 * The tick's share is bounded separately, by `kMaxDeliveredPerTick`: the
 * drain runs on the engine thread alongside the audio pump and the
 * dead-man judge, so an unbounded drain would let a flood hold the tick
 * hostage.  Leftover messages stay queued (and age out under the limits
 * above) instead of starving the rest of the tick.
 */
class ControlChannelInbox {
public:
    /** How many undelivered messages the inbox holds before it starts
     *  evicting the oldest.  256 control events is ~4 s of input at
     *  60 Hz — far more than a healthy session queues, far less than a
     *  flood needs to hurt. */
    static constexpr std::size_t kMaxPendingMessages = 256;

    /** How many bytes those messages may occupy in total.  A control
     *  message is tens of bytes, so 1 MiB is ~4 orders of magnitude
     *  above the normal case and still a hard ceiling. */
    static constexpr std::size_t kMaxPendingBytes = 1u << 20;

    /** How many messages one engine tick hands to the host.  Whatever is
     *  left waits for the next tick — the tick is shared with the audio
     *  pump, so the drain must not be able to monopolise it. */
    static constexpr std::size_t kMaxDeliveredPerTick = 64;

    ControlChannelInbox() = default;

    ControlChannelInbox(const ControlChannelInbox&)            = delete;
    ControlChannelInbox& operator=(const ControlChannelInbox&) = delete;

    /** The lock that guards the **channel's** state (the framing, the
     *  outbound queue, the inbound reassembly buffer).
     *
     *  It is the *only* lock the channel itself is guarded by. */
    std::mutex channel_mutex;

    /** The lock that guards the **pending queue**.
     *
     *  It is a *separate* lock from `channel_mutex` on purpose: the
     *  channel's inbound callback runs **inside** `on_transport_bytes()`,
     *  which the receive path calls while holding `channel_mutex`.  If
     *  the callback took the same lock, the path would deadlock on a
     *  non-recursive mutex.  Two locks with a strict hierarchy
     *  (`channel_mutex` → `queue_mutex`, never the other way round)
     *  keep the path deadlock-free. */
    std::mutex queue_mutex;

    /** The control messages that arrived but have not been delivered to
     *  the host yet (oldest first).  Never longer than
     *  `kMaxPendingMessages`; its total size is tracked in
     *  `pending_bytes` and never exceeds `kMaxPendingBytes`. */
    std::deque<std::vector<std::uint8_t>> pending;

    /** The total size of the vectors in `pending`.  Maintained by
     *  `push_message()` / `pop_message()` so the byte ceiling costs no
     *  scan. */
    std::size_t pending_bytes = 0;

    /** The inbound messages the queue refused because it was full.  The
     *  seam's own `messages_dropped` only counts the **outbound** queue,
     *  so without this counter a flood is invisible: the host sees
     *  "control stopped arriving" and nothing says it was dropped here
     *  rather than lost on the wire. */
    std::atomic<std::uint64_t> inbound_dropped{0};

    /** Queue one inbound message, evicting from the front when the queue
     *  is at either limit.
     *
     *  Takes `queue_mutex` — and *must* be called from a context that does
     *  not already hold it (the channel's receive callback does not: it
     *  runs under `channel_mutex`, which is the outer lock of the
     *  hierarchy). */
    void push_message(std::span<const std::uint8_t> message) noexcept {
        std::lock_guard<std::mutex> lock(queue_mutex);

        // A message that cannot fit on its own would evict the whole queue
        // and still be over the ceiling afterwards.  Refuse it instead:
        // the queue stays within its limit and the drop is counted.
        if (message.size() > kMaxPendingBytes) {
            ++inbound_dropped;
            return;
        }
        while (!pending.empty() &&
               (pending.size() >= kMaxPendingMessages ||
                pending_bytes + message.size() > kMaxPendingBytes)) {
            pending_bytes -= pending.front().size();
            pending.pop_front();
            ++inbound_dropped;
        }
        pending_bytes += message.size();
        pending.emplace_back(message.begin(), message.end());
    }

    /** Take the oldest message out of the queue (empty when there is
     *  none).  Takes `queue_mutex`. */
    std::vector<std::uint8_t> pop_message() noexcept {
        std::lock_guard<std::mutex> lock(queue_mutex);
        if (pending.empty()) return {};
        std::vector<std::uint8_t> message = std::move(pending.front());
        pending_bytes -= message.size();
        pending.pop_front();
        return message;
    }

    /** Drop every queued message (a session with no host callback, or a
     *  closed session).  Takes `queue_mutex`. */
    void clear_pending() noexcept {
        std::lock_guard<std::mutex> lock(queue_mutex);
        pending.clear();
        pending_bytes = 0;
    }

    /** Raw transport bytes that arrived on the control path but were not
     *  fed into the channel's framing yet (v1.5, p3-webtransport-pr).
     *
     *  The DataChannel control transport delivers inbound bytes from
     *  inside the outbound `send()` call (a synchronous loopback does
     *  exactly that), while the sender already holds `channel_mutex`.
     *  Feeding the framing there would take the same non-recursive lock
     *  twice and deadlock, so the inbound callback parks the bytes here
     *  (under `queue_mutex`, never `channel_mutex`) and the engine's
     *  tick feeds them into the framing after the send returned.
     *
     *  Also bounded (`kMaxInboundBytesBytes`), for the same reason the
     *  message queue is: the sender decides how fast these arrive.  The
     *  overflow policy is *drop the newest and count it*
     *  (`inbound_bytes_dropped`) rather than drop the oldest — dropping a
     *  chunk in the middle of the byte stream is what breaks reassembly,
     *  and a bounded queue that costs one stream's framing beats an
     *  unbounded one that costs the process. */
    std::deque<std::vector<std::uint8_t>> inbound_bytes;

    /** The total size of the vectors in `inbound_bytes`. */
    std::size_t inbound_buffer_bytes = 0;

    /** The inbound byte chunks `push_inbound_bytes()` refused. */
    std::atomic<std::uint64_t> inbound_bytes_dropped{0};

    /** How many bytes of parked transport data the inbox holds. */
    static constexpr std::size_t kMaxInboundBytesBytes = 1u << 20;

    /** Queue one chunk of parked transport bytes (see `inbound_bytes`). */
    void push_inbound_bytes(std::span<const std::uint8_t> bytes) noexcept {
        if (bytes.empty()) return;
        std::lock_guard<std::mutex> lock(queue_mutex);
        if (inbound_buffer_bytes + bytes.size() > kMaxInboundBytesBytes) {
            ++inbound_bytes_dropped;
            return;
        }
        inbound_buffer_bytes += bytes.size();
        inbound_bytes.emplace_back(bytes.begin(), bytes.end());
    }

    /** Take the oldest parked chunk (empty when there is none). */
    std::vector<std::uint8_t> pop_inbound_bytes() noexcept {
        std::lock_guard<std::mutex> lock(queue_mutex);
        if (inbound_bytes.empty()) return {};
        std::vector<std::uint8_t> bytes = std::move(inbound_bytes.front());
        inbound_buffer_bytes -= bytes.size();
        inbound_bytes.pop_front();
        return bytes;
    }

    /** The DataChannel the control plane rides when the host asked for
     *  `ControlChannelTransport::kDataChannel` (v1.5, p3-webtransport-pr).
     *
     *  Created lazily on first use: a DataChannel can only be created
     *  once the engine is open, while the control channel is resolved
     *  during `open()`'s module init.  Null for every other transport. */
    std::unique_ptr<plugins::IDataChannel> datachannel;
};

}  // namespace nimrtc::engine::detail
