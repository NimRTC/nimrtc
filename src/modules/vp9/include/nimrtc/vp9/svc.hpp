/**
 * @file nimrtc/vp9/svc.hpp
 * @brief VP9 SVC receive-side parsing: the RFC 9559 payload descriptor,
 *        the Scalability Structure (SS), and the dependency closure a
 *        receiver needs to decode only up to the requested spatial layer.
 *
 * ## Why a dedicated parser
 *
 * The RTP payload format for VP9 (draft-ietf-payload-vp9, the format
 * RFC 9559 references; the interoperable spec libwebrtc implements)
 * puts the picture/layer metadata in a *payload descriptor* that rides
 * in front of the compressed bitstream.  NimRTC's receive path hands
 * the VP9 RTP payload to the jitter buffer verbatim (there is no NAL
 * framing to strip, unlike H.264/265), so `EncodedVideoFrame.payload`
 * for a VP9 stream is descriptor + bitstream.
 *
 * SVC reception needs two pieces out of that descriptor:
 *
 *   1. the **spatial layer id (SID)** of each frame — which layer a
 *      packet belongs to, so the receiver can feed the decoder only the
 *      layers it has requested; and
 *   2. the **dependency structure** (the SS data plus the inter-layer
 *      dependency bit) — which lower layers must decode so that a
 *      requested layer can decode (its *ancestor closure*), and which
 *      higher layers must not (pure waste).
 *
 * ## Scope
 *
 * This header is the *authoritative* wire parser for the slice
 * (specs/slices/r6-svc-receive-vp9.md §SS 结构与 dependency descriptor).
 * The engine's receive gate uses a ~10-line inline SID parse of its own
 * (it must not depend on this module, per ADR-025), and the two are
 * pinned to agree by the module tests and the engine tests synthesizing
 * the same wire bytes.
 *
 * ## Stability
 *
 * Additive public surface: new header, new symbols, nothing removed.
 */

#pragma once

// Stability classification: NIMRTC_API_STABLE (visual marker;
// see ADR-015 / docs/plan/v0.13-plan.md). Per-symbol sweep is
// a v0.13.x follow-up.
#include <nimrtc/core/api_version.hpp>
#include <nimrtc/core/bytes.hpp>

#include <cstdint>
#include <cstddef>
#include <optional>
#include <vector>

namespace nimrtc::vp9::svc {

// ---------------------------------------------------------------------------
// RFC 9559 payload descriptor
// ---------------------------------------------------------------------------

/** Bit masks of the mandatory first octet of the VP9 payload descriptor
 *  (draft-ietf-payload-vp9 §4.2, Figure 2 / Figure 3). */
enum NIMRTC_API_STABLE FirstOctet : std::uint8_t {
    kPictureIdPresent       = 0x80,   // I
    kInterPicturePredicted  = 0x40,   // P
    kLayerIndicesPresent    = 0x20,   // L
    kFlexibleMode           = 0x10,   // F
    kStartOfFrame           = 0x08,   // B
    kEndOfFrame             = 0x04,   // E
    kScalabilityDataPresent = 0x02,   // V
    kNotRefForUpperLayers   = 0x01,   // Z
};

/** Bit masks of the layer-info octet (present when L is set). */
enum NIMRTC_API_STABLE LayerInfoBits : std::uint8_t {
    kTemporalIdMask   = 0xE0,   // TID: bits 7-5
    kSwitchUpPointBit = 0x10,   // U:   bit  4
    kSpatialIdMask    = 0x0E,   // SID: bits 3-1
    kInterLayerDepBit = 0x01,   // D:   bit  0
};

/** One picture of the pre-declared picture group (PG) inside the SS data. */
struct NIMRTC_API_STABLE PictureGroupEntry {
    std::uint8_t temporal_id = 0;
    bool         switching_up_point = false;
    /** Reference indices (P_DIFFs), 8 bits each. */
    std::vector<std::uint8_t> ref_picture_diffs;
};

/** A spatial layer entry of the SS data. */
struct NIMRTC_API_STABLE SpatialLayerEntry {
    std::uint16_t width  = 0;   ///< valid when ScalabilityStructure::has_resolutions
    std::uint16_t height = 0;

    /** 1 bit per spatial layer: bit j set ⇒ this layer (transitively)
     *  depends on layer j.  For a VP9 SS stream the direct dependency is
     *  the layer below (a chain), so entry i depends on i-1.  This is the
     *  wire shape the parser fills; `select_spatial_layer_mask` walks it
     *  to compute the ancestor closure. */
    std::uint32_t depends_on_spatial = 0;
};

/** The parsed Scalability Structure (SS) data (draft §4.2.1, Figure 4). */
struct NIMRTC_API_STABLE ScalabilityStructure {
    /** Number of spatial layers minus one.  Spatial layer count = n_s + 1. */
    std::uint8_t n_s = 0;

    /** Y bit: per-layer WIDTH/HEIGHT present. */
    bool has_resolutions = false;

    /** G bit: PG description present. */
    bool has_picture_group = false;

    std::vector<SpatialLayerEntry> spatial_layers;

    /** N_G: number of pictures in the pre-declared picture group. */
    std::uint8_t n_g = 0;
    std::vector<PictureGroupEntry> picture_group;

    /** Number of octets the SS data occupies in the payload. */
    std::size_t structure_size = 0;

    std::size_t spatial_layer_count() const noexcept {
        return static_cast<std::size_t>(n_s) + 1;
    }
};

/** The parsed RFC 9559 payload descriptor. */
struct NIMRTC_API_STABLE PayloadDescriptor {
    bool inter_picture_predicted  = false;   // P
    bool flexible_mode            = false;   // F
    bool start_of_frame           = false;   // B
    bool end_of_frame             = false;   // E
    bool scalability_data_present = false;   // V
    bool not_ref_for_upper_layers = false;   // Z

    bool             has_picture_id   = false;
    bool             picture_id_16bit = false;   // M
    std::uint16_t    picture_id       = 0;

    bool          has_layer_info = false;          // L
    std::uint8_t  temporal_id    = 0;              // TID
    std::uint8_t  spatial_id     = 0;              // SID
    bool          switching_up_point   = false;    // U
    bool          inter_layer_dependency = false;  // D
    std::uint8_t  tl0_pic_idx     = 0;             // non-flexible mode only

    /** SS data, present iff scalability_data_present. */
    std::optional<ScalabilityStructure> ss_data;

    /** Number of octets the descriptor (including SS data) occupies in
     *  the payload.  The bitstream starts right after it. */
    std::size_t descriptor_size = 0;
};

/** Result of parsing a VP9 RTP payload. */
struct NIMRTC_API_STABLE ParseResult {
    bool parsed_ok = false;
    PayloadDescriptor desc{};
    /** The compressed bitstream after the descriptor (and SS data). */
    core::ByteSpan bitstream;
};

/** Parse the RFC 9559 payload descriptor from the front of @p payload.
 *  Robust to truncated input: every field is bounds-checked and a
 *  malformed descriptor fails the whole parse. */
NIMRTC_API_STABLE ParseResult parse_payload_descriptor(core::ByteSpan payload) noexcept;

/** Parse SS data that begins at @p payload (the span right after the
 *  descriptor fields, when the V bit is set).  Fills @p out and returns
 *  true on success. */
NIMRTC_API_STABLE bool parse_scalability_structure(core::ByteSpan payload,
                                                   ScalabilityStructure& out) noexcept;

// ---------------------------------------------------------------------------
// Dependency closure
// ---------------------------------------------------------------------------

/** The set of spatial layers that must be decoded so that @p requested
 *  can be decoded: the transitive *ancestor closure* of @p requested over
 *  the SS dependency graph.
 *
 *  Returns a bitmask with bit i set iff spatial layer i must be decoded.
 *  For a VP9 SS chain this is {0 .. requested} — ancestors must decode
 *  (data dependency), layers above the request must not (pure waste).
 *  A @p requested at or beyond the top of the declared SS selects every
 *  declared layer. */
NIMRTC_API_STABLE std::uint32_t select_spatial_layer_mask(
    const ScalabilityStructure& ss,
    std::uint32_t requested) noexcept;

} // namespace nimrtc::vp9::svc
