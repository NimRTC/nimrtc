/**
 * @file alsa_pcm_linux.cpp
 * @brief The libasound PCM implementation (Linux) and the portable stubs.
 *
 * ## What an ALSA PCM is
 *
 * On embedded Linux the I2S codec shows up as a PCM node ("default",
 * "hw:0,0", "plughw:1,0").  Opening it with a direction and a hardware
 * parameter set gives a stream that is read (capture) or written
 * (playback) in periods: the device wakes the caller every
 * `period_size` frames, which is exactly the latency knob the embedded
 * path cares about.
 *
 * ## The flow
 *
 * snd_pcm_open -> snd_pcm_hw_params (access / format / channels / rate /
 * period size / buffer size) -> snd_pcm_start (capture) -> readi / writei
 * per period -> snd_pcm_drain on close.
 *
 * FLOAT_LE is negotiated first: the engine's PCM contract is float, so a
 * device that supports it needs no conversion.  When the device refuses
 * float the stream still opens in S16_LE and the frames are converted in
 * this file -- the same honest fallback the OHAudio backend makes.
 *
 * ## Portability
 *
 * On a non-Linux host, or a Linux build without the ALSA development
 * headers, every entry point still exists, but the opener returns
 * nullptr and the enumeration is empty -- the module compiles everywhere
 * and the factory's `open()` reports `kErrUnsupported` (the documented
 * availability semantics).
 */

#include "alsa_device.hpp"

#if defined(__linux__) && NIMRTC_HAS_ALSA

#include <alsa/asoundlib.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <nimrtc/audio_device/alsa_direct.hpp>

namespace nimrtc::audio_device::detail {
namespace {

/** The format the stream was negotiated in. */
enum class PcmFormat { kFloat, kS16 };

constexpr std::uint32_t kFallbackRate = 48000;
constexpr std::uint16_t kFallbackChannels = 1;
constexpr unsigned kFallbackPeriod = 480;
constexpr unsigned kPeriodsPerBuffer = 4;

/**
 * @brief The libasound PCM stream.
 *
 * All the calls are non-blocking at the PCM level: the device objects above
 * this one drive the pump (`available()` then `read()` / `write()`), so a
 * blocking call here would double-buffer for no reason.
 */
class AlsaPcm final : public AlsaPcmDevice {
  public:
    AlsaPcm(snd_pcm_t* pcm, AlsaPcmParams params, PcmFormat format,
            std::size_t period, std::size_t buffer)
        : pcm_(pcm),
          params_(std::move(params)),
          format_(format),
          channels_(params_.channels == 0 ? kFallbackChannels : params_.channels),
          period_(period),
          buffer_(buffer) {}

    ~AlsaPcm() override {
        if (pcm_ != nullptr) {
            if (!params_.capture) {
                snd_pcm_drain(pcm_);
            }
            snd_pcm_close(pcm_);
        }
    }

    std::string name() const override { return params_.device; }

    std::size_t available_frames() const override {
        if (pcm_ == nullptr) {
            return 0;
        }
        const snd_pcm_sframes_t avail = snd_pcm_avail_update(pcm_);
        if (avail < 0) {
            return 0;
        }
        return static_cast<std::size_t>(avail);
    }

    std::size_t read(float* dst, std::size_t max_frames) override {
        if (pcm_ == nullptr || dst == nullptr || max_frames == 0) {
            return 0;
        }
        if (format_ == PcmFormat::kFloat) {
            const snd_pcm_sframes_t got =
                snd_pcm_readi(pcm_, dst, static_cast<snd_pcm_uframes_t>(max_frames));
            return got > 0 ? static_cast<std::size_t>(got) : 0;
        }

        // S16_LE: read into the int16 scratch, convert to float.
        ensure_s16_scratch(max_frames);
        const snd_pcm_sframes_t got = snd_pcm_readi(
            pcm_, s16_.data(), static_cast<snd_pcm_uframes_t>(max_frames));
        if (got <= 0) {
            return 0;
        }
        const std::size_t samples = static_cast<std::size_t>(got) * channels_;
        for (std::size_t i = 0; i < samples; ++i) {
            dst[i] = static_cast<float>(s16_[i]) / 32768.0f;
        }
        return static_cast<std::size_t>(got);
    }

    std::size_t write(const float* src, std::size_t frames) override {
        if (pcm_ == nullptr || src == nullptr || frames == 0) {
            return 0;
        }
        if (format_ == PcmFormat::kFloat) {
            const snd_pcm_sframes_t put =
                snd_pcm_writei(pcm_, src, static_cast<snd_pcm_uframes_t>(frames));
            return put > 0 ? static_cast<std::size_t>(put) : 0;
        }

        ensure_s16_scratch(frames);
        const std::size_t samples = frames * channels_;
        for (std::size_t i = 0; i < samples; ++i) {
            const float v = std::clamp(src[i], -1.0f, 1.0f);
            s16_[i] = static_cast<std::int16_t>(v * 32767.0f);
        }
        const snd_pcm_sframes_t put =
            snd_pcm_writei(pcm_, s16_.data(), static_cast<snd_pcm_uframes_t>(frames));
        return put > 0 ? static_cast<std::size_t>(put) : 0;
    }

    void drain() override {
        if (pcm_ != nullptr) {
            snd_pcm_drain(pcm_);
        }
    }

    std::size_t period_frames() const override { return period_; }

    std::size_t buffer_frames() const override { return buffer_; }

    std::uint32_t sample_rate_hz() const override { return params_.sample_rate_hz; }

    std::uint16_t channels() const override { return channels_; }

    void recover_overrun() override {
        if (pcm_ != nullptr) {
            snd_pcm_prepare(pcm_);
        }
    }

  private:
    void ensure_s16_scratch(std::size_t frames) {
        const std::size_t need = frames * channels_;
        if (s16_.size() < need) {
            s16_.assign(need, 0);
        }
    }

    snd_pcm_t* pcm_ = nullptr;
    AlsaPcmParams params_;
    PcmFormat format_ = PcmFormat::kFloat;
    std::uint16_t channels_ = 1;
    std::size_t period_ = kFallbackPeriod;
    std::size_t buffer_ = kFallbackPeriod * kPeriodsPerBuffer;
    std::vector<std::int16_t> s16_;
};

/** Negotiate the hardware parameters, and report the format that was granted. */
PcmFormat configure(snd_pcm_t* pcm, AlsaPcmParams& p, std::size_t& period,
                    std::size_t& buffer) noexcept {
    snd_pcm_hw_params_t* hw = nullptr;
    if (snd_pcm_hw_params_malloc(&hw) < 0) {
        return PcmFormat::kFloat;
    }
    struct HwGuard {
        snd_pcm_hw_params_t* hw;
        ~HwGuard() { snd_pcm_hw_params_free(hw); }
    } guard {hw};

    if (snd_pcm_hw_params_any(pcm, hw) < 0) {
        return PcmFormat::kFloat;
    }
    if (snd_pcm_hw_params_set_access(pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED) < 0) {
        return PcmFormat::kFloat;
    }

    // Float first: the engine's PCM contract, so no conversion is needed.
    PcmFormat format = PcmFormat::kS16;
    if (snd_pcm_hw_params_set_format(pcm, hw, SND_PCM_FORMAT_FLOAT_LE) == 0) {
        format = PcmFormat::kFloat;
    } else if (snd_pcm_hw_params_set_format(pcm, hw, SND_PCM_FORMAT_S16_LE) < 0) {
        return PcmFormat::kFloat;
    }

    const unsigned channels = p.channels == 0 ? kFallbackChannels : p.channels;
    if (snd_pcm_hw_params_set_channels(pcm, hw, channels) < 0) {
        return format;
    }
    p.channels = static_cast<std::uint16_t>(channels);

    unsigned rate = p.sample_rate_hz == 0 ? kFallbackRate : p.sample_rate_hz;
    if (snd_pcm_hw_params_set_rate_near(pcm, hw, &rate, nullptr) < 0) {
        return format;
    }
    p.sample_rate_hz = rate;

    snd_pcm_uframes_t period_size =
        p.period_frames == 0 ? kFallbackPeriod : p.period_frames;
    if (snd_pcm_hw_params_set_period_size_near(pcm, hw, &period_size, nullptr) < 0) {
        return format;
    }
    snd_pcm_uframes_t buffer_size = p.buffer_frames == 0
        ? period_size * kPeriodsPerBuffer
        : p.buffer_frames;
    if (snd_pcm_hw_params_set_buffer_size_near(pcm, hw, &buffer_size) < 0) {
        return format;
    }

    if (snd_pcm_hw_params(pcm, hw) < 0) {
        return format;
    }

    period = static_cast<std::size_t>(period_size);
    buffer = static_cast<std::size_t>(buffer_size);
    p.period_frames = static_cast<std::uint32_t>(period_size);
    p.buffer_frames = static_cast<std::uint32_t>(buffer_size);
    return format;
}

}  // namespace

std::unique_ptr<AlsaPcmDevice> open_alsa_pcm(const AlsaPcmParams& params) noexcept {
    AlsaPcmParams p = params;
    if (p.device.empty()) {
        p.device = "default";
    }

    snd_pcm_t* pcm = nullptr;
    const int opened = snd_pcm_open(
        &pcm, p.device.c_str(),
        p.capture ? SND_PCM_STREAM_CAPTURE : SND_PCM_STREAM_PLAYBACK,
        SND_PCM_NONBLOCK);
    if (opened < 0 || pcm == nullptr) {
        return nullptr;
    }

    std::size_t period = kFallbackPeriod;
    std::size_t buffer = kFallbackPeriod * kPeriodsPerBuffer;
    const PcmFormat format = configure(pcm, p, period, buffer);

    if (p.capture) {
        // A capture stream must be started before the first read.
        snd_pcm_start(pcm);
    }
    // A playback stream starts on the first write.

    return std::make_unique<AlsaPcm>(pcm, p, format, period, buffer);
}

std::vector<plugins::AudioDevice> enumerate_alsa_pcm_devices(bool capture) noexcept {
    std::vector<plugins::AudioDevice> out;

    // The "hints" list is what aplay/arecord show: every PCM name the
    // sound server and the kernel expose, each with its direction.
    void** hints = nullptr;
    if (snd_device_name_hint(-1, "pcm", &hints) < 0 || hints == nullptr) {
        return out;
    }

    for (void** hint = hints; *hint != nullptr; ++hint) {
        char* name = snd_device_name_get_hint(*hint, "NAME");
        char* desc = snd_device_name_get_hint(*hint, "DESC");
        char* ioid = snd_device_name_get_hint(*hint, "IOID");

        if (name != nullptr) {
            // IOID is null for a duplex device, "Input" / "Output" otherwise.
            const bool is_input = ioid == nullptr || std::strcmp(ioid, "Input") == 0;
            const bool is_output = ioid == nullptr || std::strcmp(ioid, "Output") == 0;

            if ((capture && is_input) || (!capture && is_output)) {
                plugins::AudioDevice d;
                d.id = std::string(kAlsaDirectIdPrefix) + ":" + name;
                d.name = desc != nullptr ? desc : name;
                // The DESC hint can carry a newline-separated block; the
                // first line is the human-readable name.
                const std::size_t nl = d.name.find('\n');
                if (nl != std::string::npos) {
                    d.name.resize(nl);
                }
                d.can_capture = is_input;
                d.can_playback = is_output;
                d.max_input_channels = is_input ? 2 : 0;
                d.max_output_channels = is_output ? 2 : 0;
                d.default_sample_rate_hz = kFallbackRate;
                out.push_back(std::move(d));
            }
        }

        if (name != nullptr) {
            std::free(name);
        }
        if (desc != nullptr) {
            std::free(desc);
        }
        if (ioid != nullptr) {
            std::free(ioid);
        }
    }
    snd_device_name_free_hint(hints);
    return out;
}

std::string alsa_version() noexcept {
    return std::string(snd_asoundlib_version());
}

}  // namespace nimrtc::audio_device::detail

#else  // !(defined(__linux__) && NIMRTC_HAS_ALSA)

#include <memory>
#include <string>
#include <vector>

namespace nimrtc::audio_device::detail {

std::unique_ptr<AlsaPcmDevice> open_alsa_pcm(const AlsaPcmParams&) noexcept {
    return nullptr;
}

std::vector<plugins::AudioDevice> enumerate_alsa_pcm_devices(bool) noexcept {
    return {};
}

std::string alsa_version() noexcept {
    return {};
}

}  // namespace nimrtc::audio_device::detail

#endif  // defined(__linux__) && NIMRTC_HAS_ALSA
