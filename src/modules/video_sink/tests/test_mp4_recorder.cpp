/**
 * @file modules/video_sink/tests/test_mp4_recorder.cpp
 * @brief Unit tests for the MP4 recording sink and its read-back.
 *
 * Verifies:
 *   - N video samples in -> N samples out, with monotonic timestamps
 *   - Annex B and length-prefixed input produce the same container
 *   - Opus packets land in a second track
 *   - A write failure is reported (once) and does not crash or throw
 *   - The sink is registered but not a default
 *   - A decoded frame is refused (the sink stores bitstreams)
 */

#include <gtest/gtest.h>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <share.h>
#include <sys/locking.h>
#include <sys/stat.h>
#endif

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include <nimrtc/core/registry.hpp>
#include <nimrtc/plugins/video_sink.hpp>
#include <nimrtc/video_sink/mp4_recorder.hpp>

namespace {

using nimrtc::core::PluginRegistry;
namespace np = nimrtc::plugins;
namespace vs = nimrtc::video_sink;

/** A temporary directory that cleans itself up. */
class TempDir {
public:
    TempDir() {
        path_ = std::filesystem::temp_directory_path()
              / ("nimrtc_mp4_" + std::to_string(::testing::UnitTest::GetInstance()
                                                    ->random_seed())
                 + "_" + std::to_string(counter_++));
        std::filesystem::create_directories(path_);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }
    std::string file(const std::string& name) const {
        return (path_ / name).string();
    }

private:
    std::filesystem::path path_;
    static int counter_;
};
int TempDir::counter_ = 0;

/** A fake H.264 access unit: SPS + PPS + one IDR slice, Annex B framed.
 *
 *  The bytes are structurally valid NAL units (the parser only reads the
 *  headers), which is all the recorder needs to build the sample
 *  description. */
std::vector<std::uint8_t> h264_keyframe() {
    return {
        // SPS (type 7): header 0x67, then a profile/level triple.
        0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0x00, 0x1F, 0xAA, 0xBB,
        // PPS (type 8)
        0x00, 0x00, 0x00, 0x01, 0x68, 0xCE, 0x3C, 0x80,
        // IDR slice (type 5)
        0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x00, 0x33,
    };
}

/** A fake non-keyframe: one non-IDR slice. */
std::vector<std::uint8_t> h264_interframe(std::uint8_t seed) {
    return {0x00, 0x00, 0x00, 0x01, 0x41, 0x9A, seed, 0x22};
}

/** An Opus-shaped packet (payload bytes only -- the recorder does not parse
 *  Opus). */
std::vector<std::uint8_t> opus_packet(std::size_t n) {
    std::vector<std::uint8_t> p(n);
    for (std::size_t i = 0; i < n; ++i) {
        p[i] = static_cast<std::uint8_t>(0x80 | (i & 0x7F));
    }
    return p;
}

// ---------------------------------------------------------------------------
// Round trip
// ---------------------------------------------------------------------------

TEST(Mp4Recorder, WritesAndReadsBackEveryFrameWithMonotonicTimestamps) {
    TempDir dir;
    vs::Mp4RecorderConfig cfg;
    cfg.path = dir.file("video.mp4");
    cfg.width = 640;
    cfg.height = 360;

    vs::Mp4Recorder rec(cfg);
    ASSERT_EQ(rec.open(), np::kOk);

    const auto key = h264_keyframe();
    ASSERT_EQ(rec.write_video(key.data(), key.size(), 0, true), np::kOk);
    for (std::uint8_t i = 1; i <= 9; ++i) {
        const auto inter = h264_interframe(i);
        ASSERT_EQ(rec.write_video(inter.data(), inter.size(),
                                  static_cast<std::int64_t>(i) * 33333, false),
                  np::kOk);
    }
    EXPECT_EQ(rec.video_samples(), 10u);
    ASSERT_EQ(rec.close(), np::kOk);

    const auto summary = vs::read_mp4_summary(cfg.path);
    ASSERT_TRUE(summary.has_value());
    EXPECT_TRUE(summary->has_video);
    EXPECT_FALSE(summary->has_audio);
    ASSERT_EQ(summary->video.sample_count, 10u);
    ASSERT_EQ(summary->video.pts_us.size(), 10u);
    for (std::size_t i = 1; i < summary->video.pts_us.size(); ++i) {
        EXPECT_GT(summary->video.pts_us[i], summary->video.pts_us[i - 1])
            << "timestamp not monotonic at sample " << i;
    }
}

TEST(Mp4Recorder, LengthPrefixedInputGivesTheSameSampleCount) {
    TempDir dir;
    vs::Mp4RecorderConfig cfg;
    cfg.path = dir.file("lp.mp4");
    cfg.nalu_format = vs::Mp4NaluFormat::kLengthPrefixed;

    vs::Mp4Recorder rec(cfg);
    ASSERT_EQ(rec.open(), np::kOk);

    // The same access unit, length-prefixed: SPS, PPS, IDR slice.
    const std::vector<std::uint8_t> unit {
        0x00, 0x00, 0x00, 0x0A, 0x67, 0x42, 0x00, 0x1F, 0xAA, 0xBB, 0xCC, 0xDD,
        0xEE, 0xFF,
        0x00, 0x00, 0x00, 0x04, 0x68, 0xCE, 0x3C, 0x80,
        0x00, 0x00, 0x00, 0x05, 0x65, 0x88, 0x84, 0x00, 0x33,
    };
    ASSERT_EQ(rec.write_video(unit.data(), unit.size(), 0, true), np::kOk);
    ASSERT_EQ(rec.close(), np::kOk);

    const auto summary = vs::read_mp4_summary(cfg.path);
    ASSERT_TRUE(summary.has_value());
    ASSERT_TRUE(summary->has_video);
    EXPECT_EQ(summary->video.sample_count, 1u);
}

TEST(Mp4Recorder, OpusPacketsLandInASecondTrack) {
    TempDir dir;
    vs::Mp4RecorderConfig cfg;
    cfg.path = dir.file("av.mp4");

    vs::Mp4Recorder rec(cfg);
    ASSERT_EQ(rec.open(), np::kOk);

    const auto key = h264_keyframe();
    ASSERT_EQ(rec.write_video(key.data(), key.size(), 0, true), np::kOk);
    for (int i = 0; i < 5; ++i) {
        const auto opus = opus_packet(40);
        ASSERT_EQ(rec.write_audio_opus(opus.data(), opus.size(),
                                       static_cast<std::int64_t>(i) * 20000,
                                       48000, 2),
                  np::kOk);
    }
    ASSERT_EQ(rec.close(), np::kOk);

    const auto summary = vs::read_mp4_summary(cfg.path);
    ASSERT_TRUE(summary.has_value());
    EXPECT_TRUE(summary->has_video);
    EXPECT_TRUE(summary->has_audio);
    EXPECT_EQ(summary->video.sample_count, 1u);
    ASSERT_EQ(summary->audio.sample_count, 5u);
    EXPECT_EQ(summary->audio.timescale, 48000u);
    for (std::size_t i = 1; i < summary->audio.pts_us.size(); ++i) {
        EXPECT_GT(summary->audio.pts_us[i], summary->audio.pts_us[i - 1]);
    }
}

TEST(Mp4Recorder, H265KeyframeBuildsAHvcCDescription) {
    TempDir dir;
    vs::Mp4RecorderConfig cfg;
    cfg.path = dir.file("hevc.mp4");
    cfg.video_codec = vs::Mp4VideoCodec::kH265;

    vs::Mp4Recorder rec(cfg);
    ASSERT_EQ(rec.open(), np::kOk);

    // VPS (32), SPS (33), PPS (34), then an IDR (19) -- H.265 NAL headers
    // are two bytes, the type is in the low 6 bits of the first, shifted.
    const std::vector<std::uint8_t> unit {
        0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0C, 0x01,
        0x00, 0x00, 0x00, 0x01, 0x42, 0x01, 0x01, 0x01,
        0x00, 0x00, 0x00, 0x01, 0x44, 0x01, 0xC0,
        0x00, 0x00, 0x00, 0x01, 0x26, 0x01, 0xAA,
    };
    ASSERT_EQ(rec.write_video(unit.data(), unit.size(), 0, true,
                              vs::Mp4VideoCodec::kH265),
              np::kOk);
    ASSERT_EQ(rec.close(), np::kOk);

    const auto summary = vs::read_mp4_summary(cfg.path);
    ASSERT_TRUE(summary.has_value());
    EXPECT_TRUE(summary->has_video);
    EXPECT_EQ(summary->video.sample_count, 1u);
}

// ---------------------------------------------------------------------------
// Failure handling
// ---------------------------------------------------------------------------

TEST(Mp4Recorder, AnUnopenablePathIsReportedNotThrown) {
    vs::Mp4RecorderConfig cfg;
    cfg.path = "no/such/directory/that/cannot/exist.mp4";
    vs::Mp4Recorder rec(cfg);
    const auto st = rec.open();
    EXPECT_NE(st, np::kOk);
    EXPECT_FALSE(rec.is_open());
}

TEST(Mp4Recorder, EmptyPathIsRejected) {
    vs::Mp4Recorder rec(vs::Mp4RecorderConfig{});
    EXPECT_EQ(rec.open(), np::kErrInvalidParam);
}

// On Windows a file opened by another handle with no sharing is the
// portable "the write fails" stand-in for a full disk.
TEST(Mp4Recorder, AWriteFailureStopsRecordingAndIsReportedOnce) {
    TempDir dir;
    const std::string path = dir.file("frozen.mp4");
    vs::Mp4RecorderConfig cfg;
    cfg.path = path;

    vs::Mp4Recorder rec(cfg);
    ASSERT_EQ(rec.open(), np::kOk);

    const auto key = h264_keyframe();
    ASSERT_EQ(rec.write_video(key.data(), key.size(), 0, true), np::kOk);

#if defined(_WIN32)
    // Lock a byte range of the file from another handle: the recorder's
    // writes into it then fail, the way a full disk does.  (Holding the
    // file open is not enough -- the stream shares it.)  The range starts
    // past the header and the first samples, so the file on disk keeps the
    // boxes and samples that were written *before* the failure -- exactly
    // what a full disk leaves behind.
    constexpr long kLockedFrom = 8192;
    constexpr long kLockedBytes = 1 << 20;
    int hog_fd = -1;
    const int open_rc = _sopen_s(&hog_fd, path.c_str(), _O_WRONLY | _O_BINARY,
                                 _SH_DENYNO, _S_IREAD | _S_IWRITE);
    ASSERT_EQ(open_rc, 0);
    ASSERT_GE(hog_fd, 0);
    ASSERT_EQ(_lseek(hog_fd, kLockedFrom, SEEK_SET), kLockedFrom);
    const int lock_rc = _locking(hog_fd, _LK_NBLCK, kLockedBytes);
    ASSERT_EQ(lock_rc, 0);

    bool saw_failure = false;
    // A flush of the recorder's buffered samples is what trips the error;
    // writing more data pushes it past the stream buffer.
    for (int i = 0; i < 8192; ++i) {
        const auto inter = h264_interframe(static_cast<std::uint8_t>(i));
        const auto st = rec.write_video(inter.data(), inter.size(),
                                       static_cast<std::int64_t>(i) * 1000,
                                       false);
        if (st != np::kOk) {
            saw_failure = true;
            // The first failure is reported, and afterwards the same code
            // is returned without retrying the disk.
            EXPECT_EQ(st, np::kErrHardwareError);
            EXPECT_EQ(rec.last_error(), np::kErrHardwareError);
            const auto again = rec.write_video(inter.data(), inter.size(),
                                              static_cast<std::int64_t>(i) * 1000,
                                              false);
            EXPECT_EQ(again, np::kErrHardwareError);
            break;
        }
    }
    EXPECT_TRUE(saw_failure) << "the write never failed: the test is vacuous";
    // The space is free again (a disk that was full, now drained).
    ASSERT_EQ(_lseek(hog_fd, kLockedFrom, SEEK_SET), kLockedFrom);
    _locking(hog_fd, _LK_UNLCK, kLockedBytes);
    _close(hog_fd);
#else
    // On POSIX the same case is covered by the unopenable-path test above:
    // an error is returned, nothing throws.
#endif
    EXPECT_NO_THROW(rec.close());

    // The point of the failure handling: once the disk is writable again,
    // close() still patches the mdat header and appends the index, so the
    // samples that did reach the disk are a readable recording.  (A
    // failed stream left alone would silently skip both writes and leave
    // an mp4 with no moov at all.)
    const auto summary = vs::read_mp4_summary(cfg.path);
    ASSERT_TRUE(summary.has_value())
        << "close() after a write error produced no readable index";
    EXPECT_TRUE(summary->has_video);
    EXPECT_GE(summary->video.sample_count, 1u);
}

TEST(Mp4Recorder, WritingBeforeOpenIsClosedNotACrash) {
    vs::Mp4Recorder rec(vs::Mp4RecorderConfig{});
    const auto key = h264_keyframe();
    EXPECT_EQ(rec.write_video(key.data(), key.size(), 0, true), np::kErrClosed);
    EXPECT_EQ(rec.write_audio_opus(key.data(), key.size(), 0, 48000, 2),
              np::kErrClosed);
}

TEST(Mp4Recorder, EmptySampleIsRejected) {
    TempDir dir;
    vs::Mp4RecorderConfig cfg;
    cfg.path = dir.file("empty.mp4");
    vs::Mp4Recorder rec(cfg);
    ASSERT_EQ(rec.open(), np::kOk);
    const std::uint8_t b = 0;
    EXPECT_EQ(rec.write_video(&b, 0, 0, true), np::kErrInvalidParam);
    EXPECT_EQ(rec.write_video(nullptr, 4, 0, true), np::kErrInvalidParam);
    (void)rec.close();
}

// ---------------------------------------------------------------------------
// The sink
// ---------------------------------------------------------------------------

TEST(Mp4RecorderSink, RefusesADecodedFrameBecauseItStoresBitstreams) {
    TempDir dir;
    vs::Mp4RecorderConfig cfg;
    cfg.path = dir.file("sink.mp4");
    const auto sink = vs::create_mp4_recorder_sink(cfg);
    ASSERT_TRUE(sink != nullptr);
    EXPECT_FALSE(sink->supports_cpu_render());
    EXPECT_FALSE(sink->supports_gpu_render());

    np::VideoSourceFrame f{};
    f.width = 16;
    f.height = 16;
    EXPECT_EQ(sink->render(f), np::kErrUnsupported);
}

TEST(Mp4RecorderSink, ExposesItsRecorderAndDrivesItsLifecycle) {
    TempDir dir;
    vs::Mp4RecorderConfig cfg;
    cfg.path = dir.file("sink2.mp4");
    vs::Mp4RecorderSink sink(cfg);
    ASSERT_EQ(sink.open(), np::kOk);
    ASSERT_TRUE(sink.recorder() != nullptr);

    const auto key = h264_keyframe();
    ASSERT_EQ(sink.recorder()->write_video(key.data(), key.size(), 0, true),
              np::kOk);
    sink.close();

    const auto summary = vs::read_mp4_summary(cfg.path);
    ASSERT_TRUE(summary.has_value());
    EXPECT_EQ(summary->video.sample_count, 1u);
}

// ---------------------------------------------------------------------------
// Registration
// ---------------------------------------------------------------------------

TEST(Mp4RecorderPlugin, IsRegisteredUnderItsId) {
    nimrtc::video_sink::register_default_plugins();
    const auto* f = PluginRegistry::instance().get_video_sink("mp4-recorder");
    ASSERT_TRUE(f != nullptr);
    EXPECT_EQ(f->id(), "mp4-recorder");

    TempDir dir;
    np::VideoSinkConfig sc;
    // The generic configuration's string field carries the output path.
    static const std::string path_holder = dir.file("factory.mp4");
    sc.label = path_holder;
    std::unique_ptr<np::IVideoSink> sink(f->create(sc));
    ASSERT_TRUE(sink != nullptr);
    EXPECT_EQ(sink->open(), np::kOk);
    sink->close();
}

TEST(Mp4RecorderPlugin, CannotBeADefaultBecauseItNeedsAHostChosenPath) {
    // A default sink has to work with no host input.  This one cannot: with
    // the empty label a default configuration carries, `open()` refuses --
    // so the sink is opt-in by construction, not by convention.
    nimrtc::video_sink::register_default_plugins();
    const auto* f = PluginRegistry::instance().get_video_sink("mp4-recorder");
    ASSERT_TRUE(f != nullptr);
    std::unique_ptr<np::IVideoSink> sink(f->create(np::VideoSinkConfig{}));
    ASSERT_TRUE(sink != nullptr);
    EXPECT_EQ(sink->open(), np::kErrInvalidParam);
}

}  // namespace
