/**
 * @file alsa_direct_internal.hpp
 * @brief PRIVATE: construct the direct-ALSA devices over a caller-chosen PCM.
 *
 * The public factories always open a real ALSA PCM.  The unit tests need the
 * same device logic driven by a synthetic PCM, so the opener is a parameter
 * here instead of a constant.
 *
 * Nothing outside this module's own tests is expected to include it.
 */

#pragma once

#include <memory>

#include <nimrtc/plugins/audio_sink.hpp>
#include <nimrtc/plugins/audio_source.hpp>

#include "alsa_device.hpp"

namespace nimrtc::audio_device::detail {

/**
 * @brief The pull-path driver of the `alsa-direct` devices.
 *
 * `IAudioSink::write()` only queues what the PCM cannot take yet; this
 * seam is what moves a queued period into the PCM.  A real host runs it on
 * its own thread (or in `start_realtime`), a test calls it explicitly so
 * every step is deterministic.
 */
class AlsaPumpable {
public:
    virtual ~AlsaPumpable() = default;

    /** Move one period from the queue to the PCM.
     *  @return kOk when a period was written; `kErrNotReady` when the PCM
     *          has no room; `kErrClosed` when the device is not open. */
    virtual plugins::Status pump() noexcept = 0;

    /** The PCM in use, or nullptr when not open (for the tests). */
    virtual const AlsaPcmDevice* pcm() const noexcept = 0;
};

/** Build a capture device whose PCM comes from @p opener. */
std::unique_ptr<plugins::IAudioSource> make_alsa_source_with_opener(
    plugins::AudioSourceConfig cfg, AlsaPcmOpener opener);

/** Build a playback device whose PCM comes from @p opener. */
std::unique_ptr<plugins::IAudioSink> make_alsa_sink_with_opener(
    plugins::AudioSinkConfig cfg, AlsaPcmOpener opener);

}  // namespace nimrtc::audio_device::detail
