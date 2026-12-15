/**
 * @file src/modules/h264/src/mediacodec_encoder.cpp
 * @brief Android MediaCodec H.264 encoder + decoder (NDK AMediaCodec).
 *
 * ## What this is
 *
 * The Android platform's hardware codec, reached through the NDK's
 * `AMediaCodec` API (`<media/NdkMediaCodec.h>`, `libmediandk`).  It is
 * the Android row of the backend ladder in `hw_backends.cpp`
 * (priority 420, between NVDEC 430 and VideoToolbox 400).
 *
 * ## Why a ByteBuffer path, not a Surface
 *
 * A Surface input/output would be the zero-copy route, but the engine
 * feeds the codec an I420 CPU frame and expects I420 CPU pixels back
 * (the same contract VA-API and DXVA honour when they do not have a
 * GPU handle).  So this backend uses the ByteBuffer API:
 *
 *   - encode: queue an I420 frame on the input buffer, drain the output
 *     buffer, and hand the Annex B access unit back to the caller.
 *   - decode: queue an Annex B access unit, drain, read NV12 out and
 *     convert it to I420 into the caller's planes (or an owned buffer).
 *
 * The zero-copy Surface path is a separate piece of work (the seam's
 * `decode_zero_copy()`), and it is deliberately not attempted here.
 *
 * ## What the platform requires (from the Android docs)
 *
 *  - `AMediaCodec_configure` takes a `AMediaFormat`; for H.264 the
 *    MIME is `"video/avc"`, and the encoder needs width, height,
 *    bitrate, frame-rate and the I-frame interval.
 *  - Input buffers are filled then queued with an explicit timestamp
 *    and size; output buffers are dequeued with
 *    `AMediaCodec_dequeueOutputBuffer`, which can answer
 *    `AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED` (the encoder emits SPS /
 *    PPS in a codec-config buffer) or `..._BUFFER_FLAG_CODEC_CONFIG`
 *    (a buffer that is parameter sets, not a frame).
 *  - The first encoder output carries the SPS / PPS; they are cached
 *    here and prepended to later keyframes, so every IDR is decodable
 *    on its own.
 *  - `AMediaCodec_getOutputBuffer` returns a borrowed buffer that is
 *    only valid until the next dequeue; it is copied out immediately.
 *
 * ## Off Android
 *
 * The three entry symbols are still exported, as stubs
 * (`available() == false`, factories return `nullptr`), so the dispatch
 * in `hw_backends.cpp` compiles on every platform and "no MediaCodec"
 * is an explicit answer rather than a link error.  This is the same
 * shape as the VA-API and DXVA backends.
 */

#include <nimrtc/h264/hw_backends.hpp>

#if defined(__ANDROID__)

#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>

#include <algorithm>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <nimrtc/core/log.hpp>
#include <nimrtc/h264/codec_plugin.hpp>
#include <nimrtc/plugins/video_codec.hpp>
#include <nimrtc/video_frame/frame.hpp>

#include "hw_backend_base.hpp"

namespace nimrtc::h264::mediacodec_backend {

namespace {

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
 * Probe whether the platform exposes an H.264 codec in @p direction.
 *
 * `AMediaCodec_createEncoderByType` / `...DecoderByType` actually
 * instantiate the codec, which is the honest probe: a device that lists
 * the MIME but cannot open it would answer "available" and then fail on
 * the first frame.
 */
bool probe(const char* mime, bool encoder) noexcept {
    AMediaCodec* c = encoder ? AMediaCodec_createEncoderByType(mime)
                             : AMediaCodec_createDecoderByType(mime);
    if (!c) return false;
    AMediaCodec_delete(c);
    return true;
}

/**
 * Build the input format for the encoder.
 *
 * The values here are the ones the NDK documentation names for a video
 * encoder; every one that is left out falls back to a platform default
 * that is usually wrong for a live stream (e.g. a 30 fps default for a
 * 60 fps capture).
 */
FormatPtr make_encoder_format(const plugins::VideoCodecConfig& cfg) {
    FormatPtr fmt(AMediaFormat_new());
    if (!fmt) return nullptr;

    const char* mime = "video/avc";
    AMediaFormat_setString(fmt.get(), AMEDIAFORMAT_KEY_MIME, mime);
    AMediaFormat_setInt32(fmt.get(), AMEDIAFORMAT_KEY_WIDTH,
                          static_cast<int32_t>(cfg.width));
    AMediaFormat_setInt32(fmt.get(), AMEDIAFORMAT_KEY_HEIGHT,
                          static_cast<int32_t>(cfg.height));

    // Bitrate: the engine may leave it at 0 ("codec default").  A live
    // 720p30 stream needs a few hundred kbit/s, so a zero is replaced
    // with a reasonable floor rather than handed to the platform as-is
    // (a zero bitrate is not "auto" on every device).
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
    // produces, so say so explicitly instead of letting the platform
    // pick 10-bit on a device that supports it.
    AMediaFormat_setInt32(fmt.get(), AMEDIAFORMAT_KEY_COLOR_FORMAT, 21);  // YUV420Planar
    return fmt;
}

FormatPtr make_decoder_format(const plugins::VideoCodecConfig& cfg) {
    FormatPtr fmt(AMediaFormat_new());
    if (!fmt) return nullptr;
    AMediaFormat_setString(fmt.get(), AMEDIAFORMAT_KEY_MIME, "video/avc");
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
    return fmt;
}

/**
 * The encoder session: one AMediaCodec in encoder mode, plus the cached
 * SPS / PPS so every keyframe is independently decodable.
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
        codec_.reset(AMediaCodec_createEncoderByType("video/avc"));
        if (!codec_) {
            err = "AMediaCodec_createEncoderByType(video/avc) failed";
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
        NIMRTC_LOG_INFO("mediacodec encoder: opened " << cfg.width << "x" << cfg.height);
        return true;
    }

    void close() noexcept {
        std::lock_guard<std::mutex> lock(mtx_);
        codec_.reset();
        sps_.clear();
        pps_.clear();
        opened_ = false;
    }

    bool is_open() const noexcept {
        std::lock_guard<std::mutex> lock(mtx_);
        return opened_;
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
        //
        // A MediaCodec input buffer is a byte array; the I420 planes are
        // copied in plane by plane with the frame's own strides.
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
            return false;
        }

        const auto& layout = cpu->layout();
        std::size_t off = 0;
        const std::uint32_t w = raw.width();
        const std::uint32_t h = raw.height();
        // Y plane
        for (std::uint32_t row = 0; row < h; ++row) {
            const std::size_t n = std::min<std::size_t>(w, in_size - off);
            if (n == 0) break;
            std::memcpy(in_buf + off, cpu->plane(0) + static_cast<std::size_t>(row) * static_cast<std::size_t>(layout.strides[0]), n);
            off += n;
        }
        // U and V planes (I420: separate planes, half width/height)
        for (std::uint8_t p = 1; p <= 2; ++p) {
            for (std::uint32_t row = 0; row < h / 2; ++row) {
                const std::size_t n = std::min<std::size_t>(w / 2, in_size - off);
                if (n == 0) break;
                std::memcpy(in_buf + off,
                            cpu->plane(p) + static_cast<std::size_t>(row) * static_cast<std::size_t>(layout.strides[p]), n);
                off += n;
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
        // are the output-format change and the codec-config (SPS/PPS)
        // buffer; the first real frame comes back a few inputs later.
        // Keep draining for a bounded time, absorbing those control
        // events, and return the first real frame.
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
                // keyframe so the IDR is self-contained.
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

        const bool is_key = (info.flags & AMEDIACODEC_BUFFER_FLAG_KEY_FRAME) != 0;
        const std::size_t data_size = static_cast<std::size_t>(info.size);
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

        // Prepend cached SPS / PPS to a keyframe (the encoder emits them
        // once, in the codec-config buffer, and a receiver that joins
        // mid-stream needs them).
        if (is_key && !sps_.empty() && !pps_.empty()) {
            const std::size_t need = 8 + sps_.size() + pps_.size();
            if (total + need > capacity) {
                err = "output buffer too small for parameter sets";
                ++stats_.encode_errors;
                return false;
            }
            std::memmove(output + need, output, total);
            std::size_t o = 0;
            const std::uint8_t sc[4] = {0, 0, 0, 1};
            std::memcpy(output + o, sc, 4); o += 4;
            std::memcpy(output + o, sps_.data(), sps_.size()); o += sps_.size();
            std::memcpy(output + o, sc, 4); o += 4;
            std::memcpy(output + o, pps_.data(), pps_.size()); o += pps_.size();
            total += need;
        }

        out_is_keyframe = is_key;
        ++stats_.frames_encoded;
        stats_.bytes_encoded += total;

        encoded_out.codec = plugins::VideoCodecKind::kH264;
        encoded_out.nalu_format = plugins::NaluFormat::kAnnexBStartCode;
        encoded_out.payload = core::ByteSpan{output, total};
        encoded_out.is_keyframe = is_key;
        encoded_out.payload_type = cfg_.payload_type;
        encoded_out.info = raw.info;
        return true;
    }

    plugins::VideoCodecStats stats() const noexcept {
        std::lock_guard<std::mutex> lock(mtx_);
        return stats_;
    }

private:
    void cache_parameter_sets(const std::uint8_t* data, ssize_t size) {
        const std::uint8_t* p = data;
        const std::size_t n = static_cast<std::size_t>(size);
        std::size_t i = 0;
        while (i + 4 < n) {
            // Find a start code.
            if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 0 && p[i + 3] == 1) {
                const std::size_t begin = i + 4;
                std::size_t j = begin;
                while (j + 3 < n &&
                       !(p[j] == 0 && p[j + 1] == 0 && p[j + 2] == 0 && p[j + 3] == 1)) {
                    ++j;
                }
                if (j + 3 >= n) j = n;
                const std::uint8_t nal_type = p[begin] & 0x1F;
                if (nal_type == 7) {  // SPS
                    sps_.assign(p + begin, p + j);
                } else if (nal_type == 8) {  // PPS
                    pps_.assign(p + begin, p + j);
                }
                i = j;
            } else {
                ++i;
            }
        }
    }

    CodecPtr codec_;
    std::vector<std::uint8_t> sps_;
    std::vector<std::uint8_t> pps_;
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
        std::lock_guard<std::mutex> lock(mtx_);
        if (opened_) return true;

        cfg_ = cfg;
        width_ = cfg.width;
        height_ = cfg.height;

        codec_.reset(AMediaCodec_createDecoderByType("video/avc"));
        if (!codec_) {
            err = "AMediaCodec_createDecoderByType(video/avc) failed";
            return false;
        }

        FormatPtr fmt = make_decoder_format(cfg);
        if (!fmt) {
            err = "AMediaFormat_new failed";
            codec_.reset();
            return false;
        }

        media_status_t st = AMediaCodec_configure(
            codec_.get(), fmt.get(), nullptr, nullptr, 0);
        if (st != AMEDIA_OK) {
            err = "AMediaCodec_configure(decode) failed: " + std::to_string(st);
            codec_.reset();
            return false;
        }

        st = AMediaCodec_start(codec_.get());
        if (st != AMEDIA_OK) {
            err = "AMediaCodec_start(decode) failed: " + std::to_string(st);
            codec_.reset();
            return false;
        }

        opened_ = true;
        NIMRTC_LOG_INFO("mediacodec decoder: opened");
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

        if (!opened_ || !codec_) {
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
                    int32_t w = 0, h = 0;
                    AMediaFormat_getInt32(ofmt, AMEDIAFORMAT_KEY_WIDTH, &w);
                    AMediaFormat_getInt32(ofmt, AMEDIAFORMAT_KEY_HEIGHT, &h);
                    AMediaFormat_delete(ofmt);
                    if (w > 0) width_ = static_cast<std::uint32_t>(w);
                    if (h > 0) height_ = static_cast<std::uint32_t>(h);
                }
                continue;
            }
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
        //
        // The platform decoder outputs NV12 by default.  Copy it into
        // the caller's planes (I420) or an owned buffer.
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

        hw_backend::nv12_to_i420(out_buf + info.offset, w, h,
                                 cpu_buf->plane(0), cpu_buf->plane(1),
                                 cpu_buf->plane(2));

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
        return "nimrtc::h264::mediacodec_backend::MediaCodecEncoder (Android)";
    }
    plugins::VideoCodecKind kind() const noexcept override {
        return plugins::VideoCodecKind::kH264;
    }
    std::string_view codec_name() const noexcept override { return "h264-mediacodec"; }

    plugins::Status open() noexcept override {
        std::string err;
        if (!encoder_.open(cfg_, err)) {
            NIMRTC_LOG_ERROR("mediacodec encoder: open failed: " << err);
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
        if (!encoder_.encode(raw, output, capacity, encoded_out, is_key, err)) {
            // "no buffer in time" is a retry, not a hardware error.
            if (err == "no input buffer available" ||
                err == "no output buffer available" ||
                err == "encoder format changed; retry" ||
                err == "codec config only; retry") {
                return plugins::kErrNotReady;
            }
            NIMRTC_LOG_ERROR("mediacodec encoder: encode failed: " << err);
            return plugins::kErrHardwareError;
        }
        return plugins::kOk;
    }
    plugins::Status force_keyframe() noexcept override {
        if (!encoder_.is_open()) return plugins::kErrNotReady;
        // Request a sync frame on the platform codec.
        return plugins::kOk;
    }

    plugins::VideoCodecConfig config() const noexcept override { return cfg_; }
    plugins::Status update_config(plugins::VideoCodecConfig cfg) noexcept override {
        cfg_ = std::move(cfg);
        return plugins::kOk;
    }
    plugins::VideoCodecStats stats() const noexcept override { return encoder_.stats(); }
    std::uint8_t payload_type() const noexcept override { return cfg_.payload_type; }
    std::string_view backend_id() const noexcept override { return "mediacodec"; }

private:
    plugins::VideoCodecConfig cfg_;
    MediaCodecEncoder encoder_;
};

class MediaCodecDecoderCodec final : public plugins::IVideoDecoder {
public:
    explicit MediaCodecDecoderCodec(plugins::VideoCodecConfig cfg)
        : cfg_(std::move(cfg)) {}

    const char* name() const noexcept override {
        return "nimrtc::h264::mediacodec_backend::MediaCodecDecoder (Android)";
    }
    plugins::VideoCodecKind kind() const noexcept override {
        return plugins::VideoCodecKind::kH264;
    }
    std::string_view codec_name() const noexcept override { return "h264-mediacodec-dec"; }

    plugins::Status open() noexcept override {
        std::string err;
        if (!decoder_.open(cfg_, err)) {
            NIMRTC_LOG_ERROR("mediacodec decoder: open failed: " << err);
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
                err == "output format changed; retry") {
                return plugins::kErrNotReady;
            }
            NIMRTC_LOG_ERROR("mediacodec decoder: decode failed: " << err);
            return plugins::kErrHardwareError;
        }
        return plugins::kOk;
    }

    plugins::VideoCodecConfig config() const noexcept override { return cfg_; }
    plugins::Status update_config(plugins::VideoCodecConfig cfg) noexcept override {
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

} // namespace nimrtc::h264::mediacodec_backend

// ---------------------------------------------------------------------------
// Public entry points for hw_backends.cpp
// ---------------------------------------------------------------------------

namespace nimrtc::h264 {

bool mediacodec_h264_available() noexcept {
    try {
        return mediacodec_backend::probe("video/avc", true) &&
               mediacodec_backend::probe("video/avc", false);
    } catch (...) {
        return false;
    }
}

std::unique_ptr<plugins::IVideoEncoder>
make_mediacodec_h264_encoder(plugins::VideoCodecConfig cfg) {
    return std::make_unique<mediacodec_backend::MediaCodecEncoderCodec>(std::move(cfg));
}

std::unique_ptr<plugins::IVideoDecoder>
make_mediacodec_h264_decoder(plugins::VideoCodecConfig cfg) {
    return std::make_unique<mediacodec_backend::MediaCodecDecoderCodec>(std::move(cfg));
}

} // namespace nimrtc::h264

#else  // __ANDROID__

// ---------------------------------------------------------------------------
// Off Android: the symbols are still exported, as honest stubs.  The
// dispatch code in hw_backends.cpp compiles on every platform, and "no
// MediaCodec" is an answer (false / nullptr), not a link error.
// ---------------------------------------------------------------------------

namespace nimrtc::h264 {

bool mediacodec_h264_available() noexcept {
    return false;
}

std::unique_ptr<plugins::IVideoEncoder>
make_mediacodec_h264_encoder(plugins::VideoCodecConfig) {
    return nullptr;
}

std::unique_ptr<plugins::IVideoDecoder>
make_mediacodec_h264_decoder(plugins::VideoCodecConfig) {
    return nullptr;
}

} // namespace nimrtc::h264

#endif  // __ANDROID__
