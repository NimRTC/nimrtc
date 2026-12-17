/**
 * @file v4l2_device.hpp
 * @brief PRIVATE: the M2M device abstraction the codec classes drive.
 *
 * The codec logic (format negotiation, the plane copies, the buffer
 * lifecycle) is the part worth unit-testing, and it is also the part
 * that is not Linux-specific in spirit: it is "feed a raw frame, get a
 * compressed one".  So it is written against this small abstract
 * interface, and the kernel calls live behind one Linux implementation:
 *
 *   - `v4l2m2m_linux.cpp`   the real `/dev/videoN` implementation
 *                          (VIDIOC_* ioctls, mmap'ed buffers);
 *   - the synthetic device in the tests implements the same interface
 *                          with an in-process buffer, so the codec
 *                          classes are exercised on every CI leg --
 *                          including the Windows one, which has no
 *                          M2M hardware at all.
 *
 * The interface is deliberately tiny: a device is opened once with a
 * direction and a format pair, and then it is a frame pump.  Anything
 * more (controls, profiles, rate control) is a device detail the
 * implementation handles internally.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <nimrtc/plugins/video_codec.hpp>

namespace nimrtc::v4l2m2m::detail {

/** The fourcc codes this module names (Linux V4L2 spellings). */
struct Fourcc {
    static constexpr std::uint32_t kH264 = 0x34363248;  // 'H264'
    static constexpr std::uint32_t kHevc = 0x43564548;  // 'HEVC'
    static constexpr std::uint32_t kAv1  = 0x31305641;  // 'AV10'
    static constexpr std::uint32_t kI420 = 0x30323449;  // 'I420'
    static constexpr std::uint32_t kNv12 = 0x3231564E;  // 'NV12'
};

/** The codec's fourcc for a codec family, or 0 when unsupported. */
constexpr std::uint32_t codec_fourcc(plugins::VideoCodecKind kind) noexcept {
    switch (kind) {
        case plugins::VideoCodecKind::kH264: return Fourcc::kH264;
        case plugins::VideoCodecKind::kH265: return Fourcc::kHevc;
        case plugins::VideoCodecKind::kAV1:  return Fourcc::kAv1;
        default:                            return 0;
    }
}

/** One opened M2M device, negotiated for one direction. */
class M2mDevice {
  public:
    virtual ~M2mDevice() = default;

    /** The device path this session is bound to. */
    virtual std::string path() const = 0;

    /** The driver's card name. */
    virtual std::string card() const = 0;

    /**
     * @brief Submit one frame and wait for its result.
     *
     * @param input      the frame bytes (raw for encode, compressed for decode).
     * @param output     the destination buffer.
     * @param capacity   its capacity in bytes.
     * @param out_size   on success, the number of bytes written to @p output.
     * @param flush      true to drain the device after the last frame.
     * @return kOk on success; kErrTryAgain when the device produced
     *         nothing yet (caller may retry); an error otherwise.
     */
    virtual plugins::Status process(const std::uint8_t* input,
                                    std::size_t input_size,
                                    std::uint8_t* output,
                                    std::size_t capacity,
                                    std::size_t& out_size,
                                    bool flush) = 0;

    /** The negotiated capture-side width (0 until a frame arrives). */
    virtual std::uint32_t width() const = 0;
    /** The negotiated capture-side height. */
    virtual std::uint32_t height() const = 0;

    /** The capture-side pixel format (decoder output): I420 or NV12.
     *  Meaningless for the encoder direction, where the capture queue
     *  carries a compressed bitstream. */
    virtual std::uint32_t capture_fourcc() const noexcept { return Fourcc::kI420; }
};

/** What to open. */
struct OpenParams {
    /** true = encoder direction (raw in, compressed out). */
    bool encode = true;
    plugins::VideoCodecKind kind = plugins::VideoCodecKind::kH264;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t fps = 30;
    std::uint32_t bitrate_bps = 0;
    std::uint32_t keyframe_interval = 60;
    /** The raw pixel fourcc (I420 or NV12). */
    std::uint32_t raw_fourcc = Fourcc::kI420;
};

/** The opener signature: returns nullptr when no node can serve @p p. */
using M2mOpener = std::unique_ptr<M2mDevice> (*)(const OpenParams&) noexcept;

/**
 * @brief Open the first usable M2M node for @p p.
 *
 * Returns nullptr when no node can do the requested direction, codec
 * and geometry -- the caller turns that into `kErrUnsupported`.
 */
std::unique_ptr<M2mDevice> open_m2m_device(const OpenParams& p) noexcept;

}  // namespace nimrtc::v4l2m2m::detail
