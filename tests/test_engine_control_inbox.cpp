/**
 * @file tests/test_engine_control_inbox.cpp
 * @brief The control channel's **inbound queue ceiling** and its per-tick
 *        **drain budget** (2026-12-31 review, S1).
 *
 * The queue and its limits are a private engine collaborator
 * (`src/engine/src/engine_control_inbox.hpp`), so the test includes that
 * header directly — the same pattern as `tests/test_engine_feedback_guard.cpp`.
 *
 * ## What was wrong
 *
 * The receive path has no back pressure: the peer decides how fast it
 * writes, and the engine's queue grew at exactly that rate.  The only
 * thing that ever emptied it was the engine's tick, which ran an
 * unbounded `for (;;)` loop that called the host's callback once per
 * message — so a peer flooding the control channel could (a) grow the
 * queue without limit and (b) hold the tick hostage while draining it,
 * starving the audio pump and the dead-man judge that share the tick.
 *
 * ## What is pinned here
 *
 *   1. the message ceiling — the queue stops at `kMaxPendingMessages`
 *      and evicts the **oldest**, counting every eviction;
 *   2. the byte ceiling — the total size stops at `kMaxPendingBytes`
 *      even when the count ceiling is not reached;
 *   3. a single oversized message is refused whole (it would evict the
 *      entire queue and still be over the ceiling);
 *   4. the drain budget is a *fraction* of the ceiling: one tick cannot
 *      empty a full queue, which is the property that bounds the tick.
 */

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "engine_control_inbox.hpp"

namespace {

using nimrtc::engine::detail::ControlChannelInbox;

/** One queued message carrying @p tag as its first byte, padded to
 *  @p size bytes, so the eviction order is identifiable. */
std::vector<std::uint8_t> tagged(std::uint8_t tag, std::size_t size = 8) {
    std::vector<std::uint8_t> message(size, 0);
    message[0] = tag;
    return message;
}

TEST(ControlInbox, TheQueueStopsAtItsMessageCeilingAndEvictsTheOldest) {
    ControlChannelInbox inbox;

    const std::size_t extra = 10;
    const std::size_t total = ControlChannelInbox::kMaxPendingMessages + extra;
    for (std::size_t i = 0; i < total; ++i) {
        inbox.push_message(tagged(static_cast<std::uint8_t>(i & 0xff)));
    }

    EXPECT_EQ(inbox.pending.size(), ControlChannelInbox::kMaxPendingMessages)
        << "the queue must stop at its ceiling, not at whatever the peer sends";
    EXPECT_EQ(inbox.inbound_dropped.load(), extra)
        << "every eviction must be counted: the seam's messages_dropped only "
           "counts the outbound queue, so an uncounted inbound drop is an "
           "invisible one";

    // Oldest-first: the front is the first message that still has room.
    ASSERT_FALSE(inbox.pending.empty());
    EXPECT_EQ(inbox.pending.front().front(),
              static_cast<std::uint8_t>(extra & 0xff))
        << "the oldest messages are the ones that must go: a click that waited "
           "behind a flood no longer describes what the user is looking at";
    EXPECT_LE(inbox.pending_bytes, ControlChannelInbox::kMaxPendingBytes);
}

TEST(ControlInbox, TheQueueStopsAtItsByteCeilingBeforeItsCountCeiling) {
    ControlChannelInbox inbox;

    // Chunked so the byte ceiling is reached long before the message
    // ceiling: 1 MiB / 64 KiB = 16 pushes.
    const std::size_t chunk = 64 * 1024;
    const std::size_t pushes = 64;   // 4 MiB offered
    for (std::size_t i = 0; i < pushes; ++i) {
        inbox.push_message(tagged(static_cast<std::uint8_t>(i & 0xff), chunk));
    }

    EXPECT_LE(inbox.pending_bytes, ControlChannelInbox::kMaxPendingBytes)
        << "the byte ceiling must hold even when the count ceiling is far away";
    EXPECT_LT(inbox.pending.size(), ControlChannelInbox::kMaxPendingMessages)
        << "this case must be limited by bytes, not by count";
    EXPECT_GT(inbox.inbound_dropped.load(), 0u);
}

TEST(ControlInbox, AnOversizedMessageIsRefusedWhole) {
    ControlChannelInbox inbox;
    inbox.push_message(tagged(1));

    inbox.push_message(tagged(2, ControlChannelInbox::kMaxPendingBytes + 1));

    EXPECT_EQ(inbox.pending.size(), 1u)
        << "a message larger than the ceiling must not evict the queue it "
           "cannot fit in";
    EXPECT_EQ(inbox.inbound_dropped.load(), 1u);
}

TEST(ControlInbox, OneTickCannotEmptyAFullQueue) {
    ControlChannelInbox inbox;
    for (std::size_t i = 0;
         i < ControlChannelInbox::kMaxPendingMessages; ++i) {
        inbox.push_message(tagged(static_cast<std::uint8_t>(i & 0xff)));
    }

    std::size_t delivered = 0;
    while (delivered < ControlChannelInbox::kMaxDeliveredPerTick) {
        if (inbox.pop_message().empty()) break;
        ++delivered;
    }

    EXPECT_EQ(delivered, ControlChannelInbox::kMaxDeliveredPerTick);
    EXPECT_EQ(inbox.pending.size(),
              ControlChannelInbox::kMaxPendingMessages -
                  ControlChannelInbox::kMaxDeliveredPerTick)
        << "the drain budget must leave work for the next tick — a budget that "
           "can empty the queue does not bound the tick, and the audio pump "
           "and dead-man judge share that tick";
    EXPECT_LT(ControlChannelInbox::kMaxDeliveredPerTick,
              ControlChannelInbox::kMaxPendingMessages);
}

TEST(ControlInbox, ClearingResetsTheByteAccounting) {
    ControlChannelInbox inbox;
    inbox.push_message(tagged(1, 32));
    inbox.push_message(tagged(2, 32));
    ASSERT_EQ(inbox.pending_bytes, 64u);

    inbox.clear_pending();

    EXPECT_TRUE(inbox.pending.empty());
    EXPECT_EQ(inbox.pending_bytes, 0u)
        << "a stale byte total would make the queue look full forever";

    // And the queue accepts full-size messages again.
    inbox.push_message(tagged(3, 32));
    EXPECT_EQ(inbox.pending.size(), 1u);
}

TEST(ControlInbox, TheParkedTransportBytesAreBoundedToo) {
    ControlChannelInbox inbox;

    const std::size_t chunk = 16 * 1024;
    for (std::size_t i = 0; i < 128; ++i) {   // 2 MiB offered
        inbox.push_inbound_bytes(tagged(0, chunk));
    }

    EXPECT_LE(inbox.inbound_buffer_bytes,
              ControlChannelInbox::kMaxInboundBytesBytes)
        << "the parked transport bytes are fed by the sender, so they need a "
           "ceiling of their own";
    EXPECT_GT(inbox.inbound_bytes_dropped.load(), 0u);

    // What is parked still pops in order, and the byte total follows.
    const std::size_t before = inbox.inbound_buffer_bytes;
    const auto first = inbox.pop_inbound_bytes();
    EXPECT_EQ(first.size(), chunk);
    EXPECT_EQ(inbox.inbound_buffer_bytes, before - chunk);
}

} // namespace
