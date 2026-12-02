/**
 * @file src/modules/vp9/tests/test_vp9_svc.cpp
 * @brief Unit tests for the RFC 9559 payload descriptor / SS parser and
 *        the spatial-layer dependency closure.
 *
 * The slice (specs/slices/r6-svc-receive-vp9.md) names this parser as
 * the authoritative wire parsing for the receive side: "VP9 的 SS /
 * dependency descriptor 解析与分层解".  The engine's receive gate uses a
 * shorter inline SID parse (it must not depend on this module, per
 * ADR-025); the engine tests synthesise the same wire bytes, and the
 * assertions here pin what those bytes mean.
 *
 * The payloads below are synthesised by hand from the wire layout of
 * draft-ietf-payload-vp9 §4.2 / §4.2.1 — not produced by the code under
 * test — so they are genuine fixtures rather than a round-trip echo.
 */

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include <nimrtc/vp9/svc.hpp>

namespace svc = nimrtc::vp9::svc;
using Byte = std::uint8_t;

namespace {

std::vector<Byte> v(std::initializer_list<Byte> bytes) {
    return std::vector<Byte>(bytes);
}

} // namespace

// ---------------------------------------------------------------------------
// parse_payload_descriptor — mandatory first octet and offsets
// ---------------------------------------------------------------------------

TEST(Vp9SvcDescriptor, MinimalFirstOctetOnly) {
    // First octet: P=1 (0x40) only — no I / L / V.  The rest is bitstream.
    const auto p = v({0x40, 0x01, 0x02, 0x03});
    const auto r = svc::parse_payload_descriptor(p);
    ASSERT_TRUE(r.parsed_ok);
    EXPECT_TRUE(r.desc.inter_picture_predicted);
    EXPECT_FALSE(r.desc.has_picture_id);
    EXPECT_FALSE(r.desc.has_layer_info);
    EXPECT_FALSE(r.desc.scalability_data_present);
    EXPECT_EQ(r.desc.descriptor_size, 1u);
    EXPECT_EQ(r.bitstream.size(), 3u);
    EXPECT_EQ(r.bitstream[0], 0x01);
}

TEST(Vp9SvcDescriptor, KeyFrameFlags) {
    // P=0 → keyframe; B and E set → whole frame in one packet.
    const auto p = v({0x0C, 0xAA});
    const auto r = svc::parse_payload_descriptor(p);
    ASSERT_TRUE(r.parsed_ok);
    EXPECT_FALSE(r.desc.inter_picture_predicted);
    EXPECT_TRUE(r.desc.start_of_frame);
    EXPECT_TRUE(r.desc.end_of_frame);
}

TEST(Vp9SvcDescriptor, PictureId7Bit) {
    // I=1, M=0 → one octet, 7-bit picture id 0x53.
    const auto p = v({0x80, 0x53, 0xDE, 0xAD});
    const auto r = svc::parse_payload_descriptor(p);
    ASSERT_TRUE(r.parsed_ok);
    EXPECT_TRUE(r.desc.has_picture_id);
    EXPECT_FALSE(r.desc.picture_id_16bit);
    EXPECT_EQ(r.desc.picture_id, 0x53u);
    EXPECT_EQ(r.desc.descriptor_size, 2u);
    EXPECT_EQ(r.bitstream.size(), 2u);
}

TEST(Vp9SvcDescriptor, PictureId15Bit) {
    // I=1, M=1 → two octets, 15-bit picture id 0x3A5B.
    const auto p = v({0x80, 0xBA, 0x5B, 0x01});
    const auto r = svc::parse_payload_descriptor(p);
    ASSERT_TRUE(r.parsed_ok);
    EXPECT_TRUE(r.desc.has_picture_id);
    EXPECT_TRUE(r.desc.picture_id_16bit);
    EXPECT_EQ(r.desc.picture_id, 0x3A5Bu);
    EXPECT_EQ(r.desc.descriptor_size, 3u);
}

// ---------------------------------------------------------------------------
// parse_payload_descriptor — layer info (the spatial-layer selection core)
// ---------------------------------------------------------------------------

TEST(Vp9SvcDescriptor, LayerInfoNonFlexible) {
    // L=1, F=0.  Layer octet: TID=0, U=1(0x10), SID=2 (0x04), D=0 →
    // 0x14.  Non-flexible → one TL0PICIDX octet (0x07) follows.
    const auto p = v({0x20, 0x14, 0x07, 0x55});
    const auto r = svc::parse_payload_descriptor(p);
    ASSERT_TRUE(r.parsed_ok);
    EXPECT_TRUE(r.desc.has_layer_info);
    EXPECT_EQ(r.desc.temporal_id, 0u);
    EXPECT_EQ(r.desc.spatial_id, 2u);
    EXPECT_TRUE(r.desc.switching_up_point);
    EXPECT_FALSE(r.desc.inter_layer_dependency);
    EXPECT_EQ(r.desc.tl0_pic_idx, 0x07u);
    EXPECT_EQ(r.desc.descriptor_size, 3u);
    EXPECT_EQ(r.bitstream[0], 0x55);
}

TEST(Vp9SvcDescriptor, LayerInfoInterLayerDependencyBit) {
    // SID=1, D=1 → layer octet 0x03; non-flexible with TL0PICIDX.
    const auto p = v({0x20, 0x03, 0x00, 0xAA});
    const auto r = svc::parse_payload_descriptor(p);
    ASSERT_TRUE(r.parsed_ok);
    EXPECT_EQ(r.desc.spatial_id, 1u);
    EXPECT_TRUE(r.desc.inter_layer_dependency);
}

TEST(Vp9SvcDescriptor, LayerInfoFlexibleSkipsTl0picidx) {
    // L=1, F=1: no TL0PICIDX octet in flexible mode.  SID=3 → 0x06.
    const auto p = v({0x30, 0x06, 0x77});
    const auto r = svc::parse_payload_descriptor(p);
    ASSERT_TRUE(r.parsed_ok);
    EXPECT_TRUE(r.desc.flexible_mode);
    EXPECT_EQ(r.desc.spatial_id, 3u);
    EXPECT_EQ(r.desc.descriptor_size, 2u);
    EXPECT_EQ(r.bitstream[0], 0x77);
}

TEST(Vp9SvcDescriptor, PictureIdAndLayerInfoTogether) {
    // I=1 (7-bit pid 0x12), L=1 non-flexible: SID=0 → octet 0x00, TL0=0x09.
    const auto p = v({0xA0, 0x12, 0x00, 0x09, 0x01, 0x02});
    const auto r = svc::parse_payload_descriptor(p);
    ASSERT_TRUE(r.parsed_ok);
    EXPECT_EQ(r.desc.picture_id, 0x12u);
    EXPECT_EQ(r.desc.spatial_id, 0u);
    EXPECT_EQ(r.desc.tl0_pic_idx, 0x09u);
    EXPECT_EQ(r.desc.descriptor_size, 4u);
    EXPECT_EQ(r.bitstream.size(), 2u);
}

// ---------------------------------------------------------------------------
// parse_payload_descriptor — truncation robustness
// ---------------------------------------------------------------------------

TEST(Vp9SvcDescriptor, TruncatedPictureIdFails) {
    EXPECT_FALSE(svc::parse_payload_descriptor(v({0x80})).parsed_ok);
    EXPECT_FALSE(svc::parse_payload_descriptor(v({0x80, 0x80})).parsed_ok);  // M=1, missing second octet
}

TEST(Vp9SvcDescriptor, TruncatedLayerInfoFails) {
    EXPECT_FALSE(svc::parse_payload_descriptor(v({0x20})).parsed_ok);
    // L=1 non-flexible: layer octet present but TL0PICIDX missing.
    EXPECT_FALSE(svc::parse_payload_descriptor(v({0x20, 0x00})).parsed_ok);
}

TEST(Vp9SvcDescriptor, EmptyPayloadFails) {
    EXPECT_FALSE(svc::parse_payload_descriptor(v({})).parsed_ok);
}

// ---------------------------------------------------------------------------
// parse_scalability_structure — SS data
// ---------------------------------------------------------------------------

TEST(Vp9SsData, TwoSpatialLayersNoResolutionNoPg) {
    // SS octet: N_S=1 (0x40), Y=0, G=0 → 0x40.
    const auto p = v({0x40, 0x01, 0x02});
    svc::ScalabilityStructure ss;
    ASSERT_TRUE(svc::parse_scalability_structure(p, ss));
    EXPECT_EQ(ss.n_s, 1u);
    EXPECT_EQ(ss.spatial_layer_count(), 2u);
    EXPECT_FALSE(ss.has_resolutions);
    EXPECT_FALSE(ss.has_picture_group);
    EXPECT_EQ(ss.spatial_layers[1].depends_on_spatial, 0x1u);
    EXPECT_EQ(ss.structure_size, 1u);
}

TEST(Vp9SsData, ResolutionsPresent) {
    // N_S=2 (0x80), Y=1 (0x20), G=0 → 0xA0.  Three layers, each 4 bytes
    // (width BE + height BE).
    const auto p = v({0xA0,
                      0x02, 0x80, 0x01, 0xE0,   // L0: 640x480
                      0x05, 0x00, 0x03, 0xC0,   // L1: 1280x960
                      0x0A, 0x00, 0x07, 0x80}); // L2: 2560x1920
    svc::ScalabilityStructure ss;
    ASSERT_TRUE(svc::parse_scalability_structure(p, ss));
    EXPECT_TRUE(ss.has_resolutions);
    EXPECT_EQ(ss.spatial_layers[0].width, 640u);
    EXPECT_EQ(ss.spatial_layers[0].height, 480u);
    EXPECT_EQ(ss.spatial_layers[1].width, 1280u);
    EXPECT_EQ(ss.spatial_layers[1].height, 960u);
    EXPECT_EQ(ss.spatial_layers[2].width, 2560u);
    EXPECT_EQ(ss.spatial_layers[2].height, 1920u);
    EXPECT_EQ(ss.structure_size, 1u + 3u * 4u);
}

TEST(Vp9SsData, PictureGroupParsed) {
    // N_S=0 (0x00), Y=0, G=1 (0x10) → 0x10.  N_G=2.
    // Entry 0: TID=0, U=0, R=1 (0x04) + P_DIFF 0x07.
    // Entry 1: TID=2 (0x40), U=1 (0x10), R=2 (0x08) → 0x58 + diffs 0x06 0x05.
    const auto p = v({0x10,
                      0x02,
                      0x04, 0x07,
                      0x58, 0x06, 0x05});
    svc::ScalabilityStructure ss;
    ASSERT_TRUE(svc::parse_scalability_structure(p, ss));
    ASSERT_TRUE(ss.has_picture_group);
    EXPECT_EQ(ss.n_g, 2u);
    ASSERT_EQ(ss.picture_group.size(), 2u);
    EXPECT_EQ(ss.picture_group[0].temporal_id, 0u);
    EXPECT_FALSE(ss.picture_group[0].switching_up_point);
    ASSERT_EQ(ss.picture_group[0].ref_picture_diffs.size(), 1u);
    EXPECT_EQ(ss.picture_group[0].ref_picture_diffs[0], 0x07u);
    EXPECT_EQ(ss.picture_group[1].temporal_id, 2u);
    EXPECT_TRUE(ss.picture_group[1].switching_up_point);
    ASSERT_EQ(ss.picture_group[1].ref_picture_diffs.size(), 2u);
    EXPECT_EQ(ss.picture_group[1].ref_picture_diffs[0], 0x06u);
    EXPECT_EQ(ss.picture_group[1].ref_picture_diffs[1], 0x05u);
    EXPECT_EQ(ss.structure_size, 7u);
}

TEST(Vp9SsData, TruncatedFails) {
    svc::ScalabilityStructure ss;
    EXPECT_FALSE(svc::parse_scalability_structure(v({}), ss));
    // N_S=1, Y=1 → two layers but only one resolution pair present.
    EXPECT_FALSE(svc::parse_scalability_structure(v({0x60, 0x02, 0x80, 0x01, 0xE0}), ss));
    // N_S=0, G=1, N_G=1 but the entry is truncated.
    EXPECT_FALSE(svc::parse_scalability_structure(v({0x10, 0x01, 0x04}), ss));
}

// ---------------------------------------------------------------------------
// parse_payload_descriptor — SS data riding inside the descriptor
// ---------------------------------------------------------------------------

TEST(Vp9SvcDescriptor, ScalabilityDataInsideDescriptor) {
    // First octet: L=1, V=1 → 0x22.  Layer octet: SID=0 → 0x00; TL0=0x00.
    // SS: N_S=1, Y=1, G=0 → 0x60 + two resolutions.  Bitstream after.
    const auto p = v({0x22, 0x00, 0x00,
                      0x60,
                      0x02, 0x80, 0x01, 0xE0,
                      0x05, 0x00, 0x03, 0xC0,
                      0xDE, 0xAD});
    const auto r = svc::parse_payload_descriptor(p);
    ASSERT_TRUE(r.parsed_ok);
    EXPECT_EQ(r.desc.spatial_id, 0u);
    ASSERT_TRUE(r.desc.ss_data.has_value());
    EXPECT_EQ(r.desc.ss_data->spatial_layer_count(), 2u);
    EXPECT_EQ(r.desc.ss_data->spatial_layers[1].width, 1280u);
    EXPECT_EQ(r.desc.descriptor_size, 12u);   // 3 descriptor + 1 SS + 8 resolutions
    EXPECT_EQ(r.bitstream.size(), 2u);
    EXPECT_EQ(r.bitstream[0], 0xDE);
}

// ---------------------------------------------------------------------------
// select_spatial_layer_mask — the dependency closure
// ---------------------------------------------------------------------------

TEST(Vp9SvcClosure, RequestedBaseLayerDecodesOnlyBase) {
    svc::ScalabilityStructure ss;
    ss.n_s = 2;
    ss.spatial_layers.resize(3);
    ss.spatial_layers[1].depends_on_spatial = 0x1u;
    ss.spatial_layers[2].depends_on_spatial = 0x2u;

    EXPECT_EQ(svc::select_spatial_layer_mask(ss, 0), 0x1u);
}

TEST(Vp9SvcClosure, RequestedMiddleDecodesAncestorsOnly) {
    svc::ScalabilityStructure ss;
    ss.n_s = 2;
    ss.spatial_layers.resize(3);
    ss.spatial_layers[1].depends_on_spatial = 0x1u;
    ss.spatial_layers[2].depends_on_spatial = 0x2u;

    // Layer 1 → {0, 1}: ancestors must decode, layer 2 must not.
    EXPECT_EQ(svc::select_spatial_layer_mask(ss, 1), 0x3u);
    EXPECT_EQ(svc::select_spatial_layer_mask(ss, 2), 0x7u);
}

TEST(Vp9SvcClosure, RequestAtOrAboveTopSelectsEverything) {
    svc::ScalabilityStructure ss;
    ss.n_s = 1;
    ss.spatial_layers.resize(2);
    ss.spatial_layers[1].depends_on_spatial = 0x1u;

    EXPECT_EQ(svc::select_spatial_layer_mask(ss, 1), 0x3u);
    EXPECT_EQ(svc::select_spatial_layer_mask(ss, 5), 0x3u);   // clamped
}

TEST(Vp9SvcClosure, GeneralGraphClosure) {
    // A non-chain graph: layer 2 depends on layer 0 (not via 1), so the
    // closure of 2 must be {0, 2} — skipping 1, which layer 2 does not
    // depend on.
    svc::ScalabilityStructure ss;
    ss.n_s = 2;
    ss.spatial_layers.resize(3);
    ss.spatial_layers[1].depends_on_spatial = 0x1u;
    ss.spatial_layers[2].depends_on_spatial = 0x1u;   // 2 → 0 directly

    EXPECT_EQ(svc::select_spatial_layer_mask(ss, 2), 0x5u);
}

TEST(Vp9SvcClosure, EmptyStructureSelectsNothing) {
    svc::ScalabilityStructure ss;
    EXPECT_EQ(svc::select_spatial_layer_mask(ss, 0), 0u);
}
