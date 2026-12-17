// modules/audio_device/tests/test_alsa_direct.cpp
//
// The direct ALSA backend (embodied-AI P1).
//
// What they cover:
//
//   1. the backend id is the stable "alsa-direct" on every platform;
//   2. where ALSA is not compiled in, the factory is honest: no device is
//      created and nothing is registered;
//   3. the device logic itself (period sizing, the ring buffer, stats) is
//      driven through the private AlsaPcmDevice seam with a synthetic PCM,
//      so it runs on every CI leg -- including Windows.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

#include <nimrtc/audio_device/alsa_direct.hpp>
#include <nimrtc/audio_device/audio_device.hpp>
#include <nimrtc/core/registry.hpp>
#include <nimrtc/plugins/audio_device.hpp>

#include "alsa_device.hpp"
#include "alsa_direct_internal.hpp"

namespace nimrtc::audio_device {
namespace {

using detail::AlsaPcmDevice;
using detail::AlsaPcmOpener;
using detail::AlsaPcmParams;

// ---------------------------------------------------------------------------
// The synthetic PCM and the shared probe
// ---------------------------------------------------------------------------

/** What the test can observe about the PCM the opener handed out. */
struct PcmProbe {
    /** True when the opener has a PCM to hand out at all. */
    bool installed = false;
    /** The parameters of the last open request. */
    AlsaPcmParams last_params{};
    /** How many times the opener was called. */
    int calls = 0;
    /** The period the synthetic PCM reports (frames). */
    std::size_t period = 480;
    /** The buffer the synthetic PCM reports (frames). */
    std::size_t buffer = 1920;
    /** What the synthetic microphone has captured, ready to be read. */
    std::vector<float> pending_capture;
    /** Frames the "hardware" has played out already.  The test bumps it to
     *  simulate the I2S clock draining the buffer. */
    std::size_t consumed = 0;
};

PcmProbe& probe() {
    static PcmProbe p;
    return p;
}

/**
 * The synthetic stand-in for an ALSA PCM.
 *
 * A loopback with a bounded hardware buffer: playback writes go into
 * `storage` while there is room, and `available_frames()` reports what is
 * left -- so the sink's queueing path is exercised too.  Capture reads come
 * out of the probe's `pending_capture`, which the test fills like a
 * microphone would.
 */
class SyntheticPcm final : public AlsaPcmDevice {
public:
    explicit SyntheticPcm(const AlsaPcmParams& p)
        : capture_(p.capture),
          channels_(p.channels == 0 ? 1 : p.channels),
          rate_(p.sample_rate_hz == 0 ? 48000 : p.sample_rate_hz),
          period_(probe().period),
          buffer_(probe().buffer) {}

    std::string name() const override { return "synthetic"; }

    std::size_t available_frames() const override {
        if (capture_) {
            return probe().pending_capture.size() / channels_;
        }
        // Playback: the room left in the hardware buffer.  The test moves
        // `consumed` forward to simulate the I2S clock draining it.
        const std::size_t buffered = storage_.size() / channels_;
        const std::size_t played = std::min(buffered, probe().consumed);
        return buffer_ - buffered + played;
    }

    std::size_t read(float* dst, std::size_t max_frames) override {
        if (!capture_ || dst == nullptr) {
            return 0;
        }
        auto& pending = probe().pending_capture;
        const std::size_t frames =
            std::min<std::size_t>(max_frames, pending.size() / channels_);
        const std::size_t samples = frames * channels_;
        std::memcpy(dst, pending.data(), samples * sizeof(float));
        pending.erase(pending.begin(),
                      pending.begin() + static_cast<std::ptrdiff_t>(samples));
        return frames;
    }

    std::size_t write(const float* src, std::size_t frames) override {
        if (capture_ || src == nullptr) {
            return 0;
        }
        // The I2S clock has drained what the test marked consumed.
        std::size_t& consumed = probe().consumed;
        const std::size_t buffered = storage_.size() / channels_;
        const std::size_t drained = std::min(buffered, consumed);
        storage_.erase(storage_.begin(),
                       storage_.begin() +
                           static_cast<std::ptrdiff_t>(drained * channels_));
        consumed -= drained;

        const std::size_t room = buffer_ - storage_.size() / channels_;
        const std::size_t got = std::min(frames, room);
        storage_.insert(storage_.end(), src, src + got * channels_);
        return got;
    }

    void drain() override {}
    std::size_t period_frames() const override { return period_; }
    std::size_t buffer_frames() const override { return buffer_; }
    std::uint32_t sample_rate_hz() const override { return rate_; }
    std::uint16_t channels() const override { return channels_; }
    void recover_overrun() override {}

    /** What the "speaker" received (used by the playback tests). */
    const std::vector<float>& played() const { return storage_; }

private:
    bool capture_ = true;
    std::uint16_t channels_ = 1;
    std::uint32_t rate_ = 48000;
    std::size_t period_ = 480;
    std::size_t buffer_ = 1920;
    std::vector<float> storage_;
};

std::unique_ptr<AlsaPcmDevice> synthetic_opener(const AlsaPcmParams& p) noexcept {
    PcmProbe& pr = probe();
    ++pr.calls;
    pr.last_params = p;
    if (!pr.installed) {
        return nullptr;
    }
    return std::make_unique<SyntheticPcm>(p);
}

/** An opener that behaves like a host with no sound card at all. */
std::unique_ptr<AlsaPcmDevice> no_device_opener(const AlsaPcmParams&) noexcept {
    return nullptr;
}

void install_pcm(std::size_t period = 480, std::size_t buffer = 1920) {
    probe() = PcmProbe{};
    probe().installed = true;
    probe().period = period;
    probe().buffer = buffer;
}

// ---------------------------------------------------------------------------
// 1. The id is stable everywhere
// ---------------------------------------------------------------------------

TEST(AlsaDirectBackendTest, IdIsStableOnEveryPlatform) {
    const AlsaDirectSourceFactory source;
    const AlsaDirectSinkFactory sink;
    EXPECT_EQ(source.id(), "alsa-direct");
    EXPECT_EQ(sink.id(), "alsa-direct");
    EXPECT_FALSE(source.display_name().empty());
    EXPECT_FALSE(sink.display_name().empty());
}

// ---------------------------------------------------------------------------
// 2. Availability is honest
// ---------------------------------------------------------------------------

TEST(AlsaDirectBackendTest, AvailabilityMatchesTheVersionString) {
    // `available()` and the version string must never disagree: a host
    // that shows the version also has the backend.
    EXPECT_EQ(alsa_direct_available(), !alsa_direct_version().empty());
}

TEST(AlsaDirectBackendTest, RegistryListsItOnlyWhereItWorks) {
    register_default_plugins();
    auto& reg = nimrtc::core::PluginRegistry::instance();
    const bool source_listed = reg.get_audio_source("alsa-direct") != nullptr;
    const bool sink_listed = reg.get_audio_sink("alsa-direct") != nullptr;
    EXPECT_EQ(source_listed, alsa_direct_available());
    EXPECT_EQ(sink_listed, alsa_direct_available());
}

TEST(AlsaDirectBackendTest, CreateIsHonestWithoutAlsa) {
    if (alsa_direct_available()) {
        GTEST_SKIP() << "ALSA is compiled in here; the stub path is not the one built";
    }
    const AlsaDirectSourceFactory source;
    const AlsaDirectSinkFactory sink;
    plugins::AudioSourceConfig sc;
    plugins::AudioSinkConfig kc;
    EXPECT_EQ(source.create(sc), nullptr);
    EXPECT_EQ(sink.create(kc), nullptr);
}

// ---------------------------------------------------------------------------
// 3. The device logic, on the synthetic PCM
// ---------------------------------------------------------------------------

TEST(AlsaDirectDeviceTest, SourceReportsUnsupportedWhenNoPcmCanBeOpened) {
    const auto src = detail::make_alsa_source_with_opener(
        plugins::AudioSourceConfig{}, &no_device_opener);
    ASSERT_NE(src, nullptr);
    EXPECT_EQ(src->open(), plugins::kErrUnsupported);
    EXPECT_FALSE(src->is_open());
    // And the error is counted, not swallowed.
    EXPECT_EQ(src->stats().device_errors, 1u);
}

TEST(AlsaDirectDeviceTest, SourceNegotiatesTheRequestedFormat) {
    install_pcm(/*period=*/128, /*buffer=*/512);
    plugins::AudioSourceConfig cfg;
    cfg.format.sample_rate_hz = 16000;
    cfg.format.channels = 2;
    cfg.format.frames_per_buffer = 128;

    const auto src = detail::make_alsa_source_with_opener(cfg, &synthetic_opener);
    ASSERT_EQ(src->open(), plugins::kOk);

    // The opener saw the request...
    EXPECT_EQ(probe().last_params.sample_rate_hz, 16000u);
    EXPECT_EQ(probe().last_params.channels, 2u);
    EXPECT_EQ(probe().last_params.period_frames, 128u);
    // ...and the device reports what the PCM actually granted, not what
    // was asked (a real I2S codec is the authority on its own period).
    EXPECT_EQ(src->config().format.sample_rate_hz, 16000u);
    EXPECT_EQ(src->config().format.channels, 2u);
    EXPECT_EQ(src->config().format.frames_per_buffer, 128u);
    EXPECT_EQ(src->config().device_id, "alsa-direct:default");
}

TEST(AlsaDirectDeviceTest, SourceRoundTripsPcmThroughTheSyntheticDevice) {
    install_pcm(/*period=*/64, /*buffer=*/256);
    plugins::AudioSourceConfig cfg;
    cfg.format.frames_per_buffer = 64;
    cfg.format.channels = 1;

    auto src = detail::make_alsa_source_with_opener(cfg, &synthetic_opener);
    ASSERT_EQ(src->open(), plugins::kOk);

    std::vector<std::size_t> received;
    src->set_on_audio_frame([&received](const plugins::AudioFrame& f) {
        received.push_back(f.num_samples);
    });

    std::vector<float> dst(256, 0.0f);
    std::size_t frames = 0;
    EXPECT_EQ(src->read_samples(dst.data(), dst.size(), &frames),
              plugins::kErrNotReady);  // nothing captured yet
    EXPECT_EQ(frames, 0u);

    // The synthetic I2S microphone produced two periods of a known ramp.
    std::vector<float> ramp(128);
    for (std::size_t i = 0; i < ramp.size(); ++i) {
        ramp[i] = static_cast<float>(i) / 128.0f;
    }
    probe().pending_capture = ramp;

    // One read drains one period, and it is the same PCM that went in.
    ASSERT_EQ(src->read_samples(dst.data(), dst.size(), &frames), plugins::kOk);
    EXPECT_EQ(frames, 64u);
    for (std::size_t i = 0; i < 64; ++i) {
        EXPECT_FLOAT_EQ(dst[i], ramp[i]);
    }
    EXPECT_EQ(received, std::vector<std::size_t>{64});

    // The second period follows, sample for sample.
    ASSERT_EQ(src->read_samples(dst.data(), dst.size(), &frames), plugins::kOk);
    EXPECT_EQ(frames, 64u);
    for (std::size_t i = 0; i < 64; ++i) {
        EXPECT_FLOAT_EQ(dst[i], ramp[64 + i]);
    }

    EXPECT_EQ(src->stats().frames_processed, 128u);
}

TEST(AlsaDirectDeviceTest, SinkQueuesWhatThePcmCannotTake) {
    install_pcm(/*period=*/8, /*buffer=*/16);
    plugins::AudioSinkConfig cfg;
    cfg.format.frames_per_buffer = 8;
    cfg.format.channels = 1;

    auto sink = detail::make_alsa_sink_with_opener(cfg, &synthetic_opener);
    ASSERT_EQ(sink->open(), plugins::kOk);

    // 40 frames into a 16-frame hardware buffer: 16 go straight out, the
    // rest are queued rather than lost.
    std::vector<float> pcm(40);
    for (std::size_t i = 0; i < pcm.size(); ++i) {
        pcm[i] = static_cast<float>(i) / 100.0f;
    }
    ASSERT_EQ(sink->write(pcm.data(), pcm.size(), 1), plugins::kOk);
    EXPECT_EQ(sink->queued_frames(), 24u);

    // The progress tracker saw all 40 queued, none played yet.
    EXPECT_EQ(sink->played_samples(), 0u);
    const PlaybackProgressTracker* progress = playback_progress_tracker(sink.get());
    ASSERT_NE(progress, nullptr);
    EXPECT_EQ(progress->frames_queued(), 40u);
    EXPECT_EQ(progress->frames_played(), 0u);
}

TEST(AlsaDirectDeviceTest, SinkPumpMovesTheQueueIntoThePcm) {
    install_pcm(/*period=*/16, /*buffer=*/32);
    plugins::AudioSinkConfig cfg;
    cfg.format.frames_per_buffer = 16;
    cfg.format.channels = 1;

    auto sink_dev = detail::make_alsa_sink_with_opener(cfg, &synthetic_opener);
    ASSERT_EQ(sink_dev->open(), plugins::kOk);

    auto* pumpable = dynamic_cast<detail::AlsaPumpable*>(sink_dev.get());
    ASSERT_NE(pumpable, nullptr);

    // 48 frames into a 32-frame hardware buffer: 32 go straight out, 16
    // are queued rather than dropped.
    std::vector<float> pcm(48, 0.25f);
    ASSERT_EQ(sink_dev->write(pcm.data(), pcm.size(), 1), plugins::kOk);
    EXPECT_EQ(sink_dev->queued_frames(), 16u);
    EXPECT_EQ(sink_dev->played_samples(), 0u);

    // The PCM is full, so a pump has nothing to do yet.
    EXPECT_EQ(pumpable->pump(), plugins::kErrNotReady);

    // The I2S clock drained one period: now the queue moves into the PCM.
    probe().consumed += 16;
    ASSERT_EQ(pumpable->pump(), plugins::kOk);
    EXPECT_EQ(sink_dev->queued_frames(), 0u);
    EXPECT_EQ(sink_dev->played_samples(), 16u);
    const PlaybackProgressTracker* progress = playback_progress_tracker(sink_dev.get());
    ASSERT_NE(progress, nullptr);
    EXPECT_EQ(progress->frames_played(), 16u);
}

TEST(AlsaDirectDeviceTest, SinkUsesTheNegotiatedPeriodAsItsQuantum) {
    // The PCM grants 32-frame periods although 480 was requested: the
    // device must follow the hardware, not its own request.
    install_pcm(/*period=*/32, /*buffer=*/128);
    plugins::AudioSinkConfig cfg;
    cfg.format.frames_per_buffer = 480;

    auto sink = detail::make_alsa_sink_with_opener(cfg, &synthetic_opener);
    ASSERT_EQ(sink->open(), plugins::kOk);
    EXPECT_EQ(sink->config().format.frames_per_buffer, 32u);
}

TEST(AlsaDirectDeviceTest, WriteBeforeOpenIsAClosedError) {
    install_pcm();
    auto sink = detail::make_alsa_sink_with_opener(plugins::AudioSinkConfig{},
                                                   &synthetic_opener);
    std::vector<float> pcm(8, 0.0f);
    EXPECT_EQ(sink->write(pcm.data(), pcm.size(), 0), plugins::kErrClosed);
}

TEST(AlsaDirectDeviceTest, MalformedWritesAreRejected) {
    install_pcm();
    plugins::AudioSinkConfig cfg;
    cfg.format.channels = 2;
    auto sink = detail::make_alsa_sink_with_opener(cfg, &synthetic_opener);
    ASSERT_EQ(sink->open(), plugins::kOk);

    std::vector<float> pcm(8, 0.0f);
    EXPECT_EQ(sink->write(nullptr, 8, 2), plugins::kErrInvalidParam);
    EXPECT_EQ(sink->write(pcm.data(), 0, 2), plugins::kErrInvalidParam);
    // A channel count that disagrees with the negotiated one.
    EXPECT_EQ(sink->write(pcm.data(), 4, 1), plugins::kErrInvalidParam);
}

TEST(AlsaDirectDeviceTest, CloseIsIdempotentAndStopsTheDevice) {
    install_pcm();
    auto sink = detail::make_alsa_sink_with_opener(plugins::AudioSinkConfig{},
                                                   &synthetic_opener);
    ASSERT_EQ(sink->open(), plugins::kOk);
    sink->close();
    EXPECT_FALSE(sink->is_open());
    sink->close();  // must not crash
    EXPECT_FALSE(sink->is_open());
}

TEST(AlsaDirectDeviceTest, CapabilitiesNameTheBackend) {
    install_pcm();
    auto src = detail::make_alsa_source_with_opener(plugins::AudioSourceConfig{},
                                                    &synthetic_opener);
    auto sink = detail::make_alsa_sink_with_opener(plugins::AudioSinkConfig{},
                                                   &synthetic_opener);
    EXPECT_EQ(src->capabilities().backend, "alsa-direct");
    EXPECT_EQ(sink->capabilities().backend, "alsa-direct");
    EXPECT_TRUE(src->capabilities().capture);
    EXPECT_FALSE(src->capabilities().playback);
    EXPECT_TRUE(sink->capabilities().playback);
    EXPECT_FALSE(sink->capabilities().capture);
}

TEST(AlsaDirectDeviceTest, SourceEnumeratesAndOffersFormats) {
    install_pcm();
    auto src = detail::make_alsa_source_with_opener(plugins::AudioSourceConfig{},
                                                    &synthetic_opener);
    const auto formats = src->supported_formats("");
    EXPECT_FALSE(formats.empty());
    for (const auto& f : formats) {
        EXPECT_GT(f.sample_rate_hz, 0u);
        EXPECT_GT(f.channels, 0u);
    }
}

}  // namespace
}  // namespace nimrtc::audio_device
