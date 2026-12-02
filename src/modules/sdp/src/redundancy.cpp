/**
 * @file src/modules/sdp/src/redundancy.cpp
 * @brief RFC 2198 RED (redundant audio) SDP attribute helpers.
 *
 * The two ends of a redundant transmission have to agree on how RED is
 * signaled, and the negotiation is an SDP matter: `a=rtpmap:<pt> red/<clock>`
 * plus an `a=fmtp:<pt>` whose last slash-separated payload type is the
 * primary (RFC 2198 §4.2).  The write side produces the map values the
 * munger serializes; the parse side reads them back.
 */

#include <nimrtc/sdp/redundancy.hpp>

#include <string>

namespace nimrtc::sdp {

namespace {

/// RFC 4566 §6: encoding names are case-insensitive.  `red` is the
/// registered name (RFC 2198 §4).
bool is_red_encoding(std::string_view encoding) noexcept {
    if (encoding.size() != 3) {
        return false;
    }
    const auto lower = [](char c) noexcept -> char {
        return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    };
    return lower(encoding[0]) == 'r' && lower(encoding[1]) == 'e' &&
           lower(encoding[2]) == 'd';
}

/// Parse a payload-type number (0..127) from a plain decimal string.
std::optional<std::uint8_t> parse_pt(std::string_view s) noexcept {
    if (s.empty()) {
        return std::nullopt;
    }
    unsigned value = 0;
    for (const char c : s) {
        if (c < '0' || c > '9') {
            return std::nullopt;
        }
        value = value * 10 + static_cast<unsigned>(c - '0');
        if (value > 127) {
            return std::nullopt;
        }
    }
    return static_cast<std::uint8_t>(value);
}

} // anonymous namespace

// ---------------------------------------------------------------------------
// Write side
// ---------------------------------------------------------------------------

MediaDescription::RtpMap red_rtpmap(std::uint32_t clock_rate_hz,
                                    std::uint32_t channels) {
    MediaDescription::RtpMap map;
    map.encoding = "red";
    map.clock_rate = clock_rate_hz;
    map.channels = channels;
    return map;
}

std::string red_fmtp_body(std::uint8_t primary_pt) {
    std::string body = std::to_string(primary_pt);
    body += '/';
    body += std::to_string(primary_pt);
    return body;
}

// ---------------------------------------------------------------------------
// Parse side
// ---------------------------------------------------------------------------

std::optional<std::uint8_t> red_fmtp_primary_pt(std::string_view fmtp_body) noexcept {
    std::string_view last = fmtp_body;
    const std::size_t slash = fmtp_body.rfind('/');
    if (slash != std::string_view::npos) {
        last = fmtp_body.substr(slash + 1);
    }
    return parse_pt(last);
}

RedAssociation find_red_association(const MediaDescription& media) noexcept {
    RedAssociation out;
    for (const auto& [fmt, map] : media.rtpmap) {
        if (!is_red_encoding(map.encoding)) {
            continue;
        }
        out.red_pt = parse_pt(fmt).value_or(0);
        break;
    }
    if (out.red_pt == 0) {
        return out;
    }
    const auto fmtp_it = media.fmtp.find(std::to_string(out.red_pt));
    if (fmtp_it != media.fmtp.end()) {
        out.primary_pt = red_fmtp_primary_pt(fmtp_it->second).value_or(0);
    }
    return out;
}

} // namespace nimrtc::sdp
