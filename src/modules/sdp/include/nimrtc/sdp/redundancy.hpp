/**
 * @file nimrtc/sdp/redundancy.hpp
 * @brief RFC 2198 RED (redundant audio) SDP attributes.
 *
 * `docs/plan/v1.4x-loss-layers-plan.md` R1 — the redundancy slice.
 *
 * ## Why this lives in the sdp module
 *
 * RFC 2198 §4 negotiates redundant audio with two media-level attributes
 * on the RED payload type:
 *
 *     a=rtpmap:<pt> red/<clock>[/<channels>]
 *     a=fmtp:<pt>   <block-pt>[/<block-pt>...]
 *
 * The fmtp parameter is a slash-separated list of the block payload
 * types the stream may carry, the *last* of which is the primary
 * (RFC 2198 §4.2).  The payload-type → primary association the *answer*
 * side needs to demultiplex inbound RED packets is read back out of
 * these two attributes.
 *
 * The write and parse sides are both pure `MediaDescription` helpers —
 * they neither invent a media section nor touch the offer/answer state
 * machine.  The munger already emits `a=rtpmap:` / `a=fmtp:` from the
 * description's maps verbatim (munger.cpp); these helpers produce the
 * *values* to put in those maps.
 *
 * The sdp module deliberately does not include the redundancy module's
 * header: the clock rate is a property of the protected media stream
 * (48000 for Opus — the rate this slice's offer writes), not of the RED
 * framing, so the helper takes it as a parameter instead of coupling
 * the two format modules.
 */

// session_description.hpp must be included before the guard because the
// helpers return / take `MediaDescription` types by value.
#include <nimrtc/sdp/session_description.hpp>

// The stability markers below (NIMRTC_API_STABLE) are defined here.
#include <nimrtc/core/api_version.hpp>

#ifndef NIMRTC_SDP_REDUNDANCY_HPP
#define NIMRTC_SDP_REDUNDANCY_HPP

// Stability classification: NIMRTC_API_STABLE (visual marker;
// see ADR-015 / docs/plan/v0.13-plan.md).

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace nimrtc::sdp {

// ---------------------------------------------------------------------------
// Write side
// ---------------------------------------------------------------------------

/** Build the RtpMap for a RED payload type.
 *
 *  RFC 2198 §4: RED is signaled as `a=rtpmap:<pt> red/<clock>[/<channels>]`.
 *  The clock rate is the media clock of the protected stream — 48000 Hz
 *  for the Opus primary this slice protects; the munger emits the
 *  `/2` channel suffix only when `channels != 1`. */
MediaDescription::RtpMap NIMRTC_API_STABLE
red_rtpmap(std::uint32_t clock_rate_hz,
           std::uint32_t channels);

/** Build the fmtp body for a RED payload type.
 *
 *  RFC 2198 §4.2: the fmtp parameter is a slash-separated list of the
 *  block payload types the stream may carry, the last being the primary.
 *  This slice's offer writes the primary twice — `<primary-pt>/<primary-pt>`
 *  — so the body carries the payload type it protects on both positions. */
NIMRTC_API_STABLE std::string red_fmtp_body(std::uint8_t primary_pt);

// ---------------------------------------------------------------------------
// Parse side
// ---------------------------------------------------------------------------

/** The RED association parsed out of a media description: the "red"
 *  payload type and the primary payload type it protects. */
struct NIMRTC_API_STABLE RedAssociation {
    /** The payload type whose rtpmap encoding is "red".  0 when the media
     *  section carries no RED payload type. */
    std::uint8_t red_pt = 0;

    /** The associated primary payload type, read from the fmtp body's
     *  last slash-separated number.  0 when absent or unparseable. */
    std::uint8_t primary_pt = 0;

    /** Both ends of the association were present. */
    bool valid() const noexcept { return red_pt != 0 && primary_pt != 0; }
};

/** Find the RED payload type and the primary it protects in a media
 *  description (the parse side of an answer).
 *
 *  Scans `MediaDescription::rtpmap` for an entry whose encoding is "red"
 *  (case-insensitive, RFC 4566 §6), then reads the fmtp body under that
 *  payload type and takes its last slash-separated payload type as the
 *  primary (RFC 2198 §4.2).  Returns an invalid `RedAssociation` when
 *  either half is missing. */
NIMRTC_API_STABLE RedAssociation
find_red_association(const MediaDescription& media) noexcept;

/** Parse the primary payload type out of a RED fmtp body.
 *
 *  RFC 2198 §4.2: the last slash-separated number is the primary block
 *  payload type.  Returns std::nullopt when the body is empty, its last
 *  token is not a plain decimal number, or that number exceeds 127. */
NIMRTC_API_STABLE std::optional<std::uint8_t>
red_fmtp_primary_pt(std::string_view fmtp_body) noexcept;

} // namespace nimrtc::sdp
#endif // NIMRTC_SDP_REDUNDANCY_HPP
