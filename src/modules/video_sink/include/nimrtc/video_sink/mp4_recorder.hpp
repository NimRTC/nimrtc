/**
 * @file nimrtc/video_sink/mp4_recorder.hpp
 * @brief The MP4 recording sink (`mp4-recorder`) and its file reader.
 *
 * A robot that has an incident needs evidence, and a regression run needs
 * the exact stream that produced it.  This is the sink that writes what
 * the engine received into one MP4 file: H.264 / H.265 video samples and
 * Opus audio packets, multiplexed into an ISO base media file (MP4).
 *
 * ## What it records
 *
 * The recorder takes **already-encoded** samples -- the compressed
 * bitstream, not raw pictures:
 *
 *   - `write_video()`  an H.264 / H.265 access unit, in Annex B or
 *                      length-prefixed form (the format is detected),
 *   - `write_audio_opus()`  one Opus packet.
 *
 * That is deliberate: a recording sink is a *witness*, so it must store
 * exactly what the codec produced, byte for byte, and must not re-encode.
 * The parameter sets (SPS/PPS, or VPS/SPS/PPS) are lifted out of the first
 * keyframe to build the sample description (`avcC` / `hvcC`), which is
 * what makes the file playable rather than merely well-formed.
 *
 * The sink's `render()` therefore reports `kErrUnsupported` for a decoded
 * frame: converting a picture back into a bitstream would mean encoding
 * again, which is not this sink's job.  A host reaches the recorder
 * through `IMp4RecordingSink::recorder()`.
 *
 * ## Failure is reported, not fatal
 *
 * A full disk is a normal event on a robot.  When a write fails the
 * recorder stops accepting samples, keeps the error in `last_error()`,
 * and the sink counts it in `stats().render_errors` -- it never throws and
 * never aborts.  `close()` still tries to finalise what reached the file.
 *
 * ## Reading it back
 *
 * `read_mp4_summary()` parses the file's box tree and returns the sample
 * count and the presentation timestamps of each track.  It is what the
 * acceptance test uses to check the "N frames in, N frames out, monotonic
 * timestamps" criterion.  Player interoperability beyond that is a
 * documented risk: the container is standard, but every player's quirks
 * are its own.
 *
 * ## Not enabled by default
 *
 * The factory is registered under the id `mp4-recorder`, and a host
 * chooses it explicitly -- nothing here changes any default.
 *
 * @note Embodied-AI P2.  Incident evidence and regression replay.
 */

#pragma once

// Stability classification: NIMRTC_API_STABLE (visual marker;
// see ADR-015 / docs/plan/v0.13-plan.md).
#include <nimrtc/core/api_version.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nimrtc/plugins/video_sink.hpp>

namespace nimrtc::video_sink {

// ---------------------------------------------------------------------------
// Configuration
// ---------------------------------------------------------------------------

/** The video codec a recording carries. */
enum class NIMRTC_API_STABLE Mp4VideoCodec : std::uint8_t {
    kH264 = 0,
    kH265 = 1,
};

/** The NAL framing the samples arrive in.
 *
 *  `kAuto` (the default) detects it per sample: an Annex B start code at
 *  the front means start-code framing, anything else is read as
 *  4-byte length-prefixed NAL units. */
enum class NIMRTC_API_STABLE Mp4NaluFormat : std::uint8_t {
    kAuto           = 0,
    kAnnexB         = 1,
    kLengthPrefixed = 2,
};

/** Where and how to record. */
struct NIMRTC_API_STABLE Mp4RecorderConfig {
    /** The output file path.  An empty path is rejected by `open()`. */
    std::string path;

    /** The video codec of the samples that will be written. */
    Mp4VideoCodec video_codec = Mp4VideoCodec::kH264;

    /** The NAL framing of the video samples. */
    Mp4NaluFormat nalu_format = Mp4NaluFormat::kAuto;

    /** The video track's media clock.  90000 is the RTP clock H.264 and
     *  H.265 use, so a pts in microseconds converts exactly once. */
    std::uint32_t video_timescale = 90000;

    /** The audio track's media clock.  48000 is Opus's own rate. */
    std::uint32_t audio_timescale = 48000;

    /** The picture size recorded in the video track header.  A track
     *  header needs one; 0 means "not known" and the file records a
     *  1x1 entry that a player may override from the SPS. */
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

// ---------------------------------------------------------------------------
// Read-back
// ---------------------------------------------------------------------------

/** What one recorded track holds. */
struct NIMRTC_API_STABLE Mp4TrackSummary {
    /** The sample count the sample-size table lists. */
    std::size_t sample_count = 0;

    /** The track's media clock. */
    std::uint32_t timescale = 0;

    /** Each sample's presentation time, in microseconds, in file order. */
    std::vector<std::int64_t> pts_us;
};

/** What a recorded file holds. */
struct NIMRTC_API_STABLE Mp4FileSummary {
    /** True when the file carried a video track. */
    bool has_video = false;
    /** True when the file carried an audio track. */
    bool has_audio = false;

    Mp4TrackSummary video;
    Mp4TrackSummary audio;
};

/**
 * @brief Parse a recorded MP4 and summarise its tracks.
 *
 * @return The summary, or `std::nullopt` when the file cannot be read or
 *         is not an ISO base media file with a `moov` box.
 */
[[nodiscard]] NIMRTC_API_STABLE std::optional<Mp4FileSummary>
read_mp4_summary(const std::string& path) noexcept;

// ---------------------------------------------------------------------------
// Mp4Recorder
// ---------------------------------------------------------------------------

/**
 * @brief The muxer: encoded samples in, one MP4 file out.
 *
 * Thread safety: NOT thread-safe.  The engine serialises `render()` for a
 * sink, so the recorder inherits that contract; a host that writes from
 * several threads locks around it.
 */
class NIMRTC_API_STABLE Mp4Recorder {
public:
    explicit Mp4Recorder(Mp4RecorderConfig cfg) noexcept;
    ~Mp4Recorder();

    Mp4Recorder(const Mp4Recorder&)            = delete;
    Mp4Recorder& operator=(const Mp4Recorder&) = delete;

    /** Create the file and write the file header.
     *
     *  @return kOk, `kErrInvalidParam` for an empty path,
     *          `kErrPermissionDenied` when the file cannot be created,
     *          `kErrClosed` when already open. */
    plugins::Status open() noexcept;

    /** Finalise the file (write the index) and close it.  Idempotent.
     *
     *  A recording that saw a write error still attempts to finalise: the
     *  samples that did reach the disk are worth keeping.
     *
     *  @return kOk, or the recorded write error. */
    plugins::Status close() noexcept;

    [[nodiscard]] bool is_open() const noexcept;
    [[nodiscard]] Mp4RecorderConfig config() const noexcept;
    [[nodiscard]] plugins::Status last_error() const noexcept;

    /** Samples accepted so far. */
    [[nodiscard]] std::uint64_t video_samples() const noexcept;
    [[nodiscard]] std::uint64_t audio_samples() const noexcept;

    /** Bytes written to the file so far (including the container). */
    [[nodiscard]] std::uint64_t bytes_written() const noexcept;

    /**
     * @brief Append one encoded video access unit.
     *
     * @param data      The bitstream.
     * @param size      Its size in bytes.
     * @param pts_us    Presentation time, microseconds.
     * @param keyframe  True for an IDR / IRAP access unit.  The first
     *                  keyframe supplies the parameter sets; without one
     *                  the file has no sample description and `close()`
     *                  reports `kErrInvalidParam`.
     * @param codec     Overrides the configured codec for this sample.
     *                  `kH264` is the default, which never overrides.
     * @return kOk, `kErrClosed` when not open, `kErrInvalidParam` for an
     *         empty sample, or the frozen write error.
     */
    plugins::Status write_video(const std::uint8_t* data,
                                std::size_t size,
                                std::int64_t pts_us,
                                bool keyframe,
                                Mp4VideoCodec codec = Mp4VideoCodec::kH264) noexcept;

    /**
     * @brief Append one Opus packet.
     *
     * @param data          The packet.
     * @param size          Its size in bytes.
     * @param pts_us        Presentation time, microseconds.
     * @param sample_rate   The rate the packet decodes at (48000).
     * @param channels      The channel count.
     * @return kOk, `kErrClosed`, `kErrInvalidParam` or the write error.
     */
    plugins::Status write_audio_opus(const std::uint8_t* data,
                                     std::size_t size,
                                     std::int64_t pts_us,
                                     std::uint32_t sample_rate,
                                     std::uint8_t channels) noexcept;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

// ---------------------------------------------------------------------------
// The sink
// ---------------------------------------------------------------------------

/**
 * @brief The seam a host uses to reach a recording sink's recorder.
 *
 * The engine talks to the sink through `plugins::IVideoSink`, which only
 * accepts decoded pictures.  A recording host needs the *recorder*, so it
 * asks the sink for it through this interface -- the same pattern the
 * module's other sinks use for their playback-progress seam.
 */
class NIMRTC_API_STABLE IMp4RecordingSink {
public:
    virtual ~IMp4RecordingSink() = default;

    /** The recorder this sink writes through.  Never null for the
     *  module's own sink; the pointer stays valid until the sink dies. */
    [[nodiscard]] virtual Mp4Recorder* recorder() noexcept = 0;
};

/**
 * @brief The `mp4-recorder` sink.
 *
 * It implements `plugins::IVideoSink` so it can be registered and resolved
 * like any other sink, but its `render()` reports `kErrUnsupported` for a
 * decoded frame: the recorder stores compressed samples, and turning a
 * picture back into one would mean encoding again.
 *
 * `open()` / `close()` drive the recorder's own lifecycle, so a host that
 * opens the sink gets a usable file without a second call.
 */
class NIMRTC_API_STABLE Mp4RecorderSink final : public plugins::IVideoSink,
                                               public IMp4RecordingSink {
public:
    // See `HeadlessSink` for why the `using` declaration is needed.
    using plugins::IVideoSink::render;

    explicit Mp4RecorderSink(Mp4RecorderConfig cfg) noexcept;
    ~Mp4RecorderSink() override;

    Mp4RecorderSink(const Mp4RecorderSink&)            = delete;
    Mp4RecorderSink& operator=(const Mp4RecorderSink&) = delete;

    // ---- plugins::IPlugin ------------------------------------------------
    const char*     name() const noexcept override;
    plugins::Status open() noexcept override;
    void            close() noexcept override;

    // ---- plugins::IVideoSink ---------------------------------------------
    plugins::Status render(const plugins::VideoSourceFrame& frame) noexcept override;
    plugins::VideoSinkStats  stats() const noexcept override;
    plugins::VideoSinkConfig config() const noexcept override;
    plugins::Status set_config(plugins::VideoSinkConfig cfg) noexcept override;

    // ---- Capability probes ------------------------------------------------
    // The sink records compressed samples, not surfaces or pictures.
    bool supports_gpu_render() const noexcept override { return false; }
    bool supports_cpu_render() const noexcept override { return false; }

    // ---- IMp4RecordingSink ------------------------------------------------
    [[nodiscard]] Mp4Recorder* recorder() noexcept override;

private:
    Mp4RecorderConfig cfg_;
    plugins::VideoSinkConfig sink_cfg_;
    std::unique_ptr<Mp4Recorder> recorder_;
    mutable std::uint64_t render_errors_ = 0;
};

// ---------------------------------------------------------------------------
// Factories
// ---------------------------------------------------------------------------

/** Build a recording sink from the full configuration. */
NIMRTC_API_STABLE std::unique_ptr<plugins::IVideoSink>
create_mp4_recorder_sink(Mp4RecorderConfig cfg) noexcept;

/** Plugin factory for the recording sink (id "mp4-recorder").
 *
 *  `create()` reads the output path from `VideoSinkConfig::label` -- the
 *  one string field the generic sink configuration has -- and records
 *  H.264.  A host that needs the full configuration (H.265, a custom
 *  timescale, a known picture size) uses `create_mp4_recorder_sink()`
 *  instead.  An empty label is an empty path, which `open()` rejects. */
class NIMRTC_API_STABLE Mp4RecorderPluginFactory final
    : public plugins::IVideoSinkFactory {
public:
    std::string_view id()           const noexcept override;
    std::string_view display_name() const noexcept override;
    plugins::IVideoSink* create(plugins::VideoSinkConfig cfg) const override;
};

} // namespace nimrtc::video_sink
