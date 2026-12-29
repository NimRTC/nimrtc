/**
 * @file tests/test_core_bytes.cpp
 * @brief `nimrtc::core::bytes` — the string <-> bytes helpers.
 *
 * The functions are one line each, which is exactly why they are worth
 * pinning: `as_string_view()` builds a `std::string_view` out of a span,
 * and a span that is empty is allowed to carry a **null** `data()`.
 * `std::string_view(nullptr, 0)` is undefined behaviour, and the empty
 * span is the *frequent* case on the RTP/RTCP zero-payload path (a
 * compound packet with no payload, a header-only report), not a corner.
 *
 * The test asserts the property the standard actually promises -- the
 * resulting view is empty and is safe to use -- rather than the
 * implementation detail of a particular `data()`.  Under UBSan this same
 * assertion is what turns the old `string_view(nullptr, 0)` red.
 */

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include <nimrtc/core/bytes.hpp>

namespace {

using nimrtc::core::as_string_view;
using nimrtc::core::ByteBuffer;
using nimrtc::core::ByteSpan;
using nimrtc::core::empty_bytes;
using nimrtc::core::to_byte_buffer;

TEST(CoreBytes, AStringRoundTripsThroughBytes) {
    const std::string text = "rtcp";
    const ByteBuffer bytes = to_byte_buffer(text);
    ASSERT_EQ(bytes.size(), text.size());
    EXPECT_EQ(bytes[0], static_cast<std::uint8_t>('r'));
    EXPECT_EQ(as_string_view(bytes), text);
}

TEST(CoreBytes, AnEmptySpanYieldsAnEmptyView) {
    // The default span: `data()` is nullptr, `size()` is 0.
    const ByteSpan span{};
    EXPECT_TRUE(span.empty());
    const auto view = as_string_view(span);
    EXPECT_TRUE(view.empty());
    EXPECT_EQ(view.size(), 0u);
}

TEST(CoreBytes, AnEmptyContainerYieldsAnEmptyView) {
    // An empty vector is the other shape that reaches the helper, and
    // its `data()` is allowed to be null as well.
    const std::vector<std::uint8_t> empty;
    const auto view = as_string_view(ByteSpan(empty));
    EXPECT_TRUE(view.empty());
}

TEST(CoreBytes, TheEmptySpanSentinelIsEmpty) {
    EXPECT_TRUE(empty_bytes().empty());
    EXPECT_TRUE(as_string_view(empty_bytes()).empty());
}

TEST(CoreBytes, AnEmptyViewFromAnEmptySpanIsSafeToCompare) {
    // The point of returning an empty view rather than
    // `string_view(nullptr, 0)`: comparing and copying it must be
    // defined behaviour, and an empty payload must compare equal to "".
    const auto view = as_string_view(ByteSpan{});
    EXPECT_EQ(view, std::string_view{});
    EXPECT_EQ(std::string(view), std::string{});
}

}  // namespace
