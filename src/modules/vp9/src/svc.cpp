/**
 * @file src/modules/vp9/src/svc.cpp
 * @brief RFC 9559 payload descriptor + Scalability Structure parser and
 *        the spatial-layer dependency closure.
 *
 * Wire layout reference (draft-ietf-payload-vp9 §4.2 / §4.2.1, the format
 * RFC 9559 points to):
 *
 *   descriptor octet 0:  I P L F B E V Z  (bit 7 … bit 0)
 *   picture id (I):      1 octet  M(7)|PID(6-0)  — 7-bit pid
 *                        2 octets M(15)|PID(14-0) — 15-bit pid
 *   layer info (L):      |TID(7-5)|U(4)|SID(3-1)|D(0)|
 *                        + TL0PICIDX octet when F == 0 (non-flexible)
 *   reference indices:   up to 3 × |P_DIFF(7-1)|N(0)|  when P && F
 *   SS data (V):         see parse_scalability_structure
 */

#include <nimrtc/vp9/svc.hpp>

namespace nimrtc::vp9::svc {

namespace {

bool read_u16(core::ByteSpan b, std::size_t& off, std::uint16_t& out) noexcept {
    if (off + 2 > b.size()) return false;
    out = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(b[off]) << 8) | b[off + 1]);
    off += 2;
    return true;
}

bool read_u8(core::ByteSpan b, std::size_t& off, std::uint8_t& out) noexcept {
    if (off + 1 > b.size()) return false;
    out = b[off];
    ++off;
    return true;
}

} // namespace

// ---------------------------------------------------------------------------
// Scalability Structure (§4.2.1, Figure 4)
// ---------------------------------------------------------------------------

bool parse_scalability_structure(core::ByteSpan payload,
                                 ScalabilityStructure& out) noexcept {
    std::size_t off = 0;
    std::uint8_t first = 0;
    if (!read_u8(payload, off, first)) return false;

    out = ScalabilityStructure{};
    // | N_S (2) | Y (1) | G (1) | reserved (4) |
    out.n_s              = static_cast<std::uint8_t>((first >> 6) & 0x3);
    out.has_resolutions  = ((first >> 5) & 0x1) != 0;
    out.has_picture_group = ((first >> 4) & 0x1) != 0;

    const std::size_t layer_count = out.spatial_layer_count();
    out.spatial_layers.resize(layer_count);

    // VP9 SS inter-layer dependency is a chain: layer i depends on i-1
    // (the D bit in each frame's layer-info octet states it per packet,
    // and the SS data itself carries no per-layer mask).
    for (std::size_t i = 0; i < layer_count; ++i) {
        if (i > 0) out.spatial_layers[i].depends_on_spatial =
            static_cast<std::uint32_t>(1u << (i - 1));
    }

    if (out.has_resolutions) {
        for (std::size_t i = 0; i < layer_count; ++i) {
            if (!read_u16(payload, off, out.spatial_layers[i].width) ||
                !read_u16(payload, off, out.spatial_layers[i].height)) {
                return false;
            }
        }
    }

    if (out.has_picture_group) {
        if (!read_u8(payload, off, out.n_g)) return false;
        out.picture_group.resize(out.n_g);
        for (std::size_t i = 0; i < out.picture_group.size(); ++i) {
            std::uint8_t entry = 0;
            if (!read_u8(payload, off, entry)) return false;
            // | TID (3) | U (1) | R (2) | reserved (2) |
            out.picture_group[i].temporal_id =
                static_cast<std::uint8_t>((entry >> 5) & 0x7);
            out.picture_group[i].switching_up_point =
                ((entry >> 4) & 0x1) != 0;
            const std::uint8_t r = static_cast<std::uint8_t>((entry >> 2) & 0x3);
            out.picture_group[i].ref_picture_diffs.reserve(r);
            for (std::size_t j = 0; j < r; ++j) {
                std::uint8_t diff = 0;
                if (!read_u8(payload, off, diff)) return false;
                out.picture_group[i].ref_picture_diffs.push_back(diff);
            }
        }
    }

    out.structure_size = off;
    return true;
}

// ---------------------------------------------------------------------------
// Payload descriptor (§4.2, Figure 2 / Figure 3)
// ---------------------------------------------------------------------------

ParseResult parse_payload_descriptor(core::ByteSpan payload) noexcept {
    ParseResult result;
    if (payload.empty()) return result;

    const std::uint8_t first = payload[0];
    PayloadDescriptor& d = result.desc;
    d.inter_picture_predicted  = (first & kInterPicturePredicted)  != 0;
    d.flexible_mode            = (first & kFlexibleMode)           != 0;
    d.start_of_frame           = (first & kStartOfFrame)           != 0;
    d.end_of_frame             = (first & kEndOfFrame)             != 0;
    d.scalability_data_present = (first & kScalabilityDataPresent) != 0;
    d.not_ref_for_upper_layers = (first & kNotRefForUpperLayers)   != 0;

    std::size_t off = 1;

    // Picture ID (I).
    if ((first & kPictureIdPresent) != 0) {
        std::uint8_t pid_byte = 0;
        if (!read_u8(payload, off, pid_byte)) return result;
        d.has_picture_id   = true;
        d.picture_id_16bit = (pid_byte & 0x80) != 0;   // M
        d.picture_id       = static_cast<std::uint16_t>(pid_byte & 0x7F);
        if (d.picture_id_16bit) {
            std::uint8_t pid_lo = 0;
            if (!read_u8(payload, off, pid_lo)) return result;
            d.picture_id = static_cast<std::uint16_t>(
                (d.picture_id << 8) | pid_lo);
        }
    }

    // Layer indices (L).
    if ((first & kLayerIndicesPresent) != 0) {
        std::uint8_t layer = 0;
        if (!read_u8(payload, off, layer)) return result;
        d.has_layer_info = true;
        d.temporal_id = static_cast<std::uint8_t>(
            (layer & kTemporalIdMask) >> 5);
        d.switching_up_point  = (layer & kSwitchUpPointBit) != 0;
        d.spatial_id = static_cast<std::uint8_t>(
            (layer & kSpatialIdMask) >> 1);
        d.inter_layer_dependency = (layer & kInterLayerDepBit) != 0;

        // TL0PICIDX is present only in non-flexible mode (F == 0).
        if (!d.flexible_mode) {
            if (!read_u8(payload, off, d.tl0_pic_idx)) return result;
        }
    }

    // Reference indices (P && F): up to 3 octets of |P_DIFF(7)|N(0)|.
    // Only the *length* matters for spatial-layer selection, so the
    // octets are consumed and discarded.
    if (d.inter_picture_predicted && d.flexible_mode) {
        for (int n = 0; n < 3; ++n) {
            std::uint8_t ref = 0;
            if (!read_u8(payload, off, ref)) break;
            // The N bit (bit 0) says whether another reference follows.
            if ((ref & 0x01) == 0) break;
        }
    }

    // Scalability Structure (V).
    if (d.scalability_data_present) {
        ScalabilityStructure ss;
        if (!parse_scalability_structure(payload.subspan(off), ss)) {
            return result;
        }
        off += ss.structure_size;
        d.ss_data = std::move(ss);
    }

    d.descriptor_size = off;
    result.bitstream  = payload.subspan(off);
    result.parsed_ok  = true;
    return result;
}

// ---------------------------------------------------------------------------
// Dependency closure
// ---------------------------------------------------------------------------

std::uint32_t select_spatial_layer_mask(const ScalabilityStructure& ss,
                                        std::uint32_t requested) noexcept {
    // The walk reads `spatial_layers`, so its size is the authoritative
    // count — `spatial_layer_count()` (n_s + 1) describes the wire shape
    // and matches after a parse, but a default-constructed structure has
    // n_s == 0 with an empty vector, and the walk must not read it.
    const std::size_t count = ss.spatial_layers.size();
    if (count == 0) return 0;
    if (requested >= count) {
        // At or beyond the top of the declared SS: decode everything.
        return (count >= 32)
            ? 0xFFFFFFFFu
            : (static_cast<std::uint32_t>(1u << count) - 1u);
    }

    std::uint32_t mask = 0;
    // Depth-first walk of the ancestor closure from the requested layer.
    // The graph is a chain for VP9 SS, but the walk is general over the
    // per-layer dependency masks the parser filled.  Each layer is pushed
    // at most once per pop, so the loop terminates.
    std::uint32_t stack = 1u << requested;
    while (stack != 0) {
        // Pick the lowest set bit without a compiler builtin (portable
        // across MSVC / GCC / Clang).
        std::uint32_t probe = 1u;
        std::uint32_t layer = 0;
        while ((stack & probe) == 0) {
            probe <<= 1;
            ++layer;
        }
        stack &= ~probe;
        if ((mask & probe) != 0) continue;
        mask |= probe;
        if (layer >= count) continue;
        stack |= ss.spatial_layers[layer].depends_on_spatial;
    }
    return mask;
}

} // namespace nimrtc::vp9::svc
