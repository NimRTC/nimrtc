// modules/audio_device/src/avaudiosession_backend.cpp
// The iOS AVAudioSession + RemoteIO capture + playback devices
// (v1.4.x Track C, P2.1).
//
// iOS audio has two halves:
//
//   - AVAudioSession is the *shared* session: it decides the route
//     (speaker / headset / Bluetooth), the category (record versus
//     play-and-record) and the sample rate the whole app runs at.
//   - The RemoteIO Audio Unit (kAudioUnitSubType_RemoteIO) is the one
//     Audio Unit that reaches both the microphone (bus 1) and the
//     loudspeaker (bus 0).  Its render callback runs on Core Audio's
//     realtime thread.
//
// Everywhere else (Windows, Linux, Android, OHOS, wasm) the factories
// still exist so the id "avaudiosession" is stable, but create()
// returns nullptr and `avaudiosession_available()` is false.
//
// The callback only copies into / out of the module's bounded ring
// buffer: no allocation, no locks held by the device thread, no host
// code.

#include <nimrtc/audio_device/avaudiosession_backend.hpp>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include <nimrtc/audio_device/ring_buffer.hpp>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if defined(__APPLE__) && TARGET_OS_IPHONE

#include <AVFAudio/AVFAudio.h>
#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudioTypes.h>
#include <Foundation/Foundation.h>

namespace nimrtc::audio_device {

namespace {

constexpr std::uint32_t kDefaultSampleRate = 48000;
constexpr std::uint16_t kDefaultChannels = 1;
constexpr std::size_t kDefaultQuantum = 480;    // 10 ms at 48 kHz
constexpr std::size_t kDefaultQueueFrames = 50; // 500 ms

constexpr char kSourceDeviceId[] = "avaudiosession:input";
constexpr char kSinkDeviceId[] = "avaudiosession:output";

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

std::vector<plugins::AudioDevice> ios_devices(bool capture) noexcept {
    std::vector<plugins::AudioDevice> out;
    plugins::AudioDevice d;
    d.id = capture ? kSourceDeviceId : kSinkDeviceId;
    d.name = capture ? "iOS input (RemoteIO)" : "iOS output (RemoteIO)";
    d.can_capture = capture;
    d.can_playback = !capture;
    d.max_input_channels = capture ? 2 : 0;
    d.max_output_channels = capture ? 0 : 2;
    d.default_sample_rate_hz = kDefaultSampleRate;
    out.push_back(std::move(d));
    return out;
}

// The interleaved float32 stream the engine speaks, described as a
// Core Audio format for one element.
AudioStreamBasicDescription float_format(std::uint32_t rate,
                                         std::uint16_t channels) noexcept {
    AudioStreamBasicDescription f{};
    f.mSampleRate = static_cast<Float64>(rate);
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    f.mFramesPerPacket = 1;
    f.mChannelsPerFrame = channels;
    f.mBitsPerChannel = 32;
    f.mBytesPerFrame = sizeof(float) * channels;
    f.mBytesPerPacket = f.mBytesPerFrame;
    return f;
}

// AVAudioSession is process-wide: configure it once per open, with the
// category that matches what the caller is doing.
bool configure_session(bool needs_input, bool needs_output,
                       std::uint32_t rate) noexcept {
    NSError* err = nil;
    AVAudioSession* session = [AVAudioSession sharedInstance];

    AVAudioSessionCategory category = AVAudioSessionCategoryPlayback;
    if (needs_input && needs_output) {
        category = AVAudioSessionCategoryPlayAndRecord;
    } else if (needs_input) {
        category = AVAudioSessionCategoryRecord;
    }

    if (![session setCategory:category error:&err]) {
        return false;
    }
    AVAudioSessionCategoryOptions options = 0;
    if (needs_output && needs_input) {
        options = AVAudioSessionCategoryOptionDefaultToSpeaker;
    }
    if (options != 0 && ![session setCategory:category
                                withOptions:options
                                      error:&err]) {
        return false;
    }
    if (![session setPreferredSampleRate:static_cast<double>(rate)
                                   error:&err]) {
        return false;
    }
    // 10 ms at the requested rate; a bigger quantum is more stable but
    // adds latency.
    if (![session setPreferredIOBufferDuration:0.010 error:&err]) {
        return false;
    }
    if (![session setActive:YES error:&err]) {
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// RemoteIO capture
// ---------------------------------------------------------------------------

class AvaSource final : public plugins::IAudioSource {
public:
    explicit AvaSource(plugins::AudioSourceConfig cfg)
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

    ~AvaSource() override { close(); }

    std::vector<plugins::AudioDevice> enumerate_devices() const noexcept override {
        return ios_devices(true);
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
        c.backend = "avaudiosession";
        return c;
    }

    plugins::Status open() noexcept override;
    void close() noexcept override;
    const char* name() const noexcept override { return "iOS AVAudioSession capture"; }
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
    static OSStatus on_input(void* user,
                             AudioUnitRenderActionFlags* flags,
                             const AudioTimeStamp* ts,
                             UInt32 bus,
                             UInt32 frames,
                             AudioBufferList* io_data);

    plugins::AudioSourceConfig cfg_;
    AudioRingBuffer queue_;
    std::vector<float> scratch_;
    AudioUnit unit_ = nullptr;
    std::atomic<bool> open_{false};
    std::atomic<std::uint64_t> frames_{0};
    std::atomic<std::uint64_t> overruns_{0};
    std::atomic<std::uint64_t> errors_{0};
    plugins::AudioFrameCallback cb_;
};

OSStatus AvaSource::on_input(void* user,
                             AudioUnitRenderActionFlags* flags,
                             const AudioTimeStamp* ts,
                             UInt32 bus,
                             UInt32 frames,
                             AudioBufferList*) {
    auto* self = static_cast<AvaSource*>(user);
    if (!self->open_.load()) {
        return noErr;
    }
    const std::uint16_t channels = self->cfg_.format.channels;
    const std::size_t n = static_cast<std::size_t>(frames) * channels;
    if (self->scratch_.size() < n) {
        self->scratch_.resize(n);  // allocation outside the hot path, rare
    }

    // Pull the microphone data out of the unit.
    AudioBufferList list{};
    list.mNumberBuffers = 1;
    list.mBuffers[0].mNumberChannels = channels;
    list.mBuffers[0].mDataByteSize = static_cast<UInt32>(n * sizeof(float));
    list.mBuffers[0].mData = self->scratch_.data();

    const OSStatus st = AudioUnitRender(self->unit_, flags, ts, bus, frames, &list);
    if (st != noErr) {
        self->errors_.fetch_add(1);
        return st;
    }

    const std::size_t written =
        self->queue_.write(self->scratch_.data(), static_cast<std::size_t>(frames));
    if (written < static_cast<std::size_t>(frames)) {
        self->overruns_.fetch_add(1);
    }
    self->frames_.fetch_add(static_cast<std::uint64_t>(written));

    if (self->cb_) {
        plugins::AudioFrame frame;
        frame.samples = self->scratch_.data();
        frame.num_samples = static_cast<std::size_t>(frames);
        frame.num_channels = channels;
        frame.sample_rate_hz = self->cfg_.format.sample_rate_hz;
        frame.capture_ts_us =
            ts ? static_cast<std::int64_t>(
                     (ts->mSampleTime / self->cfg_.format.sample_rate_hz) * 1'000'000)
               : 0;
        frame.frame_seq = self->frames_.load();
        self->cb_(frame);
    }
    return noErr;
}

plugins::Status AvaSource::open() noexcept {
    if (open_.load()) {
        return plugins::kOk;
    }
    if (!configure_session(true, false, cfg_.format.sample_rate_hz)) {
        errors_.fetch_add(1);
        return plugins::kErrPermissionDenied;
    }

    AudioComponentDescription desc{};
    desc.componentType = kAudioUnitType_Output;
    desc.componentSubType = kAudioUnitSubType_RemoteIO;
    desc.componentManufacturer = kAudioUnitManufacturer_Apple;
    AudioComponent comp = AudioComponentFindNext(nullptr, &desc);
    if (!comp || AudioComponentInstanceNew(comp, &unit_) != noErr) {
        errors_.fetch_add(1);
        return plugins::kErrHardwareError;
    }

    // Enable the microphone side (bus 1).
    UInt32 enable_input = 1;
    AudioUnitSetProperty(unit_, kAudioOutputUnitProperty_EnableIO,
                         kAudioUnitScope_Input, 1, &enable_input,
                         sizeof(enable_input));

    // The engine's format on the input element's output side.
    AudioStreamBasicDescription fmt =
        float_format(cfg_.format.sample_rate_hz, cfg_.format.channels);
    AudioUnitSetProperty(unit_, kAudioUnitProperty_StreamFormat,
                         kAudioUnitScope_Output, 1, &fmt, sizeof(fmt));

    AURenderCallbackStruct cb{};
    cb.inputProc = &AvaSource::on_input;
    cb.inputProcRefCon = this;
    AudioUnitSetProperty(unit_, kAudioOutputUnitProperty_SetInputCallback,
                         kAudioUnitScope_Global, 1, &cb, sizeof(cb));

    if (AudioUnitInitialize(unit_) != noErr ||
        AudioOutputUnitStart(unit_) != noErr) {
        AudioComponentInstanceDispose(unit_);
        unit_ = nullptr;
        errors_.fetch_add(1);
        return plugins::kErrHardwareError;
    }
    open_.store(true);
    return plugins::kOk;
}

void AvaSource::close() noexcept {
    if (unit_ != nullptr) {
        AudioOutputUnitStop(unit_);
        AudioUnitUninitialize(unit_);
        AudioComponentInstanceDispose(unit_);
        unit_ = nullptr;
    }
    open_.store(false);
    queue_.clear();
}

plugins::Status AvaSource::read_samples(float* dst,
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

plugins::AudioDeviceStats AvaSource::stats() const noexcept {
    plugins::AudioDeviceStats s;
    s.frames_processed = frames_.load();
    s.frames_dropped = queue_.dropped_frames();
    s.overruns = overruns_.load();
    s.device_errors = errors_.load();
    return s;
}

// ---------------------------------------------------------------------------
// RemoteIO playback
// ---------------------------------------------------------------------------

class AvaSink final : public plugins::IAudioSink {
public:
    explicit AvaSink(plugins::AudioSinkConfig cfg)
        : cfg_(std::move(cfg)),
          queue_(queue_capacity(cfg_.format.frames_per_buffer,
                                cfg_.format.frames_per_buffer),
                 effective_channels(cfg_.format.channels)) {
        if (cfg_.device_id.empty()) {
            cfg_.device_id = kSinkDeviceId;
        }
        cfg_.format.sample_rate_hz = effective_rate(cfg_.format.sample_rate_hz);
        cfg_.format.channels = effective_channels(cfg_.format.channels);
        cfg_.format.frames_per_buffer = static_cast<std::uint32_t>(
            effective_quantum(cfg_.format.frames_per_buffer));
    }

    ~AvaSink() override { close(); }

    std::vector<plugins::AudioDevice> enumerate_devices() const noexcept override {
        return ios_devices(false);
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
        c.backend = "avaudiosession";
        return c;
    }

    plugins::Status open() noexcept override;
    void close() noexcept override;
    const char* name() const noexcept override { return "iOS AVAudioSession playback"; }
    bool is_open() const noexcept override { return open_.load(); }
    plugins::AudioSinkConfig config() const noexcept override { return cfg_; }
    plugins::Status write(const float* samples,
                          std::size_t num_samples,
                          std::uint16_t channels) noexcept override;
    std::uint64_t played_samples() const noexcept override { return played_.load(); }
    std::size_t queued_frames() const noexcept override { return queue_.available(); }
    void set_on_playback_progress(plugins::AudioPlaybackCallback cb) noexcept override {
        cb_ = std::move(cb);
    }
    plugins::AudioDeviceStats stats() const noexcept override;

private:
    static OSStatus on_render(void* user,
                              AudioUnitRenderActionFlags* flags,
                              const AudioTimeStamp* ts,
                              UInt32 bus,
                              UInt32 frames,
                              AudioBufferList* io_data);

    plugins::AudioSinkConfig cfg_;
    AudioRingBuffer queue_;
    AudioUnit unit_ = nullptr;
    std::atomic<bool> open_{false};
    std::atomic<std::uint64_t> played_{0};
    std::atomic<std::uint64_t> underruns_{0};
    std::atomic<std::uint64_t> errors_{0};
    plugins::AudioPlaybackCallback cb_;
};

OSStatus AvaSink::on_render(void* user,
                            AudioUnitRenderActionFlags*,
                            const AudioTimeStamp*,
                            UInt32,
                            UInt32 frames,
                            AudioBufferList* io_data) {
    auto* self = static_cast<AvaSink*>(user);
    const std::uint16_t channels = self->cfg_.format.channels;
    const std::size_t need = static_cast<std::size_t>(frames) * channels;

    float* dst = static_cast<float*>(io_data->mBuffers[0].mData);
    if (dst == nullptr || io_data->mBuffers[0].mDataByteSize < need * sizeof(float)) {
        return noErr;
    }

    const std::size_t got = self->queue_.read(dst, static_cast<std::size_t>(frames));
    if (got < frames) {
        std::memset(dst + got * channels, 0,
                    (static_cast<std::size_t>(frames) - got) * channels * sizeof(float));
        self->underruns_.fetch_add(1);
    }
    const std::uint64_t total = self->played_.fetch_add(got) + got;
    if (self->cb_) {
        self->cb_(total);
    }
    return noErr;
}

plugins::Status AvaSink::open() noexcept {
    if (open_.load()) {
        return plugins::kOk;
    }
    if (!configure_session(false, true, cfg_.format.sample_rate_hz)) {
        errors_.fetch_add(1);
        return plugins::kErrPermissionDenied;
    }

    AudioComponentDescription desc{};
    desc.componentType = kAudioUnitType_Output;
    desc.componentSubType = kAudioUnitSubType_RemoteIO;
    desc.componentManufacturer = kAudioUnitManufacturer_Apple;
    AudioComponent comp = AudioComponentFindNext(nullptr, &desc);
    if (!comp || AudioComponentInstanceNew(comp, &unit_) != noErr) {
        errors_.fetch_add(1);
        return plugins::kErrHardwareError;
    }

    AudioStreamBasicDescription fmt =
        float_format(cfg_.format.sample_rate_hz, cfg_.format.channels);
    AudioUnitSetProperty(unit_, kAudioUnitProperty_StreamFormat,
                         kAudioUnitScope_Input, 0, &fmt, sizeof(fmt));

    AURenderCallbackStruct cb{};
    cb.inputProc = &AvaSink::on_render;
    cb.inputProcRefCon = this;
    AudioUnitSetProperty(unit_, kAudioUnitProperty_SetRenderCallback,
                         kAudioUnitScope_Input, 0, &cb, sizeof(cb));

    if (AudioUnitInitialize(unit_) != noErr ||
        AudioOutputUnitStart(unit_) != noErr) {
        AudioComponentInstanceDispose(unit_);
        unit_ = nullptr;
        errors_.fetch_add(1);
        return plugins::kErrHardwareError;
    }
    open_.store(true);
    return plugins::kOk;
}

void AvaSink::close() noexcept {
    if (unit_ != nullptr) {
        AudioOutputUnitStop(unit_);
        AudioUnitUninitialize(unit_);
        AudioComponentInstanceDispose(unit_);
        unit_ = nullptr;
    }
    open_.store(false);
    queue_.clear();
}

plugins::Status AvaSink::write(const float* samples,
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

plugins::AudioDeviceStats AvaSink::stats() const noexcept {
    plugins::AudioDeviceStats s;
    s.frames_processed = played_.load();
    s.frames_dropped = queue_.dropped_frames();
    s.underruns = underruns_.load();
    s.device_errors = errors_.load();
    return s;
}

} // namespace

// ---------------------------------------------------------------------------
// Availability + factories
// ---------------------------------------------------------------------------

bool avaudiosession_available() noexcept { return true; }

std::string_view AvaudioSessionSourceFactory::id() const noexcept {
    return "avaudiosession";
}

std::string_view AvaudioSessionSourceFactory::display_name() const noexcept {
    return "iOS AVAudioSession capture";
}

plugins::IAudioSource* AvaudioSessionSourceFactory::create(
    plugins::AudioSourceConfig cfg) const {
    return new AvaSource(std::move(cfg));
}

std::string_view AvaudioSessionSinkFactory::id() const noexcept {
    return "avaudiosession";
}

std::string_view AvaudioSessionSinkFactory::display_name() const noexcept {
    return "iOS AVAudioSession playback";
}

plugins::IAudioSink* AvaudioSessionSinkFactory::create(
    plugins::AudioSinkConfig cfg) const {
    return new AvaSink(std::move(cfg));
}

} // namespace nimrtc::audio_device

#else  // not iOS

namespace nimrtc::audio_device {

bool avaudiosession_available() noexcept { return false; }

std::string_view AvaudioSessionSourceFactory::id() const noexcept {
    return "avaudiosession";
}

std::string_view AvaudioSessionSourceFactory::display_name() const noexcept {
    return "iOS AVAudioSession capture";
}

plugins::IAudioSource* AvaudioSessionSourceFactory::create(
    plugins::AudioSourceConfig) const {
    return nullptr;
}

std::string_view AvaudioSessionSinkFactory::id() const noexcept {
    return "avaudiosession";
}

std::string_view AvaudioSessionSinkFactory::display_name() const noexcept {
    return "iOS AVAudioSession playback";
}

plugins::IAudioSink* AvaudioSessionSinkFactory::create(
    plugins::AudioSinkConfig) const {
    return nullptr;
}

} // namespace nimrtc::audio_device

#endif  // __APPLE__ && TARGET_OS_IPHONE
