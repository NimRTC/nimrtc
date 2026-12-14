// modules/audio_device/include/nimrtc/audio_device/avaudiosession_backend.hpp
// The iOS AVAudioSession + RemoteIO capture + playback devices
// (v1.4.x Track C, P2.1).
//
// iOS has no PortAudio host API in this tree: upstream PortAudio's APPLE
// branch is the macOS Core Audio HAL, which the iOS SDK does not expose.
// So on iOS the real audio I/O is AVAudioSession (the shared session that
// picks the route and the category) plus the RemoteIO Audio Unit
// (kAudioUnitSubType_RemoteIO), which is the one unit that reaches both
// the microphone and the loudspeaker.
//
// This header is compiled on every platform: without iOS the factory's
// `create()` returns nullptr and `avaudiosession_available()` is false,
// the same honest "not available" shape the AAudio / OHAudio rows use.
// On iOS the backend opens the session and the unit and runs in the same
// `IAudioSource` / `IAudioSink` contract as every other backend, so the
// engine never learns which one it got.
//
// Threading: the RemoteIO render callback runs on Core Audio's own
// realtime thread; the backend copies into / out of the module's bounded
// ring buffer and never blocks or allocates in the callback.

#ifndef NIMRTC_AUDIO_DEVICE_AVAUDIOSESSION_BACKEND_HPP
#define NIMRTC_AUDIO_DEVICE_AVAUDIOSESSION_BACKEND_HPP

#include <string_view>

#include <nimrtc/core/api_version.hpp>
#include <nimrtc/plugins/audio_sink.hpp>
#include <nimrtc/plugins/audio_source.hpp>

namespace nimrtc::audio_device {

/** The capture backend.  id() is "avaudiosession". */
class NIMRTC_API_STABLE AvaudioSessionSourceFactory final
    : public plugins::IAudioSourceFactory {
public:
    [[nodiscard]] std::string_view id() const noexcept override;
    [[nodiscard]] std::string_view display_name() const noexcept override;
    [[nodiscard]] plugins::IAudioSource* create(
        plugins::AudioSourceConfig cfg) const override;
};

/** The playback backend.  id() is "avaudiosession". */
class NIMRTC_API_STABLE AvaudioSessionSinkFactory final
    : public plugins::IAudioSinkFactory {
public:
    [[nodiscard]] std::string_view id() const noexcept override;
    [[nodiscard]] std::string_view display_name() const noexcept override;
    [[nodiscard]] plugins::IAudioSink* create(
        plugins::AudioSinkConfig cfg) const override;
};

/** True iff this build can actually open an AVAudioSession stream. */
[[nodiscard]] NIMRTC_API_STABLE bool avaudiosession_available() noexcept;

} // namespace nimrtc::audio_device

#endif // NIMRTC_AUDIO_DEVICE_AVAUDIOSESSION_BACKEND_HPP
