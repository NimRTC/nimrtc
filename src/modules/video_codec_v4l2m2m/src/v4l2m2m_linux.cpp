/**
 * @file v4l2m2m_linux.cpp
 * @brief The `/dev/videoN` M2M implementation (Linux) and the portable stubs.
 *
 * ## What an M2M node is
 *
 * On an embedded SoC the hardware codec is one V4L2 node with two
 * queues: the **OUTPUT** queue (what the driver reads) and the
 * **CAPTURE** queue (what it writes).  For an encoder the OUTPUT queue
 * takes raw YUV and the CAPTURE queue returns a bitstream; for a
 * decoder it is the reverse.  The node advertises
 * `V4L2_CAP_VIDEO_M2M` (single-planar) or `V4L2_CAP_VIDEO_M2M_MPLANE`
 * (multi-planar, which is what Rockchip MPP and most modern drivers
 * expose).
 *
 * ## The flow
 *
 * open node -> VIDIOC_QUERYCAP -> set OUTPUT format (raw or coded) ->
 * set CAPTURE format (coded or raw) -> REQBUFS + mmap on both queues ->
 * per frame: QBUF input, QBUF output, STREAMON (first frame),
 * DQBUF the capture buffer, copy it out.
 *
 * ## Portability
 *
 * On a non-Linux host (or a Linux build with no `<linux/videodev2.h>`)
 * every entry point still exists, but the opener returns nullptr and
 * the enumeration is empty -- the module compiles everywhere and the
 * factory's `open()` reports `kErrUnsupported` (the documented
 * availability semantics).
 */

#include "v4l2_device.hpp"

#if defined(__linux__)

#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <nimrtc/v4l2m2m/v4l2m2m_codec.hpp>

namespace nimrtc::v4l2m2m::detail {
namespace {

/** One mmap'ed queue buffer. */
struct MappedBuffer {
    void*  start  = nullptr;
    std::size_t length = 0;
};

/** The ioctl wrapper every V4L2 driver interaction goes through.
 *  EINTR is retried (a signal is not a device error); anything else
 *  is the caller's to interpret. */
int xioctl(int fd, unsigned long request, void* arg) noexcept {
    int r = 0;
    do {
        r = ::ioctl(fd, request, arg);
    } while (r == -1 && errno == EINTR);
    return r;
}

/** A right-sized-ish pool: enough buffers to keep the driver fed. */
constexpr unsigned kBufferCount = 4;

class LinuxM2mDevice final : public M2mDevice {
  public:
    ~LinuxM2mDevice() override { teardown(); }

    bool open_node(const OpenParams& p, const std::string& path) noexcept {
        fd_ = ::open(path.c_str(), O_RDWR | O_NONBLOCK, 0);
        if (fd_ < 0) return false;

        v4l2_capability cap{};
        if (xioctl(fd_, VIDIOC_QUERYCAP, &cap) < 0) return false;
        const std::uint32_t caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS)
                                      ? cap.device_caps
                                      : cap.capabilities;
        if (caps & V4L2_CAP_VIDEO_M2M_MPLANE) {
            multi_planar_ = true;
        } else if (caps & V4L2_CAP_VIDEO_M2M) {
            multi_planar_ = false;
        } else {
            return false;  // not an M2M node (a camera, a display, ...)
        }
        card_ = reinterpret_cast<const char*>(cap.card);
        path_ = path;

        const std::uint32_t coded_fourcc = codec_fourcc(p.kind);
        if (coded_fourcc == 0) return false;

        // OUTPUT = the driver reads; CAPTURE = it writes.  Encoder:
        // OUTPUT raw, CAPTURE coded.  Decoder: OUTPUT coded, CAPTURE raw.
        const std::uint32_t out_fourcc = p.encode ? p.raw_fourcc : coded_fourcc;
        const std::uint32_t cap_fourcc = p.encode ? coded_fourcc : p.raw_fourcc;

        if (!set_format(kOutQueue, out_fourcc, p.width, p.height)) return false;
        // The capture geometry: raw side is the same geometry; the coded
        // side does not care (the driver sizes it).
        if (!set_format(kCapQueue, cap_fourcc, p.width, p.height)) return false;

        capture_fourcc_ = cap_fourcc;
        width_  = p.width;
        height_ = p.height;

        if (!request_buffers(kOutQueue)) return false;
        if (!request_buffers(kCapQueue)) return false;

        if (p.bitrate_bps != 0) set_bitrate(p.bitrate_bps);
        if (p.keyframe_interval != 0) set_keyframe_interval(p.keyframe_interval);
        return true;
    }

    std::string path() const override { return path_; }
    std::string card() const override { return card_; }

    std::uint32_t width() const override { return width_; }
    std::uint32_t height() const override { return height_; }
    std::uint32_t capture_fourcc() const noexcept override { return capture_fourcc_; }

    plugins::Status process(const std::uint8_t* input, std::size_t input_size,
                            std::uint8_t* output, std::size_t capacity,
                            std::size_t& out_size, bool flush) override {
        if (fd_ < 0) return plugins::kErrNotReady;
        out_size = 0;

        if (!streaming_) {
            if (!stream_on(kOutQueue) || !stream_on(kCapQueue)) {
                return plugins::kErrHardwareError;
            }
            streaming_ = true;
        }

        // 1. Queue the input frame on OUTPUT.
        if (input_size > out_buffers_[next_out_ % out_buffers_.size()].length) {
            return plugins::kErrBufferTooSmall;
        }
        std::memcpy(out_buffers_[next_out_ % out_buffers_.size()].start,
                    input, input_size);
        if (!queue_buffer(kOutQueue, next_out_ % out_buffers_.size(), input_size)) {
            return plugins::kErrHardwareError;
        }
        ++next_out_;

        // 2. Queue a CAPTURE buffer for the driver to fill.
        const std::size_t cap_index = next_cap_ % cap_buffers_.size();
        if (!queue_buffer(kCapQueue, cap_index, 0)) {
            return plugins::kErrHardwareError;
        }
        ++next_cap_;

        // 3. Wait for the result.
        v4l2_buffer buf{};
        v4l2_plane plane{};
        fill_buffer_header(kCapQueue, buf, plane);
        for (int tries = 0; tries < 100; ++tries) {
            if (xioctl(fd_, VIDIOC_DQBUF, &buf) == 0) {
                const std::size_t used = multi_planar_
                    ? plane.bytesused
                    : buf.bytesused;
                if (used > capacity) {
                    // Put the buffer back and report honestly.
                    (void)xioctl(fd_, VIDIOC_QBUF, &buf);
                    return plugins::kErrBufferTooSmall;
                }
                std::memcpy(output, cap_buffers_[buf.index].start, used);
                out_size = used;
                (void)xioctl(fd_, VIDIOC_QBUF, &buf);  // recycle
                (void)flush;
                return plugins::kOk;
            }
            if (errno == EAGAIN) {
                continue;  // non-blocking: the driver is still working
            }
            return plugins::kErrHardwareError;
        }
        return plugins::kErrTryAgain;
    }

  private:
    enum Queue { kOutQueue = 0, kCapQueue = 1 };

    void teardown() noexcept {
        if (fd_ < 0) return;
        for (int q = 0; q < 2; ++q) {
            const v4l2_buf_type type = buf_type(q);
            (void)xioctl(fd_, VIDIOC_STREAMOFF, const_cast<v4l2_buf_type*>(&type));
        }
        for (int q = 0; q < 2; ++q) {
            auto& bufs = (q == kOutQueue) ? out_buffers_ : cap_buffers_;
            for (auto& b : bufs) {
                if (b.start != nullptr) {
                    ::munmap(b.start, b.length);
                }
            }
            bufs.clear();
            v4l2_requestbuffers req{};
            req.count  = 0;
            req.type   = buf_type(q);
            req.memory = multi_planar_ ? V4L2_MEMORY_MMAP : V4L2_MEMORY_MMAP;
            req.capabilities = multi_planar_ ? V4L2_CAP_VIDEO_M2M_MPLANE
                                            : V4L2_CAP_VIDEO_M2M;
            (void)xioctl(fd_, VIDIOC_REQBUFS, &req);
        }
        ::close(fd_);
        fd_ = -1;
    }

    v4l2_buf_type buf_type(int q) const noexcept {
        // OUTPUT (0) is the input side, CAPTURE (1) the output side.
        if (multi_planar_) {
            return q == kOutQueue ? V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE
                                  : V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        }
        return q == kOutQueue ? V4L2_BUF_TYPE_VIDEO_OUTPUT
                              : V4L2_BUF_TYPE_VIDEO_CAPTURE;
    }

    bool set_format(int q, std::uint32_t fourcc, std::uint32_t w,
                    std::uint32_t h) noexcept {
        v4l2_format fmt{};
        fmt.type = buf_type(q);
        if (multi_planar_) {
            fmt.fmt.pix_mp.width       = w;
            fmt.fmt.pix_mp.height      = h;
            fmt.fmt.pix_mp.pixelformat = fourcc;
            fmt.fmt.pix_mp.field       = V4L2_FIELD_ANY;
            fmt.fmt.pix_mp.num_planes  = 1;
            fmt.fmt.pix_mp.plane_fmt[0].sizeimage = 0;  // driver decides
        } else {
            fmt.fmt.pix.width       = w;
            fmt.fmt.pix.height      = h;
            fmt.fmt.pix.pixelformat = fourcc;
            fmt.fmt.pix.field       = V4L2_FIELD_ANY;
        }
        return xioctl(fd_, VIDIOC_S_FMT, &fmt) == 0;
    }

    bool request_buffers(int q) noexcept {
        v4l2_requestbuffers req{};
        req.count  = kBufferCount;
        req.type   = buf_type(q);
        req.memory = V4L2_MEMORY_MMAP;
        if (xioctl(fd_, VIDIOC_REQBUFS, &req) < 0) return false;
        if (req.count < 1) return false;

        auto& bufs = (q == kOutQueue) ? out_buffers_ : cap_buffers_;
        bufs.resize(req.count);
        for (unsigned i = 0; i < req.count; ++i) {
            v4l2_buffer buf{};
            v4l2_plane plane{};
            fill_buffer_header(q, buf, plane);
            buf.index = i;
            if (xioctl(fd_, VIDIOC_QUERYBUF, &buf) < 0) return false;
            const std::size_t length = multi_planar_ ? plane.length : buf.length;
            const off_t offset = multi_planar_ ? plane.m.mem_offset : buf.m.offset;
            void* start = ::mmap(nullptr, length, PROT_READ | PROT_WRITE,
                                 MAP_SHARED, fd_, offset);
            if (start == MAP_FAILED) return false;
            bufs[i].start  = start;
            bufs[i].length = length;
        }
        return true;
    }

    bool queue_buffer(int q, std::size_t index, std::size_t bytes) noexcept {
        v4l2_buffer buf{};
        v4l2_plane plane{};
        fill_buffer_header(q, buf, plane);
        buf.index = static_cast<unsigned>(index);
        if (multi_planar_) {
            plane.bytesused = static_cast<unsigned>(bytes);
            buf.m.planes    = &plane;
            buf.length      = 1;
        } else {
            buf.bytesused = static_cast<unsigned>(bytes);
        }
        return xioctl(fd_, VIDIOC_QBUF, &buf) == 0;
    }

    bool stream_on(int q) noexcept {
        const v4l2_buf_type type = buf_type(q);
        return xioctl(fd_, VIDIOC_STREAMON, const_cast<v4l2_buf_type*>(&type)) == 0;
    }

    void fill_buffer_header(int q, v4l2_buffer& buf, v4l2_plane& plane) const noexcept {
        buf.type   = buf_type(q);
        buf.memory = V4L2_MEMORY_MMAP;
        if (multi_planar_) {
            buf.m.planes = &plane;
            buf.length   = 1;
            plane.length = 0;
        }
    }

    void set_bitrate(std::uint32_t bps) noexcept {
        v4l2_ext_control ctrl{};
        ctrl.id    = V4L2_CID_MPEG_VIDEO_BITRATE;
        ctrl.value = static_cast<__s32>(bps);
        v4l2_ext_controls ctrls{};
        ctrls.ctrl_class = V4L2_CTRL_CLASS_MPEG;
        ctrls.count      = 1;
        ctrls.controls   = &ctrl;
        (void)xioctl(fd_, VIDIOC_S_EXT_CTRLS, &ctrls);
    }

    void set_keyframe_interval(std::uint32_t interval) noexcept {
        v4l2_control ctrl{};
        ctrl.id    = V4L2_CID_MPEG_VIDEO_GOP_SIZE;
        ctrl.value = static_cast<__s32>(interval);
        (void)xioctl(fd_, VIDIOC_S_CTRL, &ctrl);
    }

    int fd_ = -1;
    bool multi_planar_ = false;
    bool streaming_ = false;
    std::string path_;
    std::string card_;
    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
    std::uint32_t capture_fourcc_ = Fourcc::kI420;
    std::vector<MappedBuffer> out_buffers_;
    std::vector<MappedBuffer> cap_buffers_;
    std::size_t next_out_ = 0;
    std::size_t next_cap_ = 0;
};

}  // namespace

std::unique_ptr<M2mDevice> open_m2m_device(const OpenParams& p) noexcept {
    // Probe /dev/video0..31 -- the conventional range, and the same one
    // the capture module walks.
    for (int n = 0; n < 32; ++n) {
        const std::string path = "/dev/video" + std::to_string(n);
        if (::access(path.c_str(), R_OK | W_OK) != 0) continue;
        auto dev = std::make_unique<LinuxM2mDevice>();
        if (dev->open_node(p, path)) {
            return dev;
        }
    }
    return nullptr;
}

std::vector<DeviceInfo> enumerate_m2m_devices() noexcept {
    std::vector<DeviceInfo> out;
    for (int n = 0; n < 32; ++n) {
        const std::string path = "/dev/video" + std::to_string(n);
        const int fd = ::open(path.c_str(), O_RDWR | O_NONBLOCK, 0);
        if (fd < 0) continue;
        v4l2_capability cap{};
        if (xioctl(fd, VIDIOC_QUERYCAP, &cap) == 0) {
            const std::uint32_t caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS)
                                          ? cap.device_caps
                                          : cap.capabilities;
            if (caps & (V4L2_CAP_VIDEO_M2M | V4L2_CAP_VIDEO_M2M_MPLANE)) {
                DeviceInfo info;
                info.path        = path;
                info.card        = reinterpret_cast<const char*>(cap.card);
                info.driver      = reinterpret_cast<const char*>(cap.driver);
                info.multiplanar = (caps & V4L2_CAP_VIDEO_M2M_MPLANE) != 0;
                out.push_back(std::move(info));
            }
        }
        ::close(fd);
    }
    return out;
}

}  // namespace nimrtc::v4l2m2m::detail

#else  // !defined(__linux__)

#include <nimrtc/v4l2m2m/v4l2m2m_codec.hpp>

namespace nimrtc::v4l2m2m::detail {

std::unique_ptr<M2mDevice> open_m2m_device(const OpenParams&) noexcept {
    // No V4L2 on this host: the module compiles, the factory registers,
    // and open() reports kErrUnsupported.
    return nullptr;
}

}  // namespace nimrtc::v4l2m2m::detail

namespace nimrtc::v4l2m2m {

std::vector<DeviceInfo> enumerate_m2m_devices() noexcept { return {}; }

}  // namespace nimrtc::v4l2m2m

#endif
