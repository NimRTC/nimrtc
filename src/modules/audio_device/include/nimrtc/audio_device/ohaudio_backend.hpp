// modules/audio_device/include/nimrtc/audio_device/ohaudio_backend.hpp
// The OpenHarmony OHAudio capture + playback devices (v1.4.x Track C, C8).
//
// OHAudio is OpenHarmony's NDK audio API (sysroot/usr/include/ohaudio,
// libohaudio.so).  This header is compiled on every platform: without
// `__OHOS__` the factory's `create()` returns nullptr, which is the same
// honest "not available" shape the AAudio rows use.  On an OpenHarmony
// device the backend opens a renderer / capturer in the same
// `IAudioSource` / `IAudioSink` contract as the PortAudio and synthetic
// backends, so the engine never learns which one it got.
//
// Threading: OHAudio runs its own callback thread; the backend copies
// into the module's bounded ring buffer and never blocks the callback.

#ifndef NIMRTC_AUDIO_DEVICE_OHAUDIO_BACKEND_HPP
#define NIMRTC_AUDIO_DEVICE_OHAUDIO_BACKEND_HPP

#include <string_view>

#include <nimrtc/core/api_version.hpp>
#include <nimrtc/plugins/audio_sink.hpp>
#include <nimrtc/plugins/audio_source.hpp>

namespace nimrtc::audio_device {

/** The capture backend.  id() is "ohaudio". */
class NIMRTC_API_STABLE OhAudioSourceFactory final
    : public plugins::IAudioSourceFactory {
public:
    [[nodiscard]] std::string_view id() const noexcept override;
    [[nodiscard]] std::string_view display_name() const noexcept override;
    [[nodiscard]] plugins::IAudioSource* create(
        plugins::AudioSourceConfig cfg) const override;
};

/** The playback backend.  id() is "ohaudio". */
class NIMRTC_API_STABLE OhAudioSinkFactory final
    : public plugins::IAudioSinkFactory {
public:
    [[nodiscard]] std::string_view id() const noexcept override;
    [[nodiscard]] std::string_view display_name() const noexcept override;
    [[nodiscard]] plugins::IAudioSink* create(
        plugins::AudioSinkConfig cfg) const override;
};

/** True iff this build can actually open an OHAudio stream. */
[[nodiscard]] NIMRTC_API_STABLE bool ohaudio_available() noexcept;

} // namespace nimrtc::audio_device

#endif // NIMRTC_AUDIO_DEVICE_OHAUDIO_BACKEND_HPP
