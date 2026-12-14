/**
 * @file src/modules/h265/tests/test_mediacodec_roundtrip.cpp
 * @brief Hardware round trip for the Android MediaCodec HEVC backend.
 *
 * The remote-desktop plan's B10a asks for exactly this shape on every
 * hardware backend: encode one known frame, assert the bitstream is
 * non-empty and carries its parameter sets, decode it back and compare the
 * pixels.  `test_hw_backends.cpp` only proves the *selection* logic; this
 * test proves the silicon path really produces a decodable picture.
 *
 * It is honest about the host: on anything that is not an Android device
 * with a working MediaCodec HEVC encoder/decoder pair it SKIPS (not fails),
 * and the skip reason names the missing backend.  It is not in the standard
 * CI matrix for that reason.
 */

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#include <nimrtc/h265/hw_backends.hpp>
#include <nimrtc/plugins/hw_video_backend.hpp>
#include <nimrtc/plugins/video_codec.hpp>
#include <nimrtc/video_frame/frame.hpp>

namespace h265 = nimrtc::h265;
namespace plugins = nimrtc::plugins;
namespace vf = nimrtc::video_frame;

namespace {

constexpr std::uint32_t kWidth  = 320;
constexpr std::uint32_t kHeight = 240;

plugins::VideoCodecConfig make_config() {
    plugins::VideoCodecConfig cfg;
    cfg.codec         = plugins::VideoCodecKind::kH265;
    cfg.width         = kWidth;
    cfg.height        = kHeight;
    cfg.fps           = 30;
    cfg.bitrate_bps   = 1'000'000;
    cfg.pixel_format  = plugins::VideoPixelFormat::kI420;
    cfg.payload_type  = 103;
    cfg.name          = "h265";
    cfg.backend_preference = plugins::VideoCodecBackendPreference::kHardware;
    return cfg;
}

/** A vertical luma ramp with flat chroma: a wrong stride read shows up as
 *  horizontal banding or a repeated row pattern, which the row-uniformity
 *  check below catches. */
plugins::VideoFrame make_source_frame(std::uint32_t seq) {
    const vf::VideoFrameLayout layout =
        vf::compute_layout(vf::PixelFormat::kI420, kWidth, kHeight);
    auto buffer = std::make_shared<vf::VideoFrameBuffer>(layout);
    std::uint8_t* y = buffer->plane(0);
    std::uint8_t* u = buffer->plane(1);
    std::uint8_t* v = buffer->plane(2);
    for (std::uint32_t r = 0; r < kHeight; ++r) {
        std::memset(y + static_cast<std::size_t>(r) * layout.strides[0],
                    static_cast<int>((r * 255) / kHeight), kWidth);
    }
    for (std::uint32_t r = 0; r < kHeight / 2; ++r) {
        std::memset(u + static_cast<std::size_t>(r) * layout.strides[1], 96, kWidth / 2);
        std::memset(v + static_cast<std::size_t>(r) * layout.strides[2], 160, kWidth / 2);
    }
    plugins::VideoFrame frame;
    frame.buffer = std::move(buffer);
    frame.info.frame_seq     = seq;
    frame.info.capture_ts_us = 33'000u * seq;
    frame.info.rtp_timestamp = 3000u * seq;
    return frame;
}

const plugins::VideoEncoderBackend* mediacodec_encoder() {
    h265::register_default_video_backends();
    auto& reg = plugins::HwVideoBackendRegistry::instance();
    for (const auto* be : reg.list_encoders(plugins::VideoCodecKind::kH265)) {
        if (std::string(be->id) == "mediacodec_h265") return be;
    }
    return nullptr;
}

const plugins::VideoDecoderBackend* mediacodec_decoder() {
    h265::register_default_video_backends();
    auto& reg = plugins::HwVideoBackendRegistry::instance();
    for (const auto* be : reg.list_decoders(plugins::VideoCodecKind::kH265)) {
        if (std::string(be->id) == "mediacodec_h265") return be;
    }
    return nullptr;
}

} // namespace

TEST(H265MediaCodecRoundTrip, EncodesAndDecodesOneFrame) {
    const auto cfg = make_config();
    const auto* enc_be = mediacodec_encoder();
    const auto* dec_be = mediacodec_decoder();
    ASSERT_NE(enc_be, nullptr);
    ASSERT_NE(dec_be, nullptr);
    if (!enc_be->available(cfg)) {
        GTEST_SKIP() << "MediaCodec HEVC encoder unavailable: "
                     << (enc_be->unavailable_reason ? enc_be->unavailable_reason(cfg)
                                                    : std::string("(no reason)"));
    }
    if (!dec_be->available(cfg)) {
        GTEST_SKIP() << "MediaCodec HEVC decoder unavailable: "
                     << (dec_be->unavailable_reason ? dec_be->unavailable_reason(cfg)
                                                    : std::string("(no reason)"));
    }

    auto encoder = enc_be->create(cfg);
    ASSERT_NE(encoder, nullptr);
    ASSERT_EQ(encoder->open(), plugins::kOk);

    // Encode until the first keyframe: it is the self-contained access unit
    // (parameter sets prepended) the decoder needs to configure itself.
    std::vector<std::uint8_t> out(1u << 20);
    plugins::EncodedVideoFrame encoded;
    std::vector<std::uint8_t> keyframe;
    bool key_is_key = false;
    for (int i = 0; i < 150 && keyframe.empty(); ++i) {
        const auto src = make_source_frame(static_cast<std::uint32_t>(i + 1));
        if (encoder->encode(src, out.data(), out.size(), encoded) != plugins::kOk) continue;
        if (!encoded.payload.empty() && encoded.is_keyframe) {
            keyframe.assign(encoded.payload.begin(), encoded.payload.end());
            key_is_key = true;
        }
    }
    ASSERT_FALSE(keyframe.empty()) << "the encoder produced no keyframe";

    // The keyframe must carry VPS / SPS / PPS (NAL types 32 / 33 / 34) in
    // band, otherwise the decoder cannot configure itself.
    bool has_vps = false, has_sps = false, has_pps = false;
    for (std::size_t i = 0; i + 5 < keyframe.size(); ++i) {
        std::size_t hdr = 0;
        if (keyframe[i] == 0 && keyframe[i+1] == 0 && keyframe[i+2] == 0 && keyframe[i+3] == 1)
            hdr = i + 4;
        else if (keyframe[i] == 0 && keyframe[i+1] == 0 && keyframe[i+2] == 1)
            hdr = i + 3;
        if (!hdr) continue;
        const int t = (keyframe[hdr] >> 1) & 0x3F;
        has_vps |= (t == 32);
        has_sps |= (t == 33);
        has_pps |= (t == 34);
        i = hdr;
    }
    EXPECT_TRUE(has_vps) << "keyframe has no VPS";
    EXPECT_TRUE(has_sps) << "keyframe has no SPS";
    EXPECT_TRUE(has_pps) << "keyframe has no PPS";

    auto decoder = dec_be->create(cfg);
    ASSERT_NE(decoder, nullptr);
    ASSERT_EQ(decoder->open(), plugins::kOk);

    plugins::VideoFrame decoded;
    plugins::EncodedVideoFrame kf = encoded;
    kf.payload = nimrtc::core::ByteSpan{keyframe.data(), keyframe.size()};
    kf.is_keyframe = key_is_key;
    plugins::Status dec_status = plugins::kErrNotReady;
    for (int i = 0; i < 150 && !decoded.buffer; ++i) {
        if (i == 0) {
            dec_status = decoder->decode(kf, decoded, nullptr);
        } else {
            const auto src = make_source_frame(static_cast<std::uint32_t>(500 + i));
            if (encoder->encode(src, out.data(), out.size(), encoded) != plugins::kOk) continue;
            dec_status = decoder->decode(encoded, decoded, nullptr);
        }
    }
    ASSERT_TRUE(decoded.buffer) << "the decoder produced no picture (status "
                                << static_cast<int>(dec_status) << ")";

    // The source is a vertical ramp, so the decoded luma must rise from top
    // to bottom while staying uniform across each row.
    const auto& lay = decoded.cpu_buffer()->layout();
    const std::uint8_t* p = decoded.cpu_buffer()->plane(0);
    ASSERT_GE(lay.height, kHeight);
    ASSERT_GE(lay.strides[0], kWidth);
    const int top    = p[0];
    const int bottom = p[static_cast<std::size_t>(kHeight - 1) * lay.strides[0]];
    int max_row_delta = 0;
    for (std::uint32_t r = 0; r < kHeight; ++r) {
        const int mid  = p[static_cast<std::size_t>(r) * lay.strides[0] + kWidth / 2];
        const int edge = p[static_cast<std::size_t>(r) * lay.strides[0]];
        max_row_delta = std::max(max_row_delta, mid > edge ? mid - edge : edge - mid);
    }
    EXPECT_GT(bottom, top + 40) << "the decoded picture lost the vertical gradient";
    EXPECT_LE(max_row_delta, 20) << "rows are not uniform: a stride / slice-height bug";
}

TEST(H265MediaCodecRoundTrip, ReconfigurationAndKeyframeRequest) {
    const auto cfg = make_config();
    const auto* enc_be = mediacodec_encoder();
    ASSERT_NE(enc_be, nullptr);
    if (!enc_be->available(cfg)) {
        GTEST_SKIP() << "MediaCodec HEVC encoder unavailable: "
                     << (enc_be->unavailable_reason ? enc_be->unavailable_reason(cfg)
                                                    : std::string("(no reason)"));
    }
    auto encoder = enc_be->create(cfg);
    ASSERT_NE(encoder, nullptr);
    ASSERT_EQ(encoder->open(), plugins::kOk);

    std::vector<std::uint8_t> out(1u << 20);
    plugins::EncodedVideoFrame encoded;
    auto pump = [&](std::uint32_t seq) {
        for (int i = 0; i < 30; ++i) {
            if (encoder->encode(make_source_frame(seq + i), out.data(), out.size(),
                                encoded) == plugins::kOk &&
                !encoded.payload.empty()) {
                return encoded.is_keyframe;
            }
        }
        return false;
    };
    pump(1);

    // A bitrate change is applied in place.
    auto cfg2 = cfg;
    cfg2.bitrate_bps = 2'000'000;
    EXPECT_EQ(encoder->update_config(cfg2), plugins::kOk);

    // A geometry change cannot be applied in place: it must say so, and
    // config() must keep reporting the geometry that is actually running.
    auto cfg3 = cfg;
    cfg3.width  = 160;
    cfg3.height = 120;
    EXPECT_EQ(encoder->update_config(cfg3), plugins::kErrUnsupported);
    EXPECT_EQ(encoder->config().width, cfg.width);
    EXPECT_EQ(encoder->config().height, cfg.height);

    // force_keyframe() is best effort on the first call (the platform may
    // ignore it), but a later call must produce a keyframe: once the
    // ignore is observed the backend restarts the session, which starts
    // with an IRAP.
    EXPECT_EQ(encoder->force_keyframe(), plugins::kOk);
    bool got = pump(100);
    if (!got) {
        EXPECT_EQ(encoder->force_keyframe(), plugins::kOk);
        got = pump(200);
    }
    EXPECT_TRUE(got) << "no keyframe came out after force_keyframe()";
}
