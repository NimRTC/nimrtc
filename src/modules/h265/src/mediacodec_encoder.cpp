/**
 * @file src/modules/h265/src/mediacodec_encoder.cpp
 * @brief Android MediaCodec H.265 / HEVC encoder + decoder (NDK AMediaCodec).
 *
 * ## What this is
 *
 * The Android platform's hardware codec, reached through the NDK's
 * `AMediaCodec` API (`<media/NdkMediaCodec.h>`, `libmediandk`).  It is
 * the Android row of the backend ladder in `hw_backends.cpp`
 * (priority 420, between NVDEC 430 and VideoToolbox 400).
 *
 * This is the HEVC sibling of `src/modules/h264/src/mediacodec_encoder.cpp`:
 * the session handling, the ByteBuffer plumbing and the drain loops are
 * the same shape, and only the codec-specific parts differ:
 *
 *  - the MIME is `"video/hevc"` instead of `"video/avc"`,
 *  - an HEVC NAL unit has a two-byte header, and the parameter sets are
 *    VPS (32) / SPS (33) / PPS (34) instead of SPS (7) / PPS (8),
 *  - the keyframe NAL types are the IRAP range 16..21 (BLA / IDR /
 *    CRA), not the single IDR type 5.
 *
 * ## Why a ByteBuffer path, not a Surface
 *
 * The engine feeds the codec an I420 CPU frame and expects I420 CPU
 * pixels back, so this backend uses the ByteBuffer API:
 *
 *   - encode: queue an I420 frame on the input buffer, drain the output
 *     buffer, and hand the Annex B access unit back to the caller.
 *   - decode: queue an Annex B access unit, drain, read NV12 out and
 *     convert it to I420 into the caller's planes (or an owned buffer).
 *
 * ## Off Android
 *
 * The three entry symbols are still exported, as stubs
 * (`available() == false`, factories return `nullptr`), so the dispatch
 * in `hw_backends.cpp` compiles on every platform.
 */

#include <nimrtc/h265/hw_backends.hpp>

#if defined(__ANDROID__)

#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>

#include <algorithm>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <dlfcn.h>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <nimrtc/core/log.hpp>
#include <nimrtc/h265/codec_plugin.hpp>
#include <nimrtc/plugins/video_codec.hpp>
#include <nimrtc/video_frame/frame.hpp>

namespace nimrtc::h265::mediacodec_backend {

namespace {

/**
 * Ensure this process has a binder thread pool.
 *
 * `AMediaCodec` delivers buffer-callback events over binder.  A process
 * that never started a thread pool (a bare shell / CLI tool, for example)
 * has "Thread Pool max thread count is 0": the codec queues and consumes
 * input but its work-done callbacks are never delivered, so no output
 * frame ever appears and `stop()` / `delete()` block forever.  Apps get a
 * pool from the framework; native tools must start it themselves.
 *
 * `libbinder_ndk` exports the two C entry points but the NDK ships no
 * public header for them, so they are declared here.  Idempotent, and
 * safe to call from several threads.
 */
/**
 * Ensure this process has a binder thread pool.
 *
 * `AMediaCodec` delivers buffer-callback events over binder.  A process
 * that never started a thread pool (a bare shell / CLI tool, for example)
 * has "Thread Pool max thread count is 0": the codec queues and consumes
 * input but its work-done callbacks are never delivered, so no output
 * frame ever appears and `stop()` / `delete()` block forever.  Apps get a
 * pool from the framework; native tools must start it themselves.
 *
 * The two entry points live in the platform's `libbinder_ndk`, but the
 * NDK only ships a link stub for them from API 29, while this project's
 * Android floor is API 26.  They are resolved at run time through
 * `dlsym` instead (the library is preloaded in every Android process), so
 * there is no link-time dependency and no API-level guard.  Idempotent,
 * and safe to call from several threads.
 */
void ensure_binder_thread_pool() noexcept {
    static std::once_flag once;
    std::call_once(once, [] {
        using SetMaxFn  = int (*)(unsigned);
        using StartFn   = void (*)();
        void* h         = dlopen("libbinder_ndk.so", RTLD_NOW | RTLD_NOLOAD);
        if (!h) h       = dlopen("libbinder_ndk.so", RTLD_NOW);
        if (!h) return;
        auto set_max    = reinterpret_cast<SetMaxFn>(dlsym(h, "ABinderProcess_setThreadPoolMaxThreadCount"));
        auto start      = reinterpret_cast<StartFn>(dlsym(h, "ABinderProcess_startThreadPool"));
        if (set_max && start) {
            set_max(4);
            start();
        }
    });
}

constexpr const char* kMime        = "video/hevc";
constexpr std::uint8_t kNalVps      = 32;
constexpr std::uint8_t kNalSps      = 33;
constexpr std::uint8_t kNalPps      = 34;
// HEVC IRAP range: BLA_W_LP (16) .. CRA_NUT (21) are all keyframes.
constexpr std::uint8_t kNalIrapMin  = 16;
constexpr std::uint8_t kNalIrapMax  = 21;

// ---------------------------------------------------------------------------
// Small RAII wrappers for the AMediaCodec / AMediaFormat handles.
// ---------------------------------------------------------------------------

struct CodecDeleter {
    void operator()(AMediaCodec* c) const noexcept {
        if (c) {
            AMediaCodec_stop(c);
            AMediaCodec_delete(c);
        }
    }
};

struct FormatDeleter {
    void operator()(AMediaFormat* f) const noexcept {
        if (f) AMediaFormat_delete(f);
    }
};

using CodecPtr  = std::unique_ptr<AMediaCodec, CodecDeleter>;
using FormatPtr = std::unique_ptr<AMediaFormat, FormatDeleter>;

/**
 * Probe whether the platform exposes an HEVC codec in @p direction.
 *
 * `AMediaCodec_createEncoderByType` / `...DecoderByType` actually
 * instantiate the codec, which is the honest probe: a device that lists
 * the MIME but cannot open it would answer "available" and then fail on
 * the first frame.
 */
bool probe(const char* mime, bool encoder) noexcept {
    ensure_binder_thread_pool();
    AMediaCodec* c = encoder ? AMediaCodec_createEncoderByType(mime)
                             : AMediaCodec_createDecoderByType(mime);
    if (!c) return false;
    AMediaCodec_delete(c);
    return true;
}

/** HEVC NAL unit type from the first header byte (ITU-T H.265 §7.4.2.2). */
constexpr std::uint8_t nal_type_of(std::uint8_t first_byte) noexcept {
    return static_cast<std::uint8_t>((first_byte >> 1) & 0x3F);
}

/** True if @p first_byte starts an IRAP (keyframe) NAL unit. */
constexpr bool is_irap(std::uint8_t first_byte) noexcept {
    const std::uint8_t t = nal_type_of(first_byte);
    return t >= kNalIrapMin && t <= kNalIrapMax;
}

/**
 * NV12 -> I420 into three separate planes.
 *
 * The platform's output buffer is not tightly packed: each plane starts at
 * a row boundary padded to the codec's stride, and the picture may sit in
 * a taller slice.  @p uv_stride / @p slice_height come from the output
 * format (`stride`, `slice-height`); when the platform does not report
 * them they are 0 and the visible geometry is used.
 */
void nv12_to_i420(const std::uint8_t* nv12, std::uint32_t w, std::uint32_t h,
                  std::uint8_t* y_out, std::uint8_t* u_out,
                  std::uint8_t* v_out, std::uint32_t y_stride = 0,
                  std::uint32_t uv_stride = 0,
                  std::uint32_t slice_height = 0) noexcept {
    const std::uint32_t ys = y_stride ? y_stride : w;
    const std::uint32_t uvs = uv_stride ? uv_stride : ys;
    const std::uint32_t sh = slice_height ? slice_height : h;
    for (std::uint32_t row = 0; row < h; ++row) {
        std::memcpy(y_out + static_cast<std::size_t>(row) * w,
                    nv12 + static_cast<std::size_t>(row) * ys, w);
    }
    const std::uint8_t* uv = nv12 + static_cast<std::size_t>(sh) * ys;
    const std::size_t uv_w = w / 2;
    const std::size_t uv_h = h / 2;
    for (std::size_t row = 0; row < uv_h; ++row) {
        for (std::size_t col = 0; col < uv_w; ++col) {
            u_out[row * uv_w + col] = uv[(row * uvs) + (col * 2)];
            v_out[row * uv_w + col] = uv[(row * uvs) + (col * 2) + 1];
        }
    }
}

/**
 * Build the input format for the encoder.
 *
 * The values here are the ones the NDK documentation names for a video
 * encoder; every one that is left out falls back to a platform default
 * that is usually wrong for a live stream.
 */
FormatPtr make_encoder_format(const plugins::VideoCodecConfig& cfg) {
    FormatPtr fmt(AMediaFormat_new());
    if (!fmt) return nullptr;

    AMediaFormat_setString(fmt.get(), AMEDIAFORMAT_KEY_MIME, kMime);
    AMediaFormat_setInt32(fmt.get(), AMEDIAFORMAT_KEY_WIDTH,
                          static_cast<int32_t>(cfg.width));
    AMediaFormat_setInt32(fmt.get(), AMEDIAFORMAT_KEY_HEIGHT,
                          static_cast<int32_t>(cfg.height));

    // Bitrate: the engine may leave it at 0 ("codec default").  A live
    // 720p30 stream needs a few hundred kbit/s, so a zero is replaced
    // with a reasonable floor rather than handed to the platform as-is.
    const std::uint32_t bitrate = cfg.bitrate_bps ? cfg.bitrate_bps : 2'000'000u;
    AMediaFormat_setInt32(fmt.get(), AMEDIAFORMAT_KEY_BIT_RATE,
                          static_cast<int32_t>(bitrate));

    const std::uint32_t fps = cfg.fps ? cfg.fps : 30u;
    AMediaFormat_setInt32(fmt.get(), AMEDIAFORMAT_KEY_FRAME_RATE,
                          static_cast<int32_t>(fps));

    // The I-frame interval is in seconds on the platform API.
    const std::uint32_t kf = cfg.keyframe_interval ? cfg.keyframe_interval : 60u;
    AMediaFormat_setInt32(fmt.get(), AMEDIAFORMAT_KEY_I_FRAME_INTERVAL,
                          static_cast<int32_t>(kf / fps ? kf / fps : 1u));

    // Colour plane bit depth: 8-bit 4:2:0 is the only format the engine
    // produces, so say so explicitly.
    // MediaCodecInfo::ColorFormat: 19 = YUV420Planar (I420),
    // 21 = YUV420SemiPlanar (NV12).  We feed I420, so it must be 19.
    AMediaFormat_setInt32(fmt.get(), AMEDIAFORMAT_KEY_COLOR_FORMAT, 19);  // YUV420Planar
    return fmt;
}

FormatPtr make_decoder_format(const plugins::VideoCodecConfig& cfg,
                              const std::vector<std::uint8_t>& csd = {}) {
    FormatPtr fmt(AMediaFormat_new());
    if (!fmt) return nullptr;
    AMediaFormat_setString(fmt.get(), AMEDIAFORMAT_KEY_MIME, kMime);
    // A decoder cannot be configured with the MIME alone: the platform
    // rejects the format with AMEDIA_ERROR_UNSUPPORTED (-10000) when the
    // geometry is missing.  The engine knows the negotiated size, so set
    // it here; the real geometry is still re-read from the output format
    // once the decoder starts.
    if (cfg.width > 0) {
        AMediaFormat_setInt32(fmt.get(), AMEDIAFORMAT_KEY_WIDTH,
                              static_cast<int32_t>(cfg.width));
    }
    if (cfg.height > 0) {
        AMediaFormat_setInt32(fmt.get(), AMEDIAFORMAT_KEY_HEIGHT,
                              static_cast<int32_t>(cfg.height));
    }
    // The parameter sets (VPS/SPS/PPS) must be handed to the decoder out of
    // band as csd-0: the HEVC decoder on Android does not pick them up from
    // the bitstream alone (verified on device: in-band only decodes nothing).
    if (!csd.empty()) {
        AMediaFormat_setBuffer(fmt.get(), "csd-0", csd.data(), csd.size());
    }
    return fmt;
}

/**
 * Collect VPS / SPS / PPS from an Annex B access unit into @p out, in
 * stream order, each prefixed with a 4-byte start code (the form csd-0
 * takes).  Returns false when no parameter set is present.
 */
bool collect_parameter_sets(const std::uint8_t* p, std::size_t n,
                            std::vector<std::uint8_t>& out) {
    static const std::uint8_t kStartCode[4] = {0, 0, 0, 1};
    bool found = false;
    std::size_t i = 0;
    while (i + 5 < n) {
        std::size_t begin = 0;
        if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 0 && p[i + 3] == 1) {
            begin = i + 4;
        } else if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1) {
            begin = i + 3;
        } else {
            ++i;
            continue;
        }
        std::size_t j = begin;
        while (j + 3 < n &&
               !(p[j] == 0 && p[j + 1] == 0 && p[j + 2] == 0 && p[j + 3] == 1) &&
               !(p[j] == 0 && p[j + 1] == 0 && p[j + 2] == 1)) {
            ++j;
        }
        if (j + 3 >= n) j = n;
        const std::uint8_t t = nal_type_of(p[begin]);
        if (t == kNalVps || t == kNalSps || t == kNalPps) {
            out.insert(out.end(), kStartCode, kStartCode + 4);
            out.insert(out.end(), p + begin, p + j);
            found = true;
        }
        i = j;
    }
    return found;
}

/**
 * The encoder session: one AMediaCodec in encoder mode, plus the cached
 * VPS / SPS / PPS so every keyframe is independently decodable.
 */
class MediaCodecEncoder {
public:
    MediaCodecEncoder() = default;
    ~MediaCodecEncoder() { close(); }

    MediaCodecEncoder(const MediaCodecEncoder&)            = delete;
    MediaCodecEncoder& operator=(const MediaCodecEncoder&) = delete;

    bool open(const plugins::VideoCodecConfig& cfg, std::string& err) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (opened_) return true;

        cfg_ = cfg;
        ensure_binder_thread_pool();
        codec_.reset(AMediaCodec_createEncoderByType(kMime));
        if (!codec_) {
            err = "AMediaCodec_createEncoderByType(video/hevc) failed";
            return false;
        }

        FormatPtr fmt = make_encoder_format(cfg);
        if (!fmt) {
            err = "AMediaFormat_new failed";
            codec_.reset();
            return false;
        }

        media_status_t st = AMediaCodec_configure(
            codec_.get(), fmt.get(), nullptr, nullptr,
            AMEDIACODEC_CONFIGURE_FLAG_ENCODE);
        if (st != AMEDIA_OK) {
            err = "AMediaCodec_configure(encode) failed: " + std::to_string(st);
            codec_.reset();
            return false;
        }

        st = AMediaCodec_start(codec_.get());
        if (st != AMEDIA_OK) {
            err = "AMediaCodec_start(encode) failed: " + std::to_string(st);
            codec_.reset();
            return false;
        }

        opened_ = true;
        NIMRTC_LOG_INFO("mediacodec h265 encoder: opened " << cfg.width << "x" << cfg.height);
        return true;
    }

    void close() noexcept {
        std::lock_guard<std::mutex> lock(mtx_);
        codec_.reset();
        params_.clear();
        opened_ = false;
    }

    bool is_open() const noexcept {
        std::lock_guard<std::mutex> lock(mtx_);
        return opened_;
    }

    /**
     * Push a live parameter change into the running session.
     *
     * Bitrate and frame rate go through `AMediaCodec_setParameters()`
     * (the platform reconfigures in place).  A geometry change cannot be
     * applied in place on the ByteBuffer API, so it is reported as
     * unsupported and the engine restarts the encoder instead of being
     * told a change went through when it did not.
     */
    plugins::Status apply_params(const plugins::VideoCodecConfig& cfg,
                                 std::string& err) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!opened_ || !codec_) {
            err = "encoder not open";
            return plugins::kErrNotReady;
        }
        if (cfg.width != cfg_.width || cfg.height != cfg_.height) {
            err = "geometry change needs a restart";
            return plugins::kErrUnsupported;
        }
        FormatPtr p(AMediaFormat_new());
        if (!p) {
            err = "AMediaFormat_new failed";
            return plugins::kErrHardwareError;
        }
        if (cfg.bitrate_bps) {
            AMediaFormat_setInt32(p.get(), AMEDIAFORMAT_KEY_BIT_RATE,
                                  static_cast<int32_t>(cfg.bitrate_bps));
        }
        if (cfg.fps) {
            AMediaFormat_setInt32(p.get(), AMEDIAFORMAT_KEY_FRAME_RATE,
                                  static_cast<int32_t>(cfg.fps));
        }
        const media_status_t st = AMediaCodec_setParameters(codec_.get(), p.get());
        if (st != AMEDIA_OK) {
            err = "AMediaCodec_setParameters failed: " + std::to_string(st);
            return plugins::kErrHardwareError;
        }
        if (cfg.bitrate_bps) cfg_.bitrate_bps = cfg.bitrate_bps;
        if (cfg.fps) cfg_.fps = cfg.fps;
        return plugins::kOk;
    }

    /**
     * Ask the platform codec for a sync frame on the next input.
     *
     * The request is best effort: some vendor HEVC encoders accept
     * "request-sync-frame" and ignore it (the keyframe flag and the IRAP
     * NAL both stay absent).  The return value only says whether the
     * request was delivered, never whether the encoder honoured it.
     */
    plugins::Status request_keyframe(std::string& err, bool& delivered) {
        std::lock_guard<std::mutex> lock(mtx_);
        delivered = false;
        if (!opened_ || !codec_) {
            err = "encoder not open";
            return plugins::kErrNotReady;
        }
        FormatPtr p(AMediaFormat_new());
        if (!p) {
            err = "AMediaFormat_new failed";
            return plugins::kErrHardwareError;
        }
        // "request-sync-frame" has no NDK constant; the platform key is a string.
        AMediaFormat_setInt32(p.get(), "request-sync-frame", 1);
        const media_status_t st = AMediaCodec_setParameters(codec_.get(), p.get());
        if (st != AMEDIA_OK) {
            err = "AMediaCodec_setParameters(request-sync-frame) failed: " +
                  std::to_string(st);
            return plugins::kErrHardwareError;
        }
        delivered = true;
        return plugins::kOk;
    }

    bool encode(const plugins::VideoFrame& raw,
                std::uint8_t* output, std::size_t capacity,
                plugins::EncodedVideoFrame& encoded_out,
                bool& out_is_keyframe,
                std::string& err) {
        std::lock_guard<std::mutex> lock(mtx_);

        if (!opened_ || !codec_) {
            err = "encoder not open";
            ++stats_.encode_errors;
            return false;
        }

        auto cpu = raw.cpu_buffer();
        if (!cpu) {
            err = "no CPU buffer available";
            ++stats_.encode_errors;
            return false;
        }

        // ---- queue the input frame ---------------------------------------
        const ssize_t in_idx = AMediaCodec_dequeueInputBuffer(codec_.get(), 10'000);  // 10 ms
        if (in_idx < 0) {
            // No input buffer in time is not a failure: the codec is
            // still draining.  The caller retries.
            err = "no input buffer available";
            return false;
        }

        std::size_t in_size = 0;
        std::uint8_t* in_buf = AMediaCodec_getInputBuffer(
            codec_.get(), static_cast<size_t>(in_idx), &in_size);
        if (!in_buf) {
            err = "AMediaCodec_getInputBuffer returned null";
            ++stats_.encode_errors;
            // The slot is already dequeued; handing it back empty keeps the
            // codec from running out of input buffers after a few failures.
            AMediaCodec_queueInputBuffer(codec_.get(), static_cast<size_t>(in_idx),
                                         0, 0, 0, 0);
            return false;
        }

        const auto& layout = cpu->layout();
        const std::uint32_t w = raw.width();
        const std::uint32_t h = raw.height();
        // I420 is 12 bits per pixel: one full-size luma plane and two
        // half-size chroma planes.
        const std::size_t needed =
            static_cast<std::size_t>(w) * h +
            2 * static_cast<std::size_t>(w / 2) * (h / 2);
        if (in_size < needed) {
            // Truncating here would queue a frame with half its chroma
            // missing -- wrong colours, no error.  Refuse instead.
            err = "input buffer too small for one I420 frame";
            ++stats_.encode_errors;
            AMediaCodec_queueInputBuffer(codec_.get(), static_cast<size_t>(in_idx),
                                         0, 0, 0, 0);
            return false;
        }

        std::size_t off = 0;
        // Y plane
        for (std::uint32_t row = 0; row < h; ++row) {
            std::memcpy(in_buf + off,
                        cpu->plane(0) + static_cast<std::size_t>(row) *
                                            static_cast<std::size_t>(layout.strides[0]),
                        w);
            off += w;
        }
        // U and V planes (I420: separate planes, half width/height)
        for (std::uint8_t p = 1; p <= 2; ++p) {
            for (std::uint32_t row = 0; row < h / 2; ++row) {
                std::memcpy(in_buf + off,
                            cpu->plane(p) + static_cast<std::size_t>(row) *
                                                static_cast<std::size_t>(layout.strides[p]),
                            w / 2);
                off += w / 2;
            }
        }

        const std::uint64_t pts_us = static_cast<std::uint64_t>(
            raw.info.capture_ts_us > 0 ? raw.info.capture_ts_us : 0);
        media_status_t st = AMediaCodec_queueInputBuffer(
            codec_.get(), static_cast<size_t>(in_idx), 0, off, pts_us, 0);
        if (st != AMEDIA_OK) {
            err = "AMediaCodec_queueInputBuffer failed: " + std::to_string(st);
            ++stats_.encode_errors;
            return false;
        }

        // ---- drain the output ------------------------------------------
        //
        // A hardware encoder pipelines.  The first events after start()
        // are the output-format change and the codec-config (VPS/SPS/PPS)
        // buffer; the first real frame comes back a few inputs later.
        AMediaCodecBufferInfo info{};
        ssize_t out_idx = -1;
        std::uint8_t* out_buf = nullptr;
        std::size_t out_size = 0;
        for (int attempt = 0; attempt < 20; ++attempt) {
            out_idx = AMediaCodec_dequeueOutputBuffer(codec_.get(), &info, 10'000);
            if (out_idx == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED ||
                out_idx == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
                continue;
            }
            if (out_idx < 0) break;  // timed out: the pipeline is still filling
            out_buf = AMediaCodec_getOutputBuffer(
                codec_.get(), static_cast<size_t>(out_idx), &out_size);
            if (!out_buf) {
                err = "AMediaCodec_getOutputBuffer returned null";
                ++stats_.encode_errors;
                return false;
            }
            if ((info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG) != 0) {
                // The parameter sets: cache them, and prepend on the next
                // keyframe so the IRAP picture is self-contained.
                cache_parameter_sets(out_buf + info.offset, info.size);
                AMediaCodec_releaseOutputBuffer(codec_.get(),
                                                static_cast<size_t>(out_idx), false);
                out_buf = nullptr;
                continue;
            }
            if (info.size <= 0) {
                AMediaCodec_releaseOutputBuffer(codec_.get(),
                                                static_cast<size_t>(out_idx), false);
                out_buf = nullptr;
                continue;
            }
            break;
        }
        if (out_idx < 0 || !out_buf) {
            err = "no output buffer available";
            return false;
        }

        const std::size_t data_size = static_cast<std::size_t>(info.size);
        bool is_key = (info.flags & AMEDIACODEC_BUFFER_FLAG_KEY_FRAME) != 0;
        if (!is_key) {
            // Some HEVC encoders do not set the keyframe flag; fall back
            // to the NAL types in the access unit.  An AU can start with
            // a prefix SEI, so scan every NAL, not just the first.
            const std::uint8_t* p = out_buf + info.offset;
            for (std::size_t i = 0; i + 5 < data_size; ++i) {
                std::size_t nal = 0;
                if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 0 && p[i + 3] == 1) {
                    nal = i + 4;
                } else if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1) {
                    nal = i + 3;
                }
                if (nal && is_irap(p[nal])) { is_key = true; break; }
                if (nal) i = nal - 1;
            }
        }
        if (data_size > capacity) {
            AMediaCodec_releaseOutputBuffer(codec_.get(),
                                            static_cast<size_t>(out_idx), false);
            err = "output buffer too small";
            ++stats_.encode_errors;
            return false;
        }

        std::memcpy(output, out_buf + info.offset, data_size);
        AMediaCodec_releaseOutputBuffer(codec_.get(),
                                        static_cast<size_t>(out_idx), false);

        std::size_t total = data_size;

        // Prepend cached parameter sets to a keyframe (the encoder emits
        // them once, in the codec-config buffer, and a receiver that
        // joins mid-stream needs them).
        if (is_key && !params_.empty()) {
            std::size_t need = 0;
            for (const auto& ps : params_) need += 4 + ps.size();
            if (total + need > capacity) {
                err = "output buffer too small for parameter sets";
                ++stats_.encode_errors;
                return false;
            }
            std::memmove(output + need, output, total);
            std::size_t o = 0;
            const std::uint8_t sc[4] = {0, 0, 0, 1};
            for (const auto& ps : params_) {
                std::memcpy(output + o, sc, 4); o += 4;
                std::memcpy(output + o, ps.data(), ps.size()); o += ps.size();
            }
            total += need;
        }

        out_is_keyframe = is_key;
        ++stats_.frames_encoded;
        stats_.bytes_encoded += total;

        encoded_out.codec = plugins::VideoCodecKind::kH265;
        encoded_out.nalu_format = plugins::NaluFormat::kAnnexBStartCode;
        encoded_out.payload = core::ByteSpan{output, total};
        encoded_out.is_keyframe = is_key;
        encoded_out.payload_type = cfg_.payload_type;
        encoded_out.info = raw.info;
        return true;
    }

    /**
     * Rebuild the encoder session so the next input starts a fresh stream.
     *
     * This is the fallback for encoders that ignore "request-sync-frame":
     * a new session always begins with an IRAP.  It is not free (the first
     * frame after the restart pays the session setup), so the caller only
     * uses it when the in-place request is known not to work.
     */
    plugins::Status restart_for_keyframe(std::string& err) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!opened_ || !codec_) {
            err = "encoder not open";
            return plugins::kErrNotReady;
        }
        codec_.reset();
        params_.clear();
        ensure_binder_thread_pool();
        codec_.reset(AMediaCodec_createEncoderByType(kMime));
        if (!codec_) {
            opened_ = false;
            err = "AMediaCodec_createEncoderByType(video/hevc) failed";
            return plugins::kErrHardwareError;
        }
        FormatPtr fmt = make_encoder_format(cfg_);
        if (!fmt) {
            codec_.reset();
            opened_ = false;
            err = "AMediaFormat_new failed";
            return plugins::kErrHardwareError;
        }
        media_status_t st = AMediaCodec_configure(
            codec_.get(), fmt.get(), nullptr, nullptr,
            AMEDIACODEC_CONFIGURE_FLAG_ENCODE);
        if (st != AMEDIA_OK) {
            codec_.reset();
            opened_ = false;
            err = "AMediaCodec_configure(encode) failed after restart: " +
                  std::to_string(st);
            return plugins::kErrHardwareError;
        }
        st = AMediaCodec_start(codec_.get());
        if (st != AMEDIA_OK) {
            codec_.reset();
            opened_ = false;
            err = "AMediaCodec_start(encode) failed after restart: " +
                  std::to_string(st);
            return plugins::kErrHardwareError;
        }
        NIMRTC_LOG_INFO("mediacodec h265 encoder: restarted for a keyframe");
        return plugins::kOk;
    }

    plugins::VideoCodecStats stats() const noexcept {
        std::lock_guard<std::mutex> lock(mtx_);
        return stats_;
    }

private:
    // Cache VPS / SPS / PPS in the order they appear (VPS must precede
    // SPS / PPS in an Annex B stream).
    void cache_parameter_sets(const std::uint8_t* data, ssize_t size) {
        const std::uint8_t* p = data;
        const std::size_t n = static_cast<std::size_t>(size);
        std::size_t i = 0;
        while (i + 5 < n) {
            if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 0 && p[i + 3] == 1) {
                const std::size_t begin = i + 4;
                std::size_t j = begin;
                while (j + 3 < n &&
                       !(p[j] == 0 && p[j + 1] == 0 && p[j + 2] == 0 && p[j + 3] == 1)) {
                    ++j;
                }
                if (j + 3 >= n) j = n;
                const std::uint8_t t = nal_type_of(p[begin]);
                if (t == kNalVps || t == kNalSps || t == kNalPps) {
                    // Replace an existing set of the same type instead of
                    // duplicating it on every IDR.
                    auto& slot = (t == kNalVps) ? vps_ : (t == kNalSps) ? sps_ : pps_;
                    slot.assign(p + begin, p + j);
                }
                i = j;
            } else {
                ++i;
            }
        }
        params_.clear();
        if (!vps_.empty()) params_.push_back(vps_);
        if (!sps_.empty()) params_.push_back(sps_);
        if (!pps_.empty()) params_.push_back(pps_);
    }

    CodecPtr codec_;
    std::vector<std::uint8_t> vps_;
    std::vector<std::uint8_t> sps_;
    std::vector<std::uint8_t> pps_;
    std::vector<std::vector<std::uint8_t>> params_;
    plugins::VideoCodecConfig cfg_{};
    mutable std::mutex mtx_;
    plugins::VideoCodecStats stats_{};
    bool opened_ = false;
};

/**
 * The decoder session: one AMediaCodec in decoder mode, output NV12
 * converted to I420.
 */
class MediaCodecDecoder {
public:
    MediaCodecDecoder() = default;
    ~MediaCodecDecoder() { close(); }

    MediaCodecDecoder(const MediaCodecDecoder&)            = delete;
    MediaCodecDecoder& operator=(const MediaCodecDecoder&) = delete;

    bool open(const plugins::VideoCodecConfig& cfg, std::string& err) {
        (void)err;
        std::lock_guard<std::mutex> lock(mtx_);
        if (opened_) return true;

        cfg_ = cfg;
        width_ = cfg.width;
        height_ = cfg.height;

        ensure_binder_thread_pool();
        // The session is configured on the first keyframe, once the
        // parameter sets are known (see decode()): the Android HEVC
        // decoder needs them as csd-0 and silently decodes nothing
        // without them.
        opened_ = true;
        NIMRTC_LOG_INFO("mediacodec h265 decoder: opened (configured on first keyframe)");
        return true;
    }

    void close() noexcept {
        std::lock_guard<std::mutex> lock(mtx_);
        codec_.reset();
        opened_ = false;
    }

    bool decode(const plugins::EncodedVideoFrame& encoded,
                plugins::VideoFrame& raw_out,
                std::uint8_t* const* output_buffers,
                std::string& err) {
        std::lock_guard<std::mutex> lock(mtx_);

        if (!opened_) {
            err = "decoder not open";
            ++stats_.decode_errors;
            return false;
        }

        const std::size_t in_size_need = encoded.payload.size();
        if (in_size_need == 0) {
            err = "empty bitstream";
            ++stats_.decode_errors;
            return false;
        }

        // ---- configure on the first keyframe ---------------------------
        // The parameter sets arrive in band on a keyframe; the HEVC decoder
        // needs them as csd-0 before it will produce anything.
        if (!codec_) {
            std::vector<std::uint8_t> csd;
            if (!collect_parameter_sets(encoded.payload.data(), in_size_need, csd)) {
                err = "waiting for the first keyframe";
                return false;
            }
            codec_.reset(AMediaCodec_createDecoderByType(kMime));
            if (!codec_) {
                err = "AMediaCodec_createDecoderByType(video/hevc) failed";
                ++stats_.decode_errors;
                return false;
            }
            FormatPtr fmt = make_decoder_format(cfg_, csd);
            if (!fmt) {
                err = "AMediaFormat_new failed";
                codec_.reset();
                ++stats_.decode_errors;
                return false;
            }
            media_status_t st = AMediaCodec_configure(
                codec_.get(), fmt.get(), nullptr, nullptr, 0);
            if (st != AMEDIA_OK) {
                err = "AMediaCodec_configure(decode) failed: " + std::to_string(st);
                codec_.reset();
                ++stats_.decode_errors;
                return false;
            }
            st = AMediaCodec_start(codec_.get());
            if (st != AMEDIA_OK) {
                err = "AMediaCodec_start(decode) failed: " + std::to_string(st);
                codec_.reset();
                ++stats_.decode_errors;
                return false;
            }
        }

        // ---- queue the bitstream ----------------------------------------
        const ssize_t in_idx = AMediaCodec_dequeueInputBuffer(codec_.get(), 10'000);
        if (in_idx < 0) {
            err = "no input buffer available";
            return false;
        }

        std::size_t in_cap = 0;
        std::uint8_t* in_buf = AMediaCodec_getInputBuffer(
            codec_.get(), static_cast<size_t>(in_idx), &in_cap);
        if (!in_buf || in_cap < in_size_need) {
            err = "input buffer too small";
            ++stats_.decode_errors;
            // The slot was dequeued above; return it empty.  Leaking it
            // starves the decoder after a few failures and it stops
            // producing output altogether.
            AMediaCodec_queueInputBuffer(codec_.get(), static_cast<size_t>(in_idx),
                                         0, 0, 0, 0);
            return false;
        }
        std::memcpy(in_buf, encoded.payload.data(), in_size_need);

        media_status_t st = AMediaCodec_queueInputBuffer(
            codec_.get(), static_cast<size_t>(in_idx), 0, in_size_need,
            static_cast<std::uint64_t>(encoded.info.capture_ts_us), 0);
        if (st != AMEDIA_OK) {
            err = "AMediaCodec_queueInputBuffer failed: " + std::to_string(st);
            ++stats_.decode_errors;
            return false;
        }

        // ---- drain -----------------------------------------------------
        // Same pipelining as the encoder: the output-format change
        // arrives first, and the first decoded frame a few inputs later.
        AMediaCodecBufferInfo info{};
        ssize_t out_idx = -1;
        for (int attempt = 0; attempt < 20; ++attempt) {
            out_idx = AMediaCodec_dequeueOutputBuffer(codec_.get(), &info, 10'000);
            if (out_idx == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
                // Learn the real geometry from the platform format.
                AMediaFormat* ofmt = AMediaCodec_getOutputFormat(codec_.get());
                if (ofmt) {
                    int32_t w = 0, h = 0, stride = 0, slice = 0;
                    AMediaFormat_getInt32(ofmt, AMEDIAFORMAT_KEY_WIDTH, &w);
                    AMediaFormat_getInt32(ofmt, AMEDIAFORMAT_KEY_HEIGHT, &h);
                    AMediaFormat_getInt32(ofmt, AMEDIAFORMAT_KEY_STRIDE, &stride);
                    // "slice-height" is API 28+ as a symbol; the key is just
                    // a string, so use it literally to stay linkable at 26.
                    AMediaFormat_getInt32(ofmt, "slice-height", &slice);
                    AMediaFormat_delete(ofmt);
                    if (w > 0) width_ = static_cast<std::uint32_t>(w);
                    if (h > 0) height_ = static_cast<std::uint32_t>(h);
                    if (stride > 0) stride_ = static_cast<std::uint32_t>(stride);
                    if (slice > 0) slice_height_ = static_cast<std::uint32_t>(slice);
                }
                continue;            }
            if (out_idx == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) continue;
            if (out_idx < 0) break;
            if (info.size > 0) break;
            AMediaCodec_releaseOutputBuffer(codec_.get(),
                                            static_cast<size_t>(out_idx), false);
            out_idx = -1;
        }
        if (out_idx < 0) {
            err = "no output buffer available";
            return false;
        }

        std::size_t out_cap = 0;
        std::uint8_t* out_buf = AMediaCodec_getOutputBuffer(
            codec_.get(), static_cast<size_t>(out_idx), &out_cap);
        if (!out_buf || info.size <= 0) {
            AMediaCodec_releaseOutputBuffer(codec_.get(),
                                            static_cast<size_t>(out_idx), false);
            err = "empty decoded output";
            ++stats_.decode_errors;
            return false;
        }

        // ---- publish the frame -----------------------------------------
        const std::uint32_t w = width_;
        const std::uint32_t h = height_;
        const auto layout = video_frame::compute_layout(
            video_frame::PixelFormat::kI420, w, h);

        const bool caller_supplied = (output_buffers && output_buffers[0] != nullptr);
        std::shared_ptr<video_frame::VideoFrameBuffer> cpu_buf;
        if (caller_supplied) {
            if (auto existing = raw_out.cpu_buffer();
                existing && existing->data() == output_buffers[0]) {
                cpu_buf = std::move(existing);
            }
        }
        if (!cpu_buf) {
            cpu_buf = std::make_shared<video_frame::VideoFrameBuffer>(layout);
            if (!cpu_buf || !cpu_buf->data()) {
                AMediaCodec_releaseOutputBuffer(codec_.get(),
                                                static_cast<size_t>(out_idx), false);
                ++stats_.decode_errors;
                return false;
            }
        }

        nv12_to_i420(out_buf + info.offset, w, h,
                     cpu_buf->plane(0), cpu_buf->plane(1), cpu_buf->plane(2),
                     stride_, stride_, slice_height_);

        AMediaCodec_releaseOutputBuffer(codec_.get(),
                                        static_cast<size_t>(out_idx), false);

        raw_out.buffer = std::move(cpu_buf);
        raw_out.info.capture_ts_us = encoded.info.capture_ts_us;
        raw_out.info.frame_seq = encoded.info.frame_seq;
        raw_out.info.rtp_timestamp = encoded.info.rtp_timestamp;

        ++stats_.frames_decoded;
        stats_.bytes_decoded += in_size_need;
        return true;
    }

    plugins::VideoCodecStats stats() const noexcept {
        std::lock_guard<std::mutex> lock(mtx_);
        return stats_;
    }

private:
    CodecPtr codec_;
    plugins::VideoCodecConfig cfg_{};
    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
    std::uint32_t stride_ = 0;        // output row width, when the platform reports it
    std::uint32_t slice_height_ = 0;  // output plane height, ditto
    mutable std::mutex mtx_;
    plugins::VideoCodecStats stats_{};
    bool opened_ = false;
};

// ---------------------------------------------------------------------------
// IVideoEncoder / IVideoDecoder adapters
// ---------------------------------------------------------------------------

class MediaCodecEncoderCodec final : public plugins::IVideoEncoder {
public:
    explicit MediaCodecEncoderCodec(plugins::VideoCodecConfig cfg)
        : cfg_(std::move(cfg)) {}

    const char* name() const noexcept override {
        return "nimrtc::h265::mediacodec_backend::MediaCodecEncoder (Android)";
    }
    plugins::VideoCodecKind kind() const noexcept override {
        return plugins::VideoCodecKind::kH265;
    }
    std::string_view codec_name() const noexcept override { return "h265-mediacodec"; }

    plugins::Status open() noexcept override {
        std::string err;
        if (!encoder_.open(cfg_, err)) {
            NIMRTC_LOG_ERROR("mediacodec h265 encoder: open failed: " << err);
            return plugins::kErrHardwareError;
        }
        return plugins::kOk;
    }
    void close() noexcept override { encoder_.close(); }

    plugins::Status encode(const plugins::VideoFrame& raw,
                           std::uint8_t* output, std::size_t capacity,
                           plugins::EncodedVideoFrame& encoded_out) noexcept override {
        bool is_key = false;
        std::string err;
        const bool ok = encoder_.encode(raw, output, capacity, encoded_out, is_key, err);
        if (ok) {
            if (awaiting_keyframe_) {
                if (is_key) {
                    awaiting_keyframe_ = false;
                } else {
                    // The platform accepted the request but this frame is not
                    // a keyframe: remember that the in-place request does not
                    // work, so the next force_keyframe() restarts instead.
                    sync_frame_request_ignored_ = true;
                }
            }
            return plugins::kOk;
        }
        {
            // "no buffer in time" is a retry, not a hardware error.
            if (err == "no input buffer available" ||
                err == "no output buffer available") {
                return plugins::kErrNotReady;
            }
            NIMRTC_LOG_ERROR("mediacodec h265 encoder: encode failed: " << err);
            return plugins::kErrHardwareError;
        }
    }
    plugins::Status force_keyframe() noexcept override {
        std::string err;
        bool delivered = false;
        const plugins::Status st = encoder_.request_keyframe(err, delivered);
        if (st != plugins::kOk && st != plugins::kErrNotReady) {
            NIMRTC_LOG_ERROR("mediacodec h265 encoder: force_keyframe failed: " << err);
            return st;
        }
        if (st != plugins::kOk) return st;
        // Some vendor HEVC encoders accept "request-sync-frame" and ignore
        // it (measured on the Qualcomm encoder in a Xiaomi 2410DPN6CC: no
        // keyframe flag and no IRAP NAL followed).  A fresh session always
        // starts with an IRAP, so it is the fallback -- but it is not free,
        // so it only runs once the in-place request is *known* not to work.
        if (awaiting_keyframe_ && sync_frame_request_ignored_) {
            const plugins::Status rs = encoder_.restart_for_keyframe(err);
            if (rs != plugins::kOk) {
                NIMRTC_LOG_ERROR("mediacodec h265 encoder: keyframe restart failed: "
                                 << err);
                return rs;
            }
            awaiting_keyframe_ = false;  // the fresh session's first frame is an IRAP
            return plugins::kOk;
        }
        awaiting_keyframe_ = true;
        return st;
    }

    plugins::VideoCodecConfig config() const noexcept override { return cfg_; }
    plugins::Status update_config(plugins::VideoCodecConfig cfg) noexcept override {
        std::string err;
        const plugins::Status st = encoder_.apply_params(cfg, err);
        if (st == plugins::kOk) {
            cfg_ = std::move(cfg);
        } else if (st == plugins::kErrUnsupported) {
            // A geometry change: the running session was not
            // reconfigured, so `config()` must keep reporting what is
            // actually running.  The engine restarts the encoder with
            // the new geometry instead.
            NIMRTC_LOG_INFO("mediacodec h265 encoder: " << err);
        } else if (st != plugins::kErrNotReady) {
            NIMRTC_LOG_ERROR("mediacodec h265 encoder: update_config failed: " << err);
        }
        return st;
    }
    plugins::VideoCodecStats stats() const noexcept override { return encoder_.stats(); }
    std::uint8_t payload_type() const noexcept override { return cfg_.payload_type; }
    std::string_view backend_id() const noexcept override { return "mediacodec"; }

private:
    plugins::VideoCodecConfig cfg_;
    MediaCodecEncoder encoder_;
    // Learned from the platform: once a sync-frame request was accepted but
    // no keyframe followed, later requests take the restart path instead.
    bool sync_frame_request_ignored_ = false;
    // A force_keyframe() was issued and its keyframe has not come out yet.
    bool awaiting_keyframe_ = false;
};

class MediaCodecDecoderCodec final : public plugins::IVideoDecoder {
public:
    explicit MediaCodecDecoderCodec(plugins::VideoCodecConfig cfg)
        : cfg_(std::move(cfg)) {}

    const char* name() const noexcept override {
        return "nimrtc::h265::mediacodec_backend::MediaCodecDecoder (Android)";
    }
    plugins::VideoCodecKind kind() const noexcept override {
        return plugins::VideoCodecKind::kH265;
    }
    std::string_view codec_name() const noexcept override { return "h265-mediacodec-dec"; }

    plugins::Status open() noexcept override {
        std::string err;
        if (!decoder_.open(cfg_, err)) {
            NIMRTC_LOG_ERROR("mediacodec h265 decoder: open failed: " << err);
            return plugins::kErrHardwareError;
        }
        return plugins::kOk;
    }
    void close() noexcept override { decoder_.close(); }

    plugins::Status decode(const plugins::EncodedVideoFrame& encoded,
                           plugins::VideoFrame& raw_out,
                           std::uint8_t* const* output_buffers) noexcept override {
        std::string err;
        if (!decoder_.decode(encoded, raw_out, output_buffers, err)) {
            if (err == "no input buffer available" ||
                err == "no output buffer available" ||
                err == "waiting for the first keyframe") {
                return plugins::kErrNotReady;
            }
            NIMRTC_LOG_ERROR("mediacodec h265 decoder: decode failed: " << err);
            return plugins::kErrHardwareError;
        }
        return plugins::kOk;
    }

    plugins::VideoCodecConfig config() const noexcept override { return cfg_; }
    plugins::Status update_config(plugins::VideoCodecConfig cfg) noexcept override {
        if (cfg.width != cfg_.width || cfg.height != cfg_.height) {
            // The decoder's geometry follows the stream, it cannot be
            // changed under a running session.
            return plugins::kErrUnsupported;
        }
        cfg_ = std::move(cfg);
        return plugins::kOk;
    }
    plugins::VideoCodecStats stats() const noexcept override { return decoder_.stats(); }
    std::string_view backend_id() const noexcept override { return "mediacodec"; }

private:
    plugins::VideoCodecConfig cfg_;
    MediaCodecDecoder decoder_;
};

} // namespace

} // namespace nimrtc::h265::mediacodec_backend

// ---------------------------------------------------------------------------
// Public entry points for hw_backends.cpp
// ---------------------------------------------------------------------------

namespace nimrtc::h265 {

bool mediacodec_h265_available() noexcept {
    try {
        return mediacodec_backend::probe("video/hevc", true) &&
               mediacodec_backend::probe("video/hevc", false);
    } catch (...) {
        return false;
    }
}

std::string mediacodec_h265_unavailable_reason() {
    return "mediacodec: no usable Android MediaCodec H.265 / HEVC codec on this "
           "host — not running on Android, or the platform has no HEVC "
           "encoder/decoder";
}

std::unique_ptr<plugins::IVideoEncoder>
make_mediacodec_h265_encoder(plugins::VideoCodecConfig cfg) {
    return std::make_unique<mediacodec_backend::MediaCodecEncoderCodec>(std::move(cfg));
}

std::unique_ptr<plugins::IVideoDecoder>
make_mediacodec_h265_decoder(plugins::VideoCodecConfig cfg) {
    return std::make_unique<mediacodec_backend::MediaCodecDecoderCodec>(std::move(cfg));
}

} // namespace nimrtc::h265

#else  // __ANDROID__

// ---------------------------------------------------------------------------
// Off Android: the symbols are still exported, as honest stubs.  The
// dispatch code in hw_backends.cpp compiles on every platform, and "no
// MediaCodec" is an answer (false / nullptr), not a link error.
// ---------------------------------------------------------------------------

namespace nimrtc::h265 {

bool mediacodec_h265_available() noexcept {
    return false;
}

std::string mediacodec_h265_unavailable_reason() {
    return "mediacodec: the NDK MediaCodec HEVC backend only runs on Android";
}

std::unique_ptr<plugins::IVideoEncoder>
make_mediacodec_h265_encoder(plugins::VideoCodecConfig) {
    return nullptr;
}

std::unique_ptr<plugins::IVideoDecoder>
make_mediacodec_h265_decoder(plugins::VideoCodecConfig) {
    return nullptr;
}

} // namespace nimrtc::h265

#endif  // __ANDROID__
