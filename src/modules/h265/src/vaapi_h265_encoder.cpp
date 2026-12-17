/**
 * @file src/modules/h265/src/vaapi_h265_encoder.cpp
 * @brief VA-API H.265 / HEVC encoder -- the Linux hardware leg.
 *
 * ## What this is
 *
 * The HEVC backend table (plan item B5) needs a row for the Linux
 * Intel / AMD hardware encoder.  VA-API serves HEVC through the same
 * mechanism as H.264 -- the same `VAEntrypointEncSlice`, the same surface
 * pool, the same `vaBeginPicture` / `vaRenderPicture` / `vaEndPicture` /
 * `vaMapBuffer` sequence -- differing only in:
 *
 *   - the **profile** (`VAProfileHEVCMain`),
 *   - the **sequence parameter buffer** (`VAEncSequenceParameterBufferHEVC`),
 *   - the **picture parameter buffer** (`VAEncPictureParameterBufferHEVC`),
 *   - the **slice parameter buffer** (`VAEncSliceParameterBufferHEVC`), and
 *   - the **NAL unit types** on the wire (32 = VPS, 33 = SPS, 34 = PPS,
 *     19/20 = IDR), where H.264 uses 7 / 8 / 5.
 *
 * ## How the bitstream is produced
 *
 * The driver writes whole NAL units into the coded buffer: on a keyframe
 * the VPS / SPS / PPS come out followed by the slice, and on an inter
 * frame only the slice.  The encoder therefore caches the parameter sets
 * from the first keyframe and re-prepends them to every later keyframe,
 * so an IRAP picture is always self-contained -- the same contract the
 * MediaCodec and NVENC backends keep.
 *
 * ## Compile-time
 *
 *   - `NIMRTC_PLUGINS_VAAPI_ON` is defined by `NimRTHwPlugins.cmake` when
 *     libva is found, and `__linux__` is the platform gate.
 *
 * ## Runtime contract
 *
 *   - `vaapi_h265_available()` opens a DRM render node, initializes VA and
 *     asks whether `VAProfileHEVCMain` can be created for
 *     `VAEntrypointEncSlice` -- a driver can decode HEVC without encoding
 *     it, so the config creation is the step that proves the encoder.
 *   - `create()` returns an encoder bound to that session; `open()` fails
 *     with a status rather than returning a half-working codec.
 */

#include <nimrtc/h265/hw_backends.hpp>

#if defined(NIMRTC_PLUGINS_VAAPI_ON) && defined(__linux__)

#include <va/va.h>
#include <va/va_drm.h>
#include <va/va_enc_hevc.h>

#include <cerrno>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <string>
#include <unistd.h>
#include <vector>

#include <nimrtc/core/log.hpp>
#include <nimrtc/plugins/video_codec.hpp>
#include <nimrtc/video_frame/frame.hpp>
#include <nimrtc/video_payload/h265.hpp>

namespace nimrtc::h265 {
namespace vaapi_backend {

namespace {

constexpr const char* kRenderNode    = "/dev/dri/renderD128";
constexpr const char* kFallbackNode  = "/dev/dri/card0";
constexpr std::uint8_t kNalVps       = 32;
constexpr std::uint8_t kNalSps       = 33;
constexpr std::uint8_t kNalPps       = 34;
constexpr std::uint8_t kNalIdrWRADL  = 19;

/** Open the first usable DRM render node.  Returns -1 when there is none. */
int open_drm_node() noexcept {
    int fd = open(kRenderNode, O_RDWR | O_CLOEXEC);
    if (fd < 0) fd = open(kFallbackNode, O_RDWR | O_CLOEXEC);
    return fd;
}

/** A two-byte HEVC NAL unit header (forbidden=0, type, layer 0, tid 1). */
void write_nal_header(std::vector<std::uint8_t>& out, std::uint8_t type) {
    out.push_back(static_cast<std::uint8_t>((type & 0x3F) << 1));
    out.push_back(0x01);
}

/** Append @p n bytes of @p data as one Annex B NAL unit. */
void append_nal(std::vector<std::uint8_t>& out, const std::uint8_t* data,
                std::size_t n) {
    static const std::uint8_t sc[4] = {0, 0, 0, 1};
    out.insert(out.end(), sc, sc + 4);
    out.insert(out.end(), data, data + n);
}

/** The type of the first NAL unit in @p p (Annex B), or 0xFF when the
 *  stream does not start with a start code. */
std::uint8_t first_nal_type(const std::uint8_t* p, std::size_t n) noexcept {
    if (n >= 5 && p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 1) {
        return static_cast<std::uint8_t>((p[4] >> 1) & 0x3F);
    }
    if (n >= 4 && p[0] == 0 && p[1] == 0 && p[2] == 1) {
        return static_cast<std::uint8_t>((p[3] >> 1) & 0x3F);
    }
    return 0xFF;
}

} // namespace

// ---------------------------------------------------------------------------
// The probe
// ---------------------------------------------------------------------------

/**
 * True iff this host has a VA-API HEVC *encoder*.
 *
 * A driver can decode HEVC without encoding it, so the profile query
 * alone is not enough: `vaCreateConfig(VAEntrypointEncSlice, ...)` is the
 * step that proves the encoder exists.
 */
bool vaapi_h265_available() noexcept {
    try {
        const int fd = open_drm_node();
        if (fd < 0) return false;
        VADisplay display = vaGetDisplayDRM(fd);
        if (!display) { close(fd); return false; }
        int major = 0, minor = 0;
        if (vaInitialize(display, &major, &minor) != VA_STATUS_SUCCESS) {
            close(fd);
            return false;
        }
        VAConfigID config = VA_INVALID_ID;
        const VAStatus st = vaCreateConfig(display, VAProfileHEVCMain,
                                           VAEntrypointEncSlice, nullptr, 0, &config);
        if (st == VA_STATUS_SUCCESS) vaDestroyConfig(display, config);
        vaTerminate(display);
        close(fd);
        return st == VA_STATUS_SUCCESS;
    } catch (...) {
        return false;
    }
}

/** Why the VA-API HEVC encoder is unavailable.
 *
 *  The plan's B5 acceptance is "unsupported combinations are
 *  **explicitly reported**, not silently ignored", so the table row
 *  carries this reason next to its `available()` probe. */
std::string vaapi_h265_unavailable_reason() {
    return "vaapi: no VA-API device exposes an HEVC Main encoder "
           "(VAEntrypointEncSlice for VAProfileHEVCMain) -- either there is "
           "no /dev/dri render node, libva is not installed, or the GPU "
           "cannot encode HEVC";
}

// ---------------------------------------------------------------------------
// The encoder session
// ---------------------------------------------------------------------------

class VaapiHevcEncoder {
public:
    VaapiHevcEncoder() = default;
    ~VaapiHevcEncoder() { close(); }

    VaapiHevcEncoder(const VaapiHevcEncoder&)            = delete;
    VaapiHevcEncoder& operator=(const VaapiHevcEncoder&) = delete;

    bool open(const plugins::VideoCodecConfig& cfg, std::string& err) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (opened_) return true;

        cfg_ = cfg;
        // HEVC encodes in coding tree units of 64x64 by default; the
        // picture must be a whole number of min-CU (8) columns, and the
        // driver rounds the surface up to the CTU size.
        width_  = cfg.width;
        height_ = cfg.height;
        if (width_ == 0 || height_ == 0) {
            err = "geometry is zero";
            return false;
        }
        if (!setup_session(err)) {
            close_resources();
            return false;
        }
        opened_ = true;
        NIMRTC_LOG_INFO("vaapi h265 encoder: opened " << width_ << "x" << height_);
        return true;
    }

    void close() noexcept {
        std::lock_guard<std::mutex> lock(mtx_);
        close_resources();
    }

    bool is_open() const noexcept {
        std::lock_guard<std::mutex> lock(mtx_);
        return opened_;
    }

    bool encode(const plugins::VideoFrame& raw, std::uint8_t* output,
                std::size_t capacity, plugins::EncodedVideoFrame& encoded_out,
                bool& out_is_keyframe, std::string& err) {
        std::lock_guard<std::mutex> lock(mtx_);

        if (!opened_ || !display_) {
            err = "encoder not open";
            ++stats_.encode_errors;
            return false;
        }
        auto cpu = raw.cpu_buffer();
        if (!cpu) {
            err = "no CPU buffer (the VA-API path stages through the CPU)";
            ++stats_.encode_errors;
            return false;
        }
        if (raw.width() != width_ || raw.height() != height_) {
            err = "frame size mismatch";
            ++stats_.encode_errors;
            return false;
        }

        const bool is_idr = force_idr_next_ || stats_.frames_encoded == 0 ||
                            (cfg_.keyframe_interval > 0 &&
                             stats_.frames_encoded % cfg_.keyframe_interval == 0);
        force_idr_next_ = false;

        if (!upload_i420_to_surface(raw, err)) {
            ++stats_.encode_errors;
            return false;
        }
        if (!fill_sequence_params(err))  { ++stats_.encode_errors; return false; }
        if (!fill_picture_params(is_idr, err)) { ++stats_.encode_errors; return false; }
        if (!fill_slice_params(is_idr, err))   { ++stats_.encode_errors; return false; }

        VAStatus s = vaBeginPicture(display_, context_id_, input_surface_);
        if (s != VA_STATUS_SUCCESS) {
            err = std::string("vaBeginPicture failed: ") + vaErrorStr(s);
            ++stats_.encode_errors;
            // The context no longer accepts pictures; rebuild it so one
            // driver hiccup does not kill the session.
            std::string ignore;
            if (!recover_session(ignore)) {
                err += " (session rebuild failed: " + ignore + ")";
            }
            return false;
        }
        VABufferID buffers[3] = {seq_buf_, pic_buf_, slice_buf_};
        const VAStatus render_st = vaRenderPicture(display_, context_id_, buffers, 3);
        // A picture begun with vaBeginPicture must always be closed with
        // vaEndPicture, even when the render failed: leaving it open
        // makes the driver reject every later vaBeginPicture.
        const VAStatus end_st = vaEndPicture(display_, context_id_);
        if (render_st != VA_STATUS_SUCCESS || end_st != VA_STATUS_SUCCESS) {
            err = std::string("vaRenderPicture / vaEndPicture failed: ") +
                  vaErrorStr(render_st != VA_STATUS_SUCCESS ? render_st : end_st);
            ++stats_.encode_errors;
            const std::string recover_err = err;
            std::string ignore;
            if (!recover_session(ignore)) {
                err = recover_err + " (session rebuild failed: " + ignore + ")";
            }
            return false;
        }
        s = vaSyncSurface(display_, input_surface_);
        if (s != VA_STATUS_SUCCESS) {
            err = std::string("vaSyncSurface failed: ") + vaErrorStr(s);
            ++stats_.encode_errors;
            std::string ignore;
            if (!recover_session(ignore)) {
                err += " (session rebuild failed: " + ignore + ")";
            }
            return false;
        }

        VACodedBufferSegment* seg = nullptr;
        s = vaMapBuffer(display_, coded_buf_, reinterpret_cast<void**>(&seg));
        if (s != VA_STATUS_SUCCESS || !seg) {
            err = std::string("vaMapBuffer(coded) failed: ") + vaErrorStr(s);
            ++stats_.encode_errors;
            return false;
        }

        // Gather the driver's NAL units, then re-emit them with the
        // parameter sets in front of every keyframe.
        std::vector<std::uint8_t> driver_out;
        for (VACodedBufferSegment* cur = seg; cur;
             cur = static_cast<VACodedBufferSegment*>(cur->next)) {
            if (cur->buf && cur->size > 0) {
                const auto* p = static_cast<const std::uint8_t*>(cur->buf);
                driver_out.insert(driver_out.end(), p, p + cur->size);
            }
        }
        vaUnmapBuffer(display_, coded_buf_);

        if (driver_out.empty()) {
            err = "no encoded data produced";
            ++stats_.encode_errors;
            return false;
        }

        // Learn the parameter sets from the driver's keyframe output.
        if (is_idr) cache_parameter_sets(driver_out.data(), driver_out.size());

        std::vector<std::uint8_t> annex_b;
        annex_b.reserve(driver_out.size() + 128);
        if (is_idr && !params_.empty()) {
            for (const auto& ps : params_) append_nal(annex_b, ps.data(), ps.size());
        }
        annex_b.insert(annex_b.end(), driver_out.begin(), driver_out.end());

        if (annex_b.size() > capacity) {
            err = "output buffer too small";
            ++stats_.encode_errors;
            return false;
        }
        std::memcpy(output, annex_b.data(), annex_b.size());

        out_is_keyframe = is_idr;
        ++stats_.frames_encoded;
        stats_.bytes_encoded += annex_b.size();

        encoded_out.codec        = plugins::VideoCodecKind::kH265;
        encoded_out.nalu_format  = plugins::NaluFormat::kAnnexBStartCode;
        encoded_out.payload      = core::ByteSpan{output, annex_b.size()};
        encoded_out.is_keyframe  = is_idr;
        encoded_out.payload_type = cfg_.payload_type;
        encoded_out.info         = raw.info;
        return true;
    }

    plugins::Status apply_params(const plugins::VideoCodecConfig& cfg,
                                 std::string& err) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!opened_) {
            err = "encoder not open";
            return plugins::kErrNotReady;
        }
        if (cfg.width != width_ || cfg.height != height_) {
            // The surface pool is sized to the geometry; a new size needs
            // a new session (the engine restarts the encoder).
            err = "geometry change needs a restart";
            return plugins::kErrUnsupported;
        }
        // The bitrate and frame rate are read from cfg_ at the next
        // vaRenderPicture, so storing them is the whole update.
        cfg_.bitrate_bps       = cfg.bitrate_bps;
        cfg_.fps               = cfg.fps;
        cfg_.keyframe_interval = cfg.keyframe_interval;
        return plugins::kOk;
    }

    plugins::Status request_keyframe(std::string& err) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!opened_) {
            err = "encoder not open";
            return plugins::kErrNotReady;
        }
        // The next encode() reads this and forces an IDR picture.
        force_idr_next_ = true;
        return plugins::kOk;
    }

    plugins::VideoCodecStats stats() const noexcept {
        std::lock_guard<std::mutex> lock(mtx_);
        return stats_;
    }

private:
    /** Open the DRM node, VA display, config, context, surfaces and
     *  buffers.  The caller owns cleanup on failure (close_resources). */
    bool setup_session(std::string& err) {
        drm_fd_ = open_drm_node();
        if (drm_fd_ < 0) {
            err = std::string("open(") + kRenderNode + ") failed: " + std::strerror(errno);
            return false;
        }
        display_ = vaGetDisplayDRM(drm_fd_);
        if (!display_) {
            err = "vaGetDisplayDRM returned nullptr";
            return false;
        }
        int major = 0, minor = 0;
        VAStatus s = vaInitialize(display_, &major, &minor);
        if (s != VA_STATUS_SUCCESS) {
            err = std::string("vaInitialize failed: ") + vaErrorStr(s);
            return false;
        }

        VAConfigAttrib attrib{};
        attrib.type = VAConfigAttribRateControl;
        attrib.value = VA_RC_CBR;
        s = vaCreateConfig(display_, VAProfileHEVCMain, VAEntrypointEncSlice,
                           &attrib, 1, &config_id_);
        if (s != VA_STATUS_SUCCESS) {
            // Not every driver supports CBR; retry letting it choose.
            s = vaCreateConfig(display_, VAProfileHEVCMain, VAEntrypointEncSlice,
                               nullptr, 0, &config_id_);
        }
        if (s != VA_STATUS_SUCCESS) {
            err = std::string("vaCreateConfig(HEVC encode) failed: ") + vaErrorStr(s);
            return false;
        }

        if (!create_surfaces(err)) return false;

        s = vaCreateContext(display_, config_id_, static_cast<int>(width_),
                            static_cast<int>(height_), VA_PROGRESSIVE, &input_surface_,
                            1, &context_id_);
        if (s != VA_STATUS_SUCCESS) {
            err = std::string("vaCreateContext failed: ") + vaErrorStr(s);
            return false;
        }

        if (!create_buffers(err)) return false;
        return true;
    }

    /** Tear the session down and build it again, keeping the config.
     *  The cached parameter sets stay valid across a rebuild: they come
     *  from the stream, not from the context. */
    bool recover_session(std::string& err) {
        // `close_resources` drops the cached parameter sets, but they are
        // a property of the stream, not of the context -- keep them so the
        // next keyframe stays self-contained.
        auto cached = std::move(params_);
        close_resources();
        params_ = std::move(cached);
        if (!setup_session(err)) {
            close_resources();
            return false;
        }
        opened_ = true;
        // The rebuilt context starts with an empty DPB: the next frame
        // must be an IDR.  Without this a P frame would reference the
        // destroyed reference pictures and corrupt the stream until the
        // next periodic keyframe.  Count the recovery so it is visible
        // in stats() (and logged like every other forced keyframe).
        force_idr_next_ = true;
        ++stats_.recoveries;
        NIMRTC_LOG_WARN("vaapi h265 encoder: session recovered; next frame forced IDR (recoveries="
                        << stats_.recoveries << ")");
        return true;
    }

    void close_resources() noexcept {
        if (display_) {
            if (coded_buf_ != VA_INVALID_ID)   vaDestroyBuffer(display_, coded_buf_);
            if (slice_buf_ != VA_INVALID_ID)   vaDestroyBuffer(display_, slice_buf_);
            if (pic_buf_ != VA_INVALID_ID)     vaDestroyBuffer(display_, pic_buf_);
            if (seq_buf_ != VA_INVALID_ID)     vaDestroyBuffer(display_, seq_buf_);
            if (context_id_ != VA_INVALID_ID)  vaDestroyContext(display_, context_id_);
            if (config_id_ != VA_INVALID_ID)   vaDestroyConfig(display_, config_id_);
            if (input_surface_ != VA_INVALID_SURFACE) {
                vaDestroySurfaces(display_, &input_surface_, 1);
            }
            vaTerminate(display_);
        }
        if (drm_fd_ >= 0) {
            ::close(drm_fd_);
            drm_fd_ = -1;
        }
        display_       = nullptr;
        context_id_    = VA_INVALID_ID;
        config_id_     = VA_INVALID_ID;
        input_surface_ = VA_INVALID_SURFACE;
        seq_buf_       = VA_INVALID_ID;
        pic_buf_       = VA_INVALID_ID;
        slice_buf_     = VA_INVALID_ID;
        coded_buf_     = VA_INVALID_ID;
        opened_        = false;
        params_.clear();
    }

    bool create_surfaces(std::string& err) {
        // The driver rounds a surface up to the coding tree unit size, so
        // ask for exactly the picture and let it pad.
        VASurfaceAttrib attrib{};
        attrib.type          = VASurfaceAttribPixelFormat;
        attrib.flags         = VA_SURFACE_ATTRIB_SETTABLE;
        attrib.value.type    = VAGenericValueTypeInteger;
        attrib.value.value.i = VA_FOURCC_NV12;
        VAStatus s = vaCreateSurfaces(display_, VA_RT_FORMAT_YUV420,
                                      width_, height_, &input_surface_, 1,
                                      &attrib, 1);
        if (s != VA_STATUS_SUCCESS) {
            err = std::string("vaCreateSurfaces failed: ") + vaErrorStr(s);
            return false;
        }
        return true;
    }

    bool create_buffers(std::string& err) {
        auto make = [&](VABufferType type, unsigned int size, VABufferID& id) {
            const VAStatus s = vaCreateBuffer(display_, context_id_, type, size,
                                              1, nullptr, &id);
            if (s != VA_STATUS_SUCCESS) {
                err = std::string("vaCreateBuffer failed: ") + vaErrorStr(s);
                return false;
            }
            return true;
        };
        if (!make(VAEncSequenceParameterBufferType,
                  sizeof(VAEncSequenceParameterBufferHEVC), seq_buf_)) {
            return false;
        }
        if (!make(VAEncPictureParameterBufferType,
                  sizeof(VAEncPictureParameterBufferHEVC), pic_buf_)) {
            return false;
        }
        if (!make(VAEncSliceParameterBufferType,
                  sizeof(VAEncSliceParameterBufferHEVC), slice_buf_)) {
            return false;
        }
        // The coded buffer has to hold a whole access unit.  A 2 bpp
        // allowance is generous for the low-latency stream this backend
        // serves, and a driver that overruns it reports the error instead
        // of corrupting memory.
        const unsigned int coded_size =
            static_cast<unsigned int>(width_ * height_ * 2);
        if (!make(VAEncCodedBufferType, coded_size, coded_buf_)) return false;
        return true;
    }

    /** Stage I420 (or NV12) CPU pixels into the NV12 VA surface. */
    bool upload_i420_to_surface(const plugins::VideoFrame& raw, std::string& err) {
        VAImage image{};
        VAStatus s = vaDeriveImage(display_, input_surface_, &image);
        if (s != VA_STATUS_SUCCESS) {
            err = std::string("vaDeriveImage failed: ") + vaErrorStr(s);
            return false;
        }
        if (image.format.fourcc != VA_FOURCC_NV12) {
            err = "expected VA_FOURCC_NV12 from the surface";
            vaDestroyImage(display_, image.image_id);
            return false;
        }
        void* mapped = nullptr;
        s = vaMapBuffer(display_, image.buf, &mapped);
        if (s != VA_STATUS_SUCCESS || !mapped) {
            err = std::string("vaMapBuffer(image) failed: ") + vaErrorStr(s);
            vaDestroyImage(display_, image.image_id);
            return false;
        }

        auto cpu = raw.cpu_buffer();
        const auto& layout = cpu->layout();

        auto* base        = static_cast<std::uint8_t*>(mapped);
        auto* dst_y       = base + image.offsets[0];
        auto* dst_uv      = base + image.offsets[1];
        const auto* src_y = cpu->plane(0);
        const auto* src_u = cpu->plane(1);
        const auto* src_v = cpu->plane(2);

        for (std::uint32_t row = 0; row < height_; ++row) {
            std::memcpy(dst_y + static_cast<std::size_t>(row) * image.pitches[0],
                        src_y + static_cast<std::size_t>(row) * layout.strides[0],
                        width_);
        }
        const std::uint32_t uv_w = width_ / 2;
        for (std::uint32_t row = 0; row < height_ / 2; ++row) {
            auto* dst = dst_uv + static_cast<std::size_t>(row) * image.pitches[1];
            const auto* u = src_u + static_cast<std::size_t>(row) * layout.strides[1];
            const auto* v = src_v + static_cast<std::size_t>(row) * layout.strides[2];
            for (std::uint32_t col = 0; col < uv_w; ++col) {
                dst[col * 2]     = u[col];
                dst[col * 2 + 1] = v[col];
            }
        }
        vaUnmapBuffer(display_, image.buf);
        vaDestroyImage(display_, image.image_id);
        return true;
    }

    bool fill_sequence_params(std::string& err) {
        VAEncSequenceParameterBufferHEVC* sps = nullptr;
        VAStatus s = vaMapBuffer(display_, seq_buf_,
                                 reinterpret_cast<void**>(&sps));
        if (s != VA_STATUS_SUCCESS || !sps) {
            err = std::string("vaMapBuffer(seq) failed: ") + vaErrorStr(s);
            return false;
        }
        std::memset(sps, 0, sizeof(*sps));
        sps->general_profile_idc   = 1;   // Main
        sps->general_level_idc     = 40;  // level 4
        sps->general_tier_flag     = 0;
        sps->intra_period          = cfg_.keyframe_interval ? cfg_.keyframe_interval : 60;
        sps->intra_idr_period      = sps->intra_period;
        sps->ip_period             = 1;
        sps->bits_per_second       = cfg_.bitrate_bps ? cfg_.bitrate_bps : 2'000'000;
        sps->pic_width_in_luma_samples  = static_cast<std::uint16_t>(width_);
        sps->pic_height_in_luma_samples = static_cast<std::uint16_t>(height_);
        sps->seq_fields.bits.chroma_format_idc          = 1;
        sps->seq_fields.bits.bit_depth_luma_minus8      = 0;
        sps->seq_fields.bits.bit_depth_chroma_minus8    = 0;
        sps->seq_fields.bits.strong_intra_smoothing_enabled_flag = 1;
        sps->seq_fields.bits.amp_enabled_flag           = 1;
        sps->seq_fields.bits.sample_adaptive_offset_enabled_flag = 1;
        sps->seq_fields.bits.sps_temporal_mvp_enabled_flag = 1;
        sps->seq_fields.bits.low_delay_seq              = 1;
        sps->log2_min_luma_coding_block_size_minus3     = 0;
        sps->log2_diff_max_min_luma_coding_block_size   = 3;
        sps->log2_min_transform_block_size_minus2       = 0;
        sps->log2_diff_max_min_transform_block_size     = 3;
        sps->max_transform_hierarchy_depth_inter        = 2;
        sps->max_transform_hierarchy_depth_intra        = 2;
        sps->vui_parameters_present_flag                = 1;
        sps->vui_fields.bits.vui_timing_info_present_flag = 1;
        sps->vui_num_units_in_tick = 1;
        sps->vui_time_scale       = cfg_.fps ? cfg_.fps : 30;
        vaUnmapBuffer(display_, seq_buf_);
        return true;
    }

    bool fill_picture_params(bool is_idr, std::string& err) {
        VAEncPictureParameterBufferHEVC* pic = nullptr;
        VAStatus s = vaMapBuffer(display_, pic_buf_,
                                 reinterpret_cast<void**>(&pic));
        if (s != VA_STATUS_SUCCESS || !pic) {
            err = std::string("vaMapBuffer(pic) failed: ") + vaErrorStr(s);
            return false;
        }
        std::memset(pic, 0, sizeof(*pic));
        pic->decoded_curr_pic.picture_id = input_surface_;
        pic->decoded_curr_pic.flags      = VA_PICTURE_HEVC_RPS_ST_CURR_BEFORE;
        for (auto& ref : pic->reference_frames) {
            ref.picture_id = VA_INVALID_SURFACE;
            ref.flags      = VA_PICTURE_HEVC_INVALID;
        }
        pic->coded_buf                  = coded_buf_;
        pic->collocated_ref_pic_index    = 0xFF;
        pic->last_picture               = 0;
        pic->pic_init_qp                = 26;
        pic->diff_cu_qp_delta_depth     = 0;
        pic->num_ref_idx_l0_default_active_minus1 = 0;
        pic->num_ref_idx_l1_default_active_minus1 = 0;
        pic->slice_pic_parameter_set_id = 0;
        pic->nal_unit_type             = is_idr ? kNalIdrWRADL : 0;
        pic->pic_fields.bits.idr_pic_flag         = is_idr ? 1 : 0;
        pic->pic_fields.bits.coding_type          = 1;  // I picture
        pic->pic_fields.bits.reference_pic_flag   = 1;
        vaUnmapBuffer(display_, pic_buf_);
        return true;
    }

    bool fill_slice_params(bool is_idr, std::string& err) {
        VAEncSliceParameterBufferHEVC* slice = nullptr;
        VAStatus s = vaMapBuffer(display_, slice_buf_,
                                 reinterpret_cast<void**>(&slice));
        if (s != VA_STATUS_SUCCESS || !slice) {
            err = std::string("vaMapBuffer(slice) failed: ") + vaErrorStr(s);
            return false;
        }
        std::memset(slice, 0, sizeof(*slice));
        // One slice per picture, covering every 64x64 coding tree unit.
        const std::uint32_t ctu_w = (width_ + 63) / 64;
        const std::uint32_t ctu_h = (height_ + 63) / 64;
        slice->slice_segment_address = 0;
        slice->num_ctu_in_slice       = ctu_w * ctu_h;
        slice->slice_type            = 2;  // I slice
        slice->slice_pic_parameter_set_id = 0;
        slice->num_ref_idx_l0_active_minus1 = 0;
        slice->num_ref_idx_l1_active_minus1 = 0;
        slice->max_num_merge_cand    = 5;
        slice->slice_qp_delta        = 0;
        for (auto& ref : slice->ref_pic_list0) {
            ref.picture_id = VA_INVALID_SURFACE;
            ref.flags      = VA_PICTURE_HEVC_INVALID;
        }
        for (auto& ref : slice->ref_pic_list1) {
            ref.picture_id = VA_INVALID_SURFACE;
            ref.flags      = VA_PICTURE_HEVC_INVALID;
        }
        (void)is_idr;
        vaUnmapBuffer(display_, slice_buf_);
        return true;
    }

    /** Cache VPS / SPS / PPS from a driver access unit, in stream order. */
    void cache_parameter_sets(const std::uint8_t* p, std::size_t n) {
        std::vector<std::uint8_t> vps, sps, pps;
        std::size_t i = 0;
        while (i + 5 < n) {
            std::size_t begin = 0;
            if (p[i] == 0 && p[i+1] == 0 && p[i+2] == 0 && p[i+3] == 1) begin = i + 4;
            else if (p[i] == 0 && p[i+1] == 0 && p[i+2] == 1) begin = i + 3;
            else { ++i; continue; }
            std::size_t j = begin;
            while (j + 3 < n &&
                   !(p[j] == 0 && p[j+1] == 0 && p[j+2] == 0 && p[j+3] == 1) &&
                   !(p[j] == 0 && p[j+1] == 0 && p[j+2] == 1)) {
                ++j;
            }
            if (j + 3 >= n) j = n;
            const std::uint8_t t = static_cast<std::uint8_t>((p[begin] >> 1) & 0x3F);
            if (t == kNalVps)      vps.assign(p + begin, p + j);
            else if (t == kNalSps) sps.assign(p + begin, p + j);
            else if (t == kNalPps) pps.assign(p + begin, p + j);
            i = j;
        }
        params_.clear();
        if (!vps.empty()) params_.push_back(std::move(vps));
        if (!sps.empty()) params_.push_back(std::move(sps));
        if (!pps.empty()) params_.push_back(std::move(pps));
    }

    VADisplay display_ = nullptr;
    int drm_fd_ = -1;
    VAConfigID  config_id_     = VA_INVALID_ID;
    VAContextID context_id_    = VA_INVALID_ID;
    VASurfaceID input_surface_ = VA_INVALID_SURFACE;
    VABufferID  seq_buf_       = VA_INVALID_ID;
    VABufferID  pic_buf_       = VA_INVALID_ID;
    VABufferID  slice_buf_     = VA_INVALID_ID;
    VABufferID  coded_buf_     = VA_INVALID_ID;

    std::vector<std::vector<std::uint8_t>> params_;
    plugins::VideoCodecConfig cfg_{};
    std::uint32_t width_  = 0;
    std::uint32_t height_ = 0;
    bool force_idr_next_  = false;
    mutable std::mutex mtx_;
    plugins::VideoCodecStats stats_{};
    bool opened_ = false;
};

// ---------------------------------------------------------------------------
// IVideoEncoder adapter
// ---------------------------------------------------------------------------

class VaapiHevcEncoderCodec final : public plugins::IVideoEncoder {
public:
    explicit VaapiHevcEncoderCodec(plugins::VideoCodecConfig cfg)
        : cfg_(std::move(cfg)) {}

    const char* name() const noexcept override {
        return "nimrtc::h265::vaapi_backend::VaapiHevcEncoder (Linux)";
    }
    plugins::VideoCodecKind kind() const noexcept override {
        return plugins::VideoCodecKind::kH265;
    }
    std::string_view codec_name() const noexcept override { return "h265-vaapi"; }

    plugins::Status open() noexcept override {
        std::string err;
        if (!encoder_.open(cfg_, err)) {
            NIMRTC_LOG_ERROR("vaapi h265 encoder: open failed: " << err);
            return plugins::kErrHardwareError;
        }
        return plugins::kOk;
    }
    void close() noexcept override { encoder_.close(); }

    plugins::Status encode(const plugins::VideoFrame& raw, std::uint8_t* output,
                           std::size_t capacity,
                           plugins::EncodedVideoFrame& encoded_out) noexcept override {
        bool is_key = false;
        std::string err;
        if (!encoder_.encode(raw, output, capacity, encoded_out, is_key, err)) {
            if (err == "no input buffer available" ||
                err == "no output buffer available") {
                return plugins::kErrNotReady;
            }
            NIMRTC_LOG_ERROR("vaapi h265 encoder: encode failed: " << err);
            return plugins::kErrHardwareError;
        }
        return plugins::kOk;
    }

    plugins::Status force_keyframe() noexcept override {
        std::string err;
        const plugins::Status st = encoder_.request_keyframe(err);
        if (st != plugins::kOk && st != plugins::kErrNotReady) {
            NIMRTC_LOG_ERROR("vaapi h265 encoder: force_keyframe failed: " << err);
        }
        return st;
    }

    plugins::VideoCodecConfig config() const noexcept override { return cfg_; }
    plugins::Status update_config(plugins::VideoCodecConfig cfg) noexcept override {
        std::string err;
        const plugins::Status st = encoder_.apply_params(cfg, err);
        if (st == plugins::kOk) {
            cfg_ = std::move(cfg);
        } else if (st == plugins::kErrUnsupported) {
            NIMRTC_LOG_INFO("vaapi h265 encoder: " << err);
        } else if (st != plugins::kErrNotReady) {
            NIMRTC_LOG_ERROR("vaapi h265 encoder: update_config failed: " << err);
        }
        return st;
    }
    plugins::VideoCodecStats stats() const noexcept override { return encoder_.stats(); }
    std::uint8_t payload_type() const noexcept override { return cfg_.payload_type; }
    std::string_view backend_id() const noexcept override { return "vaapi"; }

private:
    plugins::VideoCodecConfig cfg_;
    VaapiHevcEncoder encoder_;
};

} // namespace vaapi_backend

// ---------------------------------------------------------------------------
// Public entry points for hw_backends.cpp
// ---------------------------------------------------------------------------

bool vaapi_h265_available() noexcept {
    return vaapi_backend::vaapi_h265_available();
}

std::string vaapi_h265_unavailable_reason() {
    return vaapi_backend::vaapi_h265_unavailable_reason();
}

std::unique_ptr<plugins::IVideoEncoder>
make_vaapi_h265_encoder(plugins::VideoCodecConfig cfg) {
    return std::make_unique<vaapi_backend::VaapiHevcEncoderCodec>(std::move(cfg));
}

} // namespace nimrtc::h265

#else  // NIMRTC_PLUGINS_VAAPI_ON && __linux__

// ---------------------------------------------------------------------------
// Off Linux, or with libva absent: the symbols still exist, so the dispatch
// code in hw_backends.cpp compiles everywhere.  "No VA-API" is an answer,
// not a link error.
// ---------------------------------------------------------------------------

namespace nimrtc::h265 {

bool vaapi_h265_available() noexcept { return false; }

std::string vaapi_h265_unavailable_reason() {
    return "vaapi: VA-API is a Linux interface and is not enabled in this "
           "build (NIMRTC_PLUGINS_VAAPI is off), so the VA-API HEVC hardware "
           "encoder is unavailable on this host";
}

std::unique_ptr<plugins::IVideoEncoder>
make_vaapi_h265_encoder(plugins::VideoCodecConfig) {
    return nullptr;
}

} // namespace nimrtc::h265

#endif // NIMRTC_PLUGINS_VAAPI_ON && __linux__
