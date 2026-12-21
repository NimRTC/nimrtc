/**
 * @file src/modules/h265/src/amf_h265_encoder.cpp
 * @brief AMD AMF H.265 / HEVC encoder -- the Windows AMD hardware leg.
 *
 * ## What this is
 *
 * The HEVC backend table (plan item B5) needs a row for the AMD
 * hardware encoder on Windows.  AMF's component model is
 * codec-parameterised: the same `AMFContext` / `AMFComponent` machinery
 * serves H.264, HEVC and AV1, and the codec is selected by the
 * **component name** the context is asked to create:
 *
 *   - H.264 : `AMFVideoEncoder_H264` (`"AMFVideoEncoderHW_H264"`)
 *   - HEVC  : `AMFVideoEncoder_HEVC` (`"AMFVideoEncoderHW_HEVC"`)
 *
 * Everything else -- the surface, `SubmitInput`, `QueryOutput`, the
 * bitstream buffer -- is identical.
 *
 * ## Why this file does not reuse the H.264 AMF file
 *
 * `src/modules/h264/src/amf_encoder.cpp` was written against the
 * *superseded* plugin seam (`plugins::VideoCodecResult`,
 * `plugins::VideoCodecDirection` -- types that no longer exist in
 * `nimrtc/plugins/video_codec.hpp`), so it cannot be used as-is.  This
 * file is written against the current `plugins::IVideoEncoder` seam.
 *
 * ## Compile-time
 *
 *   - `NIMRTC_PLUGINS_AMF_ON` is defined by `NimRTHwPlugins.cmake` when
 *     the AMF SDK is found and the `NIMRTC_PLUGINS_AMF` option is on
 *     (Windows only).
 *
 * ## Runtime contract
 *
 *   - `amf_h265_available()` creates an AMF context and asks it for the
 *     HEVC encoder component -- the step that proves the *encoder*
 *     exists (the runtime can list components on silicon that cannot
 *     run them).
 *   - On any failure the entry points report the reason rather than
 *     crashing: "no AMF" is an answer, not a link error.
 */

#include <nimrtc/h265/hw_backends.hpp>

#if defined(NIMRTC_PLUGINS_AMF_ON) && defined(_WIN32)

#include <AMF/core/Factory.h>
#include <AMF/core/Context.h>
#include <AMF/core/Surface.h>
#include <AMF/core/Buffer.h>
#include <AMF/core/Plane.h>
#include <AMF/components/VideoEncoderHEVC.h>

#include <d3d11.h>
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <nimrtc/core/log.hpp>
#include <nimrtc/plugins/video_codec.hpp>
#include <nimrtc/video_frame/frame.hpp>
#include <nimrtc/video_payload/h265.hpp>

#pragma comment(lib, "d3d11.lib")

namespace nimrtc::h265 {
namespace amf_backend {

namespace {

constexpr std::uint8_t kNalVps = 32;
constexpr std::uint8_t kNalSps = 33;
constexpr std::uint8_t kNalPps = 34;

/** How many QueryOutput calls one encode() makes before giving up for
 *  this input.  AMF usually has the packet ready one picture later, so a
 *  handful of polls drains the pipeline without spinning. */
constexpr int kDrainAttempts = 8;

/** Upper bound on `pending_infos_` (the submission-ordered PTS FIFO).
 *
 *  AMF should return packets within a picture or two, so the queue is
 *  normally a handful of entries.  The bound exists for the day a driver
 *  drops a frame silently: without it the dropped picture's entry sits
 *  at the front forever and every later packet is matched against the
 *  wrong capture info ("永久偏移").  Overflow drops the OLDEST entry
 *  with a warning -- the newest packets keep correct timestamps, which
 *  is recoverable, where a permanently shifted queue is not.  120
 *  entries is two seconds of 60 fps pipeline, far beyond any real AMF
 *  latency, so hitting the bound means the driver lost frames. */
constexpr std::size_t kMaxPendingInfos = 120;

/** True iff @p p (Annex B) carries VPS/SPS/PPS and an IRAP slice.
 *
 *  The driver's own frame type is a hint; the NAL types are the
 *  bitstream itself, so the keyframe verdict is read from them. */
void classify_annex_b(const std::uint8_t* p, std::size_t n,
                     bool& saw_param_sets, bool& saw_irap) {
    saw_param_sets = false;
    saw_irap = false;
    std::size_t i = 0;
    while (i + 5 < n) {
        std::size_t begin = 0;
        if (p[i] == 0 && p[i+1] == 0 && p[i+2] == 0 && p[i+3] == 1) begin = i + 4;
        else if (p[i] == 0 && p[i+1] == 0 && p[i+2] == 1) begin = i + 3;
        else { ++i; continue; }
        const std::uint8_t t = static_cast<std::uint8_t>((p[begin] >> 1) & 0x3F);
        if (t == kNalVps || t == kNalSps || t == kNalPps) saw_param_sets = true;
        if (t >= 16 && t <= 21) saw_irap = true;
        i = begin + 1;
    }
}

/** Insert an Annex B start code before @p buf's payload if it has none. */
void ensure_start_code(const std::uint8_t* buf, std::size_t n,
                       std::vector<std::uint8_t>& out) {
    static constexpr std::uint8_t kSc[4] = {0, 0, 0, 1};
    const bool has_sc =
        (n >= 4 && buf[0] == 0 && buf[1] == 0 && buf[2] == 0 && buf[3] == 1) ||
        (n >= 3 && buf[0] == 0 && buf[1] == 0 && buf[2] == 1);
    if (!has_sc) out.insert(out.end(), kSc, kSc + 4);
    out.insert(out.end(), buf, buf + n);
}

} // namespace

// ---------------------------------------------------------------------------
// The AMF runtime, loaded from its DLL (the SDK ships no import library
// that this tree links, and the existing H.264 path does the same).
// ---------------------------------------------------------------------------

namespace {

struct AmfRuntime {
    HMODULE module   = nullptr;
    AMFInit_Fn init  = nullptr;

    bool load() {
        if (init) return true;
        module = LoadLibraryW(AMF_DLL_NAME);
        if (!module) return false;
        init = reinterpret_cast<AMFInit_Fn>(
            GetProcAddress(module, AMF_INIT_FUNCTION_NAME));
        if (!init) {
            FreeLibrary(module);
            module = nullptr;
            return false;
        }
        return true;
    }

    ~AmfRuntime() {
        if (module) FreeLibrary(module);
    }
};

AmfRuntime& amf_runtime() {
    static AmfRuntime runtime;
    return runtime;
}

/** Create a factory + context, or return false. */
bool create_factory_context(amf::AMFFactory*& factory,
                            amf::AMFContextPtr& context) {
    AmfRuntime& rt = amf_runtime();
    if (!rt.load()) return false;
    if (rt.init(AMF_FULL_VERSION, &factory) != AMF_OK || !factory) return false;
    if (factory->CreateContext(&context) != AMF_OK || !context) return false;
    return true;
}

} // namespace

// ---------------------------------------------------------------------------
// The probe
// ---------------------------------------------------------------------------

bool amf_h265_available() noexcept {
    try {
        amf::AMFFactory* factory = nullptr;
        amf::AMFContextPtr context;
        if (!create_factory_context(factory, context)) return false;
        amf::AMFComponentPtr encoder;
        const AMF_RESULT r =
            factory->CreateComponent(context, AMFVideoEncoder_HEVC, &encoder);
        if (encoder) encoder->Terminate();
        context->Terminate();
        return r == AMF_OK && encoder;
    } catch (...) {
        return false;
    }
}

/** Why the AMF HEVC encoder is unavailable.
 *
 *  The plan's B5 acceptance is "unsupported combinations are
 *  **explicitly reported**, not silently ignored", so the table row
 *  carries this reason next to its `available()` probe. */
std::string amf_h265_unavailable_reason() {
    return "amf: no AMF HEVC encoder component (AMFVideoEncoderHW_HEVC) "
           "-- either the AMF runtime is not installed, there is no AMD "
           "GPU, or the driver cannot encode HEVC";
}

// ---------------------------------------------------------------------------
// The encoder session
// ---------------------------------------------------------------------------

class AmfHevcEncoder {
public:
    AmfHevcEncoder() = default;
    ~AmfHevcEncoder() { close(); }

    AmfHevcEncoder(const AmfHevcEncoder&)            = delete;
    AmfHevcEncoder& operator=(const AmfHevcEncoder&) = delete;

    bool open(const plugins::VideoCodecConfig& cfg, std::string& err) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (opened_) return true;
        cfg_ = cfg;
        if (cfg_.width == 0 || cfg_.height == 0) {
            err = "geometry is zero";
            return false;
        }

        if (!create_factory_context(factory_, context_)) {
            err = "AMFInit / CreateContext failed (no AMD runtime)";
            return false;
        }
        if (factory_->CreateComponent(context_, AMFVideoEncoder_HEVC, &encoder_) != AMF_OK ||
            !encoder_) {
            err = "CreateComponent(AMFVideoEncoderHW_HEVC) failed";
            teardown();
            return false;
        }

        auto set = [&](const wchar_t* name, amf_int64 v) {
            encoder_->SetProperty(name, v);
        };
        set(AMF_VIDEO_ENCODER_HEVC_USAGE,
            AMF_VIDEO_ENCODER_HEVC_USAGE_LOW_LATENCY);
        set(AMF_VIDEO_ENCODER_HEVC_PROFILE,
            AMF_VIDEO_ENCODER_HEVC_PROFILE_MAIN);
        AMFRate rate{};
        rate.num = cfg_.fps ? cfg_.fps : 30;
        rate.den = 1;
        encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_FRAMERATE, rate);
        set(AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD,
            AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD_CBR);
        set(AMF_VIDEO_ENCODER_HEVC_TARGET_BITRATE,
            cfg_.bitrate_bps ? cfg_.bitrate_bps : 2'000'000);
        set(AMF_VIDEO_ENCODER_HEVC_GOP_SIZE,
            cfg_.keyframe_interval ? cfg_.keyframe_interval : 60);
        set(AMF_VIDEO_ENCODER_HEVC_HEADER_INSERTION_MODE,
            AMF_VIDEO_ENCODER_HEVC_HEADER_INSERTION_MODE_IDR_ALIGNED);

        const AMF_RESULT r =
            encoder_->Init(amf::AMF_SURFACE_NV12, static_cast<amf_int32>(cfg_.width),
                           static_cast<amf_int32>(cfg_.height));
        if (r != AMF_OK) {
            err = "encoder Init failed (AMF error " + std::to_string(static_cast<int>(r)) + ")";
            teardown();
            return false;
        }

        opened_ = true;
        NIMRTC_LOG_INFO("amf h265 encoder: opened " << cfg_.width << "x" << cfg_.height);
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
        if (!opened_ || !encoder_) {
            err = "encoder not open";
            ++stats_.encode_errors;
            return false;
        }
        auto cpu = raw.cpu_buffer();
        if (!cpu) {
            err = "no CPU buffer (the AMF path stages through the CPU)";
            ++stats_.encode_errors;
            return false;
        }
        if (raw.width() != cfg_.width || raw.height() != cfg_.height) {
            err = "frame size mismatch";
            ++stats_.encode_errors;
            return false;
        }

        // One host-memory NV12 surface per frame; AMF releases it when the
        // encoder has consumed it.
        amf::AMFSurfacePtr surface;
        AMF_RESULT r = context_->AllocSurface(amf::AMF_MEMORY_HOST, amf::AMF_SURFACE_NV12,
                                             static_cast<amf_int32>(cfg_.width),
                                             static_cast<amf_int32>(cfg_.height),
                                             &surface);
        if (r != AMF_OK || !surface) {
            err = "AllocSurface failed";
            ++stats_.encode_errors;
            return false;
        }
        stage_i420_to_nv12(raw, *surface);
        surface->SetPts(static_cast<amf_pts>(raw.info.capture_ts_us));

        if (force_idr_next_ || stats_.frames_encoded == 0) {
            encoder_->SetProperty(
                AMF_VIDEO_ENCODER_HEVC_FORCE_PICTURE_TYPE,
                AMF_VIDEO_ENCODER_HEVC_PICTURE_TYPE_IDR);
            force_idr_next_ = false;
        }

        r = encoder_->SubmitInput(surface);
        if (r != AMF_OK && r != AMF_NEED_MORE_INPUT) {
            err = "SubmitInput failed";
            ++stats_.encode_errors;
            return false;
        }
        // Remember which frame this surface belongs to.  AMF returns the
        // packets in submission order, so a FIFO is enough to give each
        // output its *own* timestamp instead of the current input's.
        const amf_pts pts = static_cast<amf_pts>(raw.info.capture_ts_us);
        // The surface is now inside the encoder: its packet *will* come
        // out, in submission order.  The entry must therefore be queued
        // even when the capture PTS is not strictly increasing -- skipping
        // it would leave every later packet matched to the previous
        // frame's metadata (the queue can only ever be consumed once per
        // output).  A duplicate PTS is not a problem either: the lookup
        // takes the oldest entry with that PTS, which is the right one in
        // submission order.  A non-monotonic PTS is only worth a warning.
        if (!pending_infos_.empty() && pts <= pending_infos_.back().first) {
            NIMRTC_LOG_WARN("amf h265 encoder: non-monotonic capture PTS " << pts
                            << " after " << pending_infos_.back().first
                            << "; queued anyway in submission order");
        }
        pending_infos_.emplace_back(pts, raw.info);
        if (pending_infos_.size() > kMaxPendingInfos) {
            // The driver has not returned a packet for the oldest
            // queued picture within the bound -- it dropped it.
            // Drop the oldest entry (and say so) so later packets
            // are not permanently matched against the wrong frame.
            NIMRTC_LOG_WARN("amf h265 encoder: pending_infos_ overflow ("
                            << pending_infos_.size() << " > " << kMaxPendingInfos
                            << "); dropping oldest PTS " << pending_infos_.front().first
                            << " (driver dropped a frame?)");
            pending_infos_.pop_front();
        }

        // AMF is asynchronous: SubmitInput only queues the surface, and the
        // encoded packet appears a picture or two later.  AMF_REPEAT means
        // "nothing yet" -- normal flow control, not a hardware error --
        // so drain until the pipeline hands us a packet or says it has
        // nothing more to give this call.
        amf::AMFDataPtr data;
        for (int attempt = 0; attempt < kDrainAttempts && !data; ++attempt) {
            r = encoder_->QueryOutput(&data);
            if (r == AMF_REPEAT || r == AMF_NEED_MORE_INPUT) break;
            if (r != AMF_OK) {
                err = "QueryOutput failed";
                ++stats_.encode_errors;
                return false;
            }
        }
        if (!data) {
            // The frame is in the pipeline; the caller retries on the next
            // input.  Not an encode error -- the pipeline is still filling.
            // The adapter maps this sentinel to kErrTryAgain (no ERROR log,
            // no buffer-resize retry in the engine); counting it here keeps
            // a draining pipeline observable without inflating encode_errors.
            err = "no output ready";
            ++stats_.try_again;
            return false;
        }

        amf::AMFBufferPtr buffer(data);
        if (!buffer) {
            err = "output is not a buffer";
            ++stats_.encode_errors;
            return false;
        }
        const auto* bits = static_cast<const std::uint8_t*>(buffer->GetNative());
        const std::size_t size = buffer->GetSize();
        if (!bits || size == 0) {
            err = "empty encoded data";
            ++stats_.encode_errors;
            return false;
        }

        // AMF's HEVC output is Annex B already, but the parameter sets may
        // live in the separate "ExtraData" buffer rather than the picture.
        std::vector<std::uint8_t> annex_b;
        annex_b.reserve(size + 128);
        bool saw_param_sets = false;
        bool saw_irap       = false;
        classify_annex_b(bits, size, saw_param_sets, saw_irap);

        if (saw_irap && !saw_param_sets) {
            append_extra_data();
            annex_b.insert(annex_b.end(), extra_data_.begin(), extra_data_.end());
        }

        annex_b.insert(annex_b.end(), bits, bits + size);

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
        // The identity of the picture that *produced this packet*, taken
        // from the buffer's own PTS -- not from the frame submitted just
        // now.  The driver's PTS round-trips the value set on the surface.
        encoded_out.info          = pop_pending_info(buffer->GetPts());
        return true;
    }

    plugins::Status apply_params(const plugins::VideoCodecConfig& cfg,
                                 std::string& err) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!opened_ || !encoder_) {
            err = "encoder not open";
            return plugins::kErrNotReady;
        }
        if (cfg.width != cfg_.width || cfg.height != cfg_.height) {
            err = "geometry change needs a restart";
            return plugins::kErrUnsupported;
        }
        if (cfg.bitrate_bps != cfg_.bitrate_bps) {
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_TARGET_BITRATE,
                                  static_cast<amf_int64>(cfg.bitrate_bps));
        }
        if (cfg.fps != cfg_.fps) {
            AMFRate rate{};
            rate.num = cfg.fps ? cfg.fps : 30;
            rate.den = 1;
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_FRAMERATE, rate);
        }
        if (cfg.keyframe_interval != cfg_.keyframe_interval) {
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_GOP_SIZE,
                                  static_cast<amf_int64>(cfg.keyframe_interval));
        }
        cfg_.bitrate_bps       = cfg.bitrate_bps;
        cfg_.fps               = cfg.fps;
        cfg_.keyframe_interval = cfg.keyframe_interval;
        return plugins::kOk;
    }

    plugins::Status request_keyframe(std::string& err) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!opened_ || !encoder_) {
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
        if (encoder_) { encoder_->Terminate(); encoder_ = nullptr; }
        if (context_) { context_->Terminate(); context_ = nullptr; }
        factory_ = nullptr;
        extra_data_.clear();
        pending_infos_.clear();
        force_idr_next_ = false;
        opened_ = false;
    }

    /** Copy the SPS/PPS buffer AMF keeps beside the picture into the
     *  cached parameter-set prefix. */
    void append_extra_data() {
        if (!encoder_) return;
        amf::AMFInterfacePtr iface;
        if (encoder_->GetProperty(AMF_VIDEO_ENCODER_HEVC_EXTRADATA, &iface) != AMF_OK ||
            !iface) {
            return;
        }
        amf::AMFBufferPtr buf(iface);
        if (!buf) return;
        const auto* p = static_cast<const std::uint8_t*>(buf->GetNative());
        const std::size_t n = buf->GetSize();
        if (!p || n == 0) return;
        extra_data_.clear();
        ensure_start_code(p, n, extra_data_);
    }

    /** Stage I420 (or NV12) CPU pixels into an AMF NV12 surface. */
    void stage_i420_to_nv12(const plugins::VideoFrame& raw, amf::AMFSurface& surface) {
        auto cpu = raw.cpu_buffer();
        const auto& layout = cpu->layout();
        const std::uint32_t w = cfg_.width;
        const std::uint32_t h = cfg_.height;

        amf::AMFPlane* plane_y  = surface.GetPlane(amf::AMF_PLANE_Y);
        amf::AMFPlane* plane_uv = surface.GetPlane(amf::AMF_PLANE_UV);
        auto* dst_y  = static_cast<std::uint8_t*>(plane_y->GetNative());
        auto* dst_uv = static_cast<std::uint8_t*>(plane_uv->GetNative());
        const int pitch_y  = plane_y->GetHPitch();
        const int pitch_uv = plane_uv->GetHPitch();

        const auto* src_y = cpu->plane(0);
        const auto* src_u = cpu->plane(1);
        const auto* src_v = cpu->plane(2);
        for (std::uint32_t row = 0; row < h; ++row) {
            std::memcpy(dst_y + static_cast<std::size_t>(row) * pitch_y,
                        src_y + static_cast<std::size_t>(row) * layout.strides[0], w);
        }
        for (std::uint32_t row = 0; row < h / 2; ++row) {
            auto* dst = dst_uv + static_cast<std::size_t>(row) * pitch_uv;
            const auto* u = src_u + static_cast<std::size_t>(row) * layout.strides[1];
            const auto* v = src_v + static_cast<std::size_t>(row) * layout.strides[2];
            for (std::uint32_t col = 0; col < w / 2; ++col) {
                dst[col * 2]     = u[col];
                dst[col * 2 + 1] = v[col];
            }
        }
    }

    /** The capture info of the picture that produced the packet whose
     *  PTS is @p pts.  AMF returns packets in submission order, so the
     *  front of the FIFO is normally the match; a driver that reorders
     *  is still served by searching the queue. */
    video_frame::VideoFrameInfo pop_pending_info(amf_pts pts) {
        for (auto it = pending_infos_.begin(); it != pending_infos_.end(); ++it) {
            if (it->first == pts) {
                video_frame::VideoFrameInfo info = it->second;
                pending_infos_.erase(it);
                return info;
            }
        }
        // No match (the driver rewrote the PTS): fall back to the oldest
        // pending picture, which is the one most likely to have produced
        // this packet, and never invent a timestamp.
        if (!pending_infos_.empty()) {
            video_frame::VideoFrameInfo info = pending_infos_.front().second;
            pending_infos_.pop_front();
            info.capture_ts_us = static_cast<std::int64_t>(pts);
            return info;
        }
        video_frame::VideoFrameInfo info{};
        info.capture_ts_us = static_cast<std::int64_t>(pts);
        return info;
    }
    amf::AMFFactory* factory_ = nullptr;
    amf::AMFContextPtr context_;
    amf::AMFComponentPtr encoder_;
    std::vector<std::uint8_t> extra_data_;

    /** Submission-ordered (PTS, capture info) of the surfaces still in
     *  the encoder pipeline. */
    std::deque<std::pair<amf_pts, video_frame::VideoFrameInfo>> pending_infos_;

    plugins::VideoCodecConfig cfg_{};
    bool opened_        = false;
    bool force_idr_next_ = false;
    mutable std::mutex mtx_;
    plugins::VideoCodecStats stats_{};
};

// ---------------------------------------------------------------------------
// IVideoEncoder adapter
// ---------------------------------------------------------------------------

class AmfHevcEncoderCodec final : public plugins::IVideoEncoder {
public:
    explicit AmfHevcEncoderCodec(plugins::VideoCodecConfig cfg)
        : cfg_(std::move(cfg)) {}

    const char* name() const noexcept override {
        return "nimrtc::h265::amf_backend::AmfHevcEncoder (AMD AMF)";
    }
    plugins::VideoCodecKind kind() const noexcept override {
        return plugins::VideoCodecKind::kH265;
    }
    std::string_view codec_name() const noexcept override { return "h265-amf"; }

    plugins::Status open() noexcept override {
        std::string err;
        if (!encoder_.open(cfg_, err)) {
            NIMRTC_LOG_ERROR("amf h265 encoder: open failed: " << err);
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
            if (err == "no output ready") {
                // Pipeline still filling: explicit try-again, not an error.
                return plugins::kErrTryAgain;
            }
            NIMRTC_LOG_ERROR("amf h265 encoder: encode failed: " << err);
            return plugins::kErrHardwareError;
        }
        return plugins::kOk;
    }

    plugins::Status force_keyframe() noexcept override {
        std::string err;
        const plugins::Status st = encoder_.request_keyframe(err);
        if (st != plugins::kOk && st != plugins::kErrNotReady) {
            NIMRTC_LOG_ERROR("amf h265 encoder: force_keyframe failed: " << err);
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
            NIMRTC_LOG_INFO("amf h265 encoder: " << err);
        } else if (st != plugins::kErrNotReady) {
            NIMRTC_LOG_ERROR("amf h265 encoder: update_config failed: " << err);
        }
        return st;
    }
    plugins::VideoCodecStats stats() const noexcept override { return encoder_.stats(); }
    std::uint8_t payload_type() const noexcept override { return cfg_.payload_type; }
    std::string_view backend_id() const noexcept override { return "amf"; }
    bool is_hardware_accelerated() const noexcept override { return true; }

private:
    plugins::VideoCodecConfig cfg_;
    AmfHevcEncoder encoder_;
};

} // namespace amf_backend

// ---------------------------------------------------------------------------
// Public entry points for hw_backends.cpp
// ---------------------------------------------------------------------------

bool amf_h265_available() noexcept {
    return amf_backend::amf_h265_available();
}

std::string amf_h265_unavailable_reason() {
    return amf_backend::amf_h265_unavailable_reason();
}

std::unique_ptr<plugins::IVideoEncoder>
make_amf_h265_encoder(plugins::VideoCodecConfig cfg) {
    return std::make_unique<amf_backend::AmfHevcEncoderCodec>(std::move(cfg));
}

} // namespace nimrtc::h265

#else  // NIMRTC_PLUGINS_AMF_ON && _WIN32

// ---------------------------------------------------------------------------
// Off Windows, or without the AMF SDK: the symbols still exist, so the
// dispatch code in hw_backends.cpp compiles everywhere.  "No AMF" is an
// answer, not a link error.
// ---------------------------------------------------------------------------

namespace nimrtc::h265 {

bool amf_h265_available() noexcept { return false; }

std::string amf_h265_unavailable_reason() {
    return "amf: the AMF SDK is not enabled in this build (NIMRTC_PLUGINS_AMF "
           "is off, or this is not Windows), so the AMD VCN HEVC hardware "
           "encoder is unavailable";
}

std::unique_ptr<plugins::IVideoEncoder>
make_amf_h265_encoder(plugins::VideoCodecConfig) {
    return nullptr;
}

} // namespace nimrtc::h265

#endif // NIMRTC_PLUGINS_AMF_ON && _WIN32
