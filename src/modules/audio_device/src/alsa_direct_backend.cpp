// audio_device/src/alsa_direct_backend.cpp
// The direct ALSA capture + playback devices for embedded Linux.
//
// The device logic (period sizing, the ring buffer, the stats, the
// device-loss path) is portable and is driven through the private
// AlsaPcmDevice interface (src/alsa_device.hpp) -- so it is unit-tested
// on every CI leg, including Windows, which has no ALSA at all.  The
// libasound calls live in alsa_pcm_linux.cpp.

#include <nimrtc/audio_device/alsa_direct.hpp>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <nimrtc/audio_device/audio_device.hpp>
#include <nimrtc/audio_device/ring_buffer.hpp>
#include <nimrtc/plugins/audio_device.hpp>

#include "alsa_device.hpp"
#include "alsa_direct_internal.hpp"

namespace nimrtc::audio_device {

namespace {

constexpr std::uint32_t kDefaultSampleRate = 48000;
constexpr std::uint16_t kDefaultChannels = 1;
constexpr std::size_t kDefaultPeriod = 480;    // 10 ms at 48 kHz
constexpr std::size_t kDefaultQueueFrames = 50; // 500 ms

constexpr char kSourceDeviceId[] = "alsa-direct:default";
constexpr char kSinkDeviceId[] = "alsa-direct:default";

std::uint16_t effective_channels(std::uint16_t requested) noexcept {
    return requested == 0 ? kDefaultChannels : requested;
}

std::uint32_t effective_rate(std::uint32_t requested) noexcept {
    return requested == 0 ? kDefaultSampleRate : requested;
}

std::size_t effective_period(std::uint32_t requested) noexcept {
    return requested == 0 ? kDefaultPeriod : static_cast<std::size_t>(requested);
}

/** The bounded queue's capacity, in frames.
 *
 *  It must hold at least one period -- a device that hands over a whole
 *  period block into a smaller queue would lose most of it.  Four periods
 *  of headroom keeps a consumer that is one block behind alive. */
std::size_t queue_capacity(std::uint32_t requested_frames,
                           std::uint32_t requested_period) noexcept {
    const std::size_t period = effective_period(requested_period);
    const std::size_t requested = requested_frames != 0
        ? static_cast<std::size_t>(requested_frames)
        : kDefaultQueueFrames;
    const std::size_t minimum = period * 4;
    return requested < minimum ? minimum : requested;
}

/** The PCM name out of a "alsa-direct:<name>" id ("default" when empty). */
std::string pcm_name_from_id(const std::string& id) noexcept {
    const std::string prefix = std::string(kAlsaDirectIdPrefix) + ":";
    if (id.rfind(prefix, 0) == 0) {
        const std::string name = id.substr(prefix.size());
        if (!name.empty()) {
            return name;
        }
    }
    return "default";
}

std::vector<plugins::AudioDevice> alsa_devices(bool capture) noexcept {
    std::vector<plugins::AudioDevice> out =
        detail::enumerate_alsa_pcm_devices(capture);
#if defined(__linux__) && NIMRTC_HAS_ALSA
    if (out.empty()) {
        // The sound server listed nothing (a bare rootfs with only
        // "default"): the default PCM still exists, so report it rather
        // than pretending there is no audio device at all.
        plugins::AudioDevice d;
        d.id = capture ? kSourceDeviceId : kSinkDeviceId;
        d.name = capture ? "ALSA default capture" : "ALSA default playback";
        d.can_capture = capture;
        d.can_playback = !capture;
        d.max_input_channels = capture ? 2 : 0;
        d.max_output_channels = capture ? 0 : 2;
        d.default_sample_rate_hz = kDefaultSampleRate;
        out.push_back(std::move(d));
    }
#endif
    return out;
}

std::vector<plugins::AudioDeviceFormat> alsa_formats() noexcept {
    std::vector<plugins::AudioDeviceFormat> out;
    // The I2S codecs on an embedded board run at a handful of rates; the
    // period is the latency knob and is reported for each.
    for (const std::uint32_t rate : {16000u, 48000u}) {
        for (const std::uint16_t channels : {std::uint16_t{1}, std::uint16_t{2}}) {
            plugins::AudioDeviceFormat f;
            f.sample_rate_hz = rate;
            f.channels = channels;
            f.frames_per_buffer = static_cast<std::uint32_t>(kDefaultPeriod);
            f.format = plugins::AudioSampleFormat::kFloat32;
            out.push_back(f);
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// ALSA capture
// ---------------------------------------------------------------------------

class AlsaDirectSource final : public plugins::IAudioSource {
public:
    AlsaDirectSource(plugins::AudioSourceConfig cfg, detail::AlsaPcmOpener opener)
        : cfg_(std::move(cfg)),
          opener_(opener),
          queue_(queue_capacity(cfg_.queue_frames, cfg_.format.frames_per_buffer),
                 effective_channels(cfg_.format.channels)) {
        if (cfg_.device_id.empty()) {
            cfg_.device_id = kSourceDeviceId;
        }
        cfg_.format.sample_rate_hz = effective_rate(cfg_.format.sample_rate_hz);
        cfg_.format.channels = effective_channels(cfg_.format.channels);
        cfg_.format.frames_per_buffer = static_cast<std::uint32_t>(
            effective_period(cfg_.format.frames_per_buffer));
        quantum_frames_ = effective_period(cfg_.format.frames_per_buffer);
        scratch_.assign(quantum_frames_ * cfg_.format.channels, 0.0f);
    }

    ~AlsaDirectSource() override { close(); }

    const char* name() const noexcept override { return "alsa-direct-audio-source"; }

    std::vector<plugins::AudioDevice> enumerate_devices() const noexcept override {
        return alsa_devices(true);
    }

    std::vector<plugins::AudioDeviceFormat> supported_formats(
        const std::string&) const noexcept override {
        return alsa_formats();
    }

    plugins::AudioDeviceCapabilities capabilities() const noexcept override {
        plugins::AudioDeviceCapabilities c;
        c.capture = true;
        c.playback = false;
        c.enumeration = true;
        c.hot_plug = false;
        c.max_sample_rate_hz = 192000;
        c.min_frames_per_buffer = 16;
        c.max_frames_per_buffer = 8192;
        c.backend = "alsa-direct";
        return c;
    }

    plugins::Status open() noexcept override {
        if (open_.load()) {
            return plugins::kOk;
        }
        detail::AlsaPcmParams params;
        params.device = pcm_name_from_id(cfg_.device_id);
        params.capture = true;
        params.sample_rate_hz = cfg_.format.sample_rate_hz;
        params.channels = cfg_.format.channels;
        params.period_frames = cfg_.format.frames_per_buffer;
        params.buffer_frames = cfg_.format.frames_per_buffer * 4;

        pcm_ = opener_ != nullptr ? opener_(params) : nullptr;
        if (!pcm_) {
            device_errors_.fetch_add(1);
            return plugins::kErrUnsupported;
        }

        // The PCM negotiates: report what it granted, not what was asked.
        cfg_.format.sample_rate_hz = pcm_->sample_rate_hz();
        cfg_.format.channels = pcm_->channels();
        cfg_.format.frames_per_buffer = static_cast<std::uint32_t>(
            pcm_->period_frames());
        quantum_frames_ = pcm_->period_frames() == 0
            ? quantum_frames_
            : pcm_->period_frames();
        scratch_.assign(quantum_frames_ * cfg_.format.channels, 0.0f);

        device_lost_.store(false);
        open_.store(true);
        return plugins::kOk;
    }

    void close() noexcept override {
        pcm_.reset();
        open_.store(false);
    }

    bool is_open() const noexcept override { return open_.load(); }

    plugins::AudioSourceConfig config() const noexcept override { return cfg_; }

    void set_on_audio_frame(plugins::AudioFrameCallback cb) noexcept override {
        cb_ = std::move(cb);
    }

    plugins::Status read_samples(float* dst,
                                 std::size_t capacity,
                                 std::size_t* out_frames) noexcept override {
        if (dst == nullptr || out_frames == nullptr) {
            return plugins::kErrInvalidParam;
        }
        *out_frames = 0;
        if (!open_.load() || !pcm_) {
            return plugins::kErrClosed;
        }
        if (device_lost_.load()) {
            return plugins::kErrHardwareError;
        }

        // Pull one period from the PCM into the queue, then hand the host
        // what it asked for.  The device thread here is the host's thread
        // (the pull path), which is what an embedded single-threaded
        // capture loop wants.
        const std::size_t readable = std::min(pcm_->available_frames(),
                                             quantum_frames_);
        if (readable > 0) {
            const std::size_t got = pcm_->read(scratch_.data(), readable);
            if (got > 0) {
                queue_.write(scratch_.data(), got);
                frames_processed_.fetch_add(got);

                if (cb_) {
                    plugins::AudioFrame frame;
                    frame.samples = scratch_.data();
                    frame.num_samples = got;
                    frame.num_channels = cfg_.format.channels;
                    frame.sample_rate_hz = cfg_.format.sample_rate_hz;
                    frame.capture_ts_us = 0;
                    frame.frame_seq = frame_seq_.fetch_add(1);
                    cb_(frame);
                }
            }
        }

        const std::size_t got = queue_.read(dst, capacity);
        *out_frames = got;
        return got == 0 ? plugins::kErrNotReady : plugins::kOk;
    }

    plugins::AudioDeviceStats stats() const noexcept override {
        plugins::AudioDeviceStats s;
        s.frames_processed = frames_processed_.load();
        s.frames_dropped = queue_.dropped_frames();
        s.overruns = queue_.dropped_frames();
        s.device_errors = device_errors_.load();
        s.bytes_copied = queue_.written_frames() *
                         static_cast<std::uint64_t>(cfg_.format.channels) *
                         sizeof(float);
        s.device_lost = device_lost_.load();
        return s;
    }

private:
    plugins::AudioSourceConfig cfg_;
    detail::AlsaPcmOpener opener_ = nullptr;
    std::unique_ptr<detail::AlsaPcmDevice> pcm_;
    AudioRingBuffer queue_;
    plugins::AudioFrameCallback cb_;
    std::vector<float> scratch_;
    std::size_t quantum_frames_ = kDefaultPeriod;
    std::atomic<bool> open_ {false};
    std::atomic<bool> device_lost_ {false};
    std::atomic<std::uint64_t> frame_seq_ {0};
    std::atomic<std::uint64_t> frames_processed_ {0};
    std::atomic<std::uint64_t> device_errors_ {0};
};

// ---------------------------------------------------------------------------
// ALSA playback
// ---------------------------------------------------------------------------

class AlsaDirectSink final : public plugins::IAudioSink,
                             public IPlaybackProgressSink,
                             public detail::AlsaPumpable {
public:
    AlsaDirectSink(plugins::AudioSinkConfig cfg, detail::AlsaPcmOpener opener)
        : cfg_(std::move(cfg)),
          opener_(opener),
          queue_(queue_capacity(cfg_.queue_frames, cfg_.format.frames_per_buffer),
                 effective_channels(cfg_.format.channels)) {
        if (cfg_.device_id.empty()) {
            cfg_.device_id = kSinkDeviceId;
        }
        cfg_.format.sample_rate_hz = effective_rate(cfg_.format.sample_rate_hz);
        cfg_.format.channels = effective_channels(cfg_.format.channels);
        cfg_.format.frames_per_buffer = static_cast<std::uint32_t>(
            effective_period(cfg_.format.frames_per_buffer));
        quantum_frames_ = effective_period(cfg_.format.frames_per_buffer);
        scratch_.assign(quantum_frames_ * cfg_.format.channels, 0.0f);
    }

    ~AlsaDirectSink() override { close(); }

    const char* name() const noexcept override { return "alsa-direct-audio-sink"; }

    std::vector<plugins::AudioDevice> enumerate_devices() const noexcept override {
        return alsa_devices(false);
    }

    std::vector<plugins::AudioDeviceFormat> supported_formats(
        const std::string&) const noexcept override {
        return alsa_formats();
    }

    plugins::AudioDeviceCapabilities capabilities() const noexcept override {
        plugins::AudioDeviceCapabilities c;
        c.capture = false;
        c.playback = true;
        c.enumeration = true;
        c.hot_plug = false;
        c.max_sample_rate_hz = 192000;
        c.min_frames_per_buffer = 16;
        c.max_frames_per_buffer = 8192;
        c.backend = "alsa-direct";
        return c;
    }

    plugins::Status open() noexcept override {
        if (open_.load()) {
            return plugins::kOk;
        }
        detail::AlsaPcmParams params;
        params.device = pcm_name_from_id(cfg_.device_id);
        params.capture = false;
        params.sample_rate_hz = cfg_.format.sample_rate_hz;
        params.channels = cfg_.format.channels;
        params.period_frames = cfg_.format.frames_per_buffer;
        params.buffer_frames = cfg_.format.frames_per_buffer * 4;

        pcm_ = opener_ != nullptr ? opener_(params) : nullptr;
        if (!pcm_) {
            device_errors_.fetch_add(1);
            return plugins::kErrUnsupported;
        }

        cfg_.format.sample_rate_hz = pcm_->sample_rate_hz();
        cfg_.format.channels = pcm_->channels();
        cfg_.format.frames_per_buffer = static_cast<std::uint32_t>(
            pcm_->period_frames());
        quantum_frames_ = pcm_->period_frames() == 0
            ? quantum_frames_
            : pcm_->period_frames();
        scratch_.assign(quantum_frames_ * cfg_.format.channels, 0.0f);

        device_lost_.store(false);
        open_.store(true);
        return plugins::kOk;
    }

    void close() noexcept override {
        if (pcm_) {
            pcm_->drain();
        }
        pcm_.reset();
        open_.store(false);
    }

    bool is_open() const noexcept override { return open_.load(); }

    plugins::AudioSinkConfig config() const noexcept override { return cfg_; }

    plugins::Status write(const float* samples,
                          std::size_t num_samples,
                          std::uint16_t channels) noexcept override {
        if (samples == nullptr || num_samples == 0) {
            return plugins::kErrInvalidParam;
        }
        if (!open_.load() || !pcm_) {
            return plugins::kErrClosed;
        }
        if (device_lost_.load()) {
            device_errors_.fetch_add(1);
            return plugins::kErrHardwareError;
        }
        if (channels != 0 && channels != cfg_.format.channels) {
            return plugins::kErrInvalidParam;
        }

        // Push straight to the PCM when it has room, and queue the rest --
        // the queue is what keeps a slow I2S clock from turning into
        // latency: it drops the OLDEST frames, so the speaker plays the
        // newest audio.
        const std::size_t writable = std::min(pcm_->available_frames(), num_samples);
        std::size_t written = 0;
        if (writable > 0) {
            written = pcm_->write(samples, writable);
        }
        if (written < num_samples) {
            queue_.write(samples + written * cfg_.format.channels,
                         num_samples - written);
        }

        progress_.on_samples_queued(num_samples);
        return plugins::kOk;
    }

    std::uint64_t played_samples() const noexcept override {
        return played_.load();
    }

    void set_on_playback_progress(
        plugins::AudioPlaybackCallback cb) noexcept override {
        progress_cb_ = std::move(cb);
    }

    const PlaybackProgressTracker&
    playback_progress() const noexcept override {
        return progress_;
    }

    std::size_t queued_frames() const noexcept override {
        return queue_.available();
    }

    plugins::AudioDeviceStats stats() const noexcept override {
        plugins::AudioDeviceStats s;
        s.frames_processed = frames_processed_.load();
        s.frames_dropped = queue_.dropped_frames();
        s.underruns = underruns_.load();
        s.device_errors = device_errors_.load();
        s.bytes_copied = played_.load() *
                         static_cast<std::uint64_t>(cfg_.format.channels) *
                         sizeof(float);
        s.device_lost = device_lost_.load();
        return s;
    }

    /** Pump one period from the queue to the PCM (the pull path's driver). */
    plugins::Status pump() noexcept override {
        if (!open_.load() || !pcm_) {
            return plugins::kErrClosed;
        }
        if (device_lost_.load()) {
            return plugins::kErrHardwareError;
        }
        const std::size_t ready = std::min(pcm_->available_frames(), quantum_frames_);
        if (ready == 0) {
            return plugins::kErrNotReady;
        }
        const std::size_t got = queue_.read(scratch_.data(), ready);
        if (got < ready) {
            std::memset(scratch_.data() + got * cfg_.format.channels,
                        0,
                        (ready - got) * cfg_.format.channels * sizeof(float));
            underruns_.fetch_add(1);
        }
        const std::size_t written = pcm_->write(scratch_.data(), ready);
        frames_processed_.fetch_add(written);
        const std::uint64_t total = played_.fetch_add(written) + written;
        progress_.on_samples_played(written);
        if (progress_cb_) {
            progress_cb_(total);
        }
        return plugins::kOk;
    }

    const detail::AlsaPcmDevice* pcm() const noexcept override { return pcm_.get(); }

private:
    plugins::AudioSinkConfig cfg_;
    detail::AlsaPcmOpener opener_ = nullptr;
    std::unique_ptr<detail::AlsaPcmDevice> pcm_;
    AudioRingBuffer queue_;
    plugins::AudioPlaybackCallback progress_cb_;
    PlaybackProgressTracker progress_;
    std::vector<float> scratch_;
    std::size_t quantum_frames_ = kDefaultPeriod;
    std::atomic<bool> open_ {false};
    std::atomic<bool> device_lost_ {false};
    std::atomic<std::uint64_t> played_ {0};
    std::atomic<std::uint64_t> frames_processed_ {0};
    std::atomic<std::uint64_t> underruns_ {0};
    std::atomic<std::uint64_t> device_errors_ {0};
};

/** The opener the public factories use: the real libasound one. */
std::unique_ptr<detail::AlsaPcmDevice> default_opener(
    const detail::AlsaPcmParams& p) noexcept {
    return detail::open_alsa_pcm(p);
}

} // namespace

// ---------------------------------------------------------------------------
// Availability
// ---------------------------------------------------------------------------

bool alsa_direct_available() noexcept {
    return detail::alsa_version().size() > 0;
}

std::string alsa_direct_version() noexcept {
    return detail::alsa_version();
}

// ---------------------------------------------------------------------------
// Factories
// ---------------------------------------------------------------------------

plugins::IAudioSource* AlsaDirectSourceFactory::create(
    plugins::AudioSourceConfig cfg) const {
    if (!alsa_direct_available()) {
        return nullptr;
    }
    return new AlsaDirectSource(std::move(cfg), &default_opener);
}

plugins::IAudioSink* AlsaDirectSinkFactory::create(
    plugins::AudioSinkConfig cfg) const {
    if (!alsa_direct_available()) {
        return nullptr;
    }
    return new AlsaDirectSink(std::move(cfg), &default_opener);
}

// ---------------------------------------------------------------------------
// The test seam
// ---------------------------------------------------------------------------

namespace detail {

std::unique_ptr<plugins::IAudioSource> make_alsa_source_with_opener(
    plugins::AudioSourceConfig cfg, AlsaPcmOpener opener) {
    return std::make_unique<AlsaDirectSource>(std::move(cfg), opener);
}

std::unique_ptr<plugins::IAudioSink> make_alsa_sink_with_opener(
    plugins::AudioSinkConfig cfg, AlsaPcmOpener opener) {
    return std::make_unique<AlsaDirectSink>(std::move(cfg), opener);
}

} // namespace detail

} // namespace nimrtc::audio_device
