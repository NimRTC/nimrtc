/**
 * @file test_v4l2m2m.cpp
 * @brief The M2M codec logic, driven by a synthetic device.
 *
 * What is tested here is the part of the backend that is NimRTC's: the
 * frame copies (strided planes in, tight planes out), the NV12 -> I420
 * split, the status mapping, the stats, and the "no device means
 * kErrUnsupported" contract.  The kernel calls are the driver's, and
 * they are tested on the SoC that has them.
 *
 * The synthetic device stands in for the kernel: it consumes whatever
 * the codec queues as input and returns a deterministic transform of
 * it, so a round trip is observable without any hardware.
 */

#include <gtest/gtest.h>

#include <cstring>
#include <memory>
#include <vector>

#include <nimrtc/plugins/video_codec.hpp>
#include <nimrtc/core/registry.hpp>
#include <nimrtc/video_frame/frame.hpp>
#include <nimrtc/v4l2m2m/v4l2m2m_codec.hpp>

#include "v4l2_codec_internal.hpp"
#include "v4l2_device.hpp"

namespace nimrtc::v4l2m2m {
namespace {

using plugins::Status;
using plugins::VideoCodecConfig;
using plugins::VideoCodecKind;
using detail::Fourcc;
using detail::M2mDevice;
using detail::OpenParams;

// ---------------------------------------------------------------------------
// The synthetic device and the shared probe
// ---------------------------------------------------------------------------

/** What the test can observe about the device the opener handed out.
 *
 *  The opener creates a fresh device per open() (as a real one would), so
 *  the observables live in a shared record rather than on the object. */
struct DeviceProbe {
    int calls = 0;
    std::size_t last_input_size = 0;
    /** True when the opener has a device to hand out at all. */
    bool installed = false;
    /** The capture format the installed device produces. */
    std::uint32_t installed_capture_fourcc = Fourcc::kI420;
};

DeviceProbe& probe() {
    static DeviceProbe p;
    return p;
}

/** The synthetic stand-in for /dev/videoN.
 *
 *  - encode direction: "compresses" by keeping every 4th byte and
 *    prefixing a 4-byte start code (so the output looks like Annex B);
 *  - decode direction: produces a solid picture of a known geometry, laid
 *    out as NV12 or I420 as configured, so the decoder's plane handling is
 *    exercised with a known pattern.
 */
class SyntheticDevice final : public M2mDevice {
  public:
    SyntheticDevice(bool encode, std::uint32_t capture) : encode_(encode) {
        capture_fourcc_ = capture;
        width_  = 64;
        height_ = 48;
    }

    std::string path() const override { return "/dev/synthetic-video0"; }
    std::string card() const override { return "synthetic-m2m"; }

    Status process(const std::uint8_t* input, std::size_t input_size,
                   std::uint8_t* output, std::size_t capacity,
                   std::size_t& out_size, bool /*flush*/) override {
        DeviceProbe& pr = probe();
        ++pr.calls;
        pr.last_input_size = input_size;
        out_size = 0;

        if (encode_) {
            // Annex B start code + every 4th byte.
            const std::size_t payload = input_size / 4;
            if (capacity < payload + 4) return plugins::kErrBufferTooSmall;
            output[0] = 0; output[1] = 0; output[2] = 0; output[3] = 1;
            for (std::size_t i = 0; i < payload; ++i) {
                output[4 + i] = input[i * 4];
            }
            out_size = payload + 4;
            return plugins::kOk;
        }

        // Decode: produce a full picture of the configured geometry.
        const std::size_t y_size =
            static_cast<std::size_t>(width_) * height_;
        const std::size_t need = y_size * 3 / 2;
        if (capacity < need) return plugins::kErrBufferTooSmall;
        std::memset(output, 0x10, y_size);
        if (capture_fourcc_ == Fourcc::kNv12) {
            // Interleaved UV = (0x80, 0x90).
            std::uint8_t* uv = output + y_size;
            for (std::size_t i = 0; i < y_size / 2; i += 2) {
                uv[i]     = 0x80;  // U
                uv[i + 1] = 0x90;  // V
            }
        } else {
            std::memset(output + y_size, 0x80, y_size / 4);
            std::memset(output + y_size + y_size / 4, 0x90, y_size / 4);
        }
        out_size = need;
        return plugins::kOk;
    }

    std::uint32_t width() const override { return width_; }
    std::uint32_t height() const override { return height_; }
    std::uint32_t capture_fourcc() const noexcept override { return capture_fourcc_; }

  private:
    bool encode_ = true;
    std::uint32_t capture_fourcc_ = Fourcc::kI420;
    std::uint32_t width_  = 64;
    std::uint32_t height_ = 48;
};

std::unique_ptr<M2mDevice> synthetic_opener(const OpenParams& p) noexcept {
    DeviceProbe& pr = probe();
    if (!pr.installed) return nullptr;
    return std::make_unique<SyntheticDevice>(p.encode, pr.installed_capture_fourcc);
}

/** An opener that behaves like a host with no M2M node at all. */
std::unique_ptr<M2mDevice> no_device_opener(const OpenParams&) noexcept {
    return nullptr;
}

/** Install a synthetic device for the duration of one test. */
void install_device(std::uint32_t capture = Fourcc::kI420) {
    probe() = DeviceProbe{};
    probe().installed               = true;
    probe().installed_capture_fourcc = capture;
}

void uninstall_device() {
    probe() = DeviceProbe{};
}

// ---------------------------------------------------------------------------
// Fixtures
// ---------------------------------------------------------------------------

VideoCodecConfig make_config(std::uint32_t w = 64, std::uint32_t h = 48) {
    VideoCodecConfig cfg;
    cfg.width        = w;
    cfg.height       = h;
    cfg.fps          = 30;
    cfg.bitrate_bps  = 1'000'000;
    cfg.codec        = VideoCodecKind::kH264;
    cfg.payload_type = 102;
    cfg.name         = "v4l2m2m";
    return cfg;
}

/** Build an I420 frame of the given geometry with a recognisable pattern. */
plugins::VideoFrame make_i420_frame(std::uint32_t w, std::uint32_t h,
                                    std::uint32_t seq = 1) {
    const auto layout =
        video_frame::compute_layout(video_frame::PixelFormat::kI420, w, h);
    auto buf = std::make_shared<video_frame::VideoFrameBuffer>(layout);
    std::memset(buf->plane(0), 0x40,
                static_cast<std::size_t>(layout.strides[0]) * h);
    std::memset(buf->plane(1), 0x50,
                static_cast<std::size_t>(layout.strides[1]) * (h / 2));
    std::memset(buf->plane(2), 0x60,
                static_cast<std::size_t>(layout.strides[2]) * (h / 2));

    plugins::VideoFrame frame;
    frame.buffer             = std::move(buf);
    frame.info.frame_seq     = seq;
    frame.info.capture_ts_us = 1234;
    return frame;
}

plugins::EncodedVideoFrame make_bitstream(std::uint32_t seq = 0) {
    static std::vector<std::uint8_t> bits(128, 0x22);
    plugins::EncodedVideoFrame ef;
    ef.codec          = video_frame::CodecKind::kH264;
    ef.nalu_format    = plugins::NaluFormat::kAnnexBStartCode;
    ef.payload        = core::ByteSpan{bits.data(), bits.size()};
    ef.info.frame_seq = seq;
    return ef;
}

// ---------------------------------------------------------------------------
// The "no device" contract -- the slice's acceptance criterion 1
// ---------------------------------------------------------------------------

TEST(V4l2M2m, encoder_open_without_a_device_is_unsupported_not_a_crash) {
    auto enc = detail::make_encoder_with_opener(make_config(), &no_device_opener);
    ASSERT_NE(enc, nullptr);
    EXPECT_EQ(enc->open(), plugins::kErrUnsupported);
    // And it refuses to encode rather than dereferencing a null device.
    std::vector<std::uint8_t> out(4096);
    plugins::EncodedVideoFrame ef;
    EXPECT_EQ(enc->encode(make_i420_frame(64, 48), out.data(), out.size(), ef),
              plugins::kErrNotReady);
}

TEST(V4l2M2m, decoder_open_without_a_device_is_unsupported_not_a_crash) {
    auto dec = detail::make_decoder_with_opener(make_config(), &no_device_opener);
    ASSERT_NE(dec, nullptr);
    EXPECT_EQ(dec->open(), plugins::kErrUnsupported);

    plugins::VideoFrame raw;
    EXPECT_EQ(dec->decode(make_bitstream(), raw, nullptr), plugins::kErrNotReady);
}

TEST(V4l2M2m, public_factory_still_exists_when_no_node_is_present) {
    // On this host (no M2M node) the public factories produce an object whose
    // open() reports kErrUnsupported -- the module is registered but honest.
    auto enc = make_v4l2m2m_encoder(make_config());
    ASSERT_NE(enc, nullptr);
    EXPECT_EQ(enc->backend_id(), "v4l2m2m");
    // open() is either kOk (a real SoC) or kErrUnsupported (this host).
    const Status s = enc->open();
    EXPECT_TRUE(s == plugins::kOk || s == plugins::kErrUnsupported);
    enc->close();
}

// ---------------------------------------------------------------------------
// The encode path over the synthetic device
// ---------------------------------------------------------------------------

TEST(V4l2M2m, encoder_round_trips_a_frame_through_the_device) {
    install_device();

    auto enc = detail::make_encoder_with_opener(make_config(), &synthetic_opener);
    ASSERT_EQ(enc->open(), plugins::kOk);
    EXPECT_TRUE(enc->is_hardware_accelerated());

    std::vector<std::uint8_t> out(64 * 48 * 2);
    plugins::EncodedVideoFrame ef;
    ASSERT_EQ(enc->encode(make_i420_frame(64, 48), out.data(), out.size(), ef),
              plugins::kOk);

    // The synthetic device wrote an Annex B start code + compressed bytes.
    ASSERT_GE(ef.payload.size(), 4u);
    EXPECT_EQ(ef.payload[0], 0);
    EXPECT_EQ(ef.payload[1], 0);
    EXPECT_EQ(ef.payload[2], 0);
    EXPECT_EQ(ef.payload[3], 1);
    EXPECT_EQ(ef.nalu_format, plugins::NaluFormat::kAnnexBStartCode);
    EXPECT_EQ(ef.payload_type, 102);
    EXPECT_TRUE(ef.is_keyframe);   // the first frame is always a keyframe
    EXPECT_EQ(ef.info.frame_seq, 1u);
    EXPECT_EQ(ef.info.capture_ts_us, 1234);

    const auto stats = enc->stats();
    EXPECT_EQ(stats.frames_encoded, 1u);
    EXPECT_EQ(stats.keyframes_encoded, 1u);
    EXPECT_EQ(stats.encode_errors, 0u);

    // The device was fed a *tight* I420 frame, not the strided source.
    EXPECT_EQ(probe().last_input_size, 64u * 48u * 3 / 2);

    enc->close();
    uninstall_device();
}

TEST(V4l2M2m, force_keyframe_marks_the_next_frame) {
    install_device();
    auto enc = detail::make_encoder_with_opener(make_config(), &synthetic_opener);
    ASSERT_EQ(enc->open(), plugins::kOk);

    std::vector<std::uint8_t> out(64 * 48 * 2);
    plugins::EncodedVideoFrame ef;

    ASSERT_EQ(enc->encode(make_i420_frame(64, 48), out.data(), out.size(), ef),
              plugins::kOk);
    EXPECT_TRUE(ef.is_keyframe);          // first frame
    ASSERT_EQ(enc->encode(make_i420_frame(64, 48), out.data(), out.size(), ef),
              plugins::kOk);
    EXPECT_FALSE(ef.is_keyframe);         // steady state

    ASSERT_EQ(enc->force_keyframe(), plugins::kOk);
    ASSERT_EQ(enc->encode(make_i420_frame(64, 48), out.data(), out.size(), ef),
              plugins::kOk);
    EXPECT_TRUE(ef.is_keyframe);          // forced
    EXPECT_EQ(enc->stats().keyframes_encoded, 2u);

    enc->close();
    uninstall_device();
}

TEST(V4l2M2m, a_too_small_output_buffer_is_reported_not_overrun) {
    install_device();
    auto enc = detail::make_encoder_with_opener(make_config(), &synthetic_opener);
    ASSERT_EQ(enc->open(), plugins::kOk);

    std::uint8_t tiny[8] = {};
    plugins::EncodedVideoFrame ef;
    EXPECT_EQ(enc->encode(make_i420_frame(64, 48), tiny, sizeof(tiny), ef),
              plugins::kErrBufferTooSmall);
    EXPECT_EQ(enc->stats().encode_errors, 1u);

    enc->close();
    uninstall_device();
}

// ---------------------------------------------------------------------------
// The decode path over the synthetic device -- the NV12 -> I420 split
// ---------------------------------------------------------------------------

TEST(V4l2M2m, decoder_splits_the_nv12_output_into_i420_planes) {
    install_device(Fourcc::kNv12);
    auto dec = detail::make_decoder_with_opener(make_config(), &synthetic_opener);
    ASSERT_EQ(dec->open(), plugins::kOk);

    plugins::VideoFrame raw;
    ASSERT_EQ(dec->decode(make_bitstream(7), raw, nullptr), plugins::kOk);

    const auto buf = raw.cpu_buffer();
    ASSERT_NE(buf, nullptr);
    EXPECT_EQ(buf->width(), 64u);
    EXPECT_EQ(buf->height(), 48u);

    // Y came from the synthetic Y plane; U and V were de-interleaved.
    EXPECT_EQ(buf->plane(0)[0], 0x10);
    EXPECT_EQ(buf->plane(1)[0], 0x80);
    EXPECT_EQ(buf->plane(2)[0], 0x90);
    EXPECT_EQ(raw.info.frame_seq, 7u);
    EXPECT_EQ(dec->stats().frames_decoded, 1u);

    dec->close();
    uninstall_device();
}

TEST(V4l2M2m, decoder_honours_caller_supplied_plane_buffers) {
    install_device(Fourcc::kI420);
    auto dec = detail::make_decoder_with_opener(make_config(), &synthetic_opener);
    ASSERT_EQ(dec->open(), plugins::kOk);

    std::vector<std::uint8_t> y(64 * 48), u(32 * 24), v(32 * 24);
    std::uint8_t* planes[3] = {y.data(), u.data(), v.data()};

    plugins::VideoFrame raw;
    ASSERT_EQ(dec->decode(make_bitstream(), raw, planes), plugins::kOk);
    // The caller's memory was filled, not a private allocation.
    EXPECT_EQ(y[0], 0x10);
    EXPECT_EQ(u[0], 0x80);
    EXPECT_EQ(v[0], 0x90);

    dec->close();
    uninstall_device();
}

// ---------------------------------------------------------------------------
// The real-device round trip (acceptance criterion 2)
//
// Runs only on an SoC that has an M2M node; on every other host it skips
// with the reason spelled out, so a green test never implies hardware
// was exercised when it was not.
// ---------------------------------------------------------------------------

TEST(V4l2M2m, h264_encode_round_trip_on_a_real_device) {
    if (enumerate_m2m_devices().empty()) {
        GTEST_SKIP() << "skip: no V4L2 M2M device on this host "
                        "(/dev/video* with V4L2_CAP_VIDEO_M2M) -- "
                        "the real round trip is verified on the SoC";
    }

    auto enc = make_v4l2m2m_encoder(make_config(640, 480));
    ASSERT_NE(enc, nullptr);
    const Status open_status = enc->open();
    if (open_status != plugins::kOk) {
        GTEST_SKIP() << "skip: the M2M node cannot encode H.264 640x480 "
                        "(status=" << open_status << ")";
    }

    std::vector<std::uint8_t> out(640 * 480 * 2);
    plugins::EncodedVideoFrame ef;
    ASSERT_EQ(enc->encode(make_i420_frame(640, 480), out.data(), out.size(), ef),
              plugins::kOk);
    EXPECT_TRUE(ef.is_keyframe);
    EXPECT_EQ(ef.nalu_format, plugins::NaluFormat::kAnnexBStartCode);
    ASSERT_GE(ef.payload.size(), 8u);
    EXPECT_EQ(ef.payload[0], 0);
    EXPECT_EQ(ef.payload[1], 0);
    EXPECT_EQ(ef.payload[2], 1);

    // And the decoder takes it back.
    auto dec = make_v4l2m2m_decoder(make_config(640, 480));
    ASSERT_NE(dec, nullptr);
    if (dec->open() == plugins::kOk) {
        plugins::VideoFrame raw;
        EXPECT_EQ(dec->decode(ef, raw, nullptr), plugins::kOk);
        EXPECT_NE(raw.cpu_buffer(), nullptr);
        dec->close();
    }

    enc->close();
}

// ---------------------------------------------------------------------------
// Registry
// ---------------------------------------------------------------------------

TEST(V4l2M2m, factories_register_under_the_v4l2m2m_id) {
    register_default_plugins();
    auto& reg = core::PluginRegistry::instance();
    EXPECT_NE(reg.get_video_encoder("v4l2m2m"), nullptr);
    EXPECT_NE(reg.get_video_decoder("v4l2m2m"), nullptr);
    // Idempotent: registering again does not duplicate or crash.
    register_default_plugins();
    EXPECT_NE(reg.get_video_encoder("v4l2m2m"), nullptr);
}

TEST(V4l2M2m, enumeration_is_empty_or_real_but_never_crashes) {
    const auto devices = enumerate_m2m_devices();
    for (const auto& d : devices) {
        EXPECT_FALSE(d.path.empty());
    }
    // On a host with no node the probe is an honest false, not a crash.
    if (devices.empty()) {
        EXPECT_FALSE(codec_available(VideoCodecKind::kH264, true));
    }
}

}  // namespace
}  // namespace nimrtc::v4l2m2m
