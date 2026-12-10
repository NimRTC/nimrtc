/**
 * @file src/modules/vp9/tests/test_vp9_svc_send.cpp
 * @brief Slice s1-vp9-svc-send acceptance tests, part 1: the wire writer
 *        round-trips through the receive-side parser field-equal, and the
 *        real libvpx encoder emits at least two spatial layers with the SS
 *        written into every payload descriptor.
 *
 * ## What is tested here
 *
 * The slice's acceptance criteria 1–3:
 *
 *   1. a synthetic SS written by `svc::write_scalability_structure()`
 *      parses back field-equal through `svc::parse_scalability_structure()`
 *      (two layers, three layers, with / without resolutions, with a
 *      picture group, and the payload-descriptor layer-info fields);
 *   2. real libvpx output parses to `ss_data.has_value()` with
 *      `spatial_layer_count() >= 2`, and both SID 0 and SID 1 frames are
 *      observed across the run;
 *   3. every frame's SID is within the declared SS layer range and every
 *      layer i > 0 frame carries `inter_layer_dependency == true`.
 *
 * The receive-side parser (`svc.hpp` / `svc.cpp`) is the slice's
 * acceptance oracle and is *read-only* here — this test only consumes it.
 *
 * The libvpx-requiring tests skip (GTEST_SKIP) when the vendored libvpx
 * build is not compiled in (`NIMRTC_PLUGINS_LIBVPX_ON`); the synthetic
 * round-trip tests always run.
 */

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <nimrtc/core/bytes.hpp>
#include <nimrtc/plugins/video_codec.hpp>
#include <nimrtc/video_frame/frame.hpp>
#include <nimrtc/vp9/hw_backends.hpp>
#include <nimrtc/vp9/svc.hpp>
#include <nimrtc/vp9/svc_writer.hpp>

namespace svc = nimrtc::vp9::svc;
namespace vp9 = nimrtc::vp9;
namespace plugins = nimrtc::plugins;
namespace vf = nimrtc::video_frame;

namespace {

/** Build a chain-shaped Scalability Structure the way the send side
 *  declares it: layer i depends on layer i-1 (`depends_on_spatial` is the
 *  mask the receive-side parser derives for the same wire bytes). */
svc::ScalabilityStructure make_chain_ss(std::uint32_t layers,
                                        const std::uint16_t* widths,
                                        const std::uint16_t* heights,
                                        bool with_resolutions,
                                        bool with_picture_group = false) {
    svc::ScalabilityStructure ss;
    ss.n_s = static_cast<std::uint8_t>(layers - 1);
    ss.has_resolutions  = with_resolutions;
    ss.has_picture_group = with_picture_group;
    ss.spatial_layers.resize(layers);
    for (std::uint32_t i = 0; i < layers; ++i) {
        ss.spatial_layers[i].depends_on_spatial =
            (i > 0) ? static_cast<std::uint32_t>(1u << (i - 1)) : 0u;
        if (with_resolutions) {
            ss.spatial_layers[i].width  = widths[i];
            ss.spatial_layers[i].height = heights[i];
        }
    }
    return ss;
}

void expect_ss_equal(const svc::ScalabilityStructure& a,
                     const svc::ScalabilityStructure& b) {
    EXPECT_EQ(a.n_s, b.n_s);
    EXPECT_EQ(a.has_resolutions, b.has_resolutions);
    EXPECT_EQ(a.has_picture_group, b.has_picture_group);
    EXPECT_EQ(a.spatial_layers.size(), b.spatial_layers.size());
    for (std::size_t i = 0; i < a.spatial_layers.size() && i < b.spatial_layers.size(); ++i) {
        EXPECT_EQ(a.spatial_layers[i].width, b.spatial_layers[i].width) << "layer " << i;
        EXPECT_EQ(a.spatial_layers[i].height, b.spatial_layers[i].height) << "layer " << i;
        EXPECT_EQ(a.spatial_layers[i].depends_on_spatial,
                  b.spatial_layers[i].depends_on_spatial) << "layer " << i;
    }
    EXPECT_EQ(a.n_g, b.n_g);
    ASSERT_EQ(a.picture_group.size(), b.picture_group.size());
    for (std::size_t i = 0; i < a.picture_group.size(); ++i) {
        EXPECT_EQ(a.picture_group[i].temporal_id, b.picture_group[i].temporal_id) << "pg " << i;
        EXPECT_EQ(a.picture_group[i].switching_up_point,
                  b.picture_group[i].switching_up_point) << "pg " << i;
        ASSERT_EQ(a.picture_group[i].ref_picture_diffs.size(),
                  b.picture_group[i].ref_picture_diffs.size()) << "pg " << i;
        for (std::size_t j = 0; j < a.picture_group[i].ref_picture_diffs.size(); ++j) {
            EXPECT_EQ(a.picture_group[i].ref_picture_diffs[j],
                      b.picture_group[i].ref_picture_diffs[j]) << "pg " << i << " diff " << j;
        }
    }
}

} // namespace

// ---------------------------------------------------------------------------
// Criterion 1: synthetic SS / descriptor round-trips field-equal
// ---------------------------------------------------------------------------

TEST(SvcWriterRoundTrip, TwoLayersWithResolutions) {
    const std::uint16_t widths[2]  = {160, 320};
    const std::uint16_t heights[2] = {120, 240};
    const svc::ScalabilityStructure ss =
        make_chain_ss(2, widths, heights, /*with_resolutions=*/true);

    std::vector<std::uint8_t> wire;
    svc::write_scalability_structure(ss, wire);
    ASSERT_FALSE(wire.empty());

    svc::ScalabilityStructure parsed;
    ASSERT_TRUE(svc::parse_scalability_structure(
        nimrtc::core::ByteSpan{wire.data(), wire.size()}, parsed));

    expect_ss_equal(ss, parsed);
    EXPECT_EQ(parsed.spatial_layer_count(), 2u);
}

TEST(SvcWriterRoundTrip, ThreeLayersWithResolutions) {
    const std::uint16_t widths[3]  = {160, 320, 640};
    const std::uint16_t heights[3] = {90, 180, 360};
    const svc::ScalabilityStructure ss =
        make_chain_ss(3, widths, heights, /*with_resolutions=*/true);

    std::vector<std::uint8_t> wire;
    svc::write_scalability_structure(ss, wire);

    svc::ScalabilityStructure parsed;
    ASSERT_TRUE(svc::parse_scalability_structure(
        nimrtc::core::ByteSpan{wire.data(), wire.size()}, parsed));

    expect_ss_equal(ss, parsed);
    EXPECT_EQ(parsed.spatial_layer_count(), 3u);
}

TEST(SvcWriterRoundTrip, WithoutResolutions) {
    // The Y bit off: no per-layer width/height on the wire, but the parser
    // still derives the chain dependency closure from n_s.
    const std::uint16_t widths[2]  = {0, 0};
    const std::uint16_t heights[2] = {0, 0};
    const svc::ScalabilityStructure ss =
        make_chain_ss(2, widths, heights, /*with_resolutions=*/false);

    std::vector<std::uint8_t> wire;
    svc::write_scalability_structure(ss, wire);

    svc::ScalabilityStructure parsed;
    ASSERT_TRUE(svc::parse_scalability_structure(
        nimrtc::core::ByteSpan{wire.data(), wire.size()}, parsed));

    expect_ss_equal(ss, parsed);
    EXPECT_EQ(parsed.has_resolutions, false);
}

TEST(SvcWriterRoundTrip, WithPictureGroup) {
    const std::uint16_t widths[2]  = {160, 320};
    const std::uint16_t heights[2] = {120, 240};
    svc::ScalabilityStructure ss =
        make_chain_ss(2, widths, heights, /*with_resolutions=*/true,
                      /*with_picture_group=*/true);
    ss.n_g = 2;
    ss.picture_group.resize(2);
    ss.picture_group[0].temporal_id = 0;
    ss.picture_group[0].switching_up_point = true;
    ss.picture_group[0].ref_picture_diffs = {1, 2};
    ss.picture_group[1].temporal_id = 1;
    ss.picture_group[1].switching_up_point = false;
    ss.picture_group[1].ref_picture_diffs = {3};

    std::vector<std::uint8_t> wire;
    svc::write_scalability_structure(ss, wire);

    svc::ScalabilityStructure parsed;
    ASSERT_TRUE(svc::parse_scalability_structure(
        nimrtc::core::ByteSpan{wire.data(), wire.size()}, parsed));

    expect_ss_equal(ss, parsed);
}

TEST(SvcWriterRoundTrip, PayloadDescriptorInterFrame15BitPid) {
    const std::uint16_t widths[2]  = {160, 320};
    const std::uint16_t heights[2] = {120, 240};
    const svc::ScalabilityStructure ss =
        make_chain_ss(2, widths, heights, /*with_resolutions=*/true);

    svc::PayloadDescriptor desc;
    desc.inter_picture_predicted  = true;   // P
    desc.start_of_frame           = true;   // B
    desc.end_of_frame             = true;   // E
    desc.has_picture_id           = true;   // I
    desc.picture_id_16bit         = true;   // M
    desc.picture_id               = 0x1234;
    desc.has_layer_info           = true;   // L
    desc.temporal_id              = 0;
    desc.switching_up_point       = true;   // U
    desc.spatial_id               = 1;      // SID
    desc.inter_layer_dependency   = true;   // D
    desc.tl0_pic_idx              = 7;
    desc.scalability_data_present = true;   // V
    desc.ss_data                  = ss;

    std::vector<std::uint8_t> wire;
    svc::write_payload_descriptor(desc, wire);
    ASSERT_GT(wire.size(), 2u);

    const svc::ParseResult parsed =
        svc::parse_payload_descriptor(nimrtc::core::ByteSpan{wire.data(), wire.size()});
    ASSERT_TRUE(parsed.parsed_ok);
    ASSERT_TRUE(parsed.bitstream.empty());   // no bitstream appended

    const svc::PayloadDescriptor& d = parsed.desc;
    EXPECT_TRUE(d.inter_picture_predicted);
    EXPECT_TRUE(d.start_of_frame);
    EXPECT_TRUE(d.end_of_frame);
    EXPECT_TRUE(d.has_picture_id);
    EXPECT_TRUE(d.picture_id_16bit);
    EXPECT_EQ(d.picture_id, 0x1234u);
    EXPECT_TRUE(d.has_layer_info);
    EXPECT_EQ(d.temporal_id, 0u);
    EXPECT_TRUE(d.switching_up_point);
    EXPECT_EQ(d.spatial_id, 1u);
    EXPECT_TRUE(d.inter_layer_dependency);
    EXPECT_EQ(d.tl0_pic_idx, 7u);
    EXPECT_TRUE(d.scalability_data_present);
    ASSERT_TRUE(d.ss_data.has_value());
    expect_ss_equal(ss, *d.ss_data);
    EXPECT_EQ(d.flexible_mode, false);
    EXPECT_EQ(d.not_ref_for_upper_layers, false);
}

TEST(SvcWriterRoundTrip, PayloadDescriptorKeyFrame7BitPid) {
    svc::PayloadDescriptor desc;
    desc.inter_picture_predicted  = false;  // keyframe → P=0
    desc.has_picture_id           = true;
    desc.picture_id_16bit         = false;  // M=0 → 7-bit pid
    desc.picture_id               = 0x42;
    desc.has_layer_info           = true;
    desc.temporal_id              = 0;
    desc.switching_up_point       = false;
    desc.spatial_id               = 0;      // base layer
    desc.inter_layer_dependency   = false;
    desc.tl0_pic_idx              = 3;
    desc.scalability_data_present = false;  // V=0

    std::vector<std::uint8_t> wire;
    svc::write_payload_descriptor(desc, wire);

    const svc::ParseResult parsed =
        svc::parse_payload_descriptor(nimrtc::core::ByteSpan{wire.data(), wire.size()});
    ASSERT_TRUE(parsed.parsed_ok);

    const svc::PayloadDescriptor& d = parsed.desc;
    EXPECT_FALSE(d.inter_picture_predicted);
    EXPECT_TRUE(d.has_picture_id);
    EXPECT_FALSE(d.picture_id_16bit);
    EXPECT_EQ(d.picture_id, 0x42u);
    EXPECT_TRUE(d.has_layer_info);
    EXPECT_EQ(d.spatial_id, 0u);
    EXPECT_FALSE(d.inter_layer_dependency);
    EXPECT_EQ(d.tl0_pic_idx, 3u);
    EXPECT_FALSE(d.scalability_data_present);
    EXPECT_FALSE(d.ss_data.has_value());
}

// ---------------------------------------------------------------------------
// Criteria 2 & 3: real libvpx output — at least two spatial layers, the SS
// in every descriptor, SID 0 and SID 1 both observed, layer i > 0 → D=1.
// ---------------------------------------------------------------------------

namespace {

class LibvpxSvcSendTest : public ::testing::Test {
protected:
    static constexpr std::uint32_t kWidth  = 320;
    static constexpr std::uint32_t kHeight = 240;

    void SetUp() override {
        vp9::register_default_video_backends();

        plugins::VideoCodecConfig cfg;
        cfg.width  = kWidth;
        cfg.height = kHeight;
        cfg.codec  = plugins::VideoCodecKind::kVP9;
        cfg.bitrate_bps = 600'000;
        cfg.backend_preference =
            plugins::VideoCodecBackendPreference::kSoftware;

        const plugins::VideoEncoderBackend* be = vp9::select_encoder_backend(cfg);
        if (!be || be->id != std::string_view{"libvpx_vp9"} ||
            !be->available(cfg)) {
            GTEST_SKIP() << "vendored libvpx is not compiled into this build "
                            "(NIMRTC_PLUGINS_LIBVPX_ON not defined)";
        }

        enc_ = be->create(cfg);
        ASSERT_NE(enc_, nullptr);
        ASSERT_EQ(enc_->open(), plugins::kOk);

        ctrl_ = svc::svc_send_control(*enc_);
        ASSERT_NE(ctrl_, nullptr)
            << "the libvpx SVC encoder must expose svc::ISvcSendControl";
    }

    plugins::VideoFrame make_frame(std::uint32_t seq) {
        const vf::VideoFrameLayout layout =
            vf::compute_layout(vf::PixelFormat::kI420, kWidth, kHeight);
        auto buf = std::make_shared<vf::VideoFrameBuffer>(layout);
        vf::paint_test_pattern_i420(
            buf->plane(0), buf->plane(1), buf->plane(2),
            kWidth, kHeight, seq,
            layout.strides[0], layout.strides[1], layout.strides[2]);

        plugins::VideoFrame raw;
        raw.buffer             = buf;
        raw.info.frame_seq     = seq;
        raw.info.capture_ts_us = static_cast<std::uint64_t>(seq) * 33'333;
        raw.info.rtp_timestamp = static_cast<std::uint32_t>(seq) * 3000;
        return raw;
    }

    plugins::Status encode(std::vector<std::uint8_t>& bitstream,
                           plugins::EncodedVideoFrame& encoded) {
        return enc_->encode(make_frame(next_seq_++),
                            bitstream.data(), bitstream.size(), encoded);
    }

    std::unique_ptr<plugins::IVideoEncoder> enc_;
    svc::ISvcSendControl* ctrl_ = nullptr;
    std::uint32_t next_seq_ = 1;
};

} // namespace

TEST_F(LibvpxSvcSendTest, AtLeastTwoSpatialLayersWithSid0AndSid1) {
    std::vector<std::uint8_t> bitstream(512 * 1024);
    plugins::EncodedVideoFrame encoded;

    bool saw_sid0 = false;
    bool saw_sid1 = false;

    for (int f = 0; f < 8; ++f) {
        ASSERT_EQ(encode(bitstream, encoded), plugins::kOk);

        const auto layers = ctrl_->take_last_encoded_layers();
        ASSERT_GE(layers.size(), 2u)
            << "frame " << f << ": with the active layer at the top, both "
               "layers must be emitted (the receiver's ancestor closure)";

        for (const svc::EncodedLayerPacket& pkt : layers) {
            const svc::ParseResult parsed =
                svc::parse_payload_descriptor(pkt.payload);
            ASSERT_TRUE(parsed.parsed_ok) << "frame " << f << " SID " << pkt.spatial_layer_id;
            ASSERT_TRUE(parsed.desc.scalability_data_present)
                << "frame " << f << " SID " << pkt.spatial_layer_id
                << ": every descriptor must carry the SS (V bit)";
            ASSERT_TRUE(parsed.desc.ss_data.has_value());
            EXPECT_GE(parsed.desc.ss_data->spatial_layer_count(), 2u);

            // Criterion 3: the descriptor SID is within the declared SS
            // layer range, and matches the layer the packet was routed as.
            ASSERT_LT(parsed.desc.spatial_id,
                      parsed.desc.ss_data->spatial_layer_count());
            EXPECT_EQ(parsed.desc.spatial_id, pkt.spatial_layer_id);

            if (parsed.desc.spatial_id == 0) saw_sid0 = true;
            if (parsed.desc.spatial_id == 1) saw_sid1 = true;

            // Criterion 3: layer i > 0 depends on the layer below (D bit).
            if (parsed.desc.spatial_id > 0) {
                EXPECT_TRUE(parsed.desc.inter_layer_dependency)
                    << "frame " << f << " SID " << parsed.desc.spatial_id
                    << ": layer i>0 must set inter_layer_dependency (D)";
            }

            // The SS the encoder declares is the codec's own geometry:
            // base layer 1:2, top layer 1:1.
            const svc::ScalabilityStructure& ss = *parsed.desc.ss_data;
            EXPECT_EQ(ss.spatial_layers[0].width,  kWidth / 2);
            EXPECT_EQ(ss.spatial_layers[0].height, kHeight / 2);
            EXPECT_EQ(ss.spatial_layers.back().width,  kWidth);
            EXPECT_EQ(ss.spatial_layers.back().height, kHeight);
        }
    }

    EXPECT_TRUE(saw_sid0) << "must observe at least one SID 0 frame";
    EXPECT_TRUE(saw_sid1) << "must observe at least one SID 1 frame";
}

TEST_F(LibvpxSvcSendTest, FirstFrameIsKeyframeLaterFramesInter) {
    std::vector<std::uint8_t> bitstream(512 * 1024);
    plugins::EncodedVideoFrame encoded;

    ASSERT_EQ(encode(bitstream, encoded), plugins::kOk);
    EXPECT_TRUE(encoded.is_keyframe)
        << "the first access unit must be a key frame (random-access point)";
    EXPECT_EQ(enc_->stats().keyframes_encoded, 1u);

    ASSERT_EQ(encode(bitstream, encoded), plugins::kOk);
    EXPECT_FALSE(encoded.is_keyframe)
        << "steady-state frames must be inter frames, not repeated keyframes";
    EXPECT_EQ(enc_->stats().keyframes_encoded, 1u);
}
