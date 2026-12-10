/**
 * @file nimrtc/sdp/src/parser.cpp
 * @brief SDP Parser implementation (RFC 4566 + WebRTC extensions).
 *
 * Parses SDP text into a SessionDescription. Line-oriented, ASCII-only.
 * Well-formed lines populate the session; malformed lines produce a
 * ProtocolError and the first few bytes of the offending line for context.
 *
 * @note P1 — full RFC 4566 + WebRTC extensions.
 */

#include <nimrtc/sdp/session_description.hpp>

#include <algorithm>
#include <cctype>   // isdigit, isspace
#include <charconv> // from_chars
#include <cstring> // strchr
#include <optional>
#include <string_view>
#include <utility>

#include <nimrtc/core/error.hpp>

namespace nimrtc::sdp {

namespace {

// Helpers ----------------------------------------------------------------

[[maybe_unused]]
constexpr std::string_view kProtocol = "UDP/TLS/RTP/SAVPF";

[[nodiscard]] inline bool is_digit(char c) noexcept {
    return c >= '0' && c <= '9';
}

[[nodiscard]] inline bool is_space(char c) noexcept {
    return c == ' ' || c == '\t';
}

[[nodiscard]] inline bool is_eol(char c) noexcept {
    return c == '\r' || c == '\n';
}

/** Split a line "key=value" at the first '='. */
[[nodiscard]] inline std::pair<std::string_view, std::string_view>
split_at(std::string_view line, char delim) noexcept {
    auto pos = line.find(delim);
    if (pos == std::string_view::npos) return {line, {}};
    return {line.substr(0, pos), line.substr(pos + 1)};
}

/** Trim leading and trailing whitespace from a string_view. */
[[nodiscard]] inline std::string_view trim(std::string_view s) noexcept {
    while (!s.empty() && is_space(s.front())) s.remove_prefix(1);
    while (!s.empty() && is_space(s.back())) s.remove_suffix(1);
    return s;
}

/**
 * Drop the first `n` characters of `s`, or everything if `s` is shorter.
 *
 * `std::string_view::substr` throws `std::out_of_range` when `pos > size()`,
 * so the obvious `s.substr(n)` is not safe on attacker-controlled input: a
 * truncated attribute line ("a=msid-semantic:" with no value) makes the
 * skip length exceed the string, and the parser -- which must never throw on
 * malformed input -- dies instead of reporting the malformed line.
 */
[[nodiscard]] inline std::string_view drop_prefix(std::string_view s,
                                                  std::size_t n) noexcept {
    return s.size() > n ? s.substr(n) : std::string_view{};
}

/** Parse a uint16_t from a string_view, or return nullopt. */
[[nodiscard]] std::optional<std::uint16_t>
parse_uint16(std::string_view s) noexcept {
    if (s.empty()) return std::nullopt;
    std::uint16_t result = 0;
    for (char c : s) {
        if (!is_digit(c)) return std::nullopt;
        result = static_cast<std::uint16_t>(result * 10 + (c - '0'));
    }
    return result;
}

/** Parse a uint32_t from a string_view, or return nullopt. */
[[nodiscard]] std::optional<std::uint32_t>
parse_uint32(std::string_view s) noexcept {
    if (s.empty()) return std::nullopt;
    std::uint64_t result = 0;
    for (char c : s) {
        if (!is_digit(c)) return std::nullopt;
        result = result * 10 + static_cast<std::uint64_t>(c - '0');
        if (result > 0xFFFFFFFFULL) return std::nullopt;
    }
    return static_cast<std::uint32_t>(result);
}

/** Consume a quoted or unquoted token (stops at space or end). */
[[nodiscard]] std::string_view next_token(std::string_view& s) noexcept {
    s = trim(s);
    if (s.empty()) return {};
    auto pos = s.find(' ');
    auto token = s.substr(0, pos);
    s = (pos == std::string_view::npos) ? std::string_view{} : s.substr(pos + 1);
    return token;
}

// -----------------------------------------------------------------------
// Candidate-line helper (RFC 8445 §5.1, RFC 6544 §4.1 / §4.5)
// -----------------------------------------------------------------------

/** The transport and optional tcptype of a candidate line body, read far
 *  enough for the RFC 6544 consistency checks below.
 *
 *  The candidate-attribute grammar (RFC 8445 §5.1) is
 *
 *      candidate-attribute = "candidate" ":" foundation SP component-id SP
 *                            transport SP priority SP connection-address SP
 *                            port SP "typ" SP cand-type
 *                            [SP cand-related-address]
 *                            *(SP extension-attribute)
 *
 *  RFC 6544 §4.1 adds the tcptype extension attribute — "tcptype" SP
 *  ("active" / "passive" / "so") — which MUST be present on every TCP
 *  candidate (§4.5).  The parser needs only the transport and the optional
 *  tcptype token; every other field is opaque and preserved verbatim in
 *  the stored candidate body. */
struct ParsedCandidateBody {
    std::string_view transport;  // "udp" / "tcp" (case preserved)
    std::string_view tcptype;    // "active" / "passive" / "so"; empty if absent
    bool has_tcptype = false;
};

/** Parse a candidate body ("foundation 1 udp <pri> <addr> <port> typ ...").
 *  Returns nullopt for a body that is too short to be a candidate line —
 *  such bodies are stored verbatim, matching the parser's lenient stance on
 *  degenerate attribute lines ("a=candidate:" with no value). */
[[nodiscard]] std::optional<ParsedCandidateBody>
parse_candidate_body(std::string_view body) noexcept {
    auto sv = trim(body);
    (void)next_token(sv);  // foundation
    (void)next_token(sv);  // component-id
    const auto transport = next_token(sv);
    if (transport.empty()) return std::nullopt;
    (void)next_token(sv);  // priority
    (void)next_token(sv);  // connection-address
    (void)next_token(sv);  // port
    if (next_token(sv) != "typ") return std::nullopt;
    (void)next_token(sv);  // cand-type ("host" / "srflx" / "prflx" / "relay")

    ParsedCandidateBody out;
    out.transport = transport;
    if (auto tok = next_token(sv); tok == "tcptype") {
        out.tcptype = next_token(sv);
        out.has_tcptype = true;
    }
    return out;
}

// -----------------------------------------------------------------------
// Per-line parsers (each returns void on success, error string on failure)
// -----------------------------------------------------------------------

void parse_origin(std::string_view value,
                  SessionDescription& out,
                  std::string& err) {
    (void)err; // reserved for future error reporting
    // o=<username> <sess-id> <sess-version> <nettype> <addrtype> <unicast-address>
    auto sv = value;
    out.origin_username = std::string(next_token(sv));
    out.origin_session_id = std::string(next_token(sv));
    out.origin_session_version = std::string(next_token(sv));
    (void)next_token(sv); // nettype (IN)
    (void)next_token(sv); // addrtype (IP4/IP6)
    out.origin_address = std::string(trim(sv));
}

void parse_connection(std::string_view value,
                      std::string& conn_addr,
                      int& ttl,
                      int& family,
                      std::string& err) {
    (void)err; // reserved for future error reporting
    // c=IN IP4 <addr>[/<ttl>]
    auto sv = value;
    auto nettype = next_token(sv); (void)nettype;
    auto addrtype = next_token(sv);
    family = (addrtype == "IP6") ? 6 : 4;
    auto addr = trim(sv);
    // Remove TTL suffix if present
    if (auto slash = addr.find('/'); slash != std::string_view::npos) {
        auto ttl_str = addr.substr(slash + 1);
        if (auto t = parse_uint16(ttl_str)) ttl = static_cast<int>(*t);
        addr = addr.substr(0, slash);
    } else {
        ttl = 0;
    }
    conn_addr = std::string(addr);
}

void parse_bandwidth(std::string_view value,
                    std::string& modifier,
                    std::uint64_t& value_out) {
    // b=<modifier>:<value>
    auto sv = value;
    modifier = std::string(next_token(sv));
    auto val_str = trim(sv);
    value_out = 0;
    for (char c : val_str) {
        if (is_digit(c)) {
            value_out = value_out * 10 + static_cast<std::uint64_t>(c - '0');
        }
    }
}

void parse_media_desc(std::string_view value,
                      MediaDescription& out,
                      std::string& err) {
    (void)err; // reserved for future error reporting
    // m=<media> <port> <proto> <fmt> ...
    auto sv = value;
    auto media = next_token(sv);
    if (media == "audio") out.type = MediaType::Audio;
    else if (media == "video") out.type = MediaType::Video;
    else if (media == "application") out.type = MediaType::Application;
    else if (media == "data") out.type = MediaType::Data;
    else out.type = MediaType::Other;

    if (auto port = parse_uint16(next_token(sv))) out.port = *port;
    out.protocol = std::string(next_token(sv));

    // Remaining tokens are formats (space-separated; some specs allow ranges
    // like "96-127", which we keep verbatim as strings).
    while (true) {
        sv = trim(sv);
        if (sv.empty()) break;
        auto fmt = next_token(sv);
        if (fmt.empty()) break;
        out.formats.emplace_back(fmt);
    }
}

void parse_rtpmap(std::string_view value,
                  std::string& fmt,
                  MediaDescription::RtpMap& map_out,
                  std::string& err) {
    (void)err; // reserved for future error reporting
    // a=rtpmap:<fmt> <encoding>/<clock>[/<channels>]
    auto sv = value;
    fmt = std::string(next_token(sv));
    auto encoding_str = next_token(sv);
    auto slash = encoding_str.find('/');
    map_out.encoding = std::string(
        slash == std::string_view::npos ? encoding_str : encoding_str.substr(0, slash));
    auto remainder = slash == std::string_view::npos
                     ? std::string_view{}
                     : encoding_str.substr(slash + 1);
    auto slash2 = remainder.find('/');
    auto clock_str = slash2 == std::string_view::npos ? remainder : remainder.substr(0, slash2);
    if (auto r = parse_uint32(clock_str)) map_out.clock_rate = *r;
    if (slash2 != std::string_view::npos) {
        auto chan_str = remainder.substr(slash2 + 1);
        if (auto r = parse_uint32(chan_str)) map_out.channels = *r;
    }
}

void parse_extmap(std::string_view value,
                  MediaDescription::ExtMap& out,
                  std::string& err) {
    (void)err; // reserved for future error reporting
    // a=extmap:<id>[/<direction>] <URI> [<params>]
    //
    // The id field is *optionally* followed by '/' and a direction token
    // (sendrecv/sendonly/recvonly/inactive). RFC 5285 §6 / RFC 8285.
    auto sv = value;
    auto id_str = next_token(sv);

    // Look for "/<direction>" suffix on the id token.
    auto slash = id_str.find('/');
    std::string_view dir_part;
    if (slash != std::string_view::npos) {
        dir_part = id_str.substr(slash + 1);
        id_str   = id_str.substr(0, slash);
    }

    if (auto id_val = parse_uint16(id_str)) {
        out.id = static_cast<int>(*id_val);
    }

    if (!dir_part.empty()) {
        if (auto d = parse_direction(dir_part)) {
            out.direction = *d;
        }
    }

    out.uri = std::string(next_token(sv));
    sv = trim(sv);
    while (!sv.empty()) {
        auto param_token = next_token(sv);
        auto eq = param_token.find('=');
        if (eq != std::string_view::npos) {
            auto key = std::string(param_token.substr(0, eq));
            auto val = std::string(param_token.substr(eq + 1));
            out.params.emplace(std::move(key), std::move(val));
        } else if (!param_token.empty()) {
            out.params.emplace(std::string(param_token), std::string{});
        }
    }
}

/**
 * Parse an `a=rid` restriction string ("pt=96;max-width=1280") into the
 * ordered name=value view stored in `RtpRestriction::params`.
 *
 * The restrictions text is split on ';' (RFC 8853 §4.1
 * `rid-restriction = rid-param *( ";" rid-param )`), then each parameter
 * at the first '='; a parameter without '=' is stored as {"token", ""}.
 * Trailing/leading whitespace around a parameter is trimmed for the view —
 * the *original* `restrictions` string is kept untouched for writing, so
 * this view never changes the wire bytes.
 */
[[nodiscard]] std::vector<std::pair<std::string, std::string>>
parse_rid_params(std::string_view restrictions) noexcept {
    std::vector<std::pair<std::string, std::string>> out;
    auto sv = restrictions;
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
        out.emplace_back(std::string(name), std::string(value));
    }
    return out;
}

} // anonymous namespace

// ---------------------------------------------------------------------------
// Parser
// ---------------------------------------------------------------------------

struct Parser::Impl {
    std::string_view remaining;
    std::string error_msg;
    std::size_t line_number = 0;

    explicit Impl(std::string_view text) : remaining(text) {}

    /** Parse the next line (stopping at \r, \n, or end). Advances remaining. */
    [[nodiscard]] std::pair<std::string_view, std::string_view> next_line() noexcept {
        if (remaining.empty()) return {{}, {}};
        std::size_t end = 0;
        while (end < remaining.size() && !is_eol(remaining[end])) ++end;
        // Skip \r\n or \n or \r
        std::size_t consumed = end;
        if (consumed < remaining.size() && remaining[consumed] == '\r') ++consumed;
        if (consumed < remaining.size() && remaining[consumed] == '\n') ++consumed;
        auto line = remaining.substr(0, end);
        remaining = remaining.substr(consumed);
        ++line_number;
        return {line, {}};
    }

    [[nodiscard]] bool is_session_line(std::string_view line) noexcept {
        return !line.empty() && line[0] >= 'a' && line[0] <= 'z';
    }
};

// NOTE: Parser::Impl is constructed on the stack inside parse(); the
// class-level impl_ member declared in the header is currently unused.
// Kept around for future state (e.g. preset extension maps), but the
// ctor and dtor must still be defined out-of-line so the pImpl member
// doesn't force implicit-dtor instantiation in TUs that only see the
// header.
Parser::Parser() = default;
Parser::~Parser() = default;

core::Result<SessionDescription> Parser::parse(std::string_view sdp_text) const {
    Impl impl(sdp_text);

    SessionDescription session;
    std::optional<MediaDescription> cur_media; // in-progress media block

    while (!impl.remaining.empty()) {
        auto [line, _2] = impl.next_line(); (void)_2;
        if (line.empty()) continue;

        // Strip leading char (e.g., 'v=', 'a=')
        if (line.size() < 2 || line[1] != '=') {
            impl.error_msg = "malformed line (expected <letter>=...): " + std::string(line);
            return core::Result<SessionDescription>::fail(
                core::ErrorCode::ProtocolError, impl.error_msg);
        }
        char type = line[0];
        auto value = drop_prefix(line, 2);

        switch (type) {
        case 'v': {
            // v=0
            if (auto v = parse_uint16(trim(value))) {
                session.version = static_cast<int>(*v);
            }
            break;
        }
        case 'o': {
            parse_origin(value, session, impl.error_msg);
            break;
        }
        case 's': {
            session.session_name = std::string(trim(value));
            break;
        }
        case 'i': {
            if (!cur_media) session.session_info = std::string(trim(value));
            else cur_media->extra_attrs.emplace_back("i", std::string(trim(value)));
            break;
        }
        case 'u': {
            session.uri = std::string(trim(value));
            break;
        }
        case 'c': {
            std::string addr; int ttl = 0; int fam = 4;
            parse_connection(value, addr, ttl, fam, impl.error_msg);
            if (!cur_media) {
                session.session_connection_address = addr;
                session.session_connection_ttl = ttl;
                session.session_address_family = fam;
            } else {
                cur_media->connection_address = addr;
                cur_media->ttl = ttl;
                cur_media->address_family = fam;
            }
            break;
        }
        case 'b': {
            std::string modifier; std::uint64_t bw = 0;
            parse_bandwidth(value, modifier, bw);
            (void)modifier; (void)bw;
            // TODO: store in session or media
            break;
        }
        case 't': {
            // t=<start-time> <stop-time> — stored in extra_attrs for now
            if (!cur_media) session.extra_attrs.emplace_back("t", std::string(trim(value)));
            break;
        }
        case 'r': {
            if (!cur_media) session.extra_attrs.emplace_back("r", std::string(trim(value)));
            break;
        }
        case 'z': {
            if (!cur_media) session.extra_attrs.emplace_back("z", std::string(trim(value)));
            break;
        }
        case 'k': {
            if (!cur_media) session.extra_attrs.emplace_back("k", std::string(trim(value)));
            break;
        }
        case 'a': {
            // Many sub-types
            auto av = trim(value);
            if (av == "rtcp-mux") {
                if (!cur_media) {
                    // session-level rtcp-mux (rare but valid)
                    session.extra_attrs.emplace_back("a", "rtcp-mux");
                } else {
                    cur_media->rtcp_mux_value = "rtcp-mux";
                }
            } else if (av == "sendonly" || av == "recvonly" ||
                       av == "sendrecv" || av == "inactive") {
                // RFC 4566 §6.4 — media-level direction attribute.
                // Session-level direction (used by e.g. SIP pre-offer) is
                // accepted via extra_attrs for round-trip safety.
                if (auto d = parse_direction(av)) {
                    if (cur_media) cur_media->direction = *d;
                    else            session.extra_attrs.emplace_back("a", std::string(av));
                }
            } else if (av.starts_with("ice-ufrag:")) {
                auto ufrag = drop_prefix(av, 10);  // skip "ice-ufrag:" (10 chars)
                if (!cur_media) session.extra_attrs.emplace_back("ice-ufrag", std::string(ufrag));
                else cur_media->ice_ufrag = std::string(ufrag);
            } else if (av.starts_with("ice-pwd:")) {
                auto pwd = drop_prefix(av, 8);
                if (!cur_media) session.extra_attrs.emplace_back("ice-pwd", std::string(pwd));
                else cur_media->ice_pwd = std::string(pwd);
            } else if (av.starts_with("ice-options:")) {
                auto opts = drop_prefix(av, 13);  // skip "ice-options:" (13 chars)
                if (!cur_media) session.ice_options = std::string(opts);
                else cur_media->ice_options = std::string(opts);
            } else if (av.starts_with("fingerprint:")) {
                // a=fingerprint:<algo> <hash> — note no space after the colon;
                // the colon is the 12th char and "sha-256" starts right at index 12.
                auto fp = drop_prefix(av, 12);
                auto [algo, hash] = split_at(fp, ' ');
                if (!cur_media) {
                    session.dtls_fingerprint_algo = std::string(algo);
                    session.dtls_fingerprint_value = std::string(hash);
                } else {
                    cur_media->dtls_fingerprint_algo = std::string(algo);
                    cur_media->dtls_fingerprint_value = std::string(hash);
                }
            } else if (av.starts_with("setup:")) {
                auto setup = drop_prefix(av, 6);  // skip "setup:" (6 chars)
                if (!cur_media) session.dtls_setup = std::string(setup);
                else cur_media->dtls_setup = std::string(setup);
            } else if (av.starts_with("connection-address:")) {
                if (cur_media) cur_media->connection_address = std::string(drop_prefix(av, 17));
            } else if (av.starts_with("x-nimrtc-control:")) {
                // The control plane's address (remote-desktop plan G2):
                // `a=x-nimrtc-control:<host:port>`.
                //
                // This needs its **own** branch: the generic fallback
                // below splits the attribute at the first *space*, so
                // "x-nimrtc-control:127.0.0.1:5000" would land as one
                // key with an empty value — the address would be lost.
                auto ep = drop_prefix(av, 17);
                if (!cur_media)
                    session.extra_attrs.emplace_back("x-nimrtc-control",
                                                    std::string(trim(ep)));
                else
                    cur_media->extra_attrs.emplace_back("x-nimrtc-control",
                                                        std::string(trim(ep)));
            } else if (av.starts_with("mid:")) {
                if (cur_media) cur_media->mid = std::string(drop_prefix(av, 4));
            } else if (av.starts_with("rtpmap:")) {
                if (cur_media) {
                    std::string fmt_str;
                    MediaDescription::RtpMap map;
                    parse_rtpmap(drop_prefix(av, 7), fmt_str, map, impl.error_msg);
                    cur_media->rtpmap.emplace(fmt_str, map);
                }
            } else if (av.starts_with("fmtp:")) {
                if (cur_media) {
                    auto fp = drop_prefix(av, 5);
                    auto [fmt_key, params] = split_at(fp, ' ');
                    cur_media->fmtp.emplace(std::string(fmt_key), std::string(params));
                }
            } else if (av.starts_with("rtcp-fb:")) {
                if (cur_media) {
                    cur_media->rtcp_fb.push_back(std::string(drop_prefix(av, 8)));
                }
            } else if (av.starts_with("rtcp-xr:")) {
                // RFC 3611 §5.1 — the RTCP Extended Report negotiation
                // attribute.  The value is the list of XR parameters
                // ("rcvr-rtt=all stat-summary=loss,jitt"), stored verbatim.
                //
                // A bare "a=rtcp-xr" (no colon) means "I understand the
                // attribute but send no XR blocks"; the parser cannot
                // express that with an empty string, so it is stored as
                // an empty parameter list and the munger re-emits the
                // attribute without a colon.  See `rtcp_xr_present`.
                //
                // RFC 3611 §5.1: "It is both a session and a media level
                // attribute.  When specified at session level, it
                // applies to all media level blocks in the session."
                // So the session-level copy is stored on the session and
                // acts as the default for every media section.
                if (cur_media) {
                    cur_media->rtcp_xr = std::string(trim(drop_prefix(av, 8)));
                    cur_media->rtcp_xr_present = true;
                } else {
                    session.rtcp_xr = std::string(trim(drop_prefix(av, 8)));
                    session.rtcp_xr_present = true;
                }
            } else if (av == "rtcp-xr") {
                // The bare form (RFC 3611 §5.1): the attribute is
                // present but carries no parameters, which tells the
                // peer not to send any XR block.
                if (cur_media) {
                    cur_media->rtcp_xr.clear();
                    cur_media->rtcp_xr_present = true;
                } else {
                    session.rtcp_xr.clear();
                    session.rtcp_xr_present = true;
                }
            } else if (av.starts_with("extmap:")) {
                if (cur_media) {
                    MediaDescription::ExtMap em;
                    parse_extmap(drop_prefix(av, 7), em, impl.error_msg);
                    // Duplicate extension id: keep the first (RFC 8285
                    // §6 ids must be unique per media description;
                    // lookups take the first match, so later duplicates
                    // would be dead entries shadowing nothing).
                    const bool dup = std::any_of(
                        cur_media->extmap.begin(), cur_media->extmap.end(),
                        [&](const MediaDescription::ExtMap& x) {
                            return x.id == em.id;
                        });
                    if (!dup) cur_media->extmap.push_back(em);
                }
            } else if (av.starts_with("candidate:")) {
                if (cur_media) {
                    const auto body = drop_prefix(av, 10);
                    // RFC 6544 §4.5: a TCP candidate MUST carry a tcptype,
                    // whose value is one of active / passive / so (§4.1), and
                    // the tcptype extension never applies to a non-TCP
                    // candidate.  Enforce both so a TCP candidate read back
                    // from the wire carries its tcptype into the media
                    // description — the transport ("tcp") and the tcptype
                    // survive as one stored line, and the munger re-emits
                    // them together.
                    if (const auto parsed = parse_candidate_body(body)) {
                        const bool is_tcp = parsed->transport == "tcp" ||
                                            parsed->transport == "TCP";
                        if (parsed->has_tcptype) {
                            if (!is_tcp) {
                                impl.error_msg =
                                    "tcptype on a non-TCP candidate: " +
                                    std::string(body);
                                return core::Result<SessionDescription>::fail(
                                    core::ErrorCode::ProtocolError,
                                    impl.error_msg);
                            }
                            if (parsed->tcptype != "active" &&
                                parsed->tcptype != "passive" &&
                                parsed->tcptype != "so") {
                                impl.error_msg =
                                    "invalid tcptype value: " +
                                    std::string(body);
                                return core::Result<SessionDescription>::fail(
                                    core::ErrorCode::ProtocolError,
                                    impl.error_msg);
                            }
                        } else if (is_tcp) {
                            // RFC 6544 §4.5 — a TCP candidate without a
                            // tcptype is malformed: the peer cannot know
                            // whether to listen or to connect.
                            impl.error_msg =
                                "TCP candidate missing tcptype: " +
                                std::string(body);
                            return core::Result<SessionDescription>::fail(
                                core::ErrorCode::ProtocolError,
                                impl.error_msg);
                        }
                    }
                    cur_media->candidates.push_back(std::string(body));
                }
            } else if (av.starts_with("group:")) {
                // a=group:BUNDLE <mid1> <mid2> ...
                auto gv = drop_prefix(av, 6);
                if (gv.starts_with("BUNDLE")) {
                    auto mids = drop_prefix(gv, 6);  // skip "BUNDLE"
                    while (!mids.empty()) {
                        auto token = next_token(mids);  // advances mids
                        if (token.empty()) break;
                        session.bundle_mids.emplace_back(std::string(token));
                    }
                }
            } else if (av.starts_with("msid-semantic:")) {
                auto ms = drop_prefix(av, 15);  // skip "msid-semantic: " (14+1 = 15 chars)
                auto [token, streams] = split_at(ms, ' ');
                session.msid_semantic_token = std::string(trim(token));
                while (!trim(streams).empty()) {
                    session.msid_semantic_streams.emplace_back(std::string(trim(streams)));
                    streams = {};
                    (void)next_token(streams);
                }
            } else if (av.starts_with("msid:")) {
                if (cur_media) {
                    auto msid_str = drop_prefix(av, 5);
                    auto [stream_id, track_id] = split_at(msid_str, ' ');
                    Msid ms;
                    ms.stream_id = std::string(trim(stream_id));
                    ms.track_id  = std::string(trim(track_id));
                    cur_media->msid = std::move(ms);
                    // Note: positional session.msids[] is filled at media
                    // finalisation time (when we hit the next 'm=' line).
                }
            } else if (av.starts_with("rid:")) {
                // RFC 8853 §4 — a=rid:<id> <send|recv> [<restrictions>...]
                // The attribute names one simulcast encoding.  `restrictions`
                // holds the trailing parameters ("pt=97", "max-width=320", …)
                // verbatim so the line can round-trip without loss; `params`
                // is the ordered name=value view of it (additive, read-only).
                if (cur_media) {
                    auto body = drop_prefix(av, 4);  // skip "rid:" (4 chars)
                    auto [id_part, rest] = split_at(body, ' ');
                    MediaDescription::RtpRestriction r;
                    r.id = std::string(trim(id_part));
                    auto [dir_part, params] = split_at(rest, ' ');
                    r.direction = std::string(trim(dir_part));
                    r.restrictions = std::string(trim(params));
                    r.params = parse_rid_params(r.restrictions);
                    cur_media->rids.push_back(std::move(r));
                }
            } else if (av.starts_with("simulcast:")) {
                // RFC 8853 §5 — a=simulcast:<send|recv> <rid-list>
                // [<send|recv> <rid-list>].  Space-separated tokens; a
                // token is either a direction keyword ("send"/"recv") or a
                // comma-separated rid list.  List order is the priority
                // order (high to low).
                if (cur_media) {
                    if (!cur_media->simulcast.has_value()) {
                        cur_media->simulcast = MediaDescription::Simulcast{};
                    }
                    auto rest = drop_prefix(av, 10);  // skip "simulcast:" (10 chars)
                    std::vector<std::string>* target = nullptr;
                    while (!trim(rest).empty()) {
                        auto token = next_token(rest);  // advances rest
                        if (token.empty()) break;
                        if (token == "send" || token == "recv") {
                            target = (token == "recv")
                                ? &cur_media->simulcast->recv_rids
                                : &cur_media->simulcast->send_rids;
                            continue;
                        }
                        if (target == nullptr) continue;
                        // A comma-separated rid list (may carry ';' params).
                        while (!token.empty()) {
                            auto comma = token.find(',');
                            auto rid = (comma == std::string_view::npos)
                                ? token : token.substr(0, comma);
                            target->emplace_back(std::string(trim(rid)));
                            token = (comma == std::string_view::npos)
                                ? std::string_view{} : token.substr(comma + 1);
                        }
                    }
                }
            } else {
                // Generic: store as extra attr
                auto eq = av.find(' ');
                if (eq == std::string_view::npos) eq = av.size();
                auto key = av.substr(0, eq);
                auto val = trim(av.substr(eq));
                if (!cur_media) session.extra_attrs.emplace_back(std::string(key), std::string(val));
                else cur_media->extra_attrs.emplace_back(std::string(key), std::string(val));
            }
            break;
        }
        case 'm': {
            // Finalize previous media block
            if (cur_media) {
                // msids[] mirrors the media[] array positionally: push the current
                // entry (may be empty if no a=msid: was seen) to keep indices in sync.
                session.msids.push_back(cur_media->msid.value_or(Msid{}));
                // Inherit session-level fingerprint if media-level is absent
                if (cur_media->dtls_fingerprint_algo.empty() &&
                    !session.dtls_fingerprint_algo.empty()) {
                    cur_media->dtls_fingerprint_algo   = session.dtls_fingerprint_algo;
                    cur_media->dtls_fingerprint_value = session.dtls_fingerprint_value;
                }
                session.media.push_back(std::move(*cur_media));
            }
            // Start new media block
            cur_media.emplace();
            parse_media_desc(value, *cur_media, impl.error_msg);
            break;
        }
        default:
            // Unknown type: ignore
            break;
        }
    }

    // Finalize last media block
    if (cur_media) {
        session.msids.push_back(cur_media->msid.value_or(Msid{}));
        // Inherit session-level fingerprint if media-level is absent
        if (cur_media->dtls_fingerprint_algo.empty() &&
            !session.dtls_fingerprint_algo.empty()) {
            cur_media->dtls_fingerprint_algo   = session.dtls_fingerprint_algo;
            cur_media->dtls_fingerprint_value = session.dtls_fingerprint_value;
        }
        session.media.push_back(std::move(*cur_media));
    }

    return core::Result<SessionDescription>::ok(std::move(session));
}

// Direction helpers (to_string / parse_direction) live in munger.cpp —
// they need a single canonical TU so we don't end up with ODR surprises
// from the `inline` declarations in the header.

} // namespace nimrtc::sdp
