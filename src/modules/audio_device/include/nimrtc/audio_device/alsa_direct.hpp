/**
 * @file nimrtc/audio_device/alsa_direct.hpp
 * @brief The direct ALSA audio backend (`alsa-direct`) for embedded Linux.
 *
 * On an embedded SoC the audio path is usually an I2S codec exposed as a
 * plain ALSA PCM node ("hw:0,0"), with no desktop sound server in front of
 * it.  The PortAudio backend already reaches ALSA on Linux, but only after
 * pulling in PortAudio's whole host-API layer and its runtime probing --
 * which a minimal rootfs often cannot afford.  This backend talks to
 * libasound directly, so the embedded path is one small dependency.
 *
 * ## Configuration
 *
 * The sample rate, channel count and period size are the fields of
 * `plugins::AudioDeviceFormat` the host already passes in
 * `AudioSourceConfig` / `AudioSinkConfig`:
 *
 *   - `sample_rate_hz`     the I2S clock (typically 48 000 or 16 000)
 *   - `channels`           1 = mono microphone, 2 = stereo line in/out
 *   - `frames_per_buffer` the period size -- the latency knob.  A 10 ms
 *                         period at 48 kHz is 480 frames; 128 frames is
 *                         a low-latency tuning.
 *
 * `queue_frames` bounds the ring buffer between the ALSA thread and the
 * host, exactly as it does for the other backends.
 *
 * ## Availability
 *
 * The libasound half is **only compiled when the ALSA development headers
 * are present** (`NIMRTC_HAS_ALSA`, probed by CMake).  Without them the
 * factories still exist -- so the id "alsa-direct" is stable in the
 * header -- but `alsa_direct_available()` is false, `open()` reports
 * `kErrUnsupported`, and nothing is registered.  A build with no ALSA
 * therefore keeps working exactly as before.
 *
 * The device objects themselves are compiled on every platform: the
 * libasound calls live behind a private `detail::AlsaPcmDevice` interface
 * (see the module's `src/alsa_device.hpp`), so the backend's queueing and
 * format handling are unit-tested on a CI machine with no sound card --
 * exactly the way `video_codec_v4l2m2m` is tested.
 *
 * The default backend is unchanged: nothing here is chosen implicitly.
 *
 * @note Embodied-AI P1.  Embedded Linux audio.
 */

#pragma once

// Stability classification: NIMRTC_API_STABLE (visual marker;
// see ADR-015 / docs/plan/v0.13-plan.md).
#include <nimrtc/core/api_version.hpp>

#include <string>
#include <string_view>

#include <nimrtc/plugins/audio_sink.hpp>
#include <nimrtc/plugins/audio_source.hpp>

namespace nimrtc::audio_device {

/** The ALSA PCM device id prefix: "alsa-direct:<pcm name>". */
inline constexpr NIMRTC_API_STABLE std::string_view kAlsaDirectIdPrefix = "alsa-direct";

/**
 * @brief Whether this build has the ALSA backend compiled in.
 *
 * `false` when the ALSA development headers were not found at configure
 * time.  The other backends are unaffected.
 */
[[nodiscard]] NIMRTC_API_STABLE bool alsa_direct_available() noexcept;

/** The libasound version string, or empty when ALSA is not compiled in. */
[[nodiscard]] NIMRTC_API_STABLE std::string alsa_direct_version() noexcept;

/** The capture backend.  id() is "alsa-direct". */
class NIMRTC_API_STABLE AlsaDirectSourceFactory final
    : public plugins::IAudioSourceFactory {
public:
    [[nodiscard]] std::string_view id() const noexcept override {
        return "alsa-direct";
    }

    [[nodiscard]] std::string_view display_name() const noexcept override {
        return "Direct ALSA capture device (I2S microphone, embedded Linux)";
    }

    /** nullptr when ALSA is not compiled in. */
    [[nodiscard]] plugins::IAudioSource* create(
        plugins::AudioSourceConfig cfg) const override;
};

/** The playback backend.  id() is "alsa-direct". */
class NIMRTC_API_STABLE AlsaDirectSinkFactory final
    : public plugins::IAudioSinkFactory {
public:
    [[nodiscard]] std::string_view id() const noexcept override {
        return "alsa-direct";
    }

    [[nodiscard]] std::string_view display_name() const noexcept override {
        return "Direct ALSA playback device (I2S speaker, embedded Linux)";
    }

    /** nullptr when ALSA is not compiled in. */
    [[nodiscard]] plugins::IAudioSink* create(
        plugins::AudioSinkConfig cfg) const override;
};

} // namespace nimrtc::audio_device
