/**
 * @file src/modules/h265/src/qsv_h265_encoder.cpp
 * @brief Intel Quick Sync (oneVPL / libvpl) H.265 / HEVC encoder.
 *
 * ## What this is
 *
 * The HEVC backend table (plan item B5) needs a row for the Intel
 * hardware encoder on Windows and Linux.  The MFX / oneVPL session code
 * is *codec-parameterised*: the same `MFXVideoENCODE_Init` /
 * `MFXVideoENCODE_EncodeFrameAsync` path serves AVC and HEVC, and the
 * only differences are:
 *
 *   - the **codec id** (`MFX_CODEC_HEVC` instead of `MFX_CODEC_AVC`),
 *   - the **profile** (`MFX_PROFILE_HEVC_MAIN` instead of
 *     `MFX_PROFILE_AVC_BASELINE`), and
 *   - the **bitstream framing**: oneVPL emits *length-prefixed* NAL
 *     units, so the output has to be converted to Annex-B start codes
 *     before the RTP packetizer can split it.
 *
 * ## Why this file does not reuse the H.264 QSV file
 *
 * `src/modules/h264/src/qsv_encoder.cpp` was written against the
 * *superseded* plugin seam (`plugins::VideoCodecResult`,
 * `plugins::VideoCodecMode` -- types that no longer exist in
 * `nimrtc/plugins/video_codec.hpp`), so it cannot be used as-is.  This
 * file is written against the current `plugins::IVideoEncoder` seam and
 * uses the oneVPL **dispatcher** API (`MFXLoad` / `MFXCreateSession`)
 * rather than the deprecated `MFXInit`.
 *
 * ## Compile-time
 *
 *   - `NIMRTC_PLUGINS_QSV_ON` is defined by `NimRTHwPlugins.cmake` when
 *     libvpl is found and the `NIMRTC_PLUGINS_QSV` option is on.
 *
 * ## Runtime contract
 *
 *   - `qsv_h265_available()` opens a oneVPL session and queries the HEVC
 *     encoder -- a driver can decode HEVC without encoding it, so the
 *     query is the step that proves the encoder exists.
 *   - Off Windows / Linux, or without libvpl, the entry points still
 *     exist and report the reason: "no QSV" is an answer, not a link
 *     error.
 */

#include <nimrtc/h265/hw_backends.hpp>

#if defined(NIMRTC_PLUGINS_QSV_ON)

#include <vpl/mfxvideo.h>
#include <vpl/mfxstructures.h>
#include <vpl/mfxdispatcher.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <nimrtc/core/log.hpp>
#include <nimrtc/plugins/video_codec.hpp>
#include <nimrtc/video_frame/frame.hpp>
#include <nimrtc/video_payload/h265.hpp>

namespace nimrtc::h265 {
namespace qsv_backend {

namespace {

constexpr std::uint8_t kHevcNalVps = 32;
constexpr std::uint8_t kHevcNalSps = 33;
constexpr std::uint8_t kHevcNalPps = 34;

/** Read a 4-byte little-endian length prefix (HEVC in oneVPL uses the
 *  same 4-byte NAL length as H.264). */
std::uint32_t read_le32(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

/** Convert oneVPL's length-prefixed NAL units to Annex B.
 *
 *  Also reports -- through @p saw_param_sets and @p saw_irap -- whether
 *  the access unit carried VPS/SPS/PPS and an IRAP slice, which is what
 *  makes a truthful `is_keyframe` verdict possible: the driver's
 *  `FrameType` is a hint, the NAL types are the bitstream itself. */
void length_prefixed_to_annex_b(const std::uint8_t* in, std::size_t n,
                                std::vector<std::uint8_t>& out,
                                bool& saw_param_sets, bool& saw_irap) {
    out.clear();
    saw_param_sets = false;
    saw_irap = false;
    static constexpr std::uint8_t kStartCode[4] = {0, 0, 0, 1};

    std::size_t offset = 0;
    while (offset + 4 <= n) {
        const std::uint32_t nal_len = read_le32(in + offset);
        offset += 4;
        if (nal_len == 0 || offset + nal_len > n) break;
        const std::uint8_t nal_type =
            static_cast<std::uint8_t>((in[offset] >> 1) & 0x3F);
        if (nal_type == kHevcNalVps || nal_type == kHevcNalSps ||
            nal_type == kHevcNalPps) {
            saw_param_sets = true;
        }
        if (nal_type >= 16 && nal_type <= 21) saw_irap = true;
        out.insert(out.end(), kStartCode, kStartCode + 4);
        out.insert(out.end(), in + offset, in + offset + nal_len);
        offset += nal_len;
    }
}

/** Open a oneVPL session, preferring a hardware implementation. */
mfxStatus open_session(mfxSession& session, mfxLoader& loader) noexcept {
    loader = MFXLoad();
    if (!loader) return MFX_ERR_NULL_PTR;

    mfxConfig cfg = MFXCreateConfig(loader);
    if (cfg) {
        mfxVariant v{};
        v.Type     = MFX_VARIANT_TYPE_U32;
        v.Data.U32 = MFX_IMPL_TYPE_HARDWARE;
        MFXSetConfigFilterProperty(
            cfg, reinterpret_cast<const mfxU8*>("mfxImplDescription.Impl"), v);
    }
    mfxStatus st = MFXCreateSession(loader, 0, &session);
    if (st != MFX_ERR_NONE) {
        // Fall back to whatever implementation the dispatcher finds.
        MFXUnload(loader);
        loader = MFXLoad();
        if (!loader) return MFX_ERR_NULL_PTR;
        st = MFXCreateSession(loader, 0, &session);
    }
    return st;
}

/** Fill the codec parameters shared by the probe and the session. */
void fill_hevc_params(mfxVideoParam& params, mfxU32 width, mfxU32 height,
                      mfxU32 bitrate, mfxU32 fps, mfxU32 gop) {
    std::memset(&params, 0, sizeof(params));
    params.IOPattern        = MFX_IOPATTERN_IN_SYSTEM_MEMORY;
    params.mfx.CodecId      = MFX_CODEC_HEVC;
    params.mfx.TargetUsage  = MFX_TARGETUSAGE_BALANCED;
    params.mfx.CodecProfile = MFX_PROFILE_HEVC_MAIN;
    params.mfx.CodecLevel   = MFX_LEVEL_UNKNOWN;

    params.mfx.RateControlMethod = MFX_RATECONTROL_CBR;
    params.mfx.TargetKbps       = static_cast<mfxU16>(std::min<mfxU32>(bitrate / 1000, 0xFFFF));
    params.mfx.BufferSizeInKB   = std::max<mfxU16>(
        static_cast<mfxU16>(std::min<mfxU32>(bitrate / 8 / 1000, 0xFFFF)), 1000);

    params.mfx.GopPicSize  = static_cast<mfxU16>(gop);
    params.mfx.GopRefDist = 1;
    params.mfx.NumSlice   = 1;

    params.mfx.FrameInfo.FourCC       = MFX_FOURCC_NV12;
    params.mfx.FrameInfo.ChromaFormat = MFX_CHROMAFORMAT_YUV420;
    params.mfx.FrameInfo.PicStruct    = MFX_PICSTRUCT_PROGRESSIVE;
    params.mfx.FrameInfo.FrameRateExtN = fps;
    params.mfx.FrameInfo.FrameRateExtD = 1;

    // OneVPL derives the frame geometry from FrameInfo for system-memory
    // encoding; Width/Height are kept in step for drivers that read them.
    const mfxU16 width16  = static_cast<mfxU16>((width + 15) & ~15u);
    const mfxU16 height16 = static_cast<mfxU16>((height + 15) & ~15u);
    params.mfx.FrameInfo.Width  = width16;
    params.mfx.FrameInfo.Height = height16;
    params.mfx.FrameInfo.CropX  = 0;
    params.mfx.FrameInfo.CropY  = 0;
    params.mfx.FrameInfo.CropW  = static_cast<mfxU16>(width);
    params.mfx.FrameInfo.CropH  = static_cast<mfxU16>(height);
}

} // namespace

// ---------------------------------------------------------------------------
// The probe
// ---------------------------------------------------------------------------

bool qsv_h265_available() noexcept {
    try {
        mfxSession session = nullptr;
        mfxLoader loader   = nullptr;
        if (open_session(session, loader) != MFX_ERR_NONE) {
            if (loader) MFXUnload(loader);
            NIMRTC_LOG_INFO("qsv: no oneVPL session for the HEVC probe");
            return false;
        }
        mfxVideoParam params{};
        fill_hevc_params(params, 640, 480, 1'000'000, 30, 30);
        mfxVideoParam out{};
        const mfxStatus st = MFXVideoENCODE_Query(session, &params, &out);
        MFXClose(session);
        MFXUnload(loader);
        return st == MFX_ERR_NONE || st == MFX_WRN_INCOMPATIBLE_VIDEO_PARAM;
    } catch (...) {
        return false;
    }
}

/** Why the Quick Sync HEVC encoder is unavailable.
 *
 *  The plan's B5 acceptance is "unsupported combinations are
 *  **explicitly reported**, not silently ignored", so the table row
 *  carries this reason next to its `available()` probe. */
std::string qsv_h265_unavailable_reason() {
    return "quicksync: no oneVPL implementation exposes an HEVC encoder "
           "(MFXVideoENCODE_Query for MFX_CODEC_HEVC failed) -- either "
           "libvpl is not installed, there is no Intel GPU, or the driver "
           "cannot encode HEVC";
}

// ---------------------------------------------------------------------------
// The encoder session
// ---------------------------------------------------------------------------

class QsvHevcEncoder {
public:
    QsvHevcEncoder() = default;
    ~QsvHevcEncoder() { close(); }

    QsvHevcEncoder(const QsvHevcEncoder&)            = delete;
    QsvHevcEncoder& operator=(const QsvHevcEncoder&) = delete;

    bool open(const plugins::VideoCodecConfig& cfg, std::string& err) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (opened_) return true;
        cfg_ = cfg;
        if (cfg_.width == 0 || cfg_.height == 0) {
            err = "geometry is zero";
            return false;
        }

        mfxStatus st = open_session(session_, loader_);
        if (st != MFX_ERR_NONE || !session_) {
            err = "no oneVPL session (status " + std::to_string(st) + ")";
            return false;
        }

        fill_hevc_params(params_, cfg_.width, cfg_.height,
                         cfg_.bitrate_bps ? cfg_.bitrate_bps : 2'000'000,
                         cfg_.fps ? cfg_.fps : 30,
                         cfg_.keyframe_interval ? cfg_.keyframe_interval : 60);

        mfxVideoParam in  = params_;
        mfxVideoParam out{};
        st = MFXVideoENCODE_Query(session_, &in, &out);
        if (st == MFX_ERR_NONE || st == MFX_WRN_INCOMPATIBLE_VIDEO_PARAM) {
            params_ = out;
        } else {
            err = "MFXVideoENCODE_Query failed (status " + std::to_string(st) + ")";
            teardown();
            return false;
        }

        st = MFXVideoENCODE_Init(session_, &params_);
        if (st != MFX_ERR_NONE) {
            err = "MFXVideoENCODE_Init failed (status " + std::to_string(st) + ")";
            teardown();
            return false;
        }

        mfxFrameAllocRequest req{};
        st = MFXVideoENCODE_QueryIOSurf(session_, &params_, &req);
        const int n = (st == MFX_ERR_NONE && req.NumFrameSuggested >= 1)
                          ? static_cast<int>(req.NumFrameSuggested)
                          : 4;

        width16_  = params_.mfx.FrameInfo.Width;
        height16_ = params_.mfx.FrameInfo.Height;

        surfaces_.resize(static_cast<std::size_t>(n));
        buffers_.resize(static_cast<std::size_t>(n));
        const std::size_t y_size  = static_cast<std::size_t>(width16_) * height16_;
        const std::size_t uv_size = static_cast<std::size_t>(width16_) * (height16_ / 2);
        for (std::size_t i = 0; i < surfaces_.size(); ++i) {
            buffers_[i].resize(y_size + uv_size);
            std::memset(&surfaces_[i], 0, sizeof(mfxFrameSurface1));
            surfaces_[i].Info              = params_.mfx.FrameInfo;
            surfaces_[i].Data.Y            = buffers_[i].data();
            surfaces_[i].Data.U            = buffers_[i].data() + y_size;
            surfaces_[i].Data.V            = buffers_[i].data() + y_size + 1;
            surfaces_[i].Data.Pitch        = width16_;
        }

        bitstream_buf_.resize(static_cast<std::size_t>(width16_) * height16_ * 2 + 64 * 1024);
        std::memset(&bitstream_, 0, sizeof(bitstream_));
        bitstream_.MaxLength = static_cast<mfxU32>(bitstream_buf_.size());
        bitstream_.Data      = bitstream_buf_.data();

        opened_ = true;
        NIMRTC_LOG_INFO("qsv h265 encoder: opened " << cfg_.width << "x" << cfg_.height
                                                    << " (" << surfaces_.size() << " surfaces)");
        return true;
    }

    void close() noexcept {
        std::lock_guard<std::mutex> lock(mtx_);
        teardown();
    }

    bool is_open() const noexcept {
        std::lock_guard<std::mutex> lock(mtx_);
        return opened_;
    }

    bool encode(const plugins::VideoFrame& raw, std::uint8_t* output,
                std::size_t capacity, plugins::EncodedVideoFrame& encoded_out,
                bool& out_is_keyframe, std::string& err) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!opened_ || !session_) {
            err = "encoder not open";
            ++stats_.encode_errors;
            return false;
        }
        auto cpu = raw.cpu_buffer();
        if (!cpu) {
            err = "no CPU buffer (the QSV path stages through the CPU)";
            ++stats_.encode_errors;
            return false;
        }
        if (raw.width() != cfg_.width || raw.height() != cfg_.height) {
            err = "frame size mismatch";
            ++stats_.encode_errors;
            return false;
        }

        if (bitrate_dirty_) {
            params_.mfx.TargetKbps = static_cast<mfxU16>(std::min<mfxU32>(
                (cfg_.bitrate_bps ? cfg_.bitrate_bps : 2'000'000) / 1000, 0xFFFF));
            const mfxStatus rs = MFXVideoENCODE_Reset(session_, &params_);
            if (rs != MFX_ERR_NONE && rs != MFX_WRN_INCOMPATIBLE_VIDEO_PARAM) {
                NIMRTC_LOG_WARN("qsv h265 encoder: bitrate reset returned " << rs);
            }
            bitrate_dirty_ = false;
        }

        mfxFrameSurface1* surface = pick_free_surface();
        if (!surface) {
            err = "no free surface";
            ++stats_.encode_errors;
            return false;
        }
        stage_i420_to_nv12(raw, *surface);
        surface->Data.TimeStamp = static_cast<mfxU64>(raw.info.capture_ts_us);

        mfxEncodeCtrl ctrl{};
        if (force_idr_next_ || stats_.frames_encoded == 0) {
            ctrl.FrameType = MFX_FRAMETYPE_I | MFX_FRAMETYPE_IDR;
            force_idr_next_ = false;
        }

        bitstream_.DataOffset = 0;
        bitstream_.DataLength = 0;

        mfxSyncPoint sync = nullptr;
        mfxStatus st = MFX_ERR_NONE;
        for (int attempt = 0; attempt < 20; ++attempt) {
            st = MFXVideoENCODE_EncodeFrameAsync(session_, &ctrl, surface,
                                                &bitstream_, &sync);
            if (st == MFX_WRN_DEVICE_BUSY) continue;
            break;
        }
        if (st != MFX_ERR_NONE || !sync) {
            err = "EncodeFrameAsync failed (status " + std::to_string(st) + ")";
            ++stats_.encode_errors;
            return false;
        }
        st = MFXVideoCORE_SyncOperation(session_, sync, 5000);
        if (st != MFX_ERR_NONE) {
            err = "SyncOperation failed (status " + std::to_string(st) + ")";
            ++stats_.encode_errors;
            return false;
        }

        std::vector<std::uint8_t> annex_b;
        bool saw_param_sets = false;
        bool saw_irap       = false;
        length_prefixed_to_annex_b(bitstream_.Data + bitstream_.DataOffset,
                                   bitstream_.DataLength, annex_b,
                                   saw_param_sets, saw_irap);
        if (annex_b.empty()) {
            err = "no encoded data produced";
            ++stats_.encode_errors;
            return false;
        }
        if (annex_b.size() > capacity) {
            err = "output buffer too small";
            ++stats_.encode_errors;
            return false;
        }
        std::memcpy(output, annex_b.data(), annex_b.size());

        out_is_keyframe = saw_irap;
        ++stats_.frames_encoded;
        stats_.bytes_encoded += annex_b.size();

        encoded_out.codec        = plugins::VideoCodecKind::kH265;
        encoded_out.nalu_format  = plugins::NaluFormat::kAnnexBStartCode;
        encoded_out.payload      = core::ByteSpan{output, annex_b.size()};
        encoded_out.is_keyframe  = saw_irap;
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
        if (cfg.width != cfg_.width || cfg.height != cfg_.height) {
            err = "geometry change needs a restart";
            return plugins::kErrUnsupported;
        }
        if (cfg.bitrate_bps != cfg_.bitrate_bps) bitrate_dirty_ = true;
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
        force_idr_next_ = true;
        return plugins::kOk;
    }

    plugins::VideoCodecStats stats() const noexcept {
        std::lock_guard<std::mutex> lock(mtx_);
        return stats_;
    }

private:
    void teardown() noexcept {
        if (session_) {
            MFXVideoENCODE_Close(session_);
            MFXClose(session_);
            session_ = nullptr;
        }
        if (loader_) {
            MFXUnload(loader_);
            loader_ = nullptr;
        }
        surfaces_.clear();
        buffers_.clear();
        bitstream_buf_.clear();
        opened_      = false;
        bitrate_dirty_ = false;
        force_idr_next_ = false;
    }

    mfxFrameSurface1* pick_free_surface() noexcept {
        for (auto& s : surfaces_) {
            if (s.Data.Locked == 0) return &s;
        }
        return nullptr;
    }

    void stage_i420_to_nv12(const plugins::VideoFrame& raw,
                           mfxFrameSurface1& surface) {
        auto cpu = raw.cpu_buffer();
        const auto& layout = cpu->layout();
        const std::uint32_t w = cfg_.width;
        const std::uint32_t h = cfg_.height;
        const auto* src_y = cpu->plane(0);
        const auto* src_u = cpu->plane(1);
        const auto* src_v = cpu->plane(2);

        for (std::uint32_t row = 0; row < h; ++row) {
            std::memcpy(surface.Data.Y + static_cast<std::size_t>(row) * surface.Data.Pitch,
                        src_y + static_cast<std::size_t>(row) * layout.strides[0], w);
        }
        for (std::uint32_t row = 0; row < h / 2; ++row) {
            auto* dst = surface.Data.U + static_cast<std::size_t>(row) * surface.Data.Pitch;
            const auto* u = src_u + static_cast<std::size_t>(row) * layout.strides[1];
            const auto* v = src_v + static_cast<std::size_t>(row) * layout.strides[2];
            for (std::uint32_t col = 0; col < w / 2; ++col) {
                dst[col * 2]     = u[col];
                dst[col * 2 + 1] = v[col];
            }
        }
    }

    mfxSession session_ = nullptr;
    mfxLoader loader_   = nullptr;
    mfxVideoParam params_{};
    std::vector<mfxFrameSurface1> surfaces_;
    std::vector<std::vector<std::uint8_t>> buffers_;
    mfxBitstream bitstream_{};
    std::vector<std::uint8_t> bitstream_buf_;
    mfxU16 width16_  = 0;
    mfxU16 height16_ = 0;

    plugins::VideoCodecConfig cfg_{};
    bool opened_        = false;
    bool bitrate_dirty_ = false;
    bool force_idr_next_ = false;
    mutable std::mutex mtx_;
    plugins::VideoCodecStats stats_{};
};

// ---------------------------------------------------------------------------
// IVideoEncoder adapter
// ---------------------------------------------------------------------------

class QsvHevcEncoderCodec final : public plugins::IVideoEncoder {
public:
    explicit QsvHevcEncoderCodec(plugins::VideoCodecConfig cfg)
        : cfg_(std::move(cfg)) {}

    const char* name() const noexcept override {
        return "nimrtc::h265::qsv_backend::QsvHevcEncoder (Intel Quick Sync)";
    }
    plugins::VideoCodecKind kind() const noexcept override {
        return plugins::VideoCodecKind::kH265;
    }
    std::string_view codec_name() const noexcept override { return "h265-qsv"; }

    plugins::Status open() noexcept override {
        std::string err;
        if (!encoder_.open(cfg_, err)) {
            NIMRTC_LOG_ERROR("qsv h265 encoder: open failed: " << err);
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
            NIMRTC_LOG_ERROR("qsv h265 encoder: encode failed: " << err);
            return plugins::kErrHardwareError;
        }
        return plugins::kOk;
    }

    plugins::Status force_keyframe() noexcept override {
        std::string err;
        const plugins::Status st = encoder_.request_keyframe(err);
        if (st != plugins::kOk && st != plugins::kErrNotReady) {
            NIMRTC_LOG_ERROR("qsv h265 encoder: force_keyframe failed: " << err);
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
            NIMRTC_LOG_INFO("qsv h265 encoder: " << err);
        } else if (st != plugins::kErrNotReady) {
            NIMRTC_LOG_ERROR("qsv h265 encoder: update_config failed: " << err);
        }
        return st;
    }
    plugins::VideoCodecStats stats() const noexcept override { return encoder_.stats(); }
    std::uint8_t payload_type() const noexcept override { return cfg_.payload_type; }
    std::string_view backend_id() const noexcept override { return "quicksync"; }
    bool is_hardware_accelerated() const noexcept override { return true; }

private:
    plugins::VideoCodecConfig cfg_;
    QsvHevcEncoder encoder_;
};

} // namespace qsv_backend

// ---------------------------------------------------------------------------
// Public entry points for hw_backends.cpp
// ---------------------------------------------------------------------------

bool qsv_h265_available() noexcept {
    return qsv_backend::qsv_h265_available();
}

std::string qsv_h265_unavailable_reason() {
    return qsv_backend::qsv_h265_unavailable_reason();
}

std::unique_ptr<plugins::IVideoEncoder>
make_qsv_h265_encoder(plugins::VideoCodecConfig cfg) {
    return std::make_unique<qsv_backend::QsvHevcEncoderCodec>(std::move(cfg));
}

} // namespace nimrtc::h265

#else  // NIMRTC_PLUGINS_QSV_ON

// ---------------------------------------------------------------------------
// Without libvpl: the symbols still exist, so the dispatch code in
// hw_backends.cpp compiles everywhere.  "No QSV" is an answer, not a
// link error.
// ---------------------------------------------------------------------------

namespace nimrtc::h265 {

bool qsv_h265_available() noexcept { return false; }

std::string qsv_h265_unavailable_reason() {
    return "quicksync: the oneVPL / libvpl SDK is not enabled in this build "
           "(NIMRTC_PLUGINS_QSV is off), so the Intel Quick Sync HEVC "
           "hardware encoder is unavailable";
}

std::unique_ptr<plugins::IVideoEncoder>
make_qsv_h265_encoder(plugins::VideoCodecConfig) {
    return nullptr;
}

} // namespace nimrtc::h265

#endif // NIMRTC_PLUGINS_QSV_ON
