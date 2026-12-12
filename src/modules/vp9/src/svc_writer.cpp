/**
 * @file src/modules/vp9/src/svc_writer.cpp
 * @brief RFC 9559 payload descriptor + Scalability Structure writer and
 *        the send-control downcast.
 *
 * Wire layout reference (draft-ietf-payload-vp9 §4.2 / §4.2.1, the format
 * RFC 9559 points to) — the mirror of `svc.cpp`:
 *
 *   descriptor octet 0:  I P L F B E V Z  (bit 7 … bit 0)
 *   picture id (I):      1 octet  M(7)|PID(6-0)  — 7-bit pid
 *                        2 octets M(15)|PID(14-0) — 15-bit pid
 *   layer info (L):      |TID(7-5)|U(4)|SID(3-1)|D(0)|
 *                        + TL0PICIDX octet when F == 0 (non-flexible)
 *   reference indices:   up to 3 × |P_DIFF(7-1)|N(0)|  when P && F
 *   SS data (V):         |N_S(2)|Y(1)|G(1)|reserved(4)| + resolutions + PG
 *
 * Every writer function is the exact byte-level inverse of the matching
 * `svc.cpp` parser, so a payload this module writes round-trips through
 * `parse_payload_descriptor()` / `parse_scalability_structure()`
 * field-equal (slice acceptance criterion 1).
 */

#include <nimrtc/vp9/svc_writer.hpp>

namespace nimrtc::vp9::svc {

namespace {

void push_u16(std::vector<std::uint8_t>& out, std::uint16_t v) noexcept {
    out.push_back(static_cast<std::uint8_t>(v >> 8));
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
}

} // namespace

void write_scalability_structure(const ScalabilityStructure& ss,
                                 std::vector<std::uint8_t>& out) noexcept {
    // | N_S (2) | Y (1) | G (1) | reserved (4) |
    std::uint8_t first = static_cast<std::uint8_t>((ss.n_s & 0x3) << 6);
    if (ss.has_resolutions)  first |= 0x20;
    if (ss.has_picture_group) first |= 0x10;
    out.push_back(first);

    const std::size_t layer_count = ss.spatial_layer_count();
    if (ss.has_resolutions) {
        const std::size_t n = (ss.spatial_layers.size() < layer_count)
                                  ? ss.spatial_layers.size()
                                  : layer_count;
        for (std::size_t i = 0; i < n; ++i) {
            push_u16(out, ss.spatial_layers[i].width);
            push_u16(out, ss.spatial_layers[i].height);
        }
    }

    if (ss.has_picture_group) {
        out.push_back(ss.n_g);
        for (const PictureGroupEntry& e : ss.picture_group) {
            // | TID (3) | U (1) | R (2) | reserved (2) |
            const std::uint8_t r = static_cast<std::uint8_t>(
                e.ref_picture_diffs.size() & 0x3);
            out.push_back(static_cast<std::uint8_t>(
                ((e.temporal_id & 0x7) << 5) |
                ((e.switching_up_point ? 1u : 0u) << 4) |
                (r << 2)));
            for (const std::uint8_t diff : e.ref_picture_diffs) {
                out.push_back(diff);
            }
        }
    }
}

void write_payload_descriptor(const PayloadDescriptor& desc,
                              std::vector<std::uint8_t>& out) noexcept {
    std::uint8_t first = 0;
    if (desc.has_picture_id)            first |= kPictureIdPresent;
    if (desc.inter_picture_predicted)   first |= kInterPicturePredicted;
    if (desc.has_layer_info)            first |= kLayerIndicesPresent;
    if (desc.flexible_mode)             first |= kFlexibleMode;
    if (desc.start_of_frame)            first |= kStartOfFrame;
    if (desc.end_of_frame)              first |= kEndOfFrame;
    if (desc.scalability_data_present)  first |= kScalabilityDataPresent;
    if (desc.not_ref_for_upper_layers)  first |= kNotRefForUpperLayers;
    out.push_back(first);

    // Picture id: 7-bit (M = 0) or 15-bit (M = 1).  The parser masks with
    // 0x7F / keeps 15 bits, so mask the same way on the way out.
    if (desc.has_picture_id) {
        const std::uint16_t pid = desc.picture_id & 0x7FFF;
        if (desc.picture_id_16bit) {
            out.push_back(static_cast<std::uint8_t>(
                0x80 | ((pid >> 8) & 0x7F)));
            out.push_back(static_cast<std::uint8_t>(pid & 0xFF));
        } else {
            out.push_back(static_cast<std::uint8_t>(pid & 0x7F));
        }
    }

    // Layer info: |TID(7-5)|U(4)|SID(3-1)|D(0)| + TL0PICIDX when non-flexible.
    if (desc.has_layer_info) {
        out.push_back(static_cast<std::uint8_t>(
            ((desc.temporal_id & 0x7) << 5) |
            ((desc.switching_up_point ? 1u : 0u) << 4) |
            ((desc.spatial_id & 0x7) << 1) |
            (desc.inter_layer_dependency ? 1u : 0u)));
        if (!desc.flexible_mode) {
            out.push_back(desc.tl0_pic_idx);
        }
    }

    // Reference indices (P && F): the parser consumes up to three octets,
    // each |P_DIFF(7-1)|N(0)|, stopping when N == 0.  The descriptor
    // carries no reference data, so a single N == 0 octet is written.
    if (desc.inter_picture_predicted && desc.flexible_mode) {
        out.push_back(0x00);
    }

    if (desc.scalability_data_present && desc.ss_data.has_value()) {
        write_scalability_structure(*desc.ss_data, out);
    }
}

ISvcSendControl* svc_send_control(plugins::IVideoEncoder& enc) noexcept {
    return dynamic_cast<ISvcSendControl*>(&enc);
}

} // namespace nimrtc::vp9::svc
