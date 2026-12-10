/**
 * @file src/modules/vp9/tests/test_vp9_svc_send_switch.cpp
 * @brief Slice s1-vp9-svc-send acceptance tests, part 2: spatial-layer
 *        switching on the send side.
 *
 * ## What is tested here
 *
 * The slice's acceptance criteria 4 and 5:
 *
 *   4. switching the emitted layer 1↔0↔1 never reinitialises the encoder
 *      (the `plugins::IVideoEncoder` instance address and the
 *      `svc::ISvcSendControl` address are stable, and the stats counters
 *      never reset), and never asks for a key frame — the whole run has
 *      exactly one keyframe (the first frame) and the first frame after
 *      a switch *up* to layer 1 is an inter frame;
 *   5. `encoded_layer` follows the active-layer request (request 0 →
 *      the frame is emitted at layer 0; request 1 → at layer 1), and the
 *      per-layer `layers_encoded[]` counts are monotonic across switches.
 *
 * The fixture skips (GTEST_SKIP) when the vendored libvpx build is not
 * compiled in (`NIMRTC_PLUGINS_LIBVPX_ON`).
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

class LibvpxSvcSendSwitchTest : public ::testing::Test {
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
        ASSERT_EQ(ctrl_->spatial_layer_count(), 2u);
        ASSERT_EQ(ctrl_->active_spatial_layer(), 1u);   // default: top layer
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

    /** Encode @p count frames; assert each stays at @p expected_sid (the
     *  top/active layer) and is *not* a key frame after the first. */
    void encode_frames_at(std::vector<std::uint8_t>& bitstream,
                          plugins::EncodedVideoFrame& encoded,
                          std::uint32_t expected_sid,
                          int count) {
        for (int i = 0; i < count; ++i) {
            ASSERT_EQ(encode(bitstream, encoded), plugins::kOk);
            ASSERT_FALSE(encoded.is_keyframe)
                << "switch (active SID " << expected_sid
                << ") must not produce a key frame";
            const svc::ParseResult parsed =
                svc::parse_payload_descriptor(encoded.payload);
            ASSERT_TRUE(parsed.parsed_ok);
            EXPECT_EQ(parsed.desc.spatial_id, expected_sid);
            EXPECT_EQ(enc_->stats().encoded_layer, expected_sid)
                << "encoded_layer must track the active-layer request";
        }
    }

    std::unique_ptr<plugins::IVideoEncoder> enc_;
    svc::ISvcSendControl* ctrl_ = nullptr;
    std::uint32_t next_seq_ = 1;
};

} // namespace

TEST_F(LibvpxSvcSendSwitchTest, DownThenUpWithoutReinitOrKeyframe) {
    std::vector<std::uint8_t> bitstream(512 * 1024);
    plugins::EncodedVideoFrame encoded;

    // --- Phase 0: default active = 1.  First frame is the only keyframe.
    ASSERT_EQ(encode(bitstream, encoded), plugins::kOk);
    ASSERT_TRUE(encoded.is_keyframe);
    EXPECT_EQ(enc_->stats().keyframes_encoded, 1u);
    encode_frames_at(bitstream, encoded, /*expected_sid=*/1, /*count=*/2);

    const plugins::IVideoEncoder* const enc_addr = enc_.get();
    svc::ISvcSendControl* const ctrl_addr = ctrl_;
    const plugins::VideoCodecStats s_before = enc_->stats();
    EXPECT_EQ(s_before.frames_encoded, 3u);
    EXPECT_EQ(s_before.layers_encoded.size(), 2u);

    // --- Phase 1: switch down to layer 0, encode 3 frames.
    ASSERT_EQ(ctrl_->set_active_spatial_layer(0), plugins::kOk);
    EXPECT_EQ(ctrl_->active_spatial_layer(), 0u);
    encode_frames_at(bitstream, encoded, /*expected_sid=*/0, /*count=*/3);

    const plugins::VideoCodecStats s_down = enc_->stats();
    EXPECT_EQ(s_down.encoded_layer, 0u);
    // No reset: every counter kept climbing, keyframes still just the first.
    EXPECT_GT(s_down.frames_encoded, s_before.frames_encoded);
    EXPECT_GT(s_down.frames_encoded_staged, s_before.frames_encoded_staged);
    EXPECT_GT(s_down.bytes_encoded, s_before.bytes_encoded);
    EXPECT_EQ(s_down.keyframes_encoded, 1u);

    // While emitting layer 0 only, layer 0's counters grow and layer 1's
    // are frozen (nothing was emitted at layer 1).
    EXPECT_GT(s_down.layers_encoded[0].frames_encoded,
              s_before.layers_encoded[0].frames_encoded);
    EXPECT_EQ(s_down.layers_encoded[1].frames_encoded,
              s_before.layers_encoded[1].frames_encoded);

    // --- Phase 2: switch back up to layer 1, encode 3 frames.
    ASSERT_EQ(ctrl_->set_active_spatial_layer(1), plugins::kOk);
    EXPECT_EQ(ctrl_->active_spatial_layer(), 1u);
    encode_frames_at(bitstream, encoded, /*expected_sid=*/1, /*count=*/3);

    const plugins::VideoCodecStats s_up = enc_->stats();
    EXPECT_EQ(s_up.encoded_layer, 1u);
    EXPECT_GT(s_up.frames_encoded, s_down.frames_encoded);
    EXPECT_GT(s_up.frames_encoded_staged, s_down.frames_encoded_staged);
    EXPECT_GT(s_up.bytes_encoded, s_down.bytes_encoded);
    // No key frame was ever requested for the switch: the run's only
    // keyframe is the first frame.
    EXPECT_EQ(s_up.keyframes_encoded, 1u);

    // Layer 1 emits again after the switch up (inter frames — the switch
    // was free), and every per-layer count is monotonic across the phases.
    EXPECT_GT(s_up.layers_encoded[1].frames_encoded,
              s_down.layers_encoded[1].frames_encoded);
    EXPECT_GE(s_up.layers_encoded[0].frames_encoded,
              s_down.layers_encoded[0].frames_encoded);
    EXPECT_GE(s_up.layers_encoded[1].bytes_encoded,
              s_down.layers_encoded[1].bytes_encoded);
    EXPECT_GE(s_up.layers_encoded[0].bytes_encoded,
              s_down.layers_encoded[0].bytes_encoded);

    // --- The encoder session was never torn down: same instance, same
    // send-control surface, counters never reset.
    EXPECT_EQ(enc_.get(), enc_addr);
    EXPECT_EQ(ctrl_, ctrl_addr);
    EXPECT_EQ(svc::svc_send_control(*enc_), ctrl_addr);
    EXPECT_EQ(s_up.frames_encoded, s_before.frames_encoded + 6u)
        << "all six switched frames were encoded; nothing was re-initialised";
}

TEST_F(LibvpxSvcSendSwitchTest, ActiveLayerRequestClampsToTop) {
    ASSERT_EQ(ctrl_->set_active_spatial_layer(99), plugins::kOk);
    EXPECT_EQ(ctrl_->active_spatial_layer(), 1u)
        << "an over-top request clamps to the declared top layer";

    ASSERT_EQ(ctrl_->set_active_spatial_layer(0), plugins::kOk);
    EXPECT_EQ(ctrl_->active_spatial_layer(), 0u);
}
