#pragma once


// Stability classification: NIMRTC_API_STABLE (visual marker;
// see ADR-015 / docs/plan/v0.13-plan.md). Per-symbol sweep is
// a v0.13.x follow-up.
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include <nimrtc/core/api_version.hpp>

namespace nimrtc::core {

// -----------------------------------------------------------------------------
// Zero-copy view of bytes (no ownership).
// -----------------------------------------------------------------------------
using NIMRTC_API_STABLE ByteSpan       = std::span<const std::uint8_t>;
using NIMRTC_API_STABLE MutableByteSpan = std::span<std::uint8_t>;

// -----------------------------------------------------------------------------
// Owned byte buffer.
// -----------------------------------------------------------------------------
using NIMRTC_API_STABLE ByteBuffer = std::vector<std::uint8_t>;

// -----------------------------------------------------------------------------
// Helpers — string ↔ bytes (no encoding conversion; ASCII / opaque).
// -----------------------------------------------------------------------------
NIMRTC_API_STABLE inline ByteBuffer to_byte_buffer(std::string_view s) {
    ByteBuffer buf;
    buf.reserve(s.size());
    for (char c : s) {
        buf.push_back(static_cast<std::uint8_t>(c));
    }
    return buf;
}

NIMRTC_API_STABLE inline std::string_view as_string_view(ByteSpan b) noexcept {
    // An empty span is allowed to carry a null `data()`, and
    // `std::string_view(nullptr, 0)` is undefined behaviour -- not a
    // harmless no-op (libstdc++ happens to tolerate it; UBSan and
    // `-D_GLIBCXX_ASSERTIONS` do not).  The comment below says empty
    // spans are *frequent* on the RTP/RTCP zero-payload path, so this is
    // the common case, not the corner.
    if (b.empty()) return std::string_view{};
    return std::string_view(reinterpret_cast<const char*>(b.data()), b.size());
}

// Empty span sentinel — frequent in RTP/RTCP zero-payload cases.
//
// An empty span does **not** promise a non-null `data()`: `std::span{}`
// and a default-constructed `ByteSpan` both yield `nullptr`.  Check
// `empty()` before touching `data()`; `as_string_view()` above does.
NIMRTC_API_STABLE inline ByteSpan empty_bytes() noexcept { return {}; }

} // namespace nimrtc::core