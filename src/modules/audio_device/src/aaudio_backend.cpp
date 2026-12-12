// modules/audio_device/src/aaudio_backend.cpp
// The Android AAudio capture + playback devices (v1.4.x Track C, C7).
//
// Two builds of the same file:
//
//   - On Android (`__ANDROID__`) the devices open an AAudio stream and
//     push/pull through the module's bounded ring buffer.  The AAudio
//     data callback only copies into the ring buffer, so it never
//     blocks.
//   - Everywhere else the factories still exist (so the id "aaudio" is
//     stable and a host can ask for it), but `create()` returns nullptr
//     and `aaudio_available()` is false: the honest answer instead of a
//     silent fake device.
//
// The seam contract (IAudioSource / IAudioSink) is identical to the
// PortAudio and synthetic backends, so the engine never learns which
// one it got.

#include <nimrtc/audio_device/aaudio_backend.hpp>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <nimrtc/audio_device/ring_buffer.hpp>
#include <nimrtc/plugins/audio_device.hpp>

#if defined(__ANDROID__)
#include <aaudio/AAudio.h>
#endif

namespace nimrtc::audio_device {

namespace {

// Everything below exists to format a configuration for the AAudio
// backend.  On a non-Android build (the seam still compiles so the
// registry entry exists, but every function reports "unsupported")
// these would be unused static declarations, which the project's
// warning set promotes to an error.  Guarding them with the same
// switch that guards their only callers keeps both builds clean.
#if defined(__ANDROID__)

constexpr std::uint32_t kDefaultSampleRate = 48000;
constexpr std::uint16_t kDefaultChannels = 1;
constexpr std::size_t kDefaultQuantum = 480;   // 10 ms at 48 kHz
constexpr std::size_t kDefaultQueueFrames = 50; // 500 ms

constexpr char kSourceDeviceId[] = "aaudio:input";
constexpr char kSinkDeviceId[] = "aaudio:output";

std::uint16_t effective_channels(std::uint16_t requested) noexcept {
    return requested == 0 ? kDefaultChannels : requested;
}

std::uint32_t effective_rate(std::uint32_t requested) noexcept {
    return requested == 0 ? kDefaultSampleRate : requested;
}

std::size_t effective_quantum(std::uint32_t requested) noexcept {
    return requested == 0 ? kDefaultQuantum : static_cast<std::size_t>(requested);
}

std::size_t queue_capacity(std::uint32_t requested_frames,
                           std::uint32_t requested_quantum) noexcept {
    const std::size_t quantum = effective_quantum(requested_quantum);
    const std::size_t requested = requested_frames != 0
        ? static_cast<std::size_t>(requested_frames)
        : kDefaultQueueFrames;
    const std::size_t minimum = quantum * 4;
    return requested < minimum ? minimum : requested;
}

#if defined(__ANDROID__)

std::vector<plugins::AudioDevice> aaudio_devices(bool capture) noexcept {
    std::vector<plugins::AudioDevice> out;
    plugins::AudioDevice d;
    d.id = capture ? kSourceDeviceId : kSinkDeviceId;
    d.name = capture ? "AAudio input" : "AAudio output";
    d.can_capture = capture;
    d.can_playback = !capture;
    d.max_input_channels = capture ? 2 : 0;
    d.max_output_channels = capture ? 0 : 2;
    d.default_sample_rate_hz = kDefaultSampleRate;
    out.push_back(std::move(d));
    return out;
}

// ---------------------------------------------------------------------------
// AAudio capture
// ---------------------------------------------------------------------------

class AaudioSource final : public plugins::IAudioSource {
public:
    explicit AaudioSource(plugins::AudioSourceConfig cfg)
        : cfg_(std::move(cfg)),
          queue_(queue_capacity(cfg_.format.frames_per_buffer,
                                 cfg_.format.frames_per_buffer),
                 effective_channels(cfg_.format.channels)) {
        if (cfg_.device_id.empty()) {
            cfg_.device_id = kSourceDeviceId;
        }
        cfg_.format.sample_rate_hz = effective_rate(cfg_.format.sample_rate_hz);
        cfg_.format.channels = effective_channels(cfg_.format.channels);
        cfg_.format.frames_per_buffer = static_cast<std::uint32_t>(
            effective_quantum(cfg_.format.frames_per_buffer));
    }

    ~AaudioSource() override { close(); }

    std::vector<plugins::AudioDevice> enumerate_devices() const noexcept override {
        return aaudio_devices(true);
    }
    std::vector<plugins::AudioDeviceFormat> supported_formats(
        const std::string&) const noexcept override {
        std::vector<plugins::AudioDeviceFormat> out;
        plugins::AudioDeviceFormat f;
        f.sample_rate_hz = kDefaultSampleRate;
        f.channels = kDefaultChannels;
        f.frames_per_buffer = static_cast<std::uint32_t>(kDefaultQuantum);
        f.format = plugins::AudioSampleFormat::kFloat32;
        out.push_back(f);
        return out;
    }
    plugins::AudioDeviceCapabilities capabilities() const noexcept override {
        plugins::AudioDeviceCapabilities c;
        c.capture = true;
        c.playback = false;
        c.enumeration = true;
        c.hot_plug = false;
        c.max_sample_rate_hz = kDefaultSampleRate;
        c.min_frames_per_buffer = static_cast<std::uint32_t>(kDefaultQuantum);
        c.max_frames_per_buffer = static_cast<std::uint32_t>(kDefaultQuantum * 8);
        c.backend = "aaudio";
        return c;
    }

    plugins::Status open() noexcept override;
    void close() noexcept override;
    const char* name() const noexcept override { return "AAudio capture"; }
    bool is_open() const noexcept override { return open_.load(); }
    plugins::AudioSourceConfig config() const noexcept override { return cfg_; }
    void set_on_audio_frame(plugins::AudioFrameCallback cb) noexcept override {
        cb_ = std::move(cb);
    }
    plugins::Status read_samples(float* dst,
                                 std::size_t capacity,
                                 std::size_t* out_frames) noexcept override;
    plugins::AudioDeviceStats stats() const noexcept override;

private:
    static aaudio_data_callback_result_t on_data(AAudioStream*, void* user,
                                                 void* audio, int32_t frames);
    static void on_error(AAudioStream*, void* user, aaudio_result_t error);

    plugins::AudioSourceConfig cfg_;
    AudioRingBuffer queue_;
    AAudioStream* stream_ = nullptr;
    std::atomic<bool> open_{false};
    std::atomic<std::uint64_t> frames_{0};
    std::atomic<std::uint64_t> overruns_{0};
    std::atomic<std::uint64_t> errors_{0};
    plugins::AudioFrameCallback cb_;
};

aaudio_data_callback_result_t AaudioSource::on_data(AAudioStream*,
                                                    void* user,
                                                    void* audio,
                                                    int32_t frames) {
    auto* self = static_cast<AaudioSource*>(user);
    const auto* in = static_cast<const float*>(audio);
    const std::size_t written = self->queue_.write(in, static_cast<std::size_t>(frames));
    if (written < static_cast<std::size_t>(frames)) {
        self->overruns_.fetch_add(1);
    }
    self->frames_.fetch_add(static_cast<std::uint64_t>(written));
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void AaudioSource::on_error(AAudioStream*, void* user, aaudio_result_t) {
    static_cast<AaudioSource*>(user)->errors_.fetch_add(1);
}

plugins::Status AaudioSource::open() noexcept {
    if (open_.load()) {
        return plugins::kOk;
    }
    AAudioStreamBuilder* builder = nullptr;
    if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK || builder == nullptr) {
        errors_.fetch_add(1);
        return plugins::kErrHardwareError;
    }
    AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_INPUT);
    AAudioStreamBuilder_setSampleRate(builder, static_cast<int32_t>(cfg_.format.sample_rate_hz));
    AAudioStreamBuilder_setChannelCount(builder, static_cast<int32_t>(cfg_.format.channels));
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setDataCallback(builder, &AaudioSource::on_data, this);
    AAudioStreamBuilder_setErrorCallback(builder, &AaudioSource::on_error, this);

    const aaudio_result_t opened = AAudioStreamBuilder_openStream(builder, &stream_);
    AAudioStreamBuilder_delete(builder);
    if (opened != AAUDIO_OK || stream_ == nullptr) {
        stream_ = nullptr;
        errors_.fetch_add(1);
        return plugins::kErrHardwareError;
    }
    const aaudio_result_t started = AAudioStream_requestStart(stream_);
    if (started != AAUDIO_OK) {
        AAudioStream_close(stream_);
        stream_ = nullptr;
        errors_.fetch_add(1);
        return plugins::kErrHardwareError;
    }
    open_.store(true);
    return plugins::kOk;
}

void AaudioSource::close() noexcept {
    if (stream_ != nullptr) {
        AAudioStream_requestStop(stream_);
        AAudioStream_close(stream_);
        stream_ = nullptr;
    }
    open_.store(false);
    queue_.clear();
}

plugins::Status AaudioSource::read_samples(float* dst,
                                           std::size_t capacity,
                                           std::size_t* out_frames) noexcept {
    if (dst == nullptr || out_frames == nullptr) {
        return plugins::kErrInvalidParam;
    }
    if (!open_.load()) {
        return plugins::kErrClosed;
    }
    const std::size_t got = queue_.read(dst, capacity);
    *out_frames = got;
    return got == 0 ? plugins::kErrNotReady : plugins::kOk;
}

plugins::AudioDeviceStats AaudioSource::stats() const noexcept {
    plugins::AudioDeviceStats s;
    s.frames_processed = frames_.load();
    s.frames_dropped = queue_.dropped_frames();
    s.overruns = overruns_.load();
    s.device_errors = errors_.load();
    return s;
}

// ---------------------------------------------------------------------------
// AAudio playback
// ---------------------------------------------------------------------------

class AaudioSink final : public plugins::IAudioSink {
public:
    explicit AaudioSink(plugins::AudioSinkConfig cfg)
        : cfg_(std::move(cfg)),
          queue_(queue_capacity(cfg_.format.frames_per_buffer,
                                 cfg_.format.frames_per_buffer),
                 effective_channels(cfg_.format.channels)),
          scratch_(effective_quantum(cfg_.format.frames_per_buffer) *
                       effective_channels(cfg_.format.channels),
                   0.0f) {
        if (cfg_.device_id.empty()) {
            cfg_.device_id = kSinkDeviceId;
        }
        cfg_.format.sample_rate_hz = effective_rate(cfg_.format.sample_rate_hz);
        cfg_.format.channels = effective_channels(cfg_.format.channels);
        cfg_.format.frames_per_buffer = static_cast<std::uint32_t>(
            effective_quantum(cfg_.format.frames_per_buffer));
    }

    ~AaudioSink() override { close(); }

    std::vector<plugins::AudioDevice> enumerate_devices() const noexcept override {
        return aaudio_devices(false);
    }
    std::vector<plugins::AudioDeviceFormat> supported_formats(
        const std::string&) const noexcept override {
        std::vector<plugins::AudioDeviceFormat> out;
        plugins::AudioDeviceFormat f;
        f.sample_rate_hz = kDefaultSampleRate;
        f.channels = kDefaultChannels;
        f.frames_per_buffer = static_cast<std::uint32_t>(kDefaultQuantum);
        f.format = plugins::AudioSampleFormat::kFloat32;
        out.push_back(f);
        return out;
    }
    plugins::AudioDeviceCapabilities capabilities() const noexcept override {
        plugins::AudioDeviceCapabilities c;
        c.capture = false;
        c.playback = true;
        c.enumeration = true;
        c.hot_plug = false;
        c.max_sample_rate_hz = kDefaultSampleRate;
        c.min_frames_per_buffer = static_cast<std::uint32_t>(kDefaultQuantum);
        c.max_frames_per_buffer = static_cast<std::uint32_t>(kDefaultQuantum * 8);
        c.backend = "aaudio";
        return c;
    }

    plugins::Status open() noexcept override;
    void close() noexcept override;
    const char* name() const noexcept override { return "AAudio playback"; }
    bool is_open() const noexcept override { return open_.load(); }
    plugins::AudioSinkConfig config() const noexcept override { return cfg_; }
    plugins::Status write(const float* samples,
                          std::size_t num_samples,
                          std::uint16_t channels) noexcept override;
    std::uint64_t played_samples() const noexcept override { return played_.load(); }
    void set_on_playback_progress(plugins::AudioPlaybackCallback cb) noexcept override {
        cb_ = std::move(cb);
    }
    plugins::AudioDeviceStats stats() const noexcept override;

private:
    static aaudio_data_callback_result_t on_data(AAudioStream*, void* user,
                                                 void* audio, int32_t frames);
    static void on_error(AAudioStream*, void* user, aaudio_result_t error);

    plugins::AudioSinkConfig cfg_;
    AudioRingBuffer queue_;
    std::vector<float> scratch_;
    AAudioStream* stream_ = nullptr;
    std::atomic<bool> open_{false};
    std::atomic<std::uint64_t> played_{0};
    std::atomic<std::uint64_t> underruns_{0};
    std::atomic<std::uint64_t> errors_{0};
    plugins::AudioPlaybackCallback cb_;
};

aaudio_data_callback_result_t AaudioSink::on_data(AAudioStream*,
                                                  void* user,
                                                  void* audio,
                                                  int32_t frames) {
    auto* self = static_cast<AaudioSink*>(user);
    auto* out = static_cast<float*>(audio);
    const std::size_t got = self->queue_.read(out, static_cast<std::size_t>(frames));
    if (got < static_cast<std::size_t>(frames)) {
        std::memset(out + got * self->cfg_.format.channels, 0,
                    (static_cast<std::size_t>(frames) - got) *
                        self->cfg_.format.channels * sizeof(float));
        self->underruns_.fetch_add(1);
    }
    const std::uint64_t total = self->played_.fetch_add(got) + got;
    if (self->cb_) {
        self->cb_(total);
    }
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void AaudioSink::on_error(AAudioStream*, void* user, aaudio_result_t) {
    static_cast<AaudioSink*>(user)->errors_.fetch_add(1);
}

plugins::Status AaudioSink::open() noexcept {
    if (open_.load()) {
        return plugins::kOk;
    }
    AAudioStreamBuilder* builder = nullptr;
    if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK || builder == nullptr) {
        errors_.fetch_add(1);
        return plugins::kErrHardwareError;
    }
    AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setSampleRate(builder, static_cast<int32_t>(cfg_.format.sample_rate_hz));
    AAudioStreamBuilder_setChannelCount(builder, static_cast<int32_t>(cfg_.format.channels));
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setDataCallback(builder, &AaudioSink::on_data, this);
    AAudioStreamBuilder_setErrorCallback(builder, &AaudioSink::on_error, this);

    const aaudio_result_t opened = AAudioStreamBuilder_openStream(builder, &stream_);
    AAudioStreamBuilder_delete(builder);
    if (opened != AAUDIO_OK || stream_ == nullptr) {
        stream_ = nullptr;
        errors_.fetch_add(1);
        return plugins::kErrHardwareError;
    }
    if (AAudioStream_requestStart(stream_) != AAUDIO_OK) {
        AAudioStream_close(stream_);
        stream_ = nullptr;
        errors_.fetch_add(1);
        return plugins::kErrHardwareError;
    }
    open_.store(true);
    return plugins::kOk;
}

void AaudioSink::close() noexcept {
    if (stream_ != nullptr) {
        AAudioStream_requestStop(stream_);
        AAudioStream_close(stream_);
        stream_ = nullptr;
    }
    open_.store(false);
    queue_.clear();
}

plugins::Status AaudioSink::write(const float* samples,
                                  std::size_t num_samples,
                                  std::uint16_t channels) noexcept {
    if (samples == nullptr || num_samples == 0) {
        return plugins::kErrInvalidParam;
    }
    if (!open_.load()) {
        return plugins::kErrClosed;
    }
    (void)channels;
    (void)queue_.write(samples, num_samples);
    return plugins::kOk;
}

plugins::AudioDeviceStats AaudioSink::stats() const noexcept {
    plugins::AudioDeviceStats s;
    s.frames_processed = played_.load();
    s.frames_dropped = queue_.dropped_frames();
    s.underruns = underruns_.load();
    s.device_errors = errors_.load();
    return s;
}

#endif // __ANDROID__

#endif // defined(__ANDROID__) — the helpers above

} // namespace

// ---------------------------------------------------------------------------
// Availability + factories
// ---------------------------------------------------------------------------

bool aaudio_available() noexcept {
#if defined(__ANDROID__)
    return true;
#else
    return false;
#endif
}

std::string_view AaudioSourceFactory::id() const noexcept { return "aaudio"; }

std::string_view AaudioSourceFactory::display_name() const noexcept {
    return "Android AAudio capture";
}

plugins::IAudioSource* AaudioSourceFactory::create(
    plugins::AudioSourceConfig cfg) const {
#if defined(__ANDROID__)
    return new AaudioSource(std::move(cfg));
#else
    (void)cfg;
    return nullptr;
#endif
}

std::string_view AaudioSinkFactory::id() const noexcept { return "aaudio"; }

std::string_view AaudioSinkFactory::display_name() const noexcept {
    return "Android AAudio playback";
}

plugins::IAudioSink* AaudioSinkFactory::create(
    plugins::AudioSinkConfig cfg) const {
#if defined(__ANDROID__)
    return new AaudioSink(std::move(cfg));
#else
    (void)cfg;
    return nullptr;
#endif
}

} // namespace nimrtc::audio_device
