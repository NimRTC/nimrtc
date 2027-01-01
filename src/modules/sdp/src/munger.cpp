/**
 * @file nimrtc/sdp/src/munger.cpp
 * @brief SDP Munger — emit SDP text from SessionDescription.
 *
 * RFC 8829 §5 mandates a specific attribute ordering for WebRTC compatibility.
 * The order within each media block is:
 *   ice-ufrag / ice-pwd / ice-lite / ice-options
 *   fingerprint
 *   setup (actpass/active/passive)
 *   connection-address (c=)
 *   rtcp-mux / rtcp-mux-require
 *   mid
 *   direction (sendrecv/sendonly/recvonly/inactive)
 *   msid
 *   rtpmap (per fmt)
 *   fmtp (per fmt)
 *   rtcp-fb (per fmt)
 *   rtcp-xr
 *   extmap (ascending id)
 *   candidate (ICE candidates)
 *   rid / simulcast
 *   ssrc / ssrc-group (SSRC lines, from extra_attrs)
 *
 * The list above is the order this file writes, top to bottom: `direction`
 * goes out right after `mid`, not at the end of the block.  Its position is
 * not semantically significant (RFC 8829 §5 constrains the attributes that
 * must be present, not their order), so the comment follows the code rather
 * than the other way round — a reader who takes the list as the spec was
 * previously told the opposite of what the writer does.
 *
 * @note P1 — RFC 4566 + RFC 8829.
 */

#include <nimrtc/sdp/session_description.hpp>

#include <algorithm>
#include <charconv>
#include <cstdio>   // snprintf
#include <string>
#include <string_view>
#include <vector>

#include <nimrtc/core/bytes.hpp>

namespace nimrtc::sdp {

namespace {

// Small output buffer helpers -----------------------------------------------

/** Append formatted integer to string. */
inline void append_int(std::string& out, std::uint64_t v) {
    char buf[24];
    auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), v);
    out.append(buf, static_cast<std::size_t>(ptr - buf));
}

/** Append a single "a=<key><value>\r\n" line. The caller provides the
 *  full attribute name including "a=" prefix and any trailing ":" that
 *  separates it from the value. Examples:
 *      attr(out, "a=ice-ufrag:", ufrag);   // -> "a=ice-ufrag:<ufrag>\r\n"
 *      attr(out, "a=rtcp-mux",   "");     // -> "a=rtcp-mux\r\n"   (flag)
 *      attr(out, "a=sendonly",   "");     // -> "a=sendonly\r\n"   (flag)
 */
inline void attr(std::string& out, const char* key, std::string_view value) {
    out.append(key);
    out.append(value.data(), value.size());
    out += "\r\n";
}

/** Append "a=key\r\n" (no value). */
inline void flag(std::string& out, const char* key) {
    out += 'a';
    out += '=';
    out += key;
    out += "\r\n";
}

// Key/value helper kept for future attribute emission (k= lines). Currently
// unused because all media attributes are written via the dedicated helpers
// below; suppress -Wunused-function on toolchains that warn here.
#if defined(__clang__)
[[maybe_unused]]
#endif
inline void key_val(std::string& out, char key, std::string_view value) {
    out += key;
    out += '=';
    out.append(value.data(), value.size());
    out += "\r\n";
}

// Media-level attribute emission in RFC 8829 §5 order ------------------------

/** Return true and fill `is_tcp` / `has_tcptype` when `body` is a candidate
 *  line far enough to name its transport and tcptype (RFC 8445 §5.1,
 *  RFC 6544 §4.1).  A body that is not a candidate line returns false and
 *  is emitted verbatim. */
bool candidate_tcp_info(std::string_view body, bool* is_tcp,
                        bool* has_tcptype) noexcept {
    auto sv = body;
    auto next = [&sv]() -> std::string_view {
        while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) {
            sv.remove_prefix(1);
        }
        if (sv.empty()) return {};
        const auto pos = sv.find(' ');
        auto token = sv.substr(0, pos);
        sv = (pos == std::string_view::npos) ? std::string_view{} : sv.substr(pos + 1);
        return token;
    };
    (void)next();  // foundation
    (void)next();  // component-id
    const auto transport = next();
    if (transport.empty()) return false;
    (void)next();  // priority
    (void)next();  // connection-address
    (void)next();  // port
    if (next() != "typ") return false;
    (void)next();  // cand-type
    *is_tcp = transport == "tcp" || transport == "TCP";
    *has_tcptype = false;
    if (next() == "tcptype") {
        (void)next();  // tcptype value
        *has_tcptype = true;
    }
    return true;
}

/** Emit a media description's attributes.  Returns an error message on
 *  failure (empty string on success), so a malformed candidate cannot
 *  silently reach the wire. */
std::string emit_media_attrs(std::string& out, const MediaDescription& m) {
    // ICE credentials first
    if (!m.ice_ufrag.empty())
        attr(out, "a=ice-ufrag:", m.ice_ufrag);
    if (!m.ice_pwd.empty())
        attr(out, "a=ice-pwd:", m.ice_pwd);
    if (!m.ice_options.empty())
        attr(out, "a=ice-options:", m.ice_options);

    // DTLS
    if (!m.dtls_fingerprint_algo.empty() && !m.dtls_fingerprint_value.empty()) {
        out += "a=fingerprint:";
        out += m.dtls_fingerprint_algo;
        out += ' ';
        out += m.dtls_fingerprint_value;
        out += "\r\n";
    }
    if (!m.dtls_setup.empty()) {
        attr(out, "a=setup:", m.dtls_setup);
    }

    // Connection (c=) — RFC 8829 §5: required in media level even if session-level present
    if (!m.connection_address.empty()) {
        out += "c=IN IP";
        out += (m.address_family == 6) ? '6' : '4';
        out += ' ';
        out += m.connection_address;
        if (m.ttl > 0) {
            out += '/';
            append_int(out, m.ttl);
        }
        out += "\r\n";
    }

    // rtcp-mux
    if (!m.rtcp_mux_value.empty())
        flag(out, "rtcp-mux");

    // mid (BUNDLE identifier)
    if (!m.mid.empty())
        attr(out, "a=mid:", m.mid);

    // Direction
    if (m.direction != Direction::SendRecv)
        attr(out, "a=", to_string(m.direction));

    // msid (RFC 8830)
    if (m.msid.has_value()) {
        out += "a=msid:";
        out += m.msid->stream_id;
        if (!m.msid->track_id.empty()) {
            out += ' ';
            out += m.msid->track_id;
        }
        out += "\r\n";
    }

    // rtpmap (one per format)
    for (auto& [fmt, map] : m.rtpmap) {
        out += "a=rtpmap:";
        out += fmt;
        out += ' ';
        out += map.encoding;
        out += '/';
        append_int(out, map.clock_rate);
        if (map.channels != 1) {
            out += '/';
            append_int(out, map.channels);
        }
        out += "\r\n";
    }

    // fmtp (per format)
    for (auto& [fmt, params] : m.fmtp) {
        out += "a=fmtp:";
        out += fmt;
        out += ' ';
        out += params;
        out += "\r\n";
    }

    // rtcp-fb (per format)
    for (auto& fb : m.rtcp_fb) {
        out += "a=rtcp-fb:";
        out += fb;
        out += "\r\n";
    }

    // rtcp-xr (RFC 3611 §5.1) — the XR parameter list, if any.
    //
    // The attribute is emitted only when it is *present*; a bare
    // "a=rtcp-xr" (no colon) is the RFC's way of saying "I understand
    // the attribute but send no XR blocks", and it is a different
    // statement from silence.
    if (m.rtcp_xr_present) {
        out += "a=rtcp-xr";
        if (!m.rtcp_xr.empty()) {
            out += ':';
            out += m.rtcp_xr;
        }
        out += "\r\n";
    }

    // extmap (ascending id). Duplicate ids are dropped (first wins,
    // matching the parser's first-match lookup): emitting two
    // `a=extmap` lines with one id is a protocol error (RFC 8285 §6)
    // and would make the peer's choice arbitrary.
    auto sorted_ext = m.extmap;
    std::sort(sorted_ext.begin(), sorted_ext.end(),
              [](const MediaDescription::ExtMap& a, const MediaDescription::ExtMap& b) {
                  return a.id < b.id;
              });
    sorted_ext.erase(std::unique(sorted_ext.begin(), sorted_ext.end(),
                                 [](const MediaDescription::ExtMap& a,
                                    const MediaDescription::ExtMap& b) {
                                     return a.id == b.id;
                                 }),
                     sorted_ext.end());
    for (auto& e : sorted_ext) {
        out += "a=extmap:";
        append_int(out, e.id);
        if (e.direction != Direction::SendRecv) {
            out += '/';
            out += to_string(e.direction);
        }
        out += ' ';
        out += e.uri;
        for (auto& [k, v] : e.params) {
            out += ' ';
            out += k;
            if (!v.empty()) {
                out += '=';
                out += v;
            }
        }
        out += "\r\n";
    }

    // ICE candidates
    for (auto& cand : m.candidates) {
        // RFC 6544 §4.5 — every TCP candidate MUST carry a tcptype; writing
        // one without would leave the peer unable to tell "active" from
        // "passive".  The parser enforces the same rule on read-back, so
        // this only fires for a programmatically built description.
        bool is_tcp = false;
        bool has_tcptype = false;
        if (candidate_tcp_info(cand, &is_tcp, &has_tcptype) && is_tcp &&
            !has_tcptype) {
            return "refusing to emit a TCP candidate without a tcptype: " +
                   cand;
        }
        out += "a=candidate:";
        out += cand;
        out += "\r\n";
    }

    // a=rid / a=simulcast (RFC 8853 §4 / §5)
    //
    // RFC 8853 §6 ordering: every `a=rid:` line must come before the
    // `a=simulcast:` line, and both must come before any `a=ssrc:` line.
    // The generic extra_attrs block below carries the a=ssrc lines for the
    // callers that need them, so emitting this pair here keeps the whole
    // simulcast block ahead of ssrc.
    for (const auto& r : m.rids) {
        out += "a=rid:";
        out += r.id;
        out += ' ';
        out += r.direction;
        if (!r.restrictions.empty()) {
            out += ' ';
            out += r.restrictions;
        }
        out += "\r\n";
    }
    // RFC 8853 §5 has no empty form of `a=simulcast:` — the attribute names
    // at least one direction and at least one rid.  A description that
    // carries the struct but no rid in either direction (a host that built
    // `Simulcast` and cleared the lists) therefore emits nothing at all,
    // rather than a bare `a=simulcast:` the parser would read back as an
    // empty simulcast set.
    if (m.simulcast.has_value() &&
        !(m.simulcast->send_rids.empty() && m.simulcast->recv_rids.empty())) {
        out += "a=simulcast:";
        bool first_direction = true;
        if (!m.simulcast->send_rids.empty()) {
            out += "send ";
            for (std::size_t i = 0; i < m.simulcast->send_rids.size(); ++i) {
                if (i) out += ',';
                out += m.simulcast->send_rids[i];
            }
            first_direction = false;
        }
        if (!m.simulcast->recv_rids.empty()) {
            if (!first_direction) out += ' ';
            out += "recv ";
            for (std::size_t i = 0; i < m.simulcast->recv_rids.size(); ++i) {
                if (i) out += ',';
                out += m.simulcast->recv_rids[i];
            }
        }
        out += "\r\n";
    }

    // Generic extra attrs (in original order)
    for (auto& [k, v] : m.extra_attrs) {
        out += 'a';
        out += '=';
        out += k;
        if (!v.empty()) {
            out += ':';
            out += v;
        }
        out += "\r\n";
    }

    return {};
}

/** Strip surrounding whitespace (space, tab, CR, LF) off a parameter
 *  token.  Used by `parse_vp9_fmtp_params`; the parser.cpp `trim` lives
 *  in that TU, so this one is kept local to the munger. */
inline std::string_view trim(std::string_view sv) noexcept {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' ||
                           sv.front() == '\r' || sv.front() == '\n')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' ||
                           sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return sv;
}

} // anonymous namespace

// ---------------------------------------------------------------------------
// Munger
// ---------------------------------------------------------------------------

// Impl is currently unused (the munger is fully stateless) but the member
// is kept in the header to allow future state (e.g. delta-tracking). The
// type must be defined out-of-line so that unique_ptr<Impl>::~unique_ptr()
// can be instantiated where Impl is complete — see ~Munger() below.
struct Munger::Impl {};

// Out-of-line ctor and dtor: see the rationale in session_description.hpp.
// Both must be defined where Impl is complete; declaring them in the header
// as `= default` still forces implicit instantiation in every TU that uses
// Munger as a value.
Munger::Munger() = default;
Munger::~Munger() = default;

core::Result<std::string> Munger::to_sdp(const SessionDescription& sdp) const {
    std::string out;
    out.reserve(1024); // heuristic

    // v=
    out += "v=";
    append_int(out, sdp.version);
    out += "\r\n";

    // o=  (RFC 4566 §5.2: one origin line required)
    //
    // The nettype/addrtype pair describes the address that follows it.  The
    // old code hardcoded "IN IP4" for every description, so a description
    // whose `origin_address` was an IPv6 literal went out claiming to be
    // IPv4 — a malformed o= line (RFC 4566 §5.2 ties the addrtype to the
    // address form).  The type follows the address: a colon means IPv6,
    // anything else IPv4.  `origin_address` holds a literal, never a
    // hostname, and an empty one falls back to 0.0.0.0 below.
    out += "o=";
    out += sdp.origin_username.empty() ? "-" : sdp.origin_username;
    out += ' ';
    out += sdp.origin_session_id.empty() ? "0" : sdp.origin_session_id;
    out += ' ';
    out += sdp.origin_session_version.empty() ? "0" : sdp.origin_session_version;
    out += " IN IP";
    out += (sdp.origin_address.find(':') != std::string::npos) ? '6' : '4';
    out += ' ';
    out += sdp.origin_address.empty() ? "0.0.0.0" : sdp.origin_address;
    out += "\r\n";

    // s=
    out += "s=";
    out += sdp.session_name.empty() ? "-" : sdp.session_name;
    out += "\r\n";

    // i= (session info, optional)
    if (!sdp.session_info.empty()) {
        out += "i=";
        out += sdp.session_info;
        out += "\r\n";
    }

    // u= (uri, optional)
    if (!sdp.uri.empty()) {
        out += "u=";
        out += sdp.uri;
        out += "\r\n";
    }

    // c= (session-level connection — RFC 8829 says media-level is sufficient,
    // but some endpoints expect session-level too)
    if (!sdp.session_connection_address.empty()) {
        out += "c=IN IP";
        out += (sdp.session_address_family == 6) ? '6' : '4';
        out += ' ';
        out += sdp.session_connection_address;
        out += "\r\n";
    }

    // b= (bandwidth — not written by munger, caller uses session/extra_attrs)

    // t= (timing — required by RFC 4566)
    out += "t=0 0\r\n";

    // a=group:BUNDLE (if any mids)
    if (!sdp.bundle_mids.empty()) {
        out += "a=group:BUNDLE";
        for (auto& mid : sdp.bundle_mids) {
            out += ' ';
            out += mid;
        }
        out += "\r\n";
    }

    // a=ice-options
    if (!sdp.ice_options.empty()) {
        attr(out, "a=ice-options:", sdp.ice_options);
    }

    // a=msid-semantic
    if (!sdp.msid_semantic_token.empty()) {
        out += "a=msid-semantic: ";
        out += sdp.msid_semantic_token;
        for (auto& s : sdp.msid_semantic_streams) {
            out += ' ';
            out += s;
        }
        out += "\r\n";
    }

    // Session-level DTLS fingerprint
    if (!sdp.dtls_fingerprint_algo.empty() && !sdp.dtls_fingerprint_value.empty()) {
        out += "a=fingerprint:";
        out += sdp.dtls_fingerprint_algo;
        out += ' ';
        out += sdp.dtls_fingerprint_value;
        out += "\r\n";
    }
    if (!sdp.dtls_setup.empty()) {
        attr(out, "a=setup:", sdp.dtls_setup);
    }

    // a=rtcp-xr (RFC 3611 §5.1) — the session-level copy.
    //
    // "It is both a session and a media level attribute.  When specified
    // at session level, it applies to all media level blocks in the
    // session.  Any media level specification MUST replace a session
    // level specification, if one is present, for that media block."
    //
    // The attribute is emitted only when it is *present*; a bare
    // "a=rtcp-xr" (no colon) is the RFC's way of saying "I understand
    // the attribute but send no XR blocks", and it is a different
    // statement from silence.
    if (sdp.rtcp_xr_present) {
        out += "a=rtcp-xr";
        if (!sdp.rtcp_xr.empty()) {
            out += ':';
            out += sdp.rtcp_xr;
        }
        out += "\r\n";
    }

    // Session-level extra attrs
    for (auto& [k, v] : sdp.extra_attrs) {
        out += 'a';
        out += '=';
        out += k;
        if (!v.empty()) {
            out += ':';
            out += v;
        }
        out += "\r\n";
    }

    // Media descriptions
    for (auto& m : sdp.media) {
        // m=
        out += "m=";
        switch (m.type) {
            case MediaType::Audio:    out += "audio"; break;
            case MediaType::Video:    out += "video"; break;
            case MediaType::Application: out += "application"; break;
            case MediaType::Data:    out += "data"; break;
            default:                out += "text"; break;
        }
        out += ' ';
        append_int(out, m.port);
        out += ' ';
        out += m.protocol.empty() ? "UDP/TLS/RTP/SAVPF" : m.protocol;
        for (auto& fmt : m.formats) {
            out += ' ';
            out += fmt;
        }
        out += "\r\n";

        // Media-level attributes in RFC 8829 §5 order
        if (const auto err = emit_media_attrs(out, m); !err.empty()) {
            return core::Result<std::string>::fail(core::ErrorCode::ProtocolError,
                                                   err);
        }
    }

    return core::Result<std::string>::ok(std::move(out));
}

// ---------------------------------------------------------------------------
// Enum helpers — declared in the header, defined here so the inline body
// stays in a single TU and we keep ODR-safety across modules.
// ---------------------------------------------------------------------------

const char* to_string(MediaType t) noexcept {
    switch (t) {
        case MediaType::Audio:       return "audio";
        case MediaType::Video:       return "video";
        case MediaType::Application: return "application";
        case MediaType::Data:        return "data";
        case MediaType::Other:       return "text";   // RFC 4566 fallback bucket
    }
    return "text";
}

std::optional<MediaType> parse_media_type(std::string_view s) noexcept {
    if (s == "audio")       return MediaType::Audio;
    if (s == "video")       return MediaType::Video;
    if (s == "application") return MediaType::Application;
    if (s == "data")        return MediaType::Data;
    return std::nullopt;          // unknown / "text" / typos → caller decides
}

const char* to_string(Direction d) noexcept {
    switch (d) {
        case Direction::SendRecv: return "sendrecv";
        case Direction::SendOnly: return "sendonly";
        case Direction::RecvOnly: return "recvonly";
        case Direction::Inactive: return "inactive";
    }
    return "sendrecv";
}

std::optional<Direction> parse_direction(std::string_view s) noexcept {
    if (s == "sendrecv") return Direction::SendRecv;
    if (s == "sendonly") return Direction::SendOnly;
    if (s == "recvonly") return Direction::RecvOnly;
    if (s == "inactive") return Direction::Inactive;
    return std::nullopt;
}

// ---------------------------------------------------------------------------
// RtpRestriction::param / simulcast rid helpers — declared in the header,
// defined here so the bodies stay in a single TU (same rationale as the
// enum helpers above).
// ---------------------------------------------------------------------------

/** First parameter with the given name, or nullopt. */
std::optional<std::string> MediaDescription::RtpRestriction::param(
    std::string_view name) const {
    for (const auto& [n, v] : params) {
        if (n == name) return v;
    }
    return std::nullopt;
}

/** True when the list entry carries Chrome's "~" pause marker. */
bool rid_is_paused(std::string_view entry) noexcept {
    return !entry.empty() && entry.front() == '~';
}

/** The entry with one leading "~" stripped; the bare id otherwise. */
std::string_view rid_id(std::string_view entry) noexcept {
    return rid_is_paused(entry) ? entry.substr(1) : entry;
}

// ---------------------------------------------------------------------------
// VP9 fmtp parameter view — declared in the header, defined here so the
// bodies stay in a single TU (same rationale as the enum helpers above).
// ---------------------------------------------------------------------------

/** Split a ';'-separated fmtp parameter list into ordered name=value
 *  pairs (RFC 7741 §6): each parameter at its first '='; a parameter
 *  without '=' is stored as {"token", ""}.  Leading/trailing whitespace
 *  around a parameter is trimmed for the view — the *original* fmtp
 *  string is kept untouched for writing, so this view never changes the
 *  wire bytes.  Mirrors `parse_rid_params` in parser.cpp (the two SDP
 *  parameter lists share their split grammar). */
Vp9FmtpParams parse_vp9_fmtp_params(std::string_view raw) noexcept {
    Vp9FmtpParams out;
    auto sv = raw;
    while (!sv.empty()) {
        auto semi = sv.find(';');
        auto token = (semi == std::string_view::npos) ? sv : sv.substr(0, semi);
        sv = (semi == std::string_view::npos) ? std::string_view{}
                                              : sv.substr(semi + 1);
        token = trim(token);
        if (token.empty()) continue;
        auto eq = token.find('=');
        auto name = eq == std::string_view::npos ? token : token.substr(0, eq);
        auto value = eq == std::string_view::npos ? std::string_view{}
                                                  : token.substr(eq + 1);
        out.params.emplace_back(std::string(name), std::string(value));
    }
    return out;
}

/** First parameter with the given name, or nullopt. */
std::optional<std::string> Vp9FmtpParams::param(
    std::string_view name) const {
    for (const auto& [n, v] : params) {
        if (n == name) return v;
    }
    return std::nullopt;
}

} // namespace nimrtc::sdp
