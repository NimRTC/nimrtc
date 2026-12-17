/**
 * @file alsa_device.hpp
 * @brief PRIVATE: the ALSA PCM device abstraction the alsa-direct backend drives.
 *
 * The embedded audio path is "open /dev/snd PCM, read or write interleaved
 * float frames at a fixed period size".  That logic (format negotiation,
 * period sizing, the ring buffer between the device thread and the host) is
 * worth unit-testing and is not Linux-specific in spirit, so it is written
 * against this small abstract interface and the libasound calls live behind
 * one Linux implementation:
 *
 *   - `alsa_pcm_linux.cpp`  the real libasound implementation
 *                           (snd_pcm_open / hw_params / readi / writei);
 *   - the synthetic device in the tests implements the same interface with
 *     an in-process buffer, so the backend is exercised on every CI leg --
 *                           including Windows, which has no ALSA at all.
 *
 * The interface is deliberately tiny: a device is opened once with a
 * direction and a format, and then it is a frame pump.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <nimrtc/plugins/audio_device.hpp>

namespace nimrtc::audio_device::detail {

/** What to open. */
struct AlsaPcmParams {
    /** The PCM device name ("default", "hw:1,0", ...).  Empty = "default". */
    std::string device;
    /** true = capture device (microphone), false = playback (speaker). */
    bool capture = true;
    /** The negotiated rate (0 = the device's default). */
    std::uint32_t sample_rate_hz = 48000;
    /** The negotiated channel count (0 = the device's default). */
    std::uint16_t channels = 1;
    /** The period size, in frames (0 = the device's default).  This is the
     *  granularity the device thread wakes up at -- the latency knob. */
    std::uint32_t period_frames = 480;
    /** The hardware buffer size, in frames (0 = periods * period_frames). */
    std::uint32_t buffer_frames = 0;
};

/**
 * @brief One opened ALSA PCM stream.
 *
 * Both directions are declared on one interface because a test device is
 * naturally a loopback: what `write()` stores, `read()` hands back.  A real
 * device only implements the direction it was opened for; the other one
 * returns 0.
 */
class AlsaPcmDevice {
  public:
    virtual ~AlsaPcmDevice() = default;

    /** The PCM name this session is bound to (post-negotiation). */
    virtual std::string name() const = 0;

    /** Interleaved float frames that can be read / written without blocking. */
    virtual std::size_t available_frames() const = 0;

    /** Read at most @p max_frames interleaved frames.  0 = nothing yet. */
    virtual std::size_t read(float* dst, std::size_t max_frames) = 0;

    /** Write at most @p frames interleaved frames.  0 = the buffer is full. */
    virtual std::size_t write(const float* src, std::size_t frames) = 0;

    /** Block until everything written has reached the device. */
    virtual void drain() = 0;

    /** The period size in force, in frames. */
    virtual std::size_t period_frames() const = 0;

    /** The hardware buffer size in force, in frames. */
    virtual std::size_t buffer_frames() const = 0;

    /** The sample rate the PCM actually granted. */
    virtual std::uint32_t sample_rate_hz() const = 0;

    /** The channel count the PCM actually granted. */
    virtual std::uint16_t channels() const = 0;

    /** Recover from an over/underrun.  A real device calls snd_pcm_prepare;
     *  a synthetic one has nothing to recover. */
    virtual void recover_overrun() = 0;
};

/** The opener signature: returns nullptr when the PCM cannot be opened. */
using AlsaPcmOpener = std::unique_ptr<AlsaPcmDevice> (*)(
    const AlsaPcmParams&) noexcept;

/**
 * @brief Open a real ALSA PCM.
 *
 * Returns nullptr when ALSA is not compiled in, the device does not exist,
 * or the parameters cannot be negotiated -- the caller turns that into
 * `kErrUnsupported` / `kErrHardwareError`.  Never throws.
 */
std::unique_ptr<AlsaPcmDevice> open_alsa_pcm(const AlsaPcmParams& p) noexcept;

/**
 * @brief Enumerate the ALSA PCM devices for one direction.
 *
 * Empty when ALSA is not compiled in or the sound server lists nothing.
 */
std::vector<plugins::AudioDevice> enumerate_alsa_pcm_devices(
    bool capture) noexcept;

/**
 * @brief The libasound version string, or empty when ALSA is not compiled in.
 */
std::string alsa_version() noexcept;

}  // namespace nimrtc::audio_device::detail
