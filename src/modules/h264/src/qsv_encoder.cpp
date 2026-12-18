/**
 * @file qsv_encoder.cpp
 * @brief Intel Quick Sync Video (QSV) H.264 encoder + decoder for NimRTC,
 *        written against **oneVPL 2.x** (loader API) and the split codec
 *        seam (`plugins::IVideoEncoder` / `plugins::IVideoDecoder`).
 *
 * History: the previous body of this file targeted MediaSDK 1.x
 * (`MFXInit`, `mfxInfoMFX::Width/Height/TargetBitrate/Profile`,
 * `MFXVideoENCODE_FrameEncode`) and the *superseded* plugin seam
 * (`plugins::VideoCodecResult`), so it did not compile once the split
 * seam landed. This rewrite keeps the exported contract that
 * `hw_backends.cpp` expects --
 *
 *     bool qsv_h264_available() noexcept;
 *     std::unique_ptr<plugins::IVideoEncoder> make_qsv_h264_encoder(cfg);
 *     std::unique_ptr<plugins::IVideoDecoder> make_qsv_h264_decoder(cfg);
 *
 * -- and uses the oneVPL 2.x loader (`MFXLoad` / `MFXCreateSession`),
 * system-memory NV12 surfaces, and `MFXVideoENCODE_EncodeFrameAsync`.
 *
 * Verified on Intel Iris Xe (TGL, i7-1165G7, driver 30.0.101.1960,
 * oneVPL 2.7 "mfx-gen"): H.264 encode supported, HEVC supported with
 * adjustments, AV1 encode unsupported (no AV1 encoder on TGL).
 */
#include <nimrtc/h264/hw_backends.hpp>

#if defined(NIMRTC_PLUGINS_QSV_ON)

#include <vpl/mfxdispatcher.h>
#include <vpl/mfxstructures.h>
#include <vpl/mfxvideo.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <nimrtc/core/log.hpp>
#include <nimrtc/plugins/video_codec.hpp>
#include <nimrtc/video_frame/frame.hpp>

#include "hw_backend_base.hpp"

namespace nimrtc {
namespace h264 {
namespace qsv_backend {
namespace {

using plugins::Status;

/** How long one driver sync may take before we call it a stall. */
constexpr mfxU32 kSyncTimeoutMs = 2000;

/** The staging bitstream capacity.  A 1080p IDR at a low bitrate is
 *  well under 1 MiB; 4 MiB leaves head-room for a forced-IDR burst. */
constexpr mfxU32 kBitstreamBytes = 4u << 20;

inline mfxU16 align16(std::uint32_t v) noexcept {
    return static_cast<mfxU16>((v + 15u) & ~15u);
}

/** True if the buffer already carries an Annex-B start code. */
bool has_start_code(const std::uint8_t* p, std::size_t n) noexcept {
    for (std::size_t i = 0; i + 2 < n; ++i) {
        if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1) return true;
    }
    return false;
}

/** True if an Annex-B buffer contains a NAL unit of the given type. */
bool contains_nal_type(const std::uint8_t* p, std::size_t n,
                       std::uint8_t type) noexcept {
    for (std::size_t i = 0; i + 3 < n; ++i) {
        if (p[i] != 0 || p[i + 1] != 0) continue;
        std::size_t hdr = 0;
        if (p[i + 2] == 1) {
            hdr = i + 3;
        } else if (p[i + 2] == 0 && i + 4 < n && p[i + 3] == 1) {
            hdr = i + 4;
        } else {
            continue;
        }
        if (hdr < n && (p[hdr] & 0x1Fu) == type) return true;
    }
    return false;
}

/**
 * @brief One oneVPL session, owned by RAII.
 *
 * `MFXLoad` enumerates the implementations the loader can reach (on
 * Windows: the driver's `mfx-gen`, plus any legacy `mfxhw64` entries).
 * We prefer a 2.x implementation because the modern loader API
 * (`MFXCreateSession`) is what this file speaks; a 1.x entry is kept
 * only as a fallback.
 */
class VplSession {
public:
    VplSession() = default;
    ~VplSession() { close(); }
    VplSession(const VplSession&) = delete;
    VplSession& operator=(const VplSession&) = delete;

    bool open() noexcept {
        loader_ = MFXLoad();
        if (!loader_) {
            NIMRTC_LOG_INFO("qsv: MFXLoad failed (no oneVPL loader reachable)");
            return false;
        }

        if (mfxConfig cfg = MFXCreateConfig(loader_)) {
            mfxVariant v{};
            v.Type = MFX_VARIANT_TYPE_U32;
            v.Data.U32 = MFX_IMPL_TYPE_HARDWARE;
            (void)MFXSetConfigFilterProperty(
                cfg, reinterpret_cast<const mfxU8*>("mfxImplDescription.Impl"), v);
        }

        mfxSession fallback = nullptr;
        mfxVersion fallback_ver{};
        for (mfxU32 i = 0; i < 8; ++i) {
            mfxSession s = nullptr;
            if (MFXCreateSession(loader_, i, &s) != MFX_ERR_NONE || !s) break;
            mfxVersion ver{};
            MFXQueryVersion(s, &ver);
            if (ver.Major >= 2) {
                session_ = s;
                ver_ = ver;
                return true;
            }
            if (!fallback) {
                fallback = s;
                fallback_ver = ver;
            } else {
                MFXClose(s);
            }
        }
        if (fallback) {
            session_ = fallback;
            ver_ = fallback_ver;
            NIMRTC_LOG_INFO("qsv: using legacy 1.x implementation (api "
                            << ver_.Major << "." << ver_.Minor << ")");
            return true;
        }
        NIMRTC_LOG_INFO("qsv: no hardware session could be created");
        return false;
    }

    void close() noexcept {
        if (session_) {
            MFXClose(session_);
            session_ = nullptr;
        }
        if (loader_) {
            MFXUnload(loader_);
            loader_ = nullptr;
        }
    }

    mfxSession get() const noexcept { return session_; }
    const mfxVersion& version() const noexcept { return ver_; }

private:
    mfxLoader  loader_  = nullptr;
    mfxSession session_ = nullptr;
    mfxVersion ver_{};
};

/** The encoder's driver-side frame pool, plus the staging pixels. */
struct SurfacePool {
    std::vector<mfxFrameSurface1> surfaces;
    std::vector<std::vector<std::uint8_t>> pixels;

    void allocate(mfxU32 count, const mfxFrameInfo& info, mfxU16 pitch) noexcept {
        surfaces.resize(count);
        pixels.resize(count);
        const std::size_t bytes =
            static_cast<std::size_t>(pitch) * info.Height * 3u / 2u;
        for (std::size_t i = 0; i < count; ++i) {
            std::memset(&surfaces[i], 0, sizeof(mfxFrameSurface1));
            pixels[i].assign(bytes, 0);
            surfaces[i].Info = info;
            surfaces[i].Data.Y = pixels[i].data();
            surfaces[i].Data.U = pixels[i].data() + static_cast<std::size_t>(pitch) * info.Height;
            surfaces[i].Data.V = surfaces[i].Data.U + 1;
            surfaces[i].Data.Pitch = pitch;
            surfaces[i].Data.MemId = nullptr;  // system memory: no MemId
        }
    }

    mfxFrameSurface1* find_free() noexcept {
        for (auto& s : surfaces) {
            if (s.Data.Locked == 0) return &s;
        }
        return nullptr;
    }

    /**
     * @brief Round-robin variant of find_free().
     *
     * `MFX_ERR_MORE_SURFACE` means "hand me a *different* buffer"; always
     * returning the first free one makes the call spin forever, because the
     * driver never accepts the same surface twice in a row.
     */
    mfxFrameSurface1* find_free_rotating(std::size_t& cursor) noexcept {
        const std::size_t n = surfaces.size();
        for (std::size_t k = 0; k < n; ++k) {
            const std::size_t idx = (cursor + k) % n;
            if (surfaces[idx].Data.Locked == 0) {
                cursor = idx + 1;
                return &surfaces[idx];
            }
        }
        return nullptr;
    }

    void clear() noexcept {
        surfaces.clear();
        pixels.clear();
    }
};

/** De-interleave an NV12 staging rectangle into the I420 planes of a
 *  freshly allocated `VideoFrameBuffer`. */
void nv12_to_i420(const std::uint8_t* y_src, const std::uint8_t* uv_src,
                  std::uint32_t pitch, std::uint32_t w, std::uint32_t h,
                  video_frame::VideoFrameBuffer& dst,
                  std::uint32_t sy, std::uint32_t su) noexcept {
    std::uint8_t* y_dst = dst.plane(0);
    std::uint8_t* u_dst = dst.plane(1);
    std::uint8_t* v_dst = dst.plane(2);
    if (!y_dst || !u_dst || !v_dst) return;

    for (std::uint32_t row = 0; row < h; ++row) {
        std::memcpy(y_dst + static_cast<std::size_t>(row) * sy,
                    y_src + static_cast<std::size_t>(row) * pitch, w);
    }
    const std::uint32_t cw = w / 2;
    for (std::uint32_t row = 0; row < h / 2; ++row) {
        const std::uint8_t* src = uv_src + static_cast<std::size_t>(row) * pitch;
        std::uint8_t* u = u_dst + static_cast<std::size_t>(row) * su;
        std::uint8_t* v = v_dst + static_cast<std::size_t>(row) * su;
        for (std::uint32_t col = 0; col < cw; ++col) {
            u[col] = src[col * 2 + 0];
            v[col] = src[col * 2 + 1];
        }
    }
}

/** Stage one I420 `VideoFrame` into an NV12 driver surface, stride-aware. */
bool stage_i420_to_nv12(const plugins::VideoFrame& raw, mfxFrameSurface1& surf,
                        mfxU16 pitch, mfxU16 w, mfxU16 h) noexcept {
    auto vbuf = raw.cpu_buffer();
    if (!vbuf) return false;
    if (vbuf->format() != plugins::VideoPixelFormat::kI420) return false;

    const std::uint8_t* y_in = vbuf->plane(0);
    const std::uint8_t* u_in = vbuf->plane(1);
    const std::uint8_t* v_in = vbuf->plane(2);
    if (!y_in || !u_in || !v_in) return false;

    const auto& layout = vbuf->layout();
    const std::uint32_t sy = layout.strides[0];
    const std::uint32_t su = layout.strides[1];

    std::uint8_t* y_dst = surf.Data.Y;
    std::uint8_t* uv_dst = surf.Data.U;

    for (std::uint16_t row = 0; row < h; ++row) {
        std::memcpy(y_dst + static_cast<std::size_t>(row) * pitch,
                    y_in + static_cast<std::size_t>(row) * sy, w);
    }
    for (std::uint16_t row = 0; row < h / 2; ++row) {
        std::uint8_t* uv_row = uv_dst + static_cast<std::size_t>(row) * pitch;
        const std::uint8_t* u_row = u_in + static_cast<std::size_t>(row) * su;
        const std::uint8_t* v_row = v_in + static_cast<std::size_t>(row) * su;
        for (std::uint16_t col = 0; col < w / 2; ++col) {
            uv_row[col * 2 + 0] = u_row[col];
            uv_row[col * 2 + 1] = v_row[col];
        }
    }
    return true;
}

}  // namespace

// ---------------------------------------------------------------------------
// Test the hardware: is there a QSV H.264 *encoder* on this host?
// ---------------------------------------------------------------------------

static bool qsv_probe_encode() noexcept {
    VplSession s;
    if (!s.open()) return false;

    mfxVideoParam par{};
    par.IOPattern                  = MFX_IOPATTERN_IN_SYSTEM_MEMORY;
    par.mfx.CodecId                = MFX_CODEC_AVC;
    par.mfx.TargetUsage            = MFX_TARGETUSAGE_BALANCED;
    par.mfx.RateControlMethod      = MFX_RATECONTROL_CBR;
    par.mfx.TargetKbps             = 1000;
    par.mfx.GopPicSize             = 30;
    par.mfx.GopRefDist             = 1;
    par.mfx.NumRefFrame            = 1;
    par.mfx.FrameInfo.FourCC       = MFX_FOURCC_NV12;
    par.mfx.FrameInfo.ChromaFormat = MFX_CHROMAFORMAT_YUV420;
    par.mfx.FrameInfo.PicStruct    = MFX_PICSTRUCT_PROGRESSIVE;
    par.mfx.FrameInfo.Width        = 640;
    par.mfx.FrameInfo.Height       = 480;
    par.mfx.FrameInfo.CropW        = 640;
    par.mfx.FrameInfo.CropH        = 480;
    par.mfx.FrameInfo.FrameRateExtN = 30;
    par.mfx.FrameInfo.FrameRateExtD = 1;

    mfxStatus st = MFXVideoENCODE_Query(s.get(), &par, &par);
    return st == MFX_ERR_NONE || st == MFX_WRN_INCOMPATIBLE_VIDEO_PARAM;
}

// ---------------------------------------------------------------------------
// Encoder
// ---------------------------------------------------------------------------

class QsvEncoder final : public plugins::IVideoEncoder {
public:
    explicit QsvEncoder(plugins::VideoCodecConfig cfg) : cfg_(cfg) {}
    ~QsvEncoder() override { close(); }

    const char* name() const noexcept override { return "NimRTC-QSV-H264"; }

    Status open() noexcept override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (opened_) return plugins::kOk;

        const std::uint32_t w = cfg_.width > 0 ? cfg_.width : 1280u;
        const std::uint32_t h = cfg_.height > 0 ? cfg_.height : 720u;
        if ((w & 1u) || (h & 1u)) {
            NIMRTC_LOG_ERROR("qsv: odd frame size " << w << "x" << h);
            return plugins::kErrInvalidParam;
        }
        if (!session_.open()) {
            return plugins::kErrUnsupported;
        }
        NIMRTC_LOG_INFO("qsv: session api "
                        << session_.version().Major << "."
                        << session_.version().Minor
                        << " for " << w << "x" << h);

        mfxVideoParam par{};
        par.IOPattern                  = MFX_IOPATTERN_IN_SYSTEM_MEMORY;
        par.mfx.CodecId                = MFX_CODEC_AVC;
        par.mfx.TargetUsage            = MFX_TARGETUSAGE_BALANCED;
        par.mfx.RateControlMethod      = MFX_RATECONTROL_CBR;
        par.mfx.TargetKbps             = static_cast<mfxU32>(
            cfg_.bitrate_bps ? cfg_.bitrate_bps / 1000u : 2000u);
        par.mfx.GopPicSize             = static_cast<mfxU16>(
            cfg_.keyframe_interval ? cfg_.keyframe_interval : 60u);
        par.mfx.GopRefDist             = 1;
        par.mfx.NumRefFrame            = 1;
        par.mfx.CodecProfile           = MFX_PROFILE_AVC_MAIN;
        par.mfx.FrameInfo.FourCC       = MFX_FOURCC_NV12;
        par.mfx.FrameInfo.ChromaFormat = MFX_CHROMAFORMAT_YUV420;
        par.mfx.FrameInfo.PicStruct    = MFX_PICSTRUCT_PROGRESSIVE;
        par.mfx.FrameInfo.Width        = align16(w);
        par.mfx.FrameInfo.Height       = align16(h);
        par.mfx.FrameInfo.CropW        = static_cast<mfxU16>(w);
        par.mfx.FrameInfo.CropH        = static_cast<mfxU16>(h);
        par.mfx.FrameInfo.FrameRateExtN = static_cast<mfxU32>(
            cfg_.fps ? cfg_.fps : 30u);
        par.mfx.FrameInfo.FrameRateExtD = 1;

        mfxStatus st = MFXVideoENCODE_Query(session_.get(), &par, &par);
        if (st != MFX_ERR_NONE && st != MFX_WRN_INCOMPATIBLE_VIDEO_PARAM) {
            NIMRTC_LOG_WARN("qsv: encode query returned " << st);
        }
        st = MFXVideoENCODE_Init(session_.get(), &par);
        if (st != MFX_ERR_NONE) {
            NIMRTC_LOG_ERROR("qsv: MFXVideoENCODE_Init failed (status=" << st << ")");
            session_.close();
            return plugins::kErrHardwareError;
        }
        params_ = par;

        // ---- surface pool -------------------------------------------------
        mfxFrameAllocRequest req{};
        st = MFXVideoENCODE_QueryIOSurf(session_.get(), &params_, &req);
        mfxU32 count = 6;
        if (st == MFX_ERR_NONE && req.NumFrameSuggested > 0) {
            count = std::max<mfxU32>(req.NumFrameSuggested + 2u, 6u);
        }
        pitch_ = align16(std::max<mfxU32>(w, params_.mfx.FrameInfo.Width));
        pool_.allocate(count, params_.mfx.FrameInfo, pitch_);

        // ---- SPS / PPS: QSV emits *no* parameter sets inline ---------------
        //
        // The AVC encoder writes the slice payload only; the parameter
        // sets have to be fetched once from the session and prepended to
        // every IDR.  Without this the stream is undecodable by a peer
        // that joined mid-session.
        mfxExtCodingOptionSPSPPS spspps{};
        spspps.Header.BufferId    = MFX_EXTBUFF_CODING_OPTION_SPSPPS;
        spspps.Header.BufferSz    = static_cast<mfxU32>(sizeof(spspps));
        std::vector<std::uint8_t> sps_buf(256), pps_buf(256);
        spspps.SPSBuffer    = sps_buf.data();
        spspps.SPSBufSize   = static_cast<mfxU16>(sps_buf.size());
        spspps.PPSBuffer    = pps_buf.data();
        spspps.PPSBufSize   = static_cast<mfxU16>(pps_buf.size());

        mfxExtBuffer* ext[] = {&spspps.Header};
        mfxVideoParam gp = params_;
        gp.ExtParam    = ext;
        gp.NumExtParam = 1;
        st = MFXVideoENCODE_GetVideoParam(session_.get(), &gp);
        if (st == MFX_ERR_NONE) {
            sps_.assign(sps_buf.data(), sps_buf.data() + spspps.SPSBufSize);
            pps_.assign(pps_buf.data(), pps_buf.data() + spspps.PPSBufSize);
            NIMRTC_LOG_INFO("qsv: fetched SPS (" << sps_.size()
                            << " B) / PPS (" << pps_.size() << " B)");
        } else {
            NIMRTC_LOG_WARN("qsv: GetVideoParam (SPS/PPS) returned " << st);
        }

        bs_buf_.assign(kBitstreamBytes, 0);
        std::memset(&bs_, 0, sizeof(bs_));
        bs_.Data       = bs_buf_.data();
        bs_.MaxLength  = static_cast<mfxU32>(bs_buf_.size());

        opened_    = true;
        frame_idx_ = 0;
        stats_     = {};
        return plugins::kOk;
    }

    void close() noexcept override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!opened_) return;
        (void)MFXVideoENCODE_Close(session_.get());
        session_.close();
        pool_.clear();
        sps_.clear();
        pps_.clear();
        opened_ = false;
    }

    plugins::VideoCodecKind kind() const noexcept override {
        return plugins::VideoCodecKind::kH264;
    }
    std::string_view codec_name() const noexcept override { return "h264"; }
    std::string_view backend_id() const noexcept override { return "qsv"; }
    bool is_hardware_accelerated() const noexcept override { return true; }

    Status encode(const plugins::VideoFrame& raw, std::uint8_t* output,
                  std::size_t output_capacity,
                  plugins::EncodedVideoFrame& encoded_out) noexcept override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!opened_) return plugins::kErrClosed;
        if (!output || output_capacity == 0) return plugins::kErrInvalidParam;

        mfxU16 w = params_.mfx.FrameInfo.CropW;
        mfxU16 h = params_.mfx.FrameInfo.CropH;
        if (raw.width() > w || raw.height() > h) {
            stats_.encode_errors++;
            NIMRTC_LOG_ERROR("qsv: frame " << raw.width() << "x" << raw.height()
                            << " larger than session " << w << "x" << h);
            return plugins::kErrInvalidParam;
        }

        mfxFrameSurface1* surf = pool_.find_free();
        if (!surf) {
            stats_.frames_skipped++;
            return plugins::kErrNotReady;
        }
        if (!stage_i420_to_nv12(raw, *surf, pitch_, w, h)) {
            stats_.encode_errors++;
            NIMRTC_LOG_ERROR("qsv: unsupported input frame (I420 required)");
            return plugins::kErrInvalidParam;
        }

        const bool want_idr = force_keyframe_next_ || frame_idx_ == 0;
        surf->Data.TimeStamp = static_cast<mfxU64>(raw.info.capture_ts_us);

        // oneVPL carries the per-picture type on the *control* buffer
        // (`mfxEncodeCtrl::FrameType`), not on the surface.  Only an explicit
        // IDR request is forwarded; for regular pictures the control buffer is
        // left out entirely so the driver picks the GOP-consistent type --
        // forcing MFX_FRAMETYPE_P here makes the AVC encoder reject the call
        // with MFX_ERR_INVALID_VIDEO_PARAM (-15).
        mfxEncodeCtrl ctrl{};
        mfxEncodeCtrl* ctrl_ptr = nullptr;
        if (want_idr) {
            ctrl.FrameType = static_cast<mfxU16>(MFX_FRAMETYPE_I |
                                                  MFX_FRAMETYPE_IDR |
                                                  MFX_FRAMETYPE_REF);
            ctrl_ptr = &ctrl;
        }

        bs_.DataOffset = 0;
        bs_.DataLength = 0;

        const auto t0 = std::chrono::steady_clock::now();
        mfxSyncPoint sync = nullptr;
        mfxStatus st = MFX_ERR_NONE;
        for (int attempt = 0; attempt < 16; ++attempt) {
            st = MFXVideoENCODE_EncodeFrameAsync(session_.get(), ctrl_ptr, surf,
                                                 &bs_, &sync);
            if (st == MFX_WRN_DEVICE_BUSY) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            if (st == MFX_ERR_MORE_SURFACE) {
                surf = pool_.find_free();
                if (!surf) break;
                continue;
            }
            break;
        }
        const auto t1 = std::chrono::steady_clock::now();
        const std::uint64_t latency_us =
            static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0)
                    .count());

        if (st == MFX_ERR_MORE_DATA) {
            // The encoder has the picture in its pipeline but has not
            // produced a packet yet: normal flow control, not a failure
            // (this is exactly what `kErrTryAgain` exists for).
            // The picture (with any IDR request attached) is already in
            // the pipeline, so the flag has done its job.
            frame_idx_++;
            force_keyframe_next_ = false;
            return plugins::kErrNotReady;
        }
        if (st < MFX_ERR_NONE) {
            stats_.encode_errors++;
            NIMRTC_LOG_ERROR("qsv: EncodeFrameAsync failed (status=" << st
                            << ") frame=" << frame_idx_
                            << " surf=" << surf->Info.Width << "x"
                            << surf->Info.Height << " crop="
                            << surf->Info.CropW << "x" << surf->Info.CropH
                            << " pitch=" << surf->Data.Pitch
                            << " fourcc=" << surf->Info.FourCC
                            << " locked=" << surf->Data.Locked
                            << " ctrlt=" << ctrl.FrameType
                            << " ipattern=" << params_.IOPattern);
            return plugins::kErrHardwareError;
        }
        if (!sync) {
            frame_idx_++;
            return plugins::kErrNotReady;
        }

        mfxStatus ss = MFXVideoCORE_SyncOperation(session_.get(), sync,
                                                  kSyncTimeoutMs);
        if (ss < MFX_ERR_NONE) {
            stats_.encode_errors++;
            NIMRTC_LOG_ERROR("qsv: SyncOperation failed (status=" << ss << ")");
            return plugins::kErrHardwareError;
        }

        // ---- assemble Annex B: [SPS][PPS][slice] on an IDR ----------------
        //
        // The bitstream returned by a given call may belong to an *earlier*
        // submitted picture (oneVPL pipelines by one frame with
        // `GopRefDist=1`), so the packet type must be derived from the
        // payload itself -- a NAL unit of type 5 -- rather than from the
        // per-call `want_idr` flag.
        const std::uint8_t* payload = bs_.Data + bs_.DataOffset;
        const std::size_t payload_len = static_cast<std::size_t>(bs_.DataLength);

        std::vector<std::uint8_t> slice;
        bool saw_param_sets = false;
        bool payload_is_idr = false;
        if (has_start_code(payload, payload_len)) {
            // Already Annex B: a driver doing the conversion for us.
            slice.assign(payload, payload + payload_len);
            payload_is_idr = contains_nal_type(payload, payload_len, 5u);
        } else {
            hw_backend::length_prefixed_to_annex_b(payload, payload_len, slice,
                                                  saw_param_sets, payload_is_idr);
        }
        (void)saw_param_sets;

        std::vector<std::uint8_t> au;
        au.reserve(slice.size() + sps_.size() + pps_.size() + 16);

        auto append = [&au](const std::uint8_t* p, std::size_t n) {
            static const std::uint8_t sc[4] = {0, 0, 0, 1};
            if (!p || n == 0) return;
            if (!has_start_code(p, n)) {
                au.insert(au.end(), sc, sc + 4);
            }
            au.insert(au.end(), p, p + n);
        };

        const bool is_key = payload_is_idr;
        if (payload_is_idr) {
            // QSV never inlines parameter sets; every IDR must carry them so
            // a peer joining mid-session can configure its decoder.
            append(sps_.data(), sps_.size());
            append(pps_.data(), pps_.size());
        }
        append(slice.data(), slice.size());

        if (au.empty()) {
            frame_idx_++;
            stats_.frames_skipped++;
            return plugins::kOk;
        }
        if (au.size() > output_capacity) {
            NIMRTC_LOG_WARN("qsv: access unit " << au.size()
                            << " B exceeds output buffer " << output_capacity
                            << " B -- truncating");
        }
        const std::size_t n = std::min(au.size(), output_capacity);
        std::memcpy(output, au.data(), n);

        encoded_out.codec        = video_frame::CodecKind::kH264;
        encoded_out.nalu_format  = plugins::NaluFormat::kAnnexBStartCode;
        encoded_out.payload      = core::ByteSpan{output, n};
        encoded_out.is_keyframe  = is_key;
        encoded_out.payload_type = cfg_.payload_type;
        encoded_out.info.capture_ts_us =
            bs_.TimeStamp ? static_cast<std::int64_t>(bs_.TimeStamp)
                          : raw.info.capture_ts_us;
        encoded_out.info.frame_seq     = raw.info.frame_seq;
        encoded_out.info.rtp_timestamp = raw.info.rtp_timestamp;

        stats_.frames_encoded++;
        stats_.bytes_encoded += n;
        stats_.frames_encoded_staged++;
        stats_.bytes_copied += static_cast<std::uint64_t>(w) * h * 3u / 2u;
        if (is_key) stats_.keyframes_encoded++;
        stats_.encode_latency_us_total += latency_us;
        if (latency_us > stats_.encode_latency_us_max) {
            stats_.encode_latency_us_max = latency_us;
        }

        frame_idx_++;
        force_keyframe_next_ = false;
        return plugins::kOk;
    }

    Status force_keyframe() noexcept override {
        std::lock_guard<std::mutex> lock(mutex_);
        force_keyframe_next_ = true;
        return plugins::kOk;
    }

    plugins::VideoCodecStats stats() const noexcept override {
        std::lock_guard<std::mutex> lock(mutex_);
        return stats_;
    }

private:
    plugins::VideoCodecConfig cfg_;
    VplSession                session_;
    mfxVideoParam             params_{};
    SurfacePool               pool_;
    mfxU16                    pitch_ = 0;
    std::vector<std::uint8_t> bs_buf_;
    mfxBitstream              bs_{};
    std::vector<std::uint8_t> sps_;
    std::vector<std::uint8_t> pps_;
    mutable std::mutex        mutex_;
    plugins::VideoCodecStats  stats_{};
    bool                      opened_ = false;
    bool                      force_keyframe_next_ = false;
    std::uint64_t             frame_idx_ = 0;
};

// ---------------------------------------------------------------------------
// Decoder
// ---------------------------------------------------------------------------

class QsvDecoder final : public plugins::IVideoDecoder {
public:
    explicit QsvDecoder(plugins::VideoCodecConfig cfg) : cfg_(cfg) {}
    ~QsvDecoder() override { close(); }

    const char* name() const noexcept override { return "NimRTC-QSV-H264-Dec"; }

    Status open() noexcept override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (opened_) return plugins::kOk;
        if (!session_.open()) return plugins::kErrUnsupported;

        mfxVideoParam par{};
        par.IOPattern                  = MFX_IOPATTERN_OUT_SYSTEM_MEMORY;
        par.mfx.CodecId                = MFX_CODEC_AVC;
        // mfx-gen refuses to initialise an AVC decoder without a resolution,
        // so the frame size is seeded from the stream config, but the pixel
        // layout is left to the SPS: pre-setting FourCC here makes the driver
        // answer the first DecodeFrameAsync with
        // MFX_WRN_VIDEO_PARAM_CHANGED (status 3) instead of a frame.
        par.mfx.FrameInfo.Width        = align16(cfg_.width ? cfg_.width : 1280u);
        par.mfx.FrameInfo.Height       = align16(cfg_.height ? cfg_.height : 720u);
        // mfx-gen rejects an AVC decoder initialise without an output FourCC
        // (Query answers MFX_ERR_UNSUPPORTED), so NV12 / 4:2:0 has to be given
        // up front.
        par.mfx.FrameInfo.FourCC       = MFX_FOURCC_NV12;
        par.mfx.FrameInfo.ChromaFormat = MFX_CHROMAFORMAT_YUV420;
        par.mfx.FrameInfo.PicStruct    = MFX_PICSTRUCT_PROGRESSIVE;
        par.mfx.FrameInfo.FrameRateExtN = static_cast<mfxU32>(cfg_.fps ? cfg_.fps : 30u);
        par.mfx.FrameInfo.FrameRateExtD = 1;

        mfxStatus st = MFXVideoDECODE_Query(session_.get(), &par, &par);
        if (st != MFX_ERR_NONE && st != MFX_WRN_INCOMPATIBLE_VIDEO_PARAM) {
            NIMRTC_LOG_WARN("qsv: decode query returned " << st);
        }
        st = MFXVideoDECODE_Init(session_.get(), &par);
        if (st != MFX_ERR_NONE) {
            NIMRTC_LOG_ERROR("qsv: MFXVideoDECODE_Init failed (status=" << st << ")");
            session_.close();
            return plugins::kErrHardwareError;
        }

        // The decoder allocates nothing itself (system-memory I/O), so the
        // pool is sized from what QueryIOSurf asks for and laid out from the
        // working parameters the decoder reports back.
        mfxFrameAllocRequest req{};
        st = MFXVideoDECODE_QueryIOSurf(session_.get(), &par, &req);
        mfxU32 count = 8;
        mfxFrameInfo pool_info = par.mfx.FrameInfo;
        if (st == MFX_ERR_NONE) {
            if (req.NumFrameSuggested > 0) {
                count = std::max<mfxU32>(req.NumFrameSuggested + 2u, 8u);
            }
            if (req.Info.Width != 0 && req.Info.Height != 0) {
                pool_info = req.Info;
            }
        }
        if (pool_info.Width == 0 || pool_info.Height == 0) {
            pool_info.Width  = align16(cfg_.width ? cfg_.width : 1280u);
            pool_info.Height = align16(cfg_.height ? cfg_.height : 720u);
        }
        pool_info.FourCC       = MFX_FOURCC_NV12;
        pool_info.ChromaFormat = MFX_CHROMAFORMAT_YUV420;
        pool_info.PicStruct    = MFX_PICSTRUCT_PROGRESSIVE;
        pitch_ = align16(pool_info.Width);
        pool_.allocate(count, pool_info, pitch_);
        params_ = par;

        opened_ = true;
        stats_  = {};
        return plugins::kOk;
    }

    void close() noexcept override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!opened_) return;
        (void)MFXVideoDECODE_Close(session_.get());
        session_.close();
        pool_.clear();
        opened_ = false;
    }

    plugins::VideoCodecKind kind() const noexcept override {
        return plugins::VideoCodecKind::kH264;
    }
    std::string_view codec_name() const noexcept override { return "h264"; }
    std::string_view backend_id() const noexcept override { return "qsv"; }
    bool is_hardware_accelerated() const noexcept override { return true; }

    Status decode(const plugins::EncodedVideoFrame& encoded,
                  plugins::VideoFrame& raw_out,
                  std::uint8_t* const* output_buffers) noexcept override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!opened_) return plugins::kErrClosed;
        if (encoded.payload.empty()) return plugins::kErrInvalidParam;

        // The driver consumes the bitstream in place and advances
        // DataOffset; a private copy keeps the caller's memory untouched.
        std::vector<std::uint8_t> bs_copy(encoded.payload.data(),
                                          encoded.payload.data() +
                                          encoded.payload.size());
        mfxBitstream bs{};
        bs.Data       = bs_copy.data();
        bs.DataLength = static_cast<mfxU32>(bs_copy.size());
        bs.MaxLength  = bs.DataLength;
        bs.DataOffset = 0;

        mfxFrameSurface1* work = nullptr;
        mfxFrameSurface1* out  = nullptr;
        mfxSyncPoint sync = nullptr;
        mfxStatus st = MFX_ERR_NONE;
        // The decoder buffers a picture and only emits it once it sees the
        // *next* submission, so a single access unit needs one draining pass
        // with a null bitstream (`DecodeFrameAsync(..., nullptr, ...)`).
        bool draining = false;

        for (int attempt = 0; attempt < 16; ++attempt) {
            work = work ? work : pool_.find_free_rotating(cursor_);
            if (!work) break;
            st = MFXVideoDECODE_DecodeFrameAsync(
                session_.get(), draining ? nullptr : &bs, work, &out, &sync);
            if (st == MFX_WRN_DEVICE_BUSY) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                work = nullptr;
                continue;
            }
            if (st == MFX_ERR_MORE_SURFACE) {
                // The driver wants a *different* buffer; the one we passed is
                // rejected, so rotate instead of handing back the same surface.
                work = nullptr;
                continue;
            }
            if (st == MFX_ERR_MORE_DATA) {
                if (draining) break;   // pipeline empty: nothing left to emit
                draining = true;       // flush the picture just submitted
                work = nullptr;
                continue;
            }
            if (st == MFX_WRN_VIDEO_PARAM_CHANGED) {
                // Benign: mfx-gen reports it right after parsing the SPS/PPS of
                // a new access unit and returns the decoded picture on the very
                // next call.  Re-initialising here (what the docs suggest for
                // mid-stream switches) tears the pipeline down and makes every
                // subsequent call return the same warning -- verified with
                // E:\qsv-probe\probe_dec.exe on this host.
                work = nullptr;
                continue;
            }
            if (st > 0 && !out) {
                // Warning without an output frame (e.g. MFX_WRN_VIDEO_PARAM_CHANGED
                // on the first access unit): keep pumping and drain instead of
                // bailing out.
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                draining = true;
                work = nullptr;
                continue;
            }
            break;
        }

        if (st < MFX_ERR_NONE && st != MFX_ERR_MORE_DATA) {
            stats_.decode_errors++;
            NIMRTC_LOG_ERROR("qsv: DecodeFrameAsync failed (status=" << st << ")");
            return plugins::kErrHardwareError;
        }
        if (!sync || !out) {
            // Prefix of the stream (needs more data) -- not an error for
            // a caller feeding access units.
            stats_.decode_errors++;
            return plugins::kErrCorrupt;
        }

        mfxStatus ss = MFXVideoCORE_SyncOperation(session_.get(), sync,
                                                  kSyncTimeoutMs);
        if (ss < MFX_ERR_NONE) {
            stats_.decode_errors++;
            return plugins::kErrHardwareError;
        }

        const std::uint32_t w = out->Info.CropW ? out->Info.CropW : out->Info.Width;
        const std::uint32_t h = out->Info.CropH ? out->Info.CropH : out->Info.Height;
        if (w == 0 || h == 0) {
            stats_.decode_errors++;
            return plugins::kErrCorrupt;
        }

        // ---- publish the pixels -------------------------------------------
        const auto layout = video_frame::compute_layout(
            plugins::VideoPixelFormat::kI420, w, h);

        std::shared_ptr<video_frame::VideoFrameBuffer> buf;
        std::uint8_t* y_dst = nullptr;
        std::uint8_t* u_dst = nullptr;
        std::uint8_t* v_dst = nullptr;
        const bool caller_supplied = output_buffers != nullptr;
        if (caller_supplied) {
            y_dst = output_buffers[0];
            u_dst = output_buffers[1];
            v_dst = output_buffers[2];
        } else {
            buf = std::make_shared<video_frame::VideoFrameBuffer>(layout);
            if (!buf || !buf->data()) {
                stats_.decode_errors++;
                return plugins::kErrInternal;
            }
            y_dst = buf->plane(0);
            u_dst = buf->plane(1);
            v_dst = buf->plane(2);
        }
        if (!y_dst || !u_dst || !v_dst) {
            stats_.decode_errors++;
            return plugins::kErrInternal;
        }

        const std::uint32_t sy = layout.strides[0];
        const std::uint32_t su = layout.strides[1];
        const std::uint8_t* src_y  = out->Data.Y;
        const std::uint8_t* src_uv = out->Data.U;
        const std::uint32_t pitch_y  = out->Data.Pitch;
        const std::uint32_t pitch_uv = out->Data.Pitch;

        if (buf) {
            // Decoder-owned pixels: de-interleave straight into the buffer.
            nv12_to_i420(src_y, src_uv, pitch_y, w, h, *buf, sy, su);
        } else {
            // Caller-owned planes: honours the caller's strides.
            for (std::uint32_t row = 0; row < h; ++row) {
                std::memcpy(y_dst + static_cast<std::size_t>(row) * sy,
                            src_y + static_cast<std::size_t>(row) * pitch_y, w);
            }
            for (std::uint32_t row = 0; row < h / 2; ++row) {
                const std::uint8_t* s = src_uv + static_cast<std::size_t>(row) * pitch_uv;
                std::uint8_t* u = u_dst + static_cast<std::size_t>(row) * su;
                std::uint8_t* v = v_dst + static_cast<std::size_t>(row) * su;
                for (std::uint32_t col = 0; col < w / 2; ++col) {
                    u[col] = s[col * 2 + 0];
                    v[col] = s[col * 2 + 1];
                }
            }
        }

        raw_out.info.capture_ts_us = encoded.info.capture_ts_us;
        raw_out.info.frame_seq     = encoded.info.frame_seq;
        raw_out.info.rtp_timestamp = encoded.info.rtp_timestamp;
        if (buf) raw_out.buffer = std::move(buf);

        out->Data.Locked = 0;
        stats_.frames_decoded++;
        stats_.bytes_decoded += encoded.payload.size();
        return plugins::kOk;
    }

    plugins::VideoCodecStats stats() const noexcept override {
        std::lock_guard<std::mutex> lock(mutex_);
        return stats_;
    }

private:
    plugins::VideoCodecConfig cfg_;
    VplSession                session_;
    mfxVideoParam             params_{};
    SurfacePool               pool_;
    mfxU16                    pitch_ = 0;
    std::size_t               cursor_ = 0;   ///< round-robin surface cursor
    mutable std::mutex        mutex_;
    plugins::VideoCodecStats  stats_{};
    bool                      opened_ = false;
};

// ---------------------------------------------------------------------------
// The exported contract (hw_backends.cpp)
// ---------------------------------------------------------------------------

}  // namespace qsv_backend

bool qsv_h264_available() noexcept {
    static const bool available = qsv_backend::qsv_probe_encode();
    return available;
}

std::unique_ptr<plugins::IVideoEncoder> make_qsv_h264_encoder(
    plugins::VideoCodecConfig cfg) {
    return std::make_unique<qsv_backend::QsvEncoder>(std::move(cfg));
}

std::unique_ptr<plugins::IVideoDecoder> make_qsv_h264_decoder(
    plugins::VideoCodecConfig cfg) {
    return std::make_unique<qsv_backend::QsvDecoder>(std::move(cfg));
}

}  // namespace h264
}  // namespace nimrtc

#else  // !NIMRTC_PLUGINS_QSV_ON

namespace nimrtc {
namespace h264 {

bool qsv_h264_available() noexcept { return false; }

std::unique_ptr<plugins::IVideoEncoder> make_qsv_h264_encoder(
    plugins::VideoCodecConfig) { return nullptr; }

std::unique_ptr<plugins::IVideoDecoder> make_qsv_h264_decoder(
    plugins::VideoCodecConfig) { return nullptr; }

}  // namespace h264
}  // namespace nimrtc

#endif  // NIMRTC_PLUGINS_QSV_ON
