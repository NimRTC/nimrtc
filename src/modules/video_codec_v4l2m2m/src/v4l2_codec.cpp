/**
 * @file v4l2_codec.cpp
 * @brief The IVideoEncoder / IVideoDecoder halves over an M2mDevice.
 *
 * Everything here is portable: the frame copies, the geometry handling
 * and the status mapping.  The kernel calls are behind `M2mDevice`
 * (v4l2_device.hpp), so this file is compiled and tested on every host.
 */

#include <nimrtc/v4l2m2m/v4l2m2m_codec.hpp>

#include <cstring>
#include <utility>

#include <nimrtc/core/log.hpp>
#include <nimrtc/core/registry.hpp>

#include "v4l2_codec_internal.hpp"
#include "v4l2_device.hpp"

namespace nimrtc::v4l2m2m {

namespace {

using detail::Fourcc;
using detail::M2mDevice;
using detail::OpenParams;

/** Copy one plane of a frame buffer into a tightly packed destination.
 *
 *  The source buffer is strided (the layout aligns every row to 16
 *  bytes), the device wants tight rows: copy row by row. */
void copy_plane_tight(const std::uint8_t* src, std::int32_t src_stride,
                      std::uint8_t* dst, std::uint32_t row_bytes,
                      std::uint32_t rows) noexcept {
    if (src == nullptr || dst == nullptr) return;
    for (std::uint32_t r = 0; r < rows; ++r) {
        std::memcpy(dst + static_cast<std::size_t>(r) * row_bytes,
                    src + static_cast<std::size_t>(r) * static_cast<std::size_t>(src_stride),
                    row_bytes);
    }
}

/** Split an NV12 picture (what most SoCs return) into I420 planes. */
void nv12_to_i420(const std::uint8_t* nv12, std::uint32_t width,
                  std::uint32_t height, std::uint8_t* y_out,
                  std::uint8_t* u_out, std::uint8_t* v_out) noexcept {
    const std::size_t y_size = static_cast<std::size_t>(width) * height;
    std::memcpy(y_out, nv12, y_size);
    const std::uint8_t* uv = nv12 + y_size;
    const std::size_t uv_w = width / 2;
    const std::size_t uv_h = height / 2;
    for (std::size_t row = 0; row < uv_h; ++row) {
        for (std::size_t col = 0; col < uv_w; ++col) {
            u_out[row * uv_w + col] = uv[row * width + col * 2];
            v_out[row * uv_w + col] = uv[row * width + col * 2 + 1];
        }
    }
}

// ---------------------------------------------------------------------------
// Encoder half
// ---------------------------------------------------------------------------

class V4l2M2mEncoder final : public plugins::IVideoEncoder {
  public:
    explicit V4l2M2mEncoder(plugins::VideoCodecConfig cfg,
                            detail::M2mOpener opener)
        : cfg_(std::move(cfg)), opener_(opener) {}

    // ---- IPlugin -----------------------------------------------------------

    const char* name() const noexcept override {
        return "nimrtc::v4l2m2m::V4l2M2mEncoder (V4L2 M2M hardware encoder)";
    }

    plugins::Status open() noexcept override {
        OpenParams p;
        p.encode            = true;
        p.kind              = cfg_.codec;
        p.width             = cfg_.width;
        p.height            = cfg_.height;
        p.fps               = cfg_.fps;
        p.bitrate_bps       = cfg_.bitrate_bps;
        p.keyframe_interval = cfg_.keyframe_interval;
        p.raw_fourcc        = Fourcc::kI420;

        device_ = opener_ ? opener_(p) : nullptr;
        if (!device_) {
            // No usable node: an honest "unsupported", not a crash and
            // not a silent CPU fallback (the factory registered us as
            // hardware).
            NIMRTC_LOG_WARN("v4l2m2m encoder: no usable M2M device for "
                            << cfg_.width << "x" << cfg_.height);
            return plugins::kErrUnsupported;
        }
        NIMRTC_LOG_INFO("v4l2m2m encoder: opened " << device_->path()
                        << " (" << device_->card() << ")");
        return plugins::kOk;
    }

    void close() noexcept override { device_.reset(); }

    // ---- IVideoEncoder ------------------------------------------------------

    plugins::VideoCodecKind kind() const noexcept override { return cfg_.codec; }

    std::string_view codec_name() const noexcept override { return "v4l2m2m"; }

    plugins::Status encode(const plugins::VideoFrame& raw,
                           std::uint8_t* output,
                           std::size_t output_capacity,
                           plugins::EncodedVideoFrame& encoded_out) noexcept override {
        if (!device_) {
            ++stats_.encode_errors;
            return plugins::kErrNotReady;
        }
        if (output == nullptr || output_capacity == 0) {
            ++stats_.encode_errors;
            return plugins::kErrInvalidParam;
        }

        const auto buf = raw.cpu_buffer();
        if (!buf || buf->plane(0) == nullptr) {
            ++stats_.encode_errors;
            return plugins::kErrInvalidParam;
        }

        const auto& layout = buf->layout();
        const std::uint32_t w = layout.width ? layout.width : cfg_.width;
        const std::uint32_t h = layout.height ? layout.height : cfg_.height;
        if (w == 0 || h == 0) {
            ++stats_.encode_errors;
            return plugins::kErrInvalidParam;
        }

        // The device wants one contiguous I420 frame: re-assemble the
        // planes (they are strided in the source buffer).
        const std::uint32_t half_w = w / 2;
        const std::uint32_t half_h = h / 2;
        input_.resize(static_cast<std::size_t>(w) * h +
                      2 * static_cast<std::size_t>(half_w) * half_h);
        std::uint8_t* dst = input_.data();
        const std::size_t y_size = static_cast<std::size_t>(w) * h;
        const std::size_t uv_size = static_cast<std::size_t>(half_w) * half_h;
        copy_plane_tight(buf->plane(0), layout.strides[0], dst, w, h);
        copy_plane_tight(buf->plane(1), layout.strides[1], dst + y_size, half_w, half_h);
        copy_plane_tight(buf->plane(2), layout.strides[2],
                         dst + y_size + uv_size, half_w, half_h);

        std::size_t out_size = 0;
        const plugins::Status s = device_->process(
            input_.data(), input_.size(), output, output_capacity, out_size, false);
        if (s != plugins::kOk) {
            if (s == plugins::kErrTryAgain) {
                ++stats_.try_again;
            } else {
                ++stats_.encode_errors;
            }
            return s;
        }

        encoded_out.codec        = cfg_.codec;
        encoded_out.nalu_format  = plugins::NaluFormat::kAnnexBStartCode;
        encoded_out.payload      = core::ByteSpan{output, out_size};
        encoded_out.is_keyframe  = force_key_;
        encoded_out.payload_type = cfg_.payload_type;
        encoded_out.info         = raw.info;

        force_key_ = false;
        ++stats_.frames_encoded;
        stats_.bytes_encoded += out_size;
        if (encoded_out.is_keyframe) ++stats_.keyframes_encoded;
        return plugins::kOk;
    }

    plugins::Status force_keyframe() noexcept override {
        force_key_ = true;
        return plugins::kOk;
    }

    plugins::VideoCodecConfig config() const noexcept override { return cfg_; }

    plugins::Status update_config(plugins::VideoCodecConfig cfg) noexcept override {
        cfg_ = std::move(cfg);
        return plugins::kOk;
    }

    plugins::VideoCodecStats stats() const noexcept override { return stats_; }

    std::uint8_t payload_type() const noexcept override { return cfg_.payload_type; }

    std::string_view backend_id() const noexcept override { return "v4l2m2m"; }

    bool is_hardware_accelerated() const noexcept override { return device_ != nullptr; }

  private:
    plugins::VideoCodecConfig cfg_;
    detail::M2mOpener opener_ = nullptr;
    std::unique_ptr<M2mDevice> device_;
    std::vector<std::uint8_t> input_;
    plugins::VideoCodecStats stats_{};
    bool force_key_ = true;
};

// ---------------------------------------------------------------------------
// Decoder half
// ---------------------------------------------------------------------------

class V4l2M2mDecoder final : public plugins::IVideoDecoder {
  public:
    explicit V4l2M2mDecoder(plugins::VideoCodecConfig cfg,
                            detail::M2mOpener opener)
        : cfg_(std::move(cfg)), opener_(opener) {}

    // ---- IPlugin -----------------------------------------------------------

    const char* name() const noexcept override {
        return "nimrtc::v4l2m2m::V4l2M2mDecoder (V4L2 M2M hardware decoder)";
    }

    plugins::Status open() noexcept override {
        OpenParams p;
        p.encode     = false;
        p.kind       = cfg_.codec;
        p.width      = cfg_.width;
        p.height     = cfg_.height;
        p.raw_fourcc = Fourcc::kI420;

        device_ = opener_ ? opener_(p) : nullptr;
        if (!device_) {
            NIMRTC_LOG_WARN("v4l2m2m decoder: no usable M2M device");
            return plugins::kErrUnsupported;
        }
        NIMRTC_LOG_INFO("v4l2m2m decoder: opened " << device_->path()
                        << " (" << device_->card() << ")");
        return plugins::kOk;
    }

    void close() noexcept override { device_.reset(); }

    // ---- IVideoDecoder ------------------------------------------------------

    plugins::VideoCodecKind kind() const noexcept override { return cfg_.codec; }

    std::string_view codec_name() const noexcept override { return "v4l2m2m"; }

    plugins::Status decode(const plugins::EncodedVideoFrame& encoded,
                           plugins::VideoFrame& raw_out,
                           std::uint8_t* const* output_buffers) noexcept override {
        if (!device_) {
            ++stats_.decode_errors;
            return plugins::kErrNotReady;
        }
        if (encoded.payload.empty()) {
            ++stats_.decode_errors;
            return plugins::kErrInvalidParam;
        }

        // The decoded geometry is the device's to report; ask for a
        // generously-sized buffer first.
        const std::uint32_t w = cfg_.width ? cfg_.width : device_->width();
        const std::uint32_t h = cfg_.height ? cfg_.height : device_->height();
        if (w == 0 || h == 0) {
            ++stats_.decode_errors;
            return plugins::kErrNotReady;
        }
        // The device writes YUV420 (1.5 bytes per pixel) -- that is the
        // most either I420 or NV12 needs.
        output_.resize(static_cast<std::size_t>(w) * h * 3 / 2);

        std::size_t out_size = 0;
        const plugins::Status s = device_->process(
            encoded.payload.data(), encoded.payload.size(),
            output_.data(), output_.size(), out_size, false);
        if (s != plugins::kOk) {
            if (s == plugins::kErrTryAgain) {
                ++stats_.try_again;
            } else {
                ++stats_.decode_errors;
            }
            return s;
        }

        const std::uint32_t dw = device_->width() ? device_->width() : w;
        const std::uint32_t dh = device_->height() ? device_->height() : h;
        auto buf = std::make_shared<video_frame::VideoFrameBuffer>(
            video_frame::compute_layout(video_frame::PixelFormat::kI420, dw, dh));

        // The caller may have supplied plane buffers -- honour them: the
        // engine pools them and wants its own memory filled, not a fresh
        // allocation.  With output_buffers == nullptr the decoder
        // allocates (the documented contract).
        std::uint8_t* y_ptr = output_buffers ? output_buffers[0] : buf->plane(0);
        std::uint8_t* u_ptr = output_buffers ? output_buffers[1] : buf->plane(1);
        std::uint8_t* v_ptr = output_buffers ? output_buffers[2] : buf->plane(2);
        if (y_ptr == nullptr || u_ptr == nullptr || v_ptr == nullptr) {
            ++stats_.decode_errors;
            return plugins::kErrInvalidParam;
        }

        // Most SoCs return NV12: split it into I420 when the caller did
        // not ask for the native format.
        if (device_->capture_fourcc() == Fourcc::kNv12) {
            nv12_to_i420(output_.data(), dw, dh, y_ptr, u_ptr, v_ptr);
        } else {
            const std::size_t y_size = static_cast<std::size_t>(dw) * dh;
            const std::size_t uv_size = y_size / 4;
            std::memcpy(y_ptr, output_.data(), y_size);
            std::memcpy(u_ptr, output_.data() + y_size, uv_size);
            std::memcpy(v_ptr, output_.data() + y_size + uv_size, uv_size);
        }

        raw_out.buffer             = std::move(buf);
        raw_out.info.capture_ts_us = encoded.info.capture_ts_us;
        raw_out.info.frame_seq     = encoded.info.frame_seq;
        raw_out.info.rtp_timestamp = encoded.info.rtp_timestamp;
        raw_out.info.color         = encoded.info.color;

        ++stats_.frames_decoded;
        stats_.bytes_decoded += encoded.payload.size();
        return plugins::kOk;
    }

    plugins::VideoCodecStats stats() const noexcept override { return stats_; }
    plugins::VideoCodecConfig config() const noexcept override { return cfg_; }
    plugins::Status update_config(plugins::VideoCodecConfig cfg) noexcept override {
        cfg_ = std::move(cfg);
        return plugins::kOk;
    }
    std::string_view backend_id() const noexcept override { return "v4l2m2m"; }
    bool is_hardware_accelerated() const noexcept override { return device_ != nullptr; }

  private:
    plugins::VideoCodecConfig cfg_;
    detail::M2mOpener opener_ = nullptr;
    std::unique_ptr<M2mDevice> device_;
    std::vector<std::uint8_t> output_;
    plugins::VideoCodecStats stats_{};
};

// ---------------------------------------------------------------------------
// The factories
// ---------------------------------------------------------------------------

class V4l2M2mEncoderFactory final : public plugins::IVideoEncoderFactory {
  public:
    explicit V4l2M2mEncoderFactory(detail::M2mOpener opener) : opener_(opener) {}

    std::string_view id() const noexcept override { return "v4l2m2m"; }
    std::string_view display_name() const noexcept override {
        return "V4L2 M2M hardware encoder (embedded SoC)";
    }
    plugins::IVideoEncoder* create_encoder(plugins::VideoCodecConfig cfg) const override {
        return new V4l2M2mEncoder(std::move(cfg), opener_);
    }

  private:
    detail::M2mOpener opener_;
};

class V4l2M2mDecoderFactory final : public plugins::IVideoDecoderFactory {
  public:
    explicit V4l2M2mDecoderFactory(detail::M2mOpener opener) : opener_(opener) {}

    std::string_view id() const noexcept override { return "v4l2m2m"; }
    std::string_view display_name() const noexcept override {
        return "V4L2 M2M hardware decoder (embedded SoC)";
    }
    plugins::IVideoDecoder* create_decoder(plugins::VideoCodecConfig cfg) const override {
        return new V4l2M2mDecoder(std::move(cfg), opener_);
    }

  private:
    detail::M2mOpener opener_;
};

}  // namespace

// ---------------------------------------------------------------------------
// Private constructors (the tests' entry point -- see v4l2_codec_internal.hpp)
// ---------------------------------------------------------------------------

namespace detail {

std::unique_ptr<plugins::IVideoEncoder>
make_encoder_with_opener(plugins::VideoCodecConfig cfg, M2mOpener opener) {
    return std::make_unique<V4l2M2mEncoder>(std::move(cfg), opener);
}

std::unique_ptr<plugins::IVideoDecoder>
make_decoder_with_opener(plugins::VideoCodecConfig cfg, M2mOpener opener) {
    return std::make_unique<V4l2M2mDecoder>(std::move(cfg), opener);
}

}  // namespace detail

// ---------------------------------------------------------------------------
// Public entry points
// ---------------------------------------------------------------------------

bool codec_available(plugins::VideoCodecKind kind, bool encode) noexcept {
    OpenParams p;
    p.encode = encode;
    p.kind   = kind;
    p.width  = 640;
    p.height = 480;
    return detail::open_m2m_device(p) != nullptr;
}

std::unique_ptr<plugins::IVideoEncoder>
make_v4l2m2m_encoder(plugins::VideoCodecConfig cfg) {
    return std::make_unique<V4l2M2mEncoder>(std::move(cfg),
                                           &detail::open_m2m_device);
}

std::unique_ptr<plugins::IVideoDecoder>
make_v4l2m2m_decoder(plugins::VideoCodecConfig cfg) {
    return std::make_unique<V4l2M2mDecoder>(std::move(cfg),
                                           &detail::open_m2m_device);
}

void register_default_plugins() noexcept {
    static const int once = []() {
        static V4l2M2mEncoderFactory enc{&detail::open_m2m_device};
        static V4l2M2mDecoderFactory dec{&detail::open_m2m_device};
        core::PluginRegistry::instance().register_video_encoder(
            std::string_view{enc.id()}, &enc);
        core::PluginRegistry::instance().register_video_decoder(
            std::string_view{dec.id()}, &dec);
        return 1;
    }();
    (void)once;
}

}  // namespace nimrtc::v4l2m2m
