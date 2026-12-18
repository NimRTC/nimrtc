/**
 * @file test_qsv_live.cpp
 * @brief Live Intel Quick Sync verification: encode (and decode) real
 *        frames through the *public* backend seam on this host.
 *
 * The registry-level guarantees (entry exists, priority, availability
 * probe) are covered by `test_hw_backends.cpp` on every build. This file
 * does the part that can only happen on a machine with an Intel iGPU:
 * drive `IVideoEncoder::encode()` for N synthetic frames, check the
 * access units are Annex B with SPS/PPS on the IDR, dump the stream for
 * an external decoder (ffmpeg), and round-trip the first access unit
 * through `IVideoDecoder::decode()`.
 *
 * On a host without QSV the tests SKIP rather than fail: the point here
 * is evidence, not a portability gate.
 */
#include <nimrtc/h264/hw_backends.hpp>
#include <nimrtc/plugins/video_codec.hpp>
#include <nimrtc/video_frame/frame.hpp>
#include <nimrtc/core/bytes.hpp>

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <vector>

namespace plugins = nimrtc::plugins;
namespace vf = nimrtc::video_frame;

namespace {

constexpr std::uint32_t kWidth  = 640;
constexpr std::uint32_t kHeight = 480;
constexpr std::uint32_t kFrames = 20;

/** A moving pattern: a flat colour would let the encoder collapse every
 *  P frame to a few bytes, which would not exercise anything. */
plugins::VideoFrame make_frame(std::uint32_t idx) {
    const vf::VideoFrameLayout layout =
        vf::compute_layout(vf::PixelFormat::kI420, kWidth, kHeight);
    auto buffer = std::make_shared<vf::VideoFrameBuffer>(layout);

    std::uint8_t* y  = buffer->plane(0);
    std::uint8_t* u  = buffer->plane(1);
    std::uint8_t* v  = buffer->plane(2);
    const std::uint32_t sy = layout.strides[0];
    const std::uint32_t su = layout.strides[1];

    for (std::uint32_t row = 0; row < kHeight; ++row) {
        for (std::uint32_t col = 0; col < kWidth; ++col) {
            const std::uint32_t bar = ((col + idx * 16u) / 32u) & 1u;
            const std::uint32_t grad = (row * 200u) / kHeight;
            y[static_cast<std::size_t>(row) * sy + col] =
                static_cast<std::uint8_t>(bar ? 200u - grad : 40u + grad);
        }
    }
    for (std::uint32_t row = 0; row < kHeight / 2; ++row) {
        for (std::uint32_t col = 0; col < kWidth / 2; ++col) {
            u[static_cast<std::size_t>(row) * su + col] = 128;
            v[static_cast<std::size_t>(row) * su + col] = 128;
        }
    }

    plugins::VideoFrame frame;
    frame.buffer = std::move(buffer);
    frame.info.frame_seq     = idx;
    frame.info.capture_ts_us = static_cast<std::int64_t>(idx) * 33333;
    return frame;
}

plugins::VideoCodecConfig make_cfg() {
    plugins::VideoCodecConfig cfg;
    cfg.width             = kWidth;
    cfg.height            = kHeight;
    cfg.fps               = 30;
    cfg.bitrate_bps       = 2000000;
    cfg.keyframe_interval = 10;
    cfg.codec             = plugins::VideoCodecKind::kH264;
    cfg.name              = "quicksync_h264";
    return cfg;
}

bool has_nal_type(const std::uint8_t* p, std::size_t n, std::uint8_t type) {
    for (std::size_t i = 0; i + 4 < n; ++i) {
        if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1) {
            if ((p[i + 3] & 0x1Fu) == type) return true;
        }
    }
    return false;
}

bool has_start_code(const std::uint8_t* p, std::size_t n) {
    return has_nal_type(p, n, 0) || [&] {
        for (std::size_t i = 0; i + 3 < n; ++i) {
            if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1) return true;
        }
        return false;
    }();
}

}  // namespace

TEST(QsvLive, BackendPresentAndAvailable) {
    nimrtc::h264::register_default_video_backends();
    const auto cfg = make_cfg();
    const auto* be = nimrtc::h264::select_encoder_backend(cfg);
    ASSERT_NE(be, nullptr);
    // The QSV row is checked *before* the id: on a host without an Intel iGPU
    // the selector correctly falls back to `stub_h264` (which is always
    // available), so asserting the id first turned every such host into a red
    // test -- the opposite of what this file's header promises.
    //
    // `unavailable_reason` is a std::function and the fallback row may leave
    // it *empty* -- calling it unguarded throws bad_function_call, which is
    // how this test first failed on a host with no iGPU.
    if (be->backend != plugins::HwBackend::Qsv) {
        GTEST_SKIP() << "no QSV backend on this host (selected '" << be->id << "')";
    }
    ASSERT_EQ(be->id, "quicksync_h264");
}

TEST(QsvLive, EncodeAnnexBWithParameterSets) {
    nimrtc::h264::register_default_video_backends();
    const auto cfg = make_cfg();
    const auto* be = nimrtc::h264::select_encoder_backend(cfg);
    ASSERT_NE(be, nullptr);
    if (be->backend != plugins::HwBackend::Qsv) {
        GTEST_SKIP() << "no QSV backend on this host (selected '" << be->id << "')";
    }
    ASSERT_EQ(be->id, "quicksync_h264");

    auto enc = be->create(cfg);
    ASSERT_NE(enc, nullptr);
    ASSERT_EQ(enc->open(), plugins::kOk);

    std::vector<std::uint8_t> out(1u << 20);
    std::vector<std::uint8_t> stream;
    std::size_t ok_frames = 0;
    std::size_t retry_frames = 0;
    std::size_t keyframes = 0;
    bool first_ok_checked = false;
    std::vector<std::uint8_t> first_au;

    for (std::uint32_t i = 0; i < kFrames; ++i) {
        const auto frame = make_frame(i);
        plugins::EncodedVideoFrame encoded;
        const plugins::Status st =
            enc->encode(frame, out.data(), out.size(), encoded);
        if (st == plugins::kErrNotReady) {
            ++retry_frames;
            continue;
        }
        ASSERT_EQ(st, plugins::kOk) << "encode failed on frame " << i
                                   << " (status " << unsigned(st) << ")";
        ASSERT_FALSE(encoded.payload.empty()) << "empty access unit";

        if (!first_ok_checked) {
            first_ok_checked = true;
            EXPECT_TRUE(encoded.is_keyframe) << "frame 0 must be an IDR";
            EXPECT_TRUE(has_start_code(encoded.payload.data(),
                                       encoded.payload.size()))
                << "access unit is not Annex B";
            EXPECT_TRUE(has_nal_type(encoded.payload.data(),
                                     encoded.payload.size(), 7))
                << "IDR access unit carries no SPS (NAL 7)";
            EXPECT_TRUE(has_nal_type(encoded.payload.data(),
                                     encoded.payload.size(), 8))
                << "IDR access unit carries no PPS (NAL 8)";
            first_au.assign(encoded.payload.data(),
                            encoded.payload.data() + encoded.payload.size());
        }
        if (encoded.is_keyframe) ++keyframes;
        stream.insert(stream.end(), encoded.payload.data(),
                      encoded.payload.data() + encoded.payload.size());
        ++ok_frames;
    }

    EXPECT_GE(ok_frames, std::size_t{15})
        << "too few frames produced output (" << ok_frames << "/" << kFrames
        << ", retry=" << retry_frames << ")";
    EXPECT_GE(keyframes, std::size_t{2}) << "keyframe interval not honoured";
    EXPECT_GT(stream.size(), std::size_t{10000});

    const auto stats = enc->stats();
    EXPECT_EQ(stats.frames_encoded, ok_frames);
    EXPECT_GT(stats.encode_latency_us_max, 0u);

    // Dump the elementary stream so an external decoder can verify it
    // (ffmpeg -i out.h264 -f null -).  A test that cannot be checked by
    // anything but itself is half a test.
    //
    // The path is the system temp directory, not a fixed drive: the first
    // version wrote to `E:\qsv-probe\`, which only exists on the machine the
    // backend was developed on -- on any other QSV host the dump failed and
    // took the whole test down with it.
    const std::filesystem::path dump =
        std::filesystem::temp_directory_path() / "nimrtc_qsv_live_out.h264";
    std::ofstream f(dump, std::ios::binary);
    ASSERT_TRUE(f.is_open()) << "cannot open " << dump.string();
    f.write(reinterpret_cast<const char*>(stream.data()),
            static_cast<std::streamsize>(stream.size()));
    f.close();

    std::printf("qsv live: %zu frames ok, %zu retries, %zu keyframes, "
                "%zu bytes, mean %.0f us, max %llu us\n",
                ok_frames, retry_frames, keyframes, stream.size(),
                ok_frames ? static_cast<double>(stats.encode_latency_us_total) /
                                static_cast<double>(ok_frames)
                          : 0.0,
                static_cast<unsigned long long>(stats.encode_latency_us_max));
    std::fflush(stdout);

    enc->close();
}

TEST(QsvLive, DecodeFirstAccessUnit) {
    nimrtc::h264::register_default_video_backends();
    const auto cfg = make_cfg();
    const auto* be = nimrtc::h264::select_decoder_backend(cfg);
    ASSERT_NE(be, nullptr);
    if (be->backend != plugins::HwBackend::Qsv) {
        GTEST_SKIP() << "no QSV backend on this host (selected '" << be->id << "')";
    }
    ASSERT_EQ(be->id, "quicksync_h264");

    // Produce one IDR with the encoder (same session family), then hand
    // it to the decoder.
    const auto* enc_be = nimrtc::h264::select_encoder_backend(cfg);
    ASSERT_NE(enc_be, nullptr);
    auto enc = enc_be->create(cfg);
    ASSERT_NE(enc, nullptr);
    ASSERT_EQ(enc->open(), plugins::kOk);

    std::vector<std::uint8_t> out(1u << 20);
    std::vector<std::uint8_t> idr;
    for (std::uint32_t i = 0; i < 8 && idr.empty(); ++i) {
        plugins::EncodedVideoFrame enc_out;
        const auto st = enc->encode(make_frame(i), out.data(), out.size(), enc_out);
        if (st == plugins::kOk && enc_out.is_keyframe && !enc_out.payload.empty()) {
            idr.assign(enc_out.payload.data(),
                       enc_out.payload.data() + enc_out.payload.size());
        }
    }
    enc->close();
    ASSERT_FALSE(idr.empty()) << "encoder produced no IDR";

    auto dec = be->create(cfg);
    ASSERT_NE(dec, nullptr);
    ASSERT_EQ(dec->open(), plugins::kOk);

    plugins::EncodedVideoFrame packet;
    packet.codec        = vf::CodecKind::kH264;
    packet.nalu_format  = plugins::NaluFormat::kAnnexBStartCode;
    packet.payload      = nimrtc::core::ByteSpan{idr.data(), idr.size()};
    packet.is_keyframe  = true;
    packet.info.frame_seq = 0;

    plugins::VideoFrame decoded;
    const auto st = dec->decode(packet, decoded, nullptr);
    ASSERT_EQ(st, plugins::kOk) << "decode failed (status " << unsigned(st) << ")";
    ASSERT_NE(decoded.buffer, nullptr);
    EXPECT_EQ(decoded.width(), kWidth);
    EXPECT_EQ(decoded.height(), kHeight);
    EXPECT_EQ(decoded.format(), vf::PixelFormat::kI420);
    std::printf("qsv live: decoded IDR -> %ux%u I420\n", decoded.width(),
                decoded.height());
    std::fflush(stdout);

    dec->close();
}
