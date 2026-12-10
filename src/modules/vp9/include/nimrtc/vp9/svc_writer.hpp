/**
 * @file nimrtc/vp9/svc_writer.hpp
 * @brief VP9 SVC send side: the RFC 9559 payload descriptor + Scalability
 *        Structure writer, and the send-control surface a layered VP9
 *        encoder implements.
 *
 * ## Why this exists
 *
 * The receive half of SVC (`svc.hpp`) is the authoritative wire *parser*:
 * it reads the RFC 9559 payload descriptor, the SS structure and the
 * spatial-layer dependency closure, and is the acceptance oracle for the
 * send side (specs/slices/s1-vp9-svc-send.md).  This header is its
 * mirror — the *writer* that produces bytes the parser reads back
 * field-equal (slice acceptance criterion 1).
 *
 * `write_scalability_structure()` and `write_payload_descriptor()` are the
 * exact byte-level inverses of `parse_scalability_structure()` and
 * `parse_payload_descriptor()` in `svc.cpp`:
 *
 * ```
 *   descriptor octet 0:  I P L F B E V Z  (bit 7 … bit 0)
 *   picture id (I):      1 octet  M(7)|PID(6-0)  — 7-bit pid
 *                        2 octets M(15)|PID(14-0) — 15-bit pid
 *   layer info (L):      |TID(7-5)|U(4)|SID(3-1)|D(0)|
 *                        + TL0PICIDX octet when F == 0 (non-flexible)
 *   reference indices:   up to 3 × |P_DIFF(7-1)|N(0)|  when P && F
 *   SS data (V):         |N_S(2)|Y(1)|G(1)|reserved(4)|, then per-layer
 *                        WIDTH/HEIGHT when Y, then N_G + PG entries when G
 * ```
 *
 * ## The send-control surface
 *
 * The layered encoder (the libvpx backend, `libvpx_vp9_codec.cpp`) also
 * implements `ISvcSendControl`, and `svc_send_control()` is the downcast
 * helper a host uses to reach it from the generic `plugins::IVideoEncoder`
 * seam.  The surface carries:
 *
 *   - the declared layer count and the *active* layer (the highest layer
 *     the sender emits — layers 0..active are produced per frame, which
 *     is the receiver's ancestor closure); and
 *   - the per-layer RFC 9559 packets of the most recent `encode()`.
 *
 * ## Stability
 *
 * Additive public surface: new header, new symbols, nothing removed
 * (ADR-015).
 */

#pragma once

// Stability classification: NIMRTC_API_STABLE (visual marker;
// see ADR-015 / docs/plan/v0.13-plan.md). Per-symbol sweep is
// a v0.13.x follow-up.
#include <nimrtc/core/api_version.hpp>
#include <nimrtc/core/bytes.hpp>
#include <nimrtc/plugins/video_codec.hpp>
#include <nimrtc/vp9/svc.hpp>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace nimrtc::vp9::svc {

// ---------------------------------------------------------------------------
// Wire writers (the byte-level inverses of the svc.cpp parser)
// ---------------------------------------------------------------------------

/** Append the SS data bytes for @p ss to @p out.
 *
 *  The wire layout mirrors `parse_scalability_structure()` exactly:
 *  `|N_S(2)|Y(1)|G(1)|reserved(4)|`, then `n_s+1` × (u16 width, u16
 *  height) when `has_resolutions`, then `n_g` + PG entries when
 *  `has_picture_group`.  The inter-layer dependency mask is not on the
 *  wire (the parser derives the chain); it is the caller's job to make
 *  the SS it writes chain-shaped, matching what the parser derives. */
NIMRTC_API_STABLE void write_scalability_structure(
    const ScalabilityStructure& ss,
    std::vector<std::uint8_t>& out) noexcept;

/** Append the RFC 9559 payload descriptor bytes for @p desc to @p out.
 *
 *  The layout mirrors `parse_payload_descriptor()` exactly: the first
 *  octet's flag bits, the optional picture id (7- or 15-bit, M in bit 7
 *  of the first id octet), the layer-info octet with the TL0PICIDX octet
 *  in non-flexible mode, a single N=0 reference octet in the P && F
 *  case (the parser consumes it and stops), and the SS data when
 *  `scalability_data_present` (the caller must also fill `ss_data`).
 *
 *  A `scalability_data_present` descriptor with no `ss_data` value is a
 *  caller error: nothing is appended for the SS bytes and the resulting
 *  wire is malformed. */
NIMRTC_API_STABLE void write_payload_descriptor(
    const PayloadDescriptor& desc,
    std::vector<std::uint8_t>& out) noexcept;

// ---------------------------------------------------------------------------
// Layered send surface
// ---------------------------------------------------------------------------

/** One spatial layer of one encoded frame, exactly as it goes on the
 *  wire: the RFC 9559 payload descriptor followed by that layer's
 *  compressed bitstream.
 *
 *  `payload` references storage owned by the encoder and is valid only
 *  until the encoder's next `encode()` call — copy the bytes if they
 *  must outlive it. */
struct NIMRTC_API_STABLE EncodedLayerPacket {
    /** The spatial layer this packet belongs to (its descriptor SID). */
    std::uint8_t spatial_layer_id = 0;
    /** True iff this layer's picture is a key frame (random-access). */
    bool is_keyframe = false;
    /** Descriptor + bitstream for this layer. */
    core::ByteSpan payload;
};

/** The send-control surface of a layered VP9 encoder.
 *
 *  Implemented by the libvpx VP9 SVC encoder; reachable from a generic
 *  `plugins::IVideoEncoder` via `svc_send_control()`.
 *
 *  ## The active-layer model
 *
 *  The sender always *encodes* every declared layer (each layer keeps its
 *  own reference state — that is what makes a switch to a higher layer
 *  free, no keyframe request), but *emits* only layers 0..active per
 *  frame.  `active_spatial_layer()` is the highest layer the receiver
 *  currently gets, which is exactly the layer the receiver decodes
 *  (its ancestor closure is {0..active}). */
class NIMRTC_API_STABLE ISvcSendControl {
public:
    virtual ~ISvcSendControl() = default;

    /** Select the highest spatial layer the sender emits per frame.
     *
     *  Valid range: `0 .. spatial_layer_count()-1`.  A request above the
     *  top clamps to the top; the selection never reconfigures the
     *  encoder, never resets it and never asks for a key frame. */
    virtual plugins::Status set_active_spatial_layer(
        std::uint32_t layer) noexcept = 0;

    /** The currently selected highest emitted layer. */
    virtual std::uint32_t active_spatial_layer() const noexcept = 0;

    /** The number of declared spatial layers. */
    virtual std::uint32_t spatial_layer_count() const noexcept = 0;

    /** The RFC 9559 packets of the most recent `encode()`, one per
     *  emitted layer (SID ascending, layers 0..active).
     *
     *  Empty when the most recent encode produced no output.  The
     *  returned payload spans are valid until the next `encode()`. */
    virtual std::vector<EncodedLayerPacket>
    take_last_encoded_layers() noexcept = 0;
};

/** Downcast a generic video encoder to its VP9 send-control surface.
 *
 *  Returns nullptr when @p enc is not a layered VP9 encoder (e.g. the
 *  stub adapter or a foreign codec) — the caller falls back to
 *  single-layer behaviour.  The cast is a dynamic cross-cast, so it
 *  needs RTTI and works even though the concrete encoder class lives in
 *  the module's .cpp. */
NIMRTC_API_STABLE ISvcSendControl* svc_send_control(
    plugins::IVideoEncoder& enc) noexcept;

} // namespace nimrtc::vp9::svc
