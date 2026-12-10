#pragma once


// Stability classification: NIMRTC_API_STABLE (visual marker;
// see ADR-015 / docs/plan/v0.13-plan.md). Per-symbol sweep is
// a v0.13.x follow-up.
#include <nimrtc/core/api_version.hpp>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nimrtc/core/error.hpp>

// =============================================================================
// nimrtc::sdp
// -----------------------------------------------------------------------------
// Session Description Protocol (RFC 4566) with WebRTC extensions
// (RFC 8829, draft-ietf-mmusic-rids, draft-ietf-mmusic-msid, RFC 5763).
//
// P0 contract: data structures + parse / serialise entry points.
// Implementation lands in P1 (Agent 2).
// =============================================================================
namespace nimrtc::sdp {

// -----------------------------------------------------------------------------
// Media / direction enums
// -----------------------------------------------------------------------------
enum class NIMRTC_API_STABLE MediaType {
    Audio,
    Video,
    Application,
    Data,
    Other,
};

NIMRTC_API_STABLE const char*       to_string(MediaType t) noexcept;
NIMRTC_API_STABLE std::optional<MediaType> parse_media_type(std::string_view s) noexcept;

enum class NIMRTC_API_STABLE Direction {
    SendRecv,
    SendOnly,
    RecvOnly,
    Inactive,
};

const char*                  to_string(Direction d) noexcept;
NIMRTC_API_STABLE std::optional<Direction>     parse_direction(std::string_view s) noexcept;

// -----------------------------------------------------------------------------
// Per-media MSID (RFC 8830 / draft-ietf-mmusic-msid)
// -----------------------------------------------------------------------------
struct NIMRTC_API_STABLE Msid {
    std::string stream_id;
    std::string track_id;
};

// -----------------------------------------------------------------------------
// Per-media description
// -----------------------------------------------------------------------------
struct NIMRTC_API_STABLE MediaDescription {
    MediaType  type            = MediaType::Audio;
    std::uint16_t port         = 0;
    std::string protocol;          // e.g. "UDP/TLS/RTP/SAVPF", "RTP/SAVPF"
    std::vector<std::string> formats;   // payload type numbers, kept as strings
                                       // (some specs allow ranges, e.g. "96-127")

    Direction   direction      = Direction::SendRecv;
    std::string mid;             // a=mid:<value>  — BUNDLE grouping identifier
    std::string ice_ufrag;
    std::string ice_pwd;
    std::string ice_options;     // e.g. "trickle"
    std::string dtls_fingerprint_algo;  // typically "sha-256"
    std::string dtls_fingerprint_value; // base64
    std::string dtls_setup;      // "actpass" | "active" | "passive" | "holdconn"
    std::string rtcp_mux_value; // "rtcp-mux" or empty when not present

    // a=rtpmap:<fmt> <encoding>/<clock>[/<channels>]
    struct RtpMap {
        std::string  encoding;
        std::uint32_t clock_rate = 0;
        std::uint32_t channels   = 1;
    };
    std::map<std::string, RtpMap> rtpmap;

    // a=fmtp:<fmt> <raw params>
    std::map<std::string, std::string> fmtp;

    // a=rtcp-fb:<fmt> <type> [<param>]
    // stored verbatim to preserve ordering and exact formatting
    std::vector<std::string> rtcp_fb;

    // a=rtcp-xr:<parameter> [<parameter>...]  (RFC 3611 §5.1)
    //
    // The RTCP Extended Report negotiation attribute.  It is a
    // *media-level* attribute whose value is the list of XR
    // parameters the endpoint supports:
    //
    //   - "rcvr-rtt=all"          — the Receiver Reference Time block
    //                              (BT = 4) and its DLRR answer (BT = 5);
    //   - "stat-summary=loss,jitt" — the Statistics Summary block
    //                              (BT = 6), with the field indicators
    //                              the peer asked for.
    //
    // RFC 3611 §5.1: "When the 'rtcp-xr' attribute is present,
    // participants SHOULD NOT send XR blocks other than the ones
    // indicated by the parameters."  So an empty value means "I
    // understand the attribute but send no XR blocks at all" — the
    // value is stored verbatim to keep that distinction.
    std::string rtcp_xr;

    /** True when the description carried an `a=rtcp-xr` attribute at
     *  all — with or without a parameter list.
     *
     *  RFC 3611 §5.1 gives the bare attribute (no parameters) a
     *  meaning of its own: "I understand the attribute, but send me
     *  no XR blocks."  Without this flag an empty `rtcp_xr` would be
     *  indistinguishable from "no attribute at all". */
    bool rtcp_xr_present = false;

    // a=extmap:<id>[/<direction>] <URI> [<params>]
    struct ExtMap {
        int id = 0;
        Direction direction = Direction::SendRecv;
        std::string uri;
        std::map<std::string, std::string> params;
    };
    std::vector<ExtMap> extmap;

    // a=rid:<id> <send|recv> [<restrictions>...]  (RFC 8853 §4)
    //
    // The restricted-id attribute names one simulcast encoding of the
    // m-line's source.  `direction` is "send" (the offerer's own
    // encoding) or "recv" (the encoding the answerer wants to receive).
    // `restrictions` holds any trailing parameters verbatim
    // ("pt=97", "max-width=320", ...) so a restricted description can
    // round-trip without loss.  Chrome writes a parameter list here
    // ("pt=96;max-width=1280;max-height=720;max-fps=30"); unknown
    // parameters are preserved, because RFC 8853 §4.1 requires a
    // receiver to ignore restriction parameters it does not understand.
    struct RtpRestriction {
        std::string id;
        std::string direction;
        std::string restrictions;
        // Ordered name=value view of `restrictions` (additive; ADR-015).
        // Populated by the parser, used for name lookup only — writing
        // still goes through `restrictions` verbatim, so parameter order,
        // spacing, case and unknown parameters round-trip byte-exact.
        // A token without '=' is stored as {"token", ""}.
        std::vector<std::pair<std::string, std::string>> params;
        std::optional<std::string> param(std::string_view name) const;
    };
    std::vector<RtpRestriction> rids;

    // a=simulcast:<send|recv> <rid-list> [<send|recv> <rid-list>]
    // (RFC 8853 §5)
    //
    // The simulcast attribute names the rid lists for the two
    // directions.  A list's order is the *priority order* (high to
    // low) — the first rid is the layer a receiver prefers.
    struct Simulcast {
        std::vector<std::string> send_rids;
        std::vector<std::string> recv_rids;
    };
    std::optional<Simulcast> simulcast;

    // a=candidate:...   (typically only present in SDP answers received
    // from ICE-lite endpoints; we capture but do not generate).
    std::vector<std::string> candidates;

    // Generic attributes not captured above, in original order.
    std::vector<std::pair<std::string, std::string>> extra_attrs;

    // c= line connection information (default 0.0.0.0 if absent).
    std::string connection_address = "0.0.0.0";
    int         ttl                = 0;
    int         address_family      = 4;   // 4 (IPv4) or 6 (IPv6)

    // a=msid:<stream_id> <track_id> (one per media line that has it).
    // The same data is also mirrored positionally in SessionDescription::msids.
    std::optional<Msid> msid;
};

// -----------------------------------------------------------------------------
// Simulcast rid-list entry helpers (RFC 8853 §5)
// -----------------------------------------------------------------------------
// A `a=simulcast` rid-list entry may carry Chrome's "~" pause marker
// ("~h" = the rid h was paused via setParameters({active:false})).
// The marker stays in the stored string so the list round-trips byte-exact;
// these helpers name the semantics without touching the model's
// vector<string> fields (ADR-015 — the engine reads those fields directly).
//
//   "~h" -> true  ;  "h" -> false
NIMRTC_API_STABLE bool rid_is_paused(std::string_view entry) noexcept;
//   "~h" -> "h"  ;  "h" -> "h"
NIMRTC_API_STABLE std::string_view rid_id(std::string_view entry) noexcept;

// -----------------------------------------------------------------------------
// VP9 fmtp parameter view (RFC 7741 §6 / slice s2-svc-negotiation)
// -----------------------------------------------------------------------------
// A `a=fmtp:<pt> <params>` line's parameter list is a ';'-separated
// name=value list ("profile-id=1;max-fs=3600;max-fr=30").  `MediaDescription::fmtp`
// stores the list **verbatim** — that is the writable copy the munger emits and
// the parser fills, so parameter order, spacing, case and unknown parameters
// round-trip byte-exact.  This view is the read-only name-lookup surface on top
// of it, the same shape R4's `RtpRestriction::params` gives a `a=rid` line.
//
// The SVC send negotiation metadata for VP9 rides in this parameter list under
// the standard `profile-id` name: an offer that carries it declares layered
// send, an answer that does not (no `a=fmtp` line for the codec, or one without
// `profile-id`) negotiates single-layer send.  The engine reads the answer
// through this view — it never splits SDP parameter strings itself.
struct NIMRTC_API_STABLE Vp9FmtpParams {
    /** Ordered name=value view of the fmtp parameters.  A token without
     *  '=' is stored as {"token", ""}. */
    std::vector<std::pair<std::string, std::string>> params;

    /** First parameter with the given name, or nullopt. */
    std::optional<std::string> param(std::string_view name) const;
};

/** Split one VP9 fmtp parameter list into its ordered name=value view.
 *  The raw string is untouched — the view is derived for lookup only. */
NIMRTC_API_STABLE Vp9FmtpParams parse_vp9_fmtp_params(std::string_view raw) noexcept;

// -----------------------------------------------------------------------------
// Session description
// -----------------------------------------------------------------------------
struct NIMRTC_API_STABLE SessionDescription {
    int version = 0;             // v= line
    std::string session_id;      // o= IN IP4 ... <sess-id>
    std::string session_name = "-";   // s= line
    std::string session_info;       // i= line (session information)
    std::string uri;                  // u= line (URI)

    // Origin (o= line), stored individually so we can rebuild.
    std::string origin_username       = "-";
    std::string origin_session_id;
    std::string origin_session_version;
    std::string origin_address        = "0.0.0.0";

    // a=group:BUNDLE <mids>
    std::vector<std::string> bundle_mids;

    // a=ice-options
    std::string ice_options;

    // a=msid-semantic: WMS <streams>
    std::string msid_semantic_token   = "WMS";
    std::vector<std::string> msid_semantic_streams;

    // a=msid:<stream_id> <track_id>   (one entry per m= line that has it)
    // Indexed positionally — i.e. msid[i] applies to media[i].
    std::vector<Msid> msids;   // positional: msids[i] applies to media[i]

    // Session-level DTLS fingerprint (a=fingerprint).
    std::string dtls_fingerprint_algo;
    std::string dtls_fingerprint_value;
    std::string dtls_setup;

    // a=rtcp-xr:<parameter> [<parameter>...]  (RFC 3611 §5.1)
    //
    // The RTCP Extended Report negotiation attribute at *session* level.
    // RFC 3611 §5.1: "It is both a session and a media level
    // attribute.  When specified at session level, it applies to all
    // media level blocks in the session.  Any media level specification
    // MUST replace a session level specification, if one is present,
    // for that media block."
    //
    // So the session-level value is the *default* for every media
    // section, and a media section that carries its own `a=rtcp-xr`
    // overrides it.  The same empty-vs-absent distinction as the
    // media-level field applies: an empty value with the present flag
    // set means "I understand the attribute but send no XR blocks".
    std::string rtcp_xr;
    bool rtcp_xr_present = false;

    // Session-level attributes not captured above.
    std::vector<std::pair<std::string, std::string>> extra_attrs;

    // Connection info from session-level c= line, if any.
    std::string session_connection_address;
    int         session_connection_ttl = 0;
    int         session_address_family = 4;

    std::vector<MediaDescription> media;
};

// -----------------------------------------------------------------------------
// Parser
// -----------------------------------------------------------------------------
class NIMRTC_API_STABLE Parser {
public:
    // Out-of-line declarations: see parser.cpp. Required by the pImpl
    // idiom — the definitions live where `Impl` is complete.
    Parser();
    ~Parser();

    // Parse full SDP text (UTF-8 ASCII).
    // Returns ProtocolError on malformed input with location hint in message.
    core::Result<SessionDescription> parse(std::string_view sdp_text) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// -----------------------------------------------------------------------------
// Munger — emit SDP text from a SessionDescription.
// WebRTC interop requires attribute order to follow RFC 8829 §5 ("Standard
// ordering of attributes"): see the comment inside the implementation.
// -----------------------------------------------------------------------------
class NIMRTC_API_STABLE Munger {
public:
    // Out-of-line declarations: the definitions live in munger.cpp where
    // `Impl` is complete. Without this, any TU that uses Munger as a value
    // fails to compile because the implicit default ctor / dtor would try
    // to instantiate unique_ptr<Impl>::~unique_ptr() without seeing Impl.
    Munger();
    ~Munger();

    core::Result<std::string> to_sdp(const SessionDescription& sdp) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace nimrtc::sdp