// modules/audio_device/src/ohaudio_backend.cpp
// The OpenHarmony OHAudio capture + playback devices (v1.4.x Track C, C8).
//
// OHAudio is the NDK audio API on OpenHarmony: include <ohaudio/...>,
// link libohaudio.so.  The stream lifecycle mirrors the AAudio backend:
//
//   - On OpenHarmony (`__OHOS__`) the devices open a renderer/capturer and
//     push/pull through the module's bounded ring buffer.  The OHAudio
//     callback thread only copies into/out of the queue; it never blocks.
//   - Everywhere else the factories still exist (so the id "ohaudio" is
//     stable and the registry entry is identical on every platform), but
//     create() returns nullptr and `ohaudio_available()` is false.
//
// Only 16-bit integer (S16LE) and float (F32LE) formats are requested; the
// engine's audio pipeline runs in float, so the callback converts S16 when
// the device refuses F32.

#include <nimrtc/audio_device/ohaudio_backend.hpp>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include <nimrtc/audio_device/ring_buffer.hpp>

#if defined(__OHOS__)
#include <ohaudio/native_audiocapturer.h>
#include <ohaudio/native_audiostream_base.h>
#include <ohaudio/native_audiorenderer.h>
#include <ohaudio/native_audiostreambuilder.h>
#endif

namespace nimrtc::audio_device {

namespace {

#if defined(__OHOS__)

constexpr std::uint32_t kDefaultSampleRate = 48000;
constexpr std::uint16_t kDefaultChannels = 1;
constexpr std::size_t kDefaultQuantum = 480;   // 10 ms at 48 kHz
constexpr std::size_t kDefaultQueueFrames = 50; // 500 ms

constexpr char kSourceDeviceId[] = "ohaudio:input";
constexpr char kSinkDeviceId[] = "ohaudio:output";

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

std::vector<plugins::AudioDevice> ohaudio_devices(bool capture) noexcept {
    std::vector<plugins::AudioDevice> out;
    plugins::AudioDevice d;
    d.id = capture ? kSourceDeviceId : kSinkDeviceId;
    d.name = capture ? "OHAudio input" : "OHAudio output";
    d.can_capture = capture;
    d.can_playback = !capture;
    d.max_input_channels = capture ? 2 : 0;
    d.max_output_channels = capture ? 0 : 2;
    d.default_sample_rate_hz = kDefaultSampleRate;
    out.push_back(std::move(d));
    return out;
}

// Convert interleaved S16LE to float in place of the callback buffer.
void s16_to_f32(const std::int16_t* src, float* dst, std::size_t n) noexcept {
    for (std::size_t i = 0; i < n; ++i) {
        dst[i] = static_cast<float>(src[i]) / 32768.0f;
    }
}

void f32_to_s16(const float* src, std::int16_t* dst, std::size_t n) noexcept {
    for (std::size_t i = 0; i < n; ++i) {
        const float v = std::clamp(src[i], -1.0f, 1.0f);
        dst[i] = static_cast<std::int16_t>(v * 32767.0f);
    }
}

// ---------------------------------------------------------------------------
// OHAudio capture
// ---------------------------------------------------------------------------

class OhAudioSource final : public plugins::IAudioSource {
public:
    explicit OhAudioSource(plugins::AudioSourceConfig cfg)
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
        scratch_.assign(effective_quantum(cfg_.format.frames_per_buffer) *
                            cfg_.format.channels,
                        0.0f);
    }

    ~OhAudioSource() override { close(); }

    std::vector<plugins::AudioDevice> enumerate_devices() const noexcept override {
        return ohaudio_devices(true);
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
        c.backend = "ohaudio";
        return c;
    }

    plugins::Status open() noexcept override;
    void close() noexcept override;
    const char* name() const noexcept override { return "OHAudio capture"; }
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
    static void on_read(OH_AudioCapturer*, void* user, void* audio, int32_t frames);

    plugins::AudioSourceConfig cfg_;
    AudioRingBuffer queue_;
    std::vector<float> scratch_;
    OH_AudioCapturer* capturer_ = nullptr;
    std::atomic<bool> open_{false};
    std::atomic<std::uint64_t> frames_{0};
    std::atomic<std::uint64_t> overruns_{0};
    std::atomic<std::uint64_t> errors_{0};
    plugins::AudioFrameCallback cb_;
};

void OhAudioSource::on_read(OH_AudioCapturer*, void* user, void* audio, int32_t frames) {
    auto* self = static_cast<OhAudioSource*>(user);
    const std::size_t n =
        static_cast<std::size_t>(frames) * self->cfg_.format.channels;
    // OHAudio hands S16LE for the format we request when F32 is available
    // only optionally; the buffer is interpreted per the requested format
    // and converted to float for the ring buffer.
    const auto* in16 = static_cast<const std::int16_t*>(audio);
    if (self->scratch_.size() < n) {
        self->scratch_.resize(n);
    }
    s16_to_f32(in16, self->scratch_.data(), n);
    const std::size_t written =
        self->queue_.write(self->scratch_.data(), static_cast<std::size_t>(frames));
    if (written < static_cast<std::size_t>(frames)) {
        self->overruns_.fetch_add(1);
    }
    self->frames_.fetch_add(static_cast<std::uint64_t>(written));
}

plugins::Status OhAudioSource::open() noexcept {
    if (open_.load()) {
        return plugins::kOk;
    }
    OH_AudioStreamBuilder* builder = nullptr;
    if (OH_AudioStreamBuilder_Create(&builder, AUDIOSTREAM_TYPE_CAPTURER) !=
            AUDIOSTREAM_SUCCESS ||
        builder == nullptr) {
        errors_.fetch_add(1);
        return plugins::kErrHardwareError;
    }
    OH_AudioStreamBuilder_SetSamplingRate(
        builder, static_cast<int32_t>(cfg_.format.sample_rate_hz));
    OH_AudioStreamBuilder_SetChannelCount(
        builder, static_cast<int32_t>(cfg_.format.channels));
    OH_AudioStreamBuilder_SetSampleFormat(builder, AUDIOSTREAM_SAMPLE_S16LE);
    OH_AudioStreamBuilder_SetEncodingType(builder, AUDIOSTREAM_ENCODING_TYPE_RAW);
    OH_AudioStreamBuilder_SetCapturerReadDataCallback(
        builder, &OhAudioSource::on_read, this);

    OH_AudioCapturer* capturer = nullptr;
    const OH_AudioStream_Result made = OH_AudioStreamBuilder_GenerateCapturer(builder, &capturer);
    OH_AudioStreamBuilder_Destroy(builder);
    if (made != AUDIOSTREAM_SUCCESS || capturer == nullptr) {
        errors_.fetch_add(1);
        return plugins::kErrHardwareError;
    }
    capturer_ = capturer;
    if (OH_AudioCapturer_Start(capturer_) != AUDIOSTREAM_SUCCESS) {
        OH_AudioCapturer_Release(capturer_);
        capturer_ = nullptr;
        errors_.fetch_add(1);
        return plugins::kErrHardwareError;
    }
    open_.store(true);
    return plugins::kOk;
}

void OhAudioSource::close() noexcept {
    if (capturer_ != nullptr) {
        OH_AudioCapturer_Stop(capturer_);
        OH_AudioCapturer_Release(capturer_);
        capturer_ = nullptr;
    }
    open_.store(false);
    queue_.clear();
}

plugins::Status OhAudioSource::read_samples(float* dst,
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

plugins::AudioDeviceStats OhAudioSource::stats() const noexcept {
    plugins::AudioDeviceStats s;
    s.frames_processed = frames_.load();
    s.frames_dropped = queue_.dropped_frames();
    s.overruns = overruns_.load();
    s.device_errors = errors_.load();
    return s;
}

// ---------------------------------------------------------------------------
// OHAudio playback
// ---------------------------------------------------------------------------

class OhAudioSink final : public plugins::IAudioSink {
public:
    explicit OhAudioSink(plugins::AudioSinkConfig cfg)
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

    ~OhAudioSink() override { close(); }

    std::vector<plugins::AudioDevice> enumerate_devices() const noexcept override {
        return ohaudio_devices(false);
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
        c.backend = "ohaudio";
        return c;
    }

    plugins::Status open() noexcept override;
    void close() noexcept override;
    const char* name() const noexcept override { return "OHAudio playback"; }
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
    static OH_AudioData_Callback_Result on_write(OH_AudioRenderer*, void* user,
                                                void* audio, int32_t audio_size);

    plugins::AudioSinkConfig cfg_;
    AudioRingBuffer queue_;
    std::vector<float> scratch_;
    OH_AudioRenderer* renderer_ = nullptr;
    std::atomic<bool> open_{false};
    std::atomic<std::uint64_t> played_{0};
    std::atomic<std::uint64_t> underruns_{0};
    std::atomic<std::uint64_t> errors_{0};
    plugins::AudioPlaybackCallback cb_;
};

OH_AudioData_Callback_Result OhAudioSink::on_write(OH_AudioRenderer*, void* user,
                                                   void* audio, int32_t audio_size) {
    auto* self = static_cast<OhAudioSink*>(user);
    const std::size_t frames = static_cast<std::size_t>(audio_size) /
                              (sizeof(std::int16_t) * self->cfg_.format.channels);
    if (self->scratch_.size() < frames * self->cfg_.format.channels) {
        self->scratch_.resize(frames * self->cfg_.format.channels);
    }
    const std::size_t got = self->queue_.read(self->scratch_.data(), frames);
    if (got < frames) {
        std::memset(self->scratch_.data() + got * self->cfg_.format.channels, 0,
                    (frames - got) * self->cfg_.format.channels * sizeof(float));
        self->underruns_.fetch_add(1);
    }
    f32_to_s16(self->scratch_.data(), static_cast<std::int16_t*>(audio),
               frames * self->cfg_.format.channels);
    const std::uint64_t total = self->played_.fetch_add(got) + got;
    if (self->cb_) {
        self->cb_(total);
    }
    return AUDIO_DATA_CALLBACK_RESULT_VALID;
}

plugins::Status OhAudioSink::open() noexcept {
    if (open_.load()) {
        return plugins::kOk;
    }
    OH_AudioStreamBuilder* builder = nullptr;
    if (OH_AudioStreamBuilder_Create(&builder, AUDIOSTREAM_TYPE_RENDERER) !=
            AUDIOSTREAM_SUCCESS ||
        builder == nullptr) {
        errors_.fetch_add(1);
        return plugins::kErrHardwareError;
    }
    OH_AudioStreamBuilder_SetSamplingRate(
        builder, static_cast<int32_t>(cfg_.format.sample_rate_hz));
    OH_AudioStreamBuilder_SetChannelCount(
        builder, static_cast<int32_t>(cfg_.format.channels));
    OH_AudioStreamBuilder_SetSampleFormat(builder, AUDIOSTREAM_SAMPLE_S16LE);
    OH_AudioStreamBuilder_SetEncodingType(builder, AUDIOSTREAM_ENCODING_TYPE_RAW);
    OH_AudioStreamBuilder_SetRendererWriteDataCallback(
        builder, &OhAudioSink::on_write, this);

    OH_AudioRenderer* renderer = nullptr;
    const OH_AudioStream_Result made = OH_AudioStreamBuilder_GenerateRenderer(builder, &renderer);
    OH_AudioStreamBuilder_Destroy(builder);
    if (made != AUDIOSTREAM_SUCCESS || renderer == nullptr) {
        errors_.fetch_add(1);
        return plugins::kErrHardwareError;
    }
    renderer_ = renderer;
    if (OH_AudioRenderer_Start(renderer_) != AUDIOSTREAM_SUCCESS) {
        OH_AudioRenderer_Release(renderer_);
        renderer_ = nullptr;
        errors_.fetch_add(1);
        return plugins::kErrHardwareError;
    }
    open_.store(true);
    return plugins::kOk;
}

void OhAudioSink::close() noexcept {
    if (renderer_ != nullptr) {
        OH_AudioRenderer_Stop(renderer_);
        OH_AudioRenderer_Release(renderer_);
        renderer_ = nullptr;
    }
    open_.store(false);
    queue_.clear();
}

plugins::Status OhAudioSink::write(const float* samples,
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

plugins::AudioDeviceStats OhAudioSink::stats() const noexcept {
    plugins::AudioDeviceStats s;
    s.frames_processed = played_.load();
    s.frames_dropped = queue_.dropped_frames();
    s.underruns = underruns_.load();
    s.device_errors = errors_.load();
    return s;
}

#endif // __OHOS__

} // namespace

// ---------------------------------------------------------------------------
// Availability + factories
// ---------------------------------------------------------------------------
bool ohaudio_available() noexcept {
#if defined(__OHOS__)
    return true;
#else
    return false;
#endif
}

std::string_view OhAudioSourceFactory::id() const noexcept { return "ohaudio"; }

std::string_view OhAudioSourceFactory::display_name() const noexcept {
    return "OpenHarmony OHAudio capture";
}

plugins::IAudioSource* OhAudioSourceFactory::create(
    plugins::AudioSourceConfig cfg) const {
#if defined(__OHOS__)
    return new OhAudioSource(std::move(cfg));
#else
    (void)cfg;
    return nullptr;
#endif
}

std::string_view OhAudioSinkFactory::id() const noexcept { return "ohaudio"; }

std::string_view OhAudioSinkFactory::display_name() const noexcept {
    return "OpenHarmony OHAudio playback";
}

plugins::IAudioSink* OhAudioSinkFactory::create(
    plugins::AudioSinkConfig cfg) const {
#if defined(__OHOS__)
    return new OhAudioSink(std::move(cfg));
#else
    (void)cfg;
    return nullptr;
#endif
}

} // namespace nimrtc::audio_device
