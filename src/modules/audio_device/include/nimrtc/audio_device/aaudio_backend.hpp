// modules/audio_device/include/nimrtc/audio_device/aaudio_backend.hpp
// The Android AAudio capture + playback devices (v1.4.x Track C, C7).
//
// AAudio is the NDK's low-latency audio API (Android 8.0 / API 26 and
// later).  This header is compiled on every platform: without
// `__ANDROID__` the factory's `create()` returns nullptr, which is the
// same honest "not available" shape the video HwBackend rows use.  On an
// Android device the backend opens a stream in the same
// `IAudioSource` / `IAudioSink` contract as the PortAudio and synthetic
// backends, so the engine never learns which one it got.
//
// Threading: AAudio runs its own callback thread; the backend copies
// into the module's bounded ring buffer and never blocks the callback.

#ifndef NIMRTC_AUDIO_DEVICE_AAUDIO_BACKEND_HPP
#define NIMRTC_AUDIO_DEVICE_AAUDIO_BACKEND_HPP

#include <string_view>

#include <nimrtc/plugins/audio_sink.hpp>
#include <nimrtc/plugins/audio_source.hpp>

namespace nimrtc::audio_device {

/** The capture backend.  id() is "aaudio".
 *  Stability classification: NIMRTC_API_STABLE. */
class AaudioSourceFactory final : public plugins::IAudioSourceFactory {
public:
    [[nodiscard]] std::string_view id() const noexcept override;
    [[nodiscard]] std::string_view display_name() const noexcept override;
    [[nodiscard]] plugins::IAudioSource* create(
        plugins::AudioSourceConfig cfg) const override;
};

/** The playback backend.  id() is "aaudio".
 *  Stability classification: NIMRTC_API_STABLE. */
class AaudioSinkFactory final : public plugins::IAudioSinkFactory {
public:
    [[nodiscard]] std::string_view id() const noexcept override;
    [[nodiscard]] std::string_view display_name() const noexcept override;
    [[nodiscard]] plugins::IAudioSink* create(
        plugins::AudioSinkConfig cfg) const override;
};

/** True iff this build can actually open an AAudio stream.
 *  Stability classification: NIMRTC_API_STABLE. */
[[nodiscard]] bool aaudio_available() noexcept;

} // namespace nimrtc::audio_device

#endif // NIMRTC_AUDIO_DEVICE_AAUDIO_BACKEND_HPP
