/**
 * @file src/modules/nvcodec/src/nvenc_encoder.cpp
 * @brief NVIDIA NVENC encoder — real adapter (H.264 / H.265 / AV1).
 *
 * Talks to nvEncodeAPI64.dll via LoadLibrary + GetProcAddress (no .lib
 * dependency) using the modern NvEncodeAPICreateInstance() entry point.
 *
 * Entry points (wired into the codec modules' backend tables):
 *   bool    nvenc_codec_available(codec)  → runtime probe (see below)
 *   make_nvenc_codec(codec, cfg)          → real NvEncEncoder or nullptr
 *
 * The encoder is *codec-parameterised*: the same session code serves
 * H.264, HEVC and AV1, and only the `encodeGUID`, the `profileGUID`
 * and the per-codec config branch differ (see `build_encode_config`).
 * The H.264 / H.265 / AV1 codec modules all call the generic entry
 * points above — they do not re-implement the driver integration.
 *
 * ## ABI: the struct version macros are NOT overridden
 *
 * The vendored headers under `src/third_party/nv_codec_headers/` are the
 * NVIDIA Video Codec SDK 13.1 headers (MIT-licensed, redistributed by the
 * FFmpeg project).  They define the struct version words for exactly
 * one SDK version, and the struct *layouts* and the version *words* must
 * come from the same header set.
 *
 * Overriding a version macro with a different SDK's word (as an earlier
 * revision of this file did — pinning the SDK 11.x type ID `0x0B` while
 * the struct in memory still had the SDK 13.1 layout) makes the driver
 * interpret the 13.1 layout with 11.x offsets: the field offsets
 * disagree, the driver reads past the end of the struct it expects, and
 * the process corrupts its heap.  That is exactly the failure the
 * previous revision documented as "hybrid ABI mismatch on driver
 * 616.92" — the mismatch was in this file, not in the driver.
 *
 * So: the version macros are used **as-is**.  When the driver rejects a
 * struct version, that is reported honestly (`nvenc_codec_available()`
 * returns false) rather than papered over with a mismatched word.
 *
 * ## Runtime availability probe
 *
 * nvenc_codec_available() probes in order:
 *   1. LoadLibrary(nvEncodeAPI64.dll)
 *   2. NvEncodeAPICreateInstance → get the function table
 *   3. D3D11CreateDevice (D3D_DRIVER_TYPE_HARDWARE)
 *   4. nvEncOpenEncodeSessionEx with NVENCAPI_VERSION
 *   5. nvEncInitializeEncoder with a real NV_ENC_CONFIG for the codec
 *
 * Steps 1-3 succeed on any machine with the driver installed.  Steps
 * 4-5 succeed only when the driver accepts the SDK 13.1 struct ABI.
 * Step 5 is *per codec*: a GPU can have a working NVENC session and
 * still have no HEVC or no AV1 encoder, and `nvEncInitializeEncoder`
 * is the only call that reports that honestly.
 *
 * ## Dynamic resolution and bitrate
 *
 * An NVENC session is bound to a fixed `encodeWidth` / `encodeHeight`.
 * When the source resolution changes the session has to be torn down and
 * re-created (see `reinit_at()`).  A bitrate change does *not* require
 * that: `nvEncReconfigureEncoder` applies it to the live session (see
 * `apply_bitrate()`).
 */

#include <nimrtc/nvcodec/nv_backends.hpp>

#if defined(NIMRTC_PLUGINS_NVENC_ON)

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include <nimrtc/nvcodec/nv_codec_kind.hpp>

// The H.265 profile enum (Q1b).  `nv_backends.hpp` only *declares* it —
// the enumerators live in this module's private header, which is the
// only place the encoder can see them.  `hevc_pts.hpp` is the module's
// parameter-set helper (Q1b): the encoder is what *writes* the sets and
// what summarises them into `HevcPtsSummary` for `last_hevc_pts()`.
#include "hevc_pts.hpp"
#include "hevc_profile.hpp"
#include "av1_obu_framing.hpp"

#if defined(_WIN32)
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #ifndef NOMINMAX
    #define NOMINMAX               // prevent <windows.h> from defining min/max
  #endif
  #ifndef _WIN32_WINNT
    #define _WIN32_WINNT 0x0A00   // Windows 10
  #endif
  #include <windows.h>
  #include <d3d11.h>
  #include <nvEncodeAPI.h>
  #pragma comment(lib, "d3d11.lib")
#endif

#include <nimrtc/core/log.hpp>
#include <nimrtc/plugins/video_codec.hpp>
#include <nimrtc/video_frame/frame.hpp>   // VideoFrame / EncodedVideoFrame

#include "hevc_profile.hpp"

namespace nimrtc::nvcodec::nvenc_backend {
namespace {

// ---------------------------------------------------------------------------
// NVENC DLL singleton — loaded once, freed on process exit.
// ---------------------------------------------------------------------------

struct NvEncLib {
    HMODULE                          dll = nullptr;
    NV_ENCODE_API_FUNCTION_LIST       fn  = {};
    NVENCSTATUS                     init_status = NV_ENC_SUCCESS;

    /** The largest NvEncodeAPI version the driver supports (0 = unknown).
     *
     *  Queried once at load time with `NvEncodeAPIGetMaxSupportedVersion`.
     *  A driver older than the SDK we compile against rejects the session
     *  open with `NV_ENC_ERR_INVALID_VERSION`, and without this number the
     *  log cannot tell the user *which* side is out of date. */
    std::uint32_t                   driver_max_version = 0;

    static NvEncLib& instance() {
        static NvEncLib inst;
        return inst;
    }

    bool loaded() const noexcept { return dll != nullptr && init_status == NV_ENC_SUCCESS; }
    bool have_session_api() const noexcept {
        return loaded() && fn.nvEncOpenEncodeSessionEx != nullptr;
    }

    /** The version word to put in `NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS`.
     *
     *  The *compiled-in* version (`NVENCAPI_VERSION`).  The struct layouts
     *  and the version words must come from the same header set, so this
     *  cannot be downgraded to match an older driver — see the file
     *  header for why a mismatched word corrupts the heap.  A driver that
     *  cannot speak this ABI is reported honestly instead. */
    std::uint32_t session_api_version() const noexcept { return NVENCAPI_VERSION; }

    /** A human-readable rendering of the driver's max supported version. */
    std::string driver_version_text() const {
        if (driver_max_version == 0) return "unknown";
        const unsigned major = (driver_max_version >> 4) & 0xFF;
        const unsigned minor = driver_max_version & 0x0F;
        return std::to_string(major) + "." + std::to_string(minor);
    }

    NVENCSTATUS try_open_session(ID3D11Device* dev, void** session) noexcept {
        if (!have_session_api()) return NV_ENC_ERR_NO_ENCODE_DEVICE;
        NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS params{};
        params.version    = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
        params.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX;
        params.device     = dev;
        params.apiVersion = session_api_version();
        return fn.nvEncOpenEncodeSessionEx(&params, session);
    }

private:
    NvEncLib() {
        dll = LoadLibraryA("nvEncodeAPI64.dll");
        if (!dll) {
            NIMRTC_LOG_WARN("nvenc: LoadLibrary(nvEncodeAPI64.dll) failed — NVENC unavailable");
            return;
        }
        auto createInstance = (decltype(&NvEncodeAPICreateInstance))
            GetProcAddress(dll, "NvEncodeAPICreateInstance");
        if (!createInstance) {
            NIMRTC_LOG_WARN("nvenc: NvEncodeAPICreateInstance export not found");
            FreeLibrary(dll);
            dll = nullptr;
            return;
        }
        fn.version = NV_ENCODE_API_FUNCTION_LIST_VER;
        init_status = createInstance(&fn);
        if (init_status != NV_ENC_SUCCESS) {
            NIMRTC_LOG_WARN("nvenc: NvEncodeAPICreateInstance failed (status="
                           << init_status << ")");
            FreeLibrary(dll);
            dll = nullptr;
            return;
        }

        // Ask the driver which API version it speaks.  This is what turns
        // a bare "INVALID_VERSION" into an actionable message: the driver
        // that answers "12.0" cannot accept the 13.1 struct ABI this
        // build was compiled against.
        {
            auto getMaxVersion = reinterpret_cast<decltype(&NvEncodeAPIGetMaxSupportedVersion)>(
                GetProcAddress(dll, "NvEncodeAPIGetMaxSupportedVersion"));
            if (getMaxVersion) {
                std::uint32_t v = 0;
                if (getMaxVersion(&v) == NV_ENC_SUCCESS) driver_max_version = v;
            }
        }
        if (!fn.nvEncOpenEncodeSessionEx || !fn.nvEncInitializeEncoder ||
            !fn.nvEncEncodePicture     || !fn.nvEncLockBitstream   ||
            !fn.nvEncUnlockBitstream   || !fn.nvEncDestroyEncoder) {
            NIMRTC_LOG_WARN("nvenc: function table missing required entries");
            FreeLibrary(dll);
            dll = nullptr;
            fn  = {};
            init_status = NV_ENC_ERR_GENERIC;
            return;
        }
        // The zero-copy path's entry points are *optional*: a driver that
        // does not expose them still encodes perfectly well through the
        // CPU staging path.  Their absence is only reported when the
        // zero-copy path is actually taken (see
        // `NvEncEncoder::supports_zero_copy_encode()`).
        NIMRTC_LOG_INFO("nvenc: DLL loaded, NvEncodeAPICreateInstance OK, "
                        "function table populated (SDK " << NVENCAPI_MAJOR_VERSION
                        << "." << NVENCAPI_MINOR_VERSION
                        << ", driver supports up to " << driver_version_text()
                        << ")");
    }
};

// ---------------------------------------------------------------------------
// D3D11 device (refcounted)
// ---------------------------------------------------------------------------
//
// ## The device is a *shared* resource
//
// NVENC's DirectX input path registers the input texture with the
// encode session, and the driver accepts the registration **only if the
// texture was created on the very same `ID3D11Device` the session was
// opened with**.  A texture from a *different* device — even on the
// *same* physical adapter — is refused with
// `NV_ENC_ERR_RESOURCE_REGISTER_FAILED` (status 9).  This was measured
// on the reference host (RTX 3060, driver 5xx) with a dedicated probe:
// the same texture registered on a second `ID3D11Device` was rejected
// with status 9, while the identical texture on the session's own
// device encoded a valid IDR NALU.
//
// So the encoder does **not** always own its device.  When the config
// carries a `GpuContext` (the capture device published one), the encoder
// uses *that* device — the same one the frames were captured on — and
// keeps it alive through the context's keepalive.
//
// When there is no context, the encoder falls back to its own private
// device, which is correct for the CPU path (the frames reach the
// encoder as host pixels, and the device is only a formality).

struct D3D11DeviceHolder {
    /** The device the encoder's session is opened on.
     *
     *  Either the one we created ourselves (`owned_dev`) or the one the
     *  capture device published (`foreign_dev`).  A foreign device
     *  wins: it is the only one on which the captured textures can be
     *  registered. */
    ID3D11Device*        dev  = nullptr;
    ID3D11DeviceContext* ctx  = nullptr;

    /** A device we created ourselves (released by this holder). */
    ID3D11Device*        owned_dev  = nullptr;
    ID3D11DeviceContext* owned_ctx  = nullptr;

    /** A device the capture device owns (borrowed; kept alive by the
     *  keepalive, released by whoever created it). */
    ID3D11Device*        foreign_dev = nullptr;
    ID3D11DeviceContext* foreign_ctx = nullptr;

    /** The keepalive for a *foreign* device (one the capture device
     *  owns).  Null when the device is ours. */
    std::shared_ptr<void> keepalive;

    /** True when the holder holds its **own** reference to
     *  `foreign_dev` (the re-open path).  False when the device was
     *  published by the capture side and is only borrowed. */
    bool foreign_owned = false;

    mutable std::mutex    mtx;

    bool create() noexcept {
        std::lock_guard<std::mutex> lock(mtx);
        if (dev) return true;
        HRESULT hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
            nullptr, 0, D3D11_SDK_VERSION, &owned_dev, nullptr, &owned_ctx);
        if (FAILED(hr) || !owned_dev) {
            NIMRTC_LOG_ERROR("nvenc: D3D11CreateDevice failed (hr=0x"
                            << std::hex << hr << std::dec << ")");
            owned_dev = nullptr;
            owned_ctx = nullptr;
            return false;
        }
        dev = owned_dev;
        ctx = owned_ctx;
        NIMRTC_LOG_INFO("nvenc: D3D11 device created");
        return true;
    }

    /**
     * @brief Adopt a *foreign* device — one the capture device owns.
     *
     * The device is used as-is; the encoder never creates a second one.
     * The keepalive keeps it alive for as long as the encoder holds it.
     *
     * A foreign device always wins over an owned one: the captured
     * textures only exist on the foreign device, so a session opened on
     * the owned one could not register them.
     */
    bool adopt(void* device, void* immediate,
               std::shared_ptr<void> keepalive_in) noexcept {
        std::lock_guard<std::mutex> lock(mtx);
        if (!device) return false;

        // Already adopted: the same device is fine, a different one is
        // not — the driver would refuse the registration.
        if (foreign_dev) {
            return foreign_dev == device;
        }

        foreign_dev = static_cast<ID3D11Device*>(device);
        foreign_ctx = static_cast<ID3D11DeviceContext*>(immediate);
        foreign_owned = false;   // borrowed: the capture side owns it
        // The context is optional — a consumer that only registers a
        // surface does not need the immediate context.
        if (!foreign_ctx) {
            foreign_dev->GetImmediateContext(&foreign_ctx);
        }
        keepalive = std::move(keepalive_in);

        // The foreign device takes over as *the* device.
        dev = foreign_dev;
        ctx = foreign_ctx;

        NIMRTC_LOG_INFO("nvenc: using the capture device's D3D11 device "
                        "(shared zero-copy device)");
        return true;
    }

    /**
     * @brief Adopt a foreign device, *replacing* a previously adopted one.
     *
     * `adopt()` refuses to move to a different device, because the
     * capture path expects the session to stay on the device the
     * capture device published.  This variant exists for the
     * *re-open* path: a host that hands the encoder a surface from a
     * device the encoder has never seen needs the session to move onto
     * that device.
     *
     * The incoming device is **reference-counted** (the holder takes its
     * own reference) because the session stays open on it after the
     * call that handed it over has returned — the producer is under no
     * obligation to keep it alive.
     */
    bool adopt_or_switch(ID3D11Device* device) noexcept {
        std::lock_guard<std::mutex> lock(mtx);
        if (!device) return false;

        if (foreign_dev == device) return true;

        // Release the previous foreign device (we hold a reference to
        // it) and take a reference on the new one.
        if (foreign_dev) {
            if (foreign_owned) {
                foreign_dev->Release();
            }
            foreign_dev = nullptr;
            foreign_ctx = nullptr;
        }
        keepalive.reset();

        device->AddRef();
        foreign_dev = device;
        foreign_ctx = nullptr;
        foreign_owned = true;
        foreign_dev->GetImmediateContext(&foreign_ctx);

        dev = foreign_dev;
        ctx = foreign_ctx;

        NIMRTC_LOG_INFO("nvenc: switching to the producer's D3D11 device");
        return true;
    }

    ~D3D11DeviceHolder() {
        std::lock_guard<std::mutex> lock(mtx);
        // A foreign device the *capture* side published is borrowed: it
        // is released by its owner, and the keepalive is what keeps it
        // alive for as long as we hold it.  A foreign device we adopted
        // ourselves (the re-open path) carries our own reference, so it
        // is released here.
        keepalive.reset();
        if (foreign_dev && foreign_dev != owned_dev) {
            // Only release the reference *we* took.  A device published
            // through `adopt()` was not reference-counted by us.
            if (foreign_owned) {
                foreign_dev->Release();
            }
        }
        foreign_dev  = nullptr;
        foreign_ctx  = nullptr;
        foreign_owned = false;
        if (owned_ctx)  { owned_ctx->Release();  owned_ctx  = nullptr; }
        if (owned_dev)  { owned_dev->Release();  owned_dev  = nullptr; }
        dev = nullptr;
        ctx = nullptr;
    }
};

static D3D11DeviceHolder& d3d11() {
    static D3D11DeviceHolder h;
    return h;
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

constexpr uint32_t kDefaultWidth     = 1280;
constexpr uint32_t kDefaultHeight    = 720;
constexpr uint32_t kDefaultFps        = 30;
constexpr uint32_t kDefaultBitrate    = 1'000'000;
constexpr uint32_t kDefaultGopLength  = 60;
constexpr size_t   kBsBufBytes       = 2 * 1024 * 1024;  // 2 MiB

// ---------------------------------------------------------------------------
// The driver's minimum frame geometry.
//
// NVENC refuses to initialize a session whose frame size is below the
// silicon's minimum: `nvEncInitializeEncoder` then fails with
// NV_ENC_ERR_INVALID_PARAM (status 8) and the driver error string is
// "Frame Dimension less than the minimum supported value."  A source
// frame that is smaller than that cannot be encoded as-is, so the
// encoder has to *pad* the picture up to the legal size instead of
// failing the whole frame.
//
// The limits below were measured on the reference host (RTX 3060,
// driver 5xx, Video Codec SDK 13.1) by probing
// `nvEncInitializeEncoder` over a width x height matrix:
//
//   width  < 145            -> rejected
//   height <  49            -> rejected
//   width  >= 145 && height >= 49 -> accepted
//
// They are *conservative* on purpose: a driver with a stricter minimum
// rejects the padded picture and the frame is dropped with an error,
// which is honest; a driver with a laxer minimum simply gets a picture
// with a small black border, which is invisible in practice.
constexpr uint32_t kMinEncodeWidth  = 160;
constexpr uint32_t kMinEncodeHeight =  64;

/** Clamp a requested geometry to the driver's minimum frame size.
 *
 *  Returns the geometry the encode session is actually created for.  The
 *  caller is responsible for padding the picture up to that size (see
 *  `pad_to_min_geometry`). */
struct Geometry {
    uint32_t width  = 0;
    uint32_t height = 0;
    /** True iff the requested geometry had to be grown. */
    bool padded = false;
};

Geometry clamp_to_min_geometry(uint32_t w, uint32_t h) noexcept {
    Geometry g;
    g.width  = w < kMinEncodeWidth  ? kMinEncodeWidth  : w;
    g.height = h < kMinEncodeHeight ? kMinEncodeHeight : h;
    g.padded = (g.width != w) || (g.height != h);
    return g;
}

// ---------------------------------------------------------------------------
// Pixel conversion helpers
// ---------------------------------------------------------------------------

/** Convert I420 (y-plane, u-plane, v-plane) to NV12 in-place layout.
 *
 *  dst_y = first w*h bytes; dst_uv = next w*h/2 bytes (interleaved U/V).
 *
 *  The source planes are *stride-aware*: the frame layout pads every
 *  stride to a 16-byte boundary, so a row of the source starts at
 *  `row * stride` and not at `row * width`.  The destination is tightly
 *  packed, because NVENC's input buffer is a flat NV12 image. */
void convert_i420_to_nv12(const uint8_t* y_in, const uint8_t* u_in,
                          const uint8_t* v_in,
                          uint32_t stride_y, uint32_t stride_u,
                          uint8_t* dst, uint32_t w, uint32_t h) {
    const uint32_t y_size = w * h;
    const uint32_t uv_size = y_size / 2;

    // Luma: copy row by row so the padded source stride is honoured.
    for (uint32_t row = 0; row < h; ++row) {
        std::memcpy(dst + static_cast<size_t>(row) * w,
                    y_in + static_cast<size_t>(row) * stride_y, w);
    }

    // Interleave U and V into the UV plane.
    uint8_t* uv_dst = dst + y_size;
    const uint32_t cw = w / 2;
    const uint32_t ch = h / 2;
    for (uint32_t row = 0; row < ch; ++row) {
        const uint8_t* u_src = u_in + static_cast<size_t>(row) * stride_u;
        const uint8_t* v_src = v_in + static_cast<size_t>(row) * stride_u;
        uint8_t* out = uv_dst + static_cast<size_t>(row) * w;
        for (uint32_t col = 0; col < cw; ++col) {
            out[col * 2]     = u_src[col];
            out[col * 2 + 1] = v_src[col];
        }
    }
    (void)uv_size;
}

// ---------------------------------------------------------------------------
// The encoder configuration.
//
// A hand-built NV_ENC_CONFIG is used (rather than
// nvEncGetEncodePresetConfig) for two reasons:
//
//   1. The preset-config query is not available on every driver, and its
//      absence must not disable the encoder.
//   2. The bitrate and the GOP length have to come from the caller
//      (`VideoCodecConfig`), and the preset config would have to be
//      fetched *and* patched — which is exactly as much code as building
//      the struct, but with an extra driver round-trip.
//
// The struct version comes from the vendored SDK 13.1 header and must
// not be overridden — see the file header.
// ---------------------------------------------------------------------------

/** The NVENC `encodeGUID` for a codec family.
 *
 *  The driver dispatches on this GUID: the same session code path
 *  serves H.264, HEVC and AV1, and the per-codec configuration
 *  struct that the driver reads is selected by the GUID. */
GUID nv_encode_guid(NvCodec codec) noexcept {
    switch (codec) {
        case NvCodec::kH265: return NV_ENC_CODEC_HEVC_GUID;
        case NvCodec::kAv1:  return NV_ENC_CODEC_AV1_GUID;
        case NvCodec::kH264:
        case NvCodec::kUnsupported:
        default:                 return NV_ENC_CODEC_H264_GUID;
    }
}

/** Build the NV_ENC_CONFIG for the given geometry and rate settings.
 *
 *  The per-codec fields live in a *union* inside NV_ENC_CONFIG
 *  (`encodeCodecConfig`), so exactly one branch may be filled.  The
 *  branch is selected by @p codec, and the union member that is *not*
 *  used stays zero-initialised — the driver only reads the member that
 *  matches the `encodeGUID` it was given.
 *
 *  @param codec  Which codec family the session encodes.
 *  @param profile  The H.265 profile the session is initialised for
 *                  (ignored by the other codecs). */
NV_ENC_CONFIG build_encode_config(NvCodec codec,
                                  uint32_t width,
                                  uint32_t height,
                                  uint32_t fps,
                                  uint32_t bitrate_bps,
                                  uint32_t gop_length,
                                  H265Profile profile = H265Profile::kMain) noexcept {
    NV_ENC_CONFIG cfg{};
    cfg.version      = NV_ENC_CONFIG_VER;
    cfg.gopLength    = gop_length > 0 ? gop_length : kDefaultGopLength;
    cfg.frameIntervalP = 1;   // IPP — no B-frames, so decode order == display order
    cfg.mvPrecision  = NV_ENC_MV_PRECISION_DEFAULT;
    cfg.frameFieldMode = NV_ENC_PARAMS_FRAME_FIELD_MODE_FRAME;

    // ---- Rate control ----------------------------------------------------
    NV_ENC_RC_PARAMS& rc = cfg.rcParams;
    rc.version        = NV_ENC_RC_PARAMS_VER;
    rc.rateControlMode = NV_ENC_PARAMS_RC_VBR;
    rc.averageBitRate = bitrate_bps > 0 ? bitrate_bps : kDefaultBitrate;
    rc.maxBitRate     = rc.averageBitRate * 3 / 2;   // 1.5x headroom
    rc.vbvBufferSize  = bitrate_bps > 0 ? bitrate_bps / 2 : kDefaultBitrate / 2;
    rc.vbvInitialDelay = rc.vbvBufferSize;
    rc.minQP = NV_ENC_QP{0};
    rc.maxQP = NV_ENC_QP{51};
    rc.initialRCQP = NV_ENC_QP{26};
    rc.enableMinQP = 0;
    rc.enableMaxQP = 0;
    rc.enableInitialRCQP = 1;
    rc.enableAQ = 0;
    rc.enableLookahead = 0;   // low-latency: no lookahead buffering

    // ---- Codec specifics --------------------------------------------------
    switch (codec) {
        case NvCodec::kH264: {
            cfg.profileGUID = NV_ENC_H264_PROFILE_MAIN_GUID;
            NV_ENC_CONFIG_H264& h264 = cfg.encodeCodecConfig.h264Config;
            h264.level              = NV_ENC_LEVEL_AUTOSELECT;
            h264.idrPeriod          = cfg.gopLength;
            h264.repeatSPSPPS       = 1;   // write SPS/PPS with every IDR
            h264.chromaFormatIDC    = 1;   // 4:2:0
            h264.maxNumRefFrames    = 1;
            h264.sliceMode          = 0;
            h264.sliceModeData      = 0;
            h264.outputBitDepth     = NV_ENC_BIT_DEPTH_8;
            h264.inputBitDepth      = NV_ENC_BIT_DEPTH_8;
            h264.numTemporalLayers  = 1;
            h264.spsId              = 0;
            h264.ppsId              = 0;
            h264.entropyCodingMode  = NV_ENC_H264_ENTROPY_CODING_MODE_CABAC;
            break;
        }
        case NvCodec::kH265: {
            // The profile is the caller's (Q1b).  MAIN is the default and
            // what this backend has always produced; MAIN10 is opt-in.
            cfg.profileGUID = (profile == H265Profile::kMain10)
                                  ? NV_ENC_HEVC_PROFILE_MAIN10_GUID
                                  : NV_ENC_HEVC_PROFILE_MAIN_GUID;
            NV_ENC_CONFIG_HEVC& hevc = cfg.encodeCodecConfig.hevcConfig;
            hevc.level              = NV_ENC_LEVEL_AUTOSELECT;
            hevc.idrPeriod          = cfg.gopLength;
            hevc.repeatSPSPPS       = 1;   // write VPS/SPS/PPS with every IDR
            hevc.chromaFormatIDC    = 1;   // 4:2:0
            hevc.outputBitDepth     = NV_ENC_BIT_DEPTH_8;
            hevc.inputBitDepth      = NV_ENC_BIT_DEPTH_8;
            hevc.numTemporalLayers  = 1;
            hevc.vpsId              = 0;
            hevc.spsId              = 0;
            hevc.ppsId              = 0;
            hevc.sliceMode          = 0;
            hevc.sliceModeData      = 0;
            hevc.maxNumRefFramesInDPB = 1;
            hevc.numRefL0          = NV_ENC_NUM_REF_FRAMES_1;
            hevc.numRefL1          = NV_ENC_NUM_REF_FRAMES_1;
            hevc.tfLevel           = NV_ENC_TEMPORAL_FILTER_LEVEL_0;
            break;
        }
        case NvCodec::kAv1: {
            cfg.profileGUID = NV_ENC_AV1_PROFILE_MAIN_GUID;
            NV_ENC_CONFIG_AV1& av1 = cfg.encodeCodecConfig.av1Config;
            av1.level              = NV_ENC_LEVEL_AUTOSELECT;
            av1.idrPeriod          = cfg.gopLength;
            // Ask for the encoder's *native* low-overhead output, and do the
            // Annex-B conversion ourselves (see av1_obu_framing.hpp).
            //
            // The driver accepts outputAnnexBFormat = 1 but does not honour
            // it: measured on an RTX 4060 Ti / driver 610.88 (2026-12-17),
            // the bytes it emitted with the flag set could not be parsed as
            // OBUs by either ffmpeg or the CUVID AV1 parser, and NVDEC
            // rejected them outright (cuvidParseVideoData -> 999).  With the
            // flag cleared the driver emits a well-formed low-overhead OBU
            // stream, which NVDEC decodes correctly.  Converting in software
            // is therefore both portable and the only path that works.
            av1.outputAnnexBFormat = 0;
            av1.repeatSeqHdr       = 1;   // write the sequence header with every key frame
            av1.chromaFormatIDC    = 1;   // 4:2:0
            av1.outputBitDepth     = NV_ENC_BIT_DEPTH_8;
            av1.inputBitDepth      = NV_ENC_BIT_DEPTH_8;
            av1.numTemporalLayers  = 1;
            av1.maxNumRefFramesInDPB = 1;
            av1.numFwdRefs         = NV_ENC_NUM_REF_FRAMES_1;
            av1.numBwdRefs         = NV_ENC_NUM_REF_FRAMES_1;
            av1.tfLevel            = NV_ENC_TEMPORAL_FILTER_LEVEL_0;
            av1.minPartSize        = NV_ENC_AV1_PART_SIZE_AUTOSELECT;
            av1.maxPartSize        = NV_ENC_AV1_PART_SIZE_AUTOSELECT;
            // BT.709 primaries / transfer / matrix — the default for
            // the 8-bit 4:2:0 content NimRTC carries.
            av1.colorPrimaries       = NV_ENC_VUI_COLOR_PRIMARIES_BT709;
            av1.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709;
            av1.matrixCoefficients   = NV_ENC_VUI_MATRIX_COEFFS_BT709;
            break;
        }
        case NvCodec::kUnsupported:
        default:
            // The caller checks the codec before it gets here; reaching
            // this branch means a programming error, and the driver will
            // reject the resulting config.
            break;
    }

    (void)width;
    (void)height;
    (void)fps;
    return cfg;
}

/** Fill the NV_ENC_INITIALIZE_PARAMS for the given geometry.
 *
 *  `encode_config` is non-const because NV_ENC_INITIALIZE_PARAMS::encodeConfig
 *  is a `NV_ENC_CONFIG*` in the pinned SDK-13.1 header.  Passing a const
 *  pointer would be a compile error there; passing a non-const one is also
 *  accepted by the older SDK headers, where the field is declared const.
 *
 *  @param codec  Which codec family the session encodes — this selects
 *                the `encodeGUID` the driver dispatches on. */
NV_ENC_INITIALIZE_PARAMS build_init_params(NvCodec codec,
                                            uint32_t width,
                                            uint32_t height,
                                            uint32_t fps,
                                            NV_ENC_CONFIG* encode_config) noexcept {
    NV_ENC_INITIALIZE_PARAMS init{};
    init.version      = NV_ENC_INITIALIZE_PARAMS_VER;
    init.encodeGUID   = nv_encode_guid(codec);
    init.presetGUID   = NV_ENC_PRESET_P4_GUID;
    init.encodeWidth  = width;
    init.encodeHeight = height;
    init.darWidth     = width;
    init.darHeight    = height;
    init.frameRateNum = fps > 0 ? fps : kDefaultFps;
    init.frameRateDen = 1;
    init.enablePTD    = 1;   // the encoder picks the picture type
    init.tuningInfo   = NV_ENC_TUNING_INFO_LOW_LATENCY;
    init.encodeConfig = encode_config;
    return init;
}

// ---------------------------------------------------------------------------
// NvEncEncoder — implements plugins::IVideoCodec
// ---------------------------------------------------------------------------

class NvEncEncoder final : public plugins::IVideoEncoder {
public:
    /** @param cfg    The caller's configuration.
     *  @param codec  Which codec family this encoder produces. */
    explicit NvEncEncoder(plugins::VideoCodecConfig cfg,
                          NvCodec codec,
                          H265Profile profile = H265Profile::kMain) noexcept
        : cfg_(std::move(cfg)), codec_(codec), profile_(profile),
          desc_(codec_desc(codec)) {}

    ~NvEncEncoder() override { close(); }

    // ---- plugins::IPlugin --------------------------------------------------

    const char* name() const noexcept override {
        return "nimrtc::nvcodec::nvenc_backend::NvEncEncoder";
    }

    plugins::Status open() noexcept override {
        std::lock_guard<std::mutex> lock(mtx_);
        if (opened_) return plugins::kOk;

        // ---- The device (remote-desktop plan B10) --------------------------
        //
        // The encoder uses the *capture device's* device when the config
        // publishes one, and its own otherwise.  The distinction is not
        // cosmetic: NVENC registers the input texture with the encode
        // session and the driver refuses a texture that was not created
        // on the session's own device (status 9,
        // NV_ENC_ERR_RESOURCE_REGISTER_FAILED).
        if (cfg_.gpu_context.valid()) {
            if (!d3d11().adopt(cfg_.gpu_context.device,
                               cfg_.gpu_context.immediate,
                               cfg_.gpu_context.keepalive)) {
                NIMRTC_LOG_ERROR("nvenc: the shared GPU device could not be "
                                 "adopted");
                return plugins::kErrHardwareError;
            }
        } else if (!d3d11().create()) {
            NIMRTC_LOG_ERROR("nvenc: cannot create D3D11 device");
            return plugins::kErrHardwareError;
        }

        auto& lib = NvEncLib::instance();
        if (!lib.have_session_api()) {
            NIMRTC_LOG_ERROR("nvenc: NVENC function table not available");
            return plugins::kErrHardwareError;
        }

        const uint32_t w = cfg_.width  > 0 ? cfg_.width  : kDefaultWidth;
        const uint32_t h = cfg_.height > 0 ? cfg_.height : kDefaultHeight;

        // The driver refuses a frame size below the silicon's minimum, so
        // the session is created for the clamped geometry and the picture
        // is padded to it (see `encode()`).
        const Geometry geo = clamp_to_min_geometry(w, h);
        if (geo.padded) {
            NIMRTC_LOG_INFO("nvenc: the requested geometry " << w << "x" << h
                            << " is below the hardware minimum — encoding at "
                            << geo.width << "x" << geo.height
                            << " and padding the picture");
        }

        if (!init_session(geo.width, geo.height)) {
            destroy_session();
            return plugins::kErrHardwareError;
        }

        opened_ = true;
        return plugins::kOk;
    }

    void close() noexcept override {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!opened_ && !session_) return;
        destroy_session();
        opened_ = false;
        NIMRTC_LOG_INFO("nvenc: encoder closed");
    }

    // ---- plugins::IVideoEncoder --------------------------------------------

    plugins::VideoCodecKind kind() const noexcept override {
        return desc_.kind;
    }
    std::string_view codec_name() const noexcept override {
        return desc_.plugin_id;
    }

    plugins::Status encode(const plugins::VideoFrame& raw,
                         std::uint8_t* output,
                         std::size_t   output_capacity,
                         plugins::EncodedVideoFrame& encoded_out) noexcept override {
        if (broken_) { NIMRTC_LOG_ERROR("nvenc: encode — the encoder is broken"); return plugins::kErrHardwareError; }
        if (!opened_) { NIMRTC_LOG_ERROR("nvenc: encode — the encoder is not open"); return plugins::kErrNotReady; }
        if (!output || output_capacity == 0) {
            stats_.encode_errors++;
            NIMRTC_LOG_ERROR("nvenc: encode — no output buffer");
            return plugins::kErrInvalidParam;
        }
        if (!session_) {
            stats_.encode_errors++;
            NIMRTC_LOG_ERROR("nvenc: encode — no session");
            return plugins::kErrNotReady;
        }

        // Resolve dimensions
        const uint32_t w = raw.width()  ? raw.width()  : width_;
        const uint32_t h = raw.height() ? raw.height() : height_;
        if (w == 0 || h == 0) {
            stats_.encode_errors++;
            NIMRTC_LOG_ERROR("nvenc: encode — the source frame has no "
                             "dimensions (raw=" << raw.width() << "x"
                             << raw.height() << ")");
            return plugins::kErrInvalidParam;
        }

        // ---- The source resolution changed ---------------------------------
        //
        // An NVENC session is bound to a fixed frame size, so a different
        // source size needs a fresh session.  Re-initialising resets the
        // frame counter, which makes the next picture an IDR with inline
        // SPS/PPS — exactly what a receiver needs after a resolution
        // change.
        //
        // The requested size is *clamped up* to the driver's minimum
        // frame geometry first: NVENC rejects a session whose frame size
        // is below the silicon's minimum, and a source that small would
        // otherwise take the whole encoder down.  The picture is padded
        // to the clamped size below.
        const Geometry want = clamp_to_min_geometry(w, h);
        if (want.width != width_ || want.height != height_) {
            NIMRTC_LOG_INFO("nvenc: the source resolution changed from "
                            << width_ << "x" << height_ << " to " << want.width
                            << "x" << want.height
                            << " — re-initializing the encode session");
            if (!reinit_at(want.width, want.height)) {
                stats_.encode_errors++;
                return plugins::kErrHardwareError;
            }
        }

        // ---- Resolve input pixels from the CPU buffer ----
        auto vbuf = raw.cpu_buffer();
        if (!vbuf) {
            // GPU path not yet supported
            stats_.encode_errors++;
            return plugins::kErrInvalidParam;
        }
        // This staging path converts I420 -> NV12 row by row; any other
        // layout would be encoded as garbage.  Reject it explicitly
        // instead of silently corrupting the picture.
        if (vbuf->format() != plugins::VideoPixelFormat::kI420) {
            stats_.encode_errors++;
            NIMRTC_LOG_ERROR("nvenc: encode — unsupported input pixel format "
                             << plugins::pixel_format_name(
                                    vbuf->format())
                             << " (the staging path converts I420 only)");
            return plugins::kErrInvalidParam;
        }
        const uint8_t* y_in = vbuf->plane(0);
        const uint8_t* u_in = vbuf->plane(1);
        const uint8_t* v_in = vbuf->plane(2);
        if (!y_in || !u_in || !v_in) {
            stats_.encode_errors++;
            return plugins::kErrInvalidParam;
        }

        // The source plane strides are padded (16-byte aligned), so the
        // I420 → NV12 conversion has to be stride-aware.
        const auto& in_layout = vbuf->layout();
        const uint32_t sy = in_layout.strides[0];
        const uint32_t su = in_layout.strides[1];

        // ---- Lock input buffer --------------------------------------------
        //
        // The lock has to happen *before* the pixels are staged: the
        // driver reports the buffer's row pitch, and the NV12 planes must
        // be written at that pitch.  A tightly-packed copy is only correct
        // when the pitch happens to equal the frame width — which is the
        // case for a width that is a multiple of the driver's alignment
        // (320 is), but *not* for e.g. 322, where every row after the
        // first would land at the wrong offset and the encoder would
        // encode a sheared picture.
        NV_ENC_LOCK_INPUT_BUFFER lock_in{};
        lock_in.version     = NV_ENC_LOCK_INPUT_BUFFER_VER;
        lock_in.inputBuffer = in_buf_.inputBuffer;
        auto& lib = NvEncLib::instance();
        NVENCSTATUS s = lib.fn.nvEncLockInputBuffer(session_, &lock_in);
        if (s != NV_ENC_SUCCESS) {
            stats_.encode_errors++;
            return plugins::kErrInternal;
        }

        auto* dst = static_cast<uint8_t*>(lock_in.bufferDataPtr);
        const uint32_t pitch = lock_in.pitch ? lock_in.pitch : width_;
        if (!dst) {
            lib.fn.nvEncUnlockInputBuffer(session_, in_buf_.inputBuffer);
            stats_.encode_errors++;
            return plugins::kErrInternal;
        }

        // The NV12 input buffer holds the luma plane first (pitch bytes per
        // row) and the interleaved chroma plane right below it, also with
        // `pitch` bytes per row.
        //
        // The *session* geometry is `width_` x `height_`, which may be
        // larger than the source picture (`w` x `h`) when the source was
        // below the driver's minimum frame size.  The picture is then
        // copied into the top-left corner and the rest is filled with
        // black luma / neutral chroma, so the receiver sees a small
        // picture with a border instead of a failed frame.
        const uint32_t enc_w = width_;
        const uint32_t enc_h = height_;
        const uint32_t half_w = (enc_w + 1u) / 2u;
        const uint32_t half_h = (enc_h + 1u) / 2u;

        // Luma — byte-for-byte, but at the driver's pitch.  The rows past
        // the source picture are black (16 = the BT.601 limited-range
        // floor).
        for (uint32_t row = 0; row < enc_h; ++row) {
            uint8_t* dst_row = dst + static_cast<size_t>(row) * pitch;
            if (row < h) {
                std::memcpy(dst_row, y_in + static_cast<size_t>(row) * sy, w);
                if (enc_w > w) {
                    std::memset(dst_row + w, 16, enc_w - w);
                }
            } else {
                std::memset(dst_row, 16, enc_w);
            }
        }

        // Chroma — U and V interleaved, at the driver's pitch, starting
        // below the luma plane.  The padding is neutral grey (128), which
        // is the chroma centre of the BT.601 limited range.
        uint8_t* uv_dst = dst + static_cast<size_t>(pitch) * enc_h;
        const uint32_t src_half_w = (w + 1u) / 2u;
        const uint32_t src_half_h = (h + 1u) / 2u;
        for (uint32_t row = 0; row < half_h; ++row) {
            uint8_t* uv_row = uv_dst + static_cast<size_t>(row) * pitch;
            if (row < src_half_h) {
                const uint8_t* u_row = u_in + static_cast<size_t>(row) * su;
                const uint8_t* v_row = v_in + static_cast<size_t>(row) * su;
                for (uint32_t col = 0; col < src_half_w && col < half_w; ++col) {
                    uv_row[col * 2 + 0] = u_row[col];
                    uv_row[col * 2 + 1] = v_row[col];
                }
            }
            // Fill the rest of the row (the padding) with neutral chroma.
            const uint32_t filled = (row < src_half_h ? src_half_w : 0u);
            for (uint32_t col = filled; col < half_w; ++col) {
                uv_row[col * 2 + 0] = 128;
                uv_row[col * 2 + 1] = 128;
            }
        }

        lib.fn.nvEncUnlockInputBuffer(session_, in_buf_.inputBuffer);

        // ---- Encode ----
        NV_ENC_PIC_PARAMS pic{};
        pic.version         = NV_ENC_PIC_PARAMS_VER;
        pic.inputBuffer     = in_buf_.inputBuffer;
        pic.bufferFmt       = NV_ENC_BUFFER_FORMAT_NV12;
        pic.pictureStruct   = NV_ENC_PIC_STRUCT_FRAME;
        pic.outputBitstream = out_buf_.bitstreamBuffer;

        if (force_keyframe_next_ || frame_idx_ == 0) {
            pic.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR |
                                NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
            force_keyframe_next_ = false;
        }

        // The encode latency is measured around the driver's call: only
        // the encoder knows where the encode actually starts and ends
        // (remote-desktop plan B15).
        const auto encode_start = std::chrono::steady_clock::now();
        s = lib.fn.nvEncEncodePicture(session_, &pic);
        const auto encode_end = std::chrono::steady_clock::now();
        const auto latency_us = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                encode_end - encode_start).count());

        if (s != NV_ENC_SUCCESS && s != NV_ENC_ERR_NEED_MORE_INPUT) {
            stats_.encode_errors++;
            NIMRTC_LOG_ERROR("nvenc: nvEncEncodePicture failed (status="
                            << unsigned(s) << ")");
            return plugins::kErrHardwareError;
        }

        // ---- Lock output ----
        NV_ENC_LOCK_BITSTREAM lock_bs{};
        lock_bs.version         = NV_ENC_LOCK_BITSTREAM_VER;
        lock_bs.outputBitstream = out_buf_.bitstreamBuffer;
        s = lib.fn.nvEncLockBitstream(session_, &lock_bs);
        if (s != NV_ENC_SUCCESS || !lock_bs.bitstreamBufferPtr) {
            stats_.encode_errors++;
            return plugins::kErrInternal;
        }

        const size_t bs_bytes = static_cast<size_t>(lock_bs.bitstreamSizeInBytes);
        if (bs_bytes == 0) {
            lib.fn.nvEncUnlockBitstream(session_, out_buf_.bitstreamBuffer);
            stats_.frames_skipped++;
            return plugins::kOk;
        }

        if (bs_bytes > output_capacity) {
            NIMRTC_LOG_WARN("nvenc: bitstream " << bs_bytes
                           << " B exceeds output buffer "
                           << output_capacity << " B — truncating");
        }
        const size_t n_copy = std::min(bs_bytes, output_capacity);
        std::memcpy(output, lock_bs.bitstreamBufferPtr, n_copy);

        const bool is_keyframe =
            (lock_bs.pictureType == NV_ENC_PIC_TYPE_IDR);

        lib.fn.nvEncUnlockBitstream(session_, out_buf_.bitstreamBuffer);

        // Q1b: remember which H.265 *parameter sets* this access unit
        // carried.  A mid-stream change is only observable if the
        // backend reports it, and the decoder side compares it with the
        // sequence it created its hardware decoder for.
        if (codec_ == NvCodec::kH265 && is_keyframe) {
            const plugins::HevcPtsSummary pts =
                hevc_detail::summarize_hevc_pts(core::ByteSpan{output, n_copy});
            std::lock_guard<std::mutex> pts_lock(pts_mtx_);
            hevc_last_pts_ = pts;
        }

        // NVENC outputs Annex B (00 00 00 01 start codes) for H.264 /
        // H.265 natively.  For AV1 it emits the low-overhead OBU form, and
        // the Annex-B conversion is done here (av1_obu_framing.hpp explains
        // why the driver's own Annex-B output cannot be used).
        std::size_t payload_size = n_copy;
        if (codec_ == NvCodec::kAv1) {
            if (!av1_detail::low_overhead_to_annex_b(output, n_copy, av1_scratch_)) {
                stats_.encode_errors++;
                NIMRTC_LOG_ERROR("nvenc: the AV1 bitstream is neither Annex-B nor "
                                 "a well-formed low-overhead OBU stream");
                return plugins::kErrCorrupt;
            }
            // Annex-B is not necessarily smaller than the low-overhead form
            // it came from: a small OBU trades a 1-byte LEB128 size for a
            // 4-byte start code.  So the converted stream can need up to a
            // few bytes per OBU more than the original, and the capacity
            // must be checked rather than assumed.  The bytes are written
            // back into `output` because that is the caller-owned output
            // buffer the seam documents.
            payload_size = av1_scratch_.size();
            if (payload_size > output_capacity) {
                stats_.encode_errors++;
                NIMRTC_LOG_ERROR("nvenc: the Annex-B AV1 bitstream ("
                                 << payload_size << " B) does not fit the output "
                                 "buffer (" << output_capacity << " B)");
                return plugins::kErrBufferTooSmall;
            }
            std::memcpy(output, av1_scratch_.data(), payload_size);
        }
        encoded_out.codec          = desc_.kind;
        encoded_out.payload        = core::ByteSpan{output, payload_size};
        encoded_out.payload_type   = cfg_.payload_type != 0 ? cfg_.payload_type
                                                          : desc_.default_payload_type;
        encoded_out.is_keyframe   = is_keyframe;
        encoded_out.nalu_format   = plugins::NaluFormat::kAnnexBStartCode;
        encoded_out.info.capture_ts_us = raw.info.capture_ts_us;
        encoded_out.info.frame_seq     = raw.info.frame_seq;
        encoded_out.info.rtp_timestamp = raw.info.rtp_timestamp;

        stats_.frames_encoded++;
        stats_.bytes_encoded += n_copy;
        // The CPU staging path: the picture was copied into the driver's
        // input buffer, so it counts as staged (not zero-copy).
        stats_.frames_encoded_staged++;
        // The telemetry view of the same fact (plan B15): the *last*
        // frame was staged through the CPU.
        stats_.zero_copy = false;
        stats_.staged_frames++;
        if (is_keyframe) stats_.keyframes_encoded++;
        stats_.encode_latency_us_total += latency_us;
        if (latency_us > stats_.encode_latency_us_max) {
            stats_.encode_latency_us_max = latency_us;
        }
        frame_idx_++;
        return plugins::kOk;
    }

    plugins::Status force_keyframe() noexcept override {
        force_keyframe_next_ = true;
        return plugins::kOk;
    }

    // ---- The zero-copy path (remote-desktop plan B10) --------------------
    //
    // The encoder can consume a *native* D3D11 texture directly: the
    // surface is registered with the driver, mapped to an encoder input
    // pointer, and handed to `nvEncEncodePicture` as-is.  The picture
    // never crosses the PCI bus into host memory, so `bytes_copied`
    // stays at zero on this route.
    //
    // The driver's contract is narrow, and the encoder reports it
    // honestly:
    //
    //   - the resource must be a **D3D11 texture** (the DirectX input
    //     resource type);
    //   - the texture must live on the **session's own device** — the
    //     driver refuses a texture created on another `ID3D11Device`
    //     with `NV_ENC_ERR_RESOURCE_REGISTER_FAILED` (status 9), even
    //     when both devices sit on the same physical adapter.  This is
    //     why the capture device publishes its device as a
    //     `GpuContext` and the encoder adopts it;
    //   - the texture must be **NV12** or **BGRA** — both are accepted
    //     for a registered DirectX input surface, and the driver does
    //     the colour conversion itself.  BGRA matters: it is the
    //     format every desktop compositor produces, so the capture →
    //     NVENC hand-off needs no shader and no host round-trip.
    //     (Measured on the reference host, RTX 3060 / driver 5xx: a
    //     BGRA texture registered as `NV_ENC_BUFFER_FORMAT_ARGB` maps
    //     to `mappedBufferFmt = 0x01000000` and encodes a valid IDR
    //     NALU — 127 bytes, no error.)
    //   - the geometry must match the session's — a resolution change
    //     needs a fresh session, which the CPU path handles.
    //
    // A refusal is a *normal* outcome, not an error: the engine counts
    // it as a zero-copy fallback and stages the pixels on the host.

    bool supports_zero_copy_encode() const noexcept override {
        // The zero-copy path needs an open session *and* the driver's
        // resource-registration entry points.
        return opened_ && session_ &&
               NvEncLib::instance().fn.nvEncRegisterResource != nullptr &&
               NvEncLib::instance().fn.nvEncMapInputResource != nullptr &&
               NvEncLib::instance().fn.nvEncUnmapInputResource != nullptr &&
               NvEncLib::instance().fn.nvEncUnregisterResource != nullptr;
    }

    plugins::Status encode_zero_copy(
            const plugins::GpuBuffer& gpu,
            plugins::EncodedVideoFrame& encoded_out) noexcept override {
        if (!opened_ || !session_) return plugins::kErrNotReady;

        // ---- The surface must be a D3D11 texture --------------------------
        if (gpu.handle().backend != plugins::GpuBackend::kWindowsD3D11Texture) {
            NIMRTC_LOG_WARN("nvenc: the captured surface is not a D3D11 "
                            "texture (backend=" << int(gpu.handle().backend)
                            << ") — the CPU staging path will be used");
            return plugins::kErrUnsupported;
        }
        auto* texture = static_cast<ID3D11Texture2D*>(gpu.handle().handle);
        if (!texture) return plugins::kErrInvalidParam;

        // ---- It must live on the session's own device ----------------------
        //
        // This is the constraint the whole seam exists for.  NVENC
        // registers the texture with the encode session, and the driver
        // accepts the registration only when the texture was created on
        // the session's own `ID3D11Device`.  A texture from a different
        // device — even on the same physical adapter — is refused with
        // `NV_ENC_ERR_RESOURCE_REGISTER_FAILED` (status 9).
        //
        // The fix is not to refuse the frame: it is to **re-open the
        // session on the producer's device**, because that is the only
        // way to make the two agree.  The engine's own path never hits
        // this (the capture device publishes its device through the
        // config's `GpuContext`, so the session is opened on it from the
        // start) — but a host that hands the encoder a surface from a
        // device it opened itself would otherwise get a permanent
        // fallback to the CPU path.
        //
        // The handle carries the device *token*, so the encoder knows
        // which device to move to without asking the texture.
        {
            ID3D11Device* tex_device = nullptr;
            texture->GetDevice(&tex_device);
            const bool same_device = (tex_device == d3d11().dev);
            if (tex_device) tex_device->Release();
            if (!same_device) {
                ID3D11Device* producer_device =
                    static_cast<ID3D11Device*>(gpu.handle().device);
                if (!producer_device) {
                    NIMRTC_LOG_WARN("nvenc: the surface was created on a "
                                    "different D3D11 device than the encode "
                                    "session, and the handle carries no "
                                    "device token — the driver would refuse "
                                    "the registration (status 9).");
                    return plugins::kErrUnsupported;
                }
                NIMRTC_LOG_INFO("nvenc: the zero-copy surface belongs to a "
                                "different D3D11 device — re-opening the "
                                "encode session on the producer's device");
                const Geometry want =
                    clamp_to_min_geometry(
                        static_cast<std::uint32_t>(gpu.width()),
                        static_cast<std::uint32_t>(gpu.height()));
                if (!reopen_on_device(producer_device, want.width, want.height)) {
                    NIMRTC_LOG_ERROR("nvenc: the encode session could not be "
                                     "re-opened on the producer's device");
                    stats_.encode_errors++;
                    return plugins::kErrHardwareError;
                }
            }
        }

        // ---- Its format must be one the driver accepts --------------------
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);

        // The driver accepts two layouts for a registered DirectX input
        // surface, and the format we *declare* has to match the layout
        // of the texture:
        //
        //   - NV12  -> `NV_ENC_BUFFER_FORMAT_NV12`
        //   - BGRA  -> `NV_ENC_BUFFER_FORMAT_ARGB`
        //
        // The ARGB declaration is *word-ordered* A8R8G8B8: a pixel is a
        // 32-bit word with B in the lowest byte.  A DXGI BGRA texture
        // (`DXGI_FORMAT_B8G8R8A8_UNORM`) has exactly that byte order
        // in memory, so the driver reads it as ARGB without a
        // conversion pass on our side.
        NV_ENC_BUFFER_FORMAT buffer_format = NV_ENC_BUFFER_FORMAT_NV12;
        if (desc.Format == DXGI_FORMAT_NV12) {
            buffer_format = NV_ENC_BUFFER_FORMAT_NV12;
        } else if (desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
                   desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) {
            buffer_format = NV_ENC_BUFFER_FORMAT_ARGB;
        } else {
            // Anything else (RGBA, a planar YUV, ...) is refused here,
            // and the caller falls back to the CPU staging path.
            NIMRTC_LOG_WARN("nvenc: the captured surface's format is not one "
                            "the driver accepts as a registered DirectX input "
                            "(DXGI format=" << unsigned(desc.Format)
                            << ") — the CPU staging path will be used");
            return plugins::kErrUnsupported;
        }

        // ---- Its geometry must match the session -------------------------
        const std::uint32_t w = static_cast<std::uint32_t>(desc.Width);
        const std::uint32_t h = static_cast<std::uint32_t>(desc.Height);
        if (w == 0 || h == 0) return plugins::kErrInvalidParam;
        if (w != width_ || h != height_) {
            // A different size needs a fresh session.  The CPU path
            // re-initialises it; the zero-copy path does the same, so a
            // capture device that renegotiates its resolution keeps
            // working on the hardware path instead of falling back to
            // the CPU for the rest of the session.
            NIMRTC_LOG_INFO("nvenc: the zero-copy source resolution changed "
                            << width_ << "x" << height_ << " -> " << w << "x"
                            << h << " — re-initializing the encode session");
            const Geometry want = clamp_to_min_geometry(w, h);
            if (!reinit_at(want.width, want.height)) {
                NIMRTC_LOG_ERROR("nvenc: the encode session could not be "
                                 "re-initialized at the new resolution");
                stats_.encode_errors++;
                return plugins::kErrHardwareError;
            }
            // The session is now at the clamped geometry, and the picture
            // is padded to it by the driver.
        }

        // The registration describes the *session's* geometry: that is
        // the picture the encoder was initialised for, and the driver
        // pads a smaller surface to it.
        const std::uint32_t reg_w = width_;
        const std::uint32_t reg_h = height_;

        auto& lib = NvEncLib::instance();

        // ---- Register the surface with the driver ------------------------
        //
        // The registered handle lives exactly as long as the encode call:
        // it is unregistered at the end of this function.  Registering
        // per frame is what the driver's contract allows (the resource is
        // *mapped* for the duration of the encode, and the registration
        // is cheap compared to the encode itself).
        NV_ENC_REGISTER_RESOURCE reg{};
        reg.version          = NV_ENC_REGISTER_RESOURCE_VER;
        reg.resourceType     = NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX;
        reg.width            = reg_w;
        reg.height           = reg_h;
        reg.pitch            = 0;   // the driver derives it for DirectX
        reg.subResourceIndex = 0;
        reg.resourceToRegister = texture;
        reg.bufferFormat     = buffer_format;
        reg.bufferUsage      = NV_ENC_INPUT_IMAGE;

        NVENCSTATUS s = lib.fn.nvEncRegisterResource(session_, &reg);
        if (s != NV_ENC_SUCCESS) {
            stats_.encode_errors++;
            NIMRTC_LOG_WARN("nvenc: nvEncRegisterResource failed (status="
                            << unsigned(s) << ") — the CPU staging path will "
                               "be used");
            return plugins::kErrHardwareError;
        }

        // ---- Map it to an encoder input pointer --------------------------
        NV_ENC_MAP_INPUT_RESOURCE map{};
        map.version           = NV_ENC_MAP_INPUT_RESOURCE_VER;
        map.registeredResource = reg.registeredResource;
        s = lib.fn.nvEncMapInputResource(session_, &map);
        if (s != NV_ENC_SUCCESS || !map.mappedResource) {
            stats_.encode_errors++;
            lib.fn.nvEncUnregisterResource(session_, reg.registeredResource);
            NIMRTC_LOG_WARN("nvenc: nvEncMapInputResource failed (status="
                            << unsigned(s) << ") — the CPU staging path will "
                               "be used");
            return plugins::kErrHardwareError;
        }

        // ---- Encode ------------------------------------------------------
        //
        // The mapped pointer is the `inputBuffer`; the driver also
        // reports the format it mapped the surface as, and *that* is the
        // format the picture parameters have to carry.
        NV_ENC_PIC_PARAMS pic{};
        pic.version         = NV_ENC_PIC_PARAMS_VER;
        pic.inputBuffer     = map.mappedResource;
        pic.bufferFmt       = map.mappedBufferFmt;
        pic.pictureStruct   = NV_ENC_PIC_STRUCT_FRAME;
        pic.outputBitstream = out_buf_.bitstreamBuffer;

        if (force_keyframe_next_ || frame_idx_ == 0) {
            pic.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR |
                                NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
            force_keyframe_next_ = false;
        }

        const auto encode_start = std::chrono::steady_clock::now();
        s = lib.fn.nvEncEncodePicture(session_, &pic);
        const auto encode_end = std::chrono::steady_clock::now();
        const auto latency_us = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                encode_end - encode_start).count());

        if (s != NV_ENC_SUCCESS && s != NV_ENC_ERR_NEED_MORE_INPUT) {
            stats_.encode_errors++;
            lib.fn.nvEncUnmapInputResource(session_, map.mappedResource);
            lib.fn.nvEncUnregisterResource(session_, reg.registeredResource);
            NIMRTC_LOG_ERROR("nvenc: nvEncEncodePicture (zero-copy) failed "
                             "(status=" << unsigned(s) << ")");
            return plugins::kErrHardwareError;
        }

        // ---- Lock the output bitstream ------------------------------------
        NV_ENC_LOCK_BITSTREAM lock_bs{};
        lock_bs.version         = NV_ENC_LOCK_BITSTREAM_VER;
        lock_bs.outputBitstream = out_buf_.bitstreamBuffer;
        s = lib.fn.nvEncLockBitstream(session_, &lock_bs);
        if (s != NV_ENC_SUCCESS || !lock_bs.bitstreamBufferPtr) {
            stats_.encode_errors++;
            lib.fn.nvEncUnmapInputResource(session_, map.mappedResource);
            lib.fn.nvEncUnregisterResource(session_, reg.registeredResource);
            return plugins::kErrInternal;
        }

        const std::size_t bs_bytes =
            static_cast<std::size_t>(lock_bs.bitstreamSizeInBytes);
        if (bs_bytes == 0) {
            lib.fn.nvEncUnlockBitstream(session_, out_buf_.bitstreamBuffer);
            lib.fn.nvEncUnmapInputResource(session_, map.mappedResource);
            lib.fn.nvEncUnregisterResource(session_, reg.registeredResource);
            stats_.frames_skipped++;
            return plugins::kOk;
        }

        // The zero-copy path writes the bitstream into the caller's
        // buffer through the same scratch the CPU path uses, so the two
        // paths produce identical output framing.
        std::uint8_t* output = out_scratch_.data();
        const std::size_t capacity = out_scratch_.size();
        if (bs_bytes > capacity) {
            NIMRTC_LOG_WARN("nvenc: bitstream " << bs_bytes
                           << " B exceeds output buffer " << capacity
                           << " B — truncating");
        }
        const std::size_t n_copy = std::min(bs_bytes, capacity);
        std::memcpy(output, lock_bs.bitstreamBufferPtr, n_copy);

        const bool is_keyframe = (lock_bs.pictureType == NV_ENC_PIC_TYPE_IDR);

        lib.fn.nvEncUnlockBitstream(session_, out_buf_.bitstreamBuffer);
        lib.fn.nvEncUnmapInputResource(session_, map.mappedResource);
        lib.fn.nvEncUnregisterResource(session_, reg.registeredResource);

        // Q1b: same bookkeeping as the CPU path.
        if (codec_ == NvCodec::kH265 && is_keyframe) {
            const plugins::HevcPtsSummary pts =
                hevc_detail::summarize_hevc_pts(core::ByteSpan{output, n_copy});
            std::lock_guard<std::mutex> pts_lock(pts_mtx_);
            hevc_last_pts_ = pts;
        }

        // Same framing normalisation as the CPU path: NVENC's AV1 output is
        // low-overhead OBU, and the tree carries Annex-B.  This path has no
        // caller-supplied output buffer (the payload points into
        // `av1_scratch_`), so no capacity check is needed here.
        core::ByteSpan payload{output, n_copy};
        if (codec_ == NvCodec::kAv1) {
            if (!av1_detail::low_overhead_to_annex_b(output, n_copy, av1_scratch_)) {
                stats_.encode_errors++;
                NIMRTC_LOG_ERROR("nvenc: the AV1 bitstream is neither Annex-B nor "
                                 "a well-formed low-overhead OBU stream");
                return plugins::kErrCorrupt;
            }
            payload = core::ByteSpan{av1_scratch_.data(), av1_scratch_.size()};
        }
        encoded_out.codec        = desc_.kind;
        encoded_out.payload      = payload;
        encoded_out.payload_type = cfg_.payload_type != 0 ? cfg_.payload_type
                                                   : desc_.default_payload_type;
        encoded_out.is_keyframe   = is_keyframe;
        encoded_out.nalu_format   = plugins::NaluFormat::kAnnexBStartCode;
        encoded_out.info.capture_ts_us = gpu.capture_ts_us();
        encoded_out.info.frame_seq     = gpu.frame_seq();
        encoded_out.info.rtp_timestamp = 0;

        stats_.frames_encoded++;
        stats_.bytes_encoded += n_copy;
        // The zero-copy counters: the picture never crossed the PCI bus,
        // so `bytes_copied` stays at zero.
        stats_.frames_encoded_zero_copy++;
        // The telemetry view of the same fact (plan B15): the *last*
        // frame took the zero-copy path, and the running count of the
        // frames that did.
        stats_.zero_copy = true;
        stats_.zero_copy_frames++;
        if (is_keyframe) stats_.keyframes_encoded++;
        stats_.encode_latency_us_total += latency_us;
        if (latency_us > stats_.encode_latency_us_max) {
            stats_.encode_latency_us_max = latency_us;
        }
        frame_idx_++;
        return plugins::kOk;
    }

    plugins::VideoCodecConfig config() const noexcept override { return cfg_; }

    plugins::Status update_config(plugins::VideoCodecConfig cfg) noexcept override {
        std::lock_guard<std::mutex> lock(mtx_);

        // The resize target is clamped to the driver's minimum geometry,
        // exactly like `open()` and `encode()` do — otherwise a resize
        // below the minimum would tear the session down and fail to
        // bring it back up.
        const Geometry want = clamp_to_min_geometry(
            cfg.width  > 0 ? cfg.width  : cfg_.width,
            cfg.height > 0 ? cfg.height : cfg_.height);

        const bool want_resize = cfg.width > 0 && cfg.height > 0 &&
                                 opened_ &&
                                 (want.width != width_ || want.height != height_);

        // Remember the requested bitrate / GOP before the (possibly
        // failing) reconfigure, so a later retry uses the same values.
        const uint32_t bitrate = cfg.bitrate_bps;
        const uint32_t gop     = cfg.keyframe_interval;

        cfg_ = std::move(cfg);

        if (!opened_) return plugins::kOk;

        if (want_resize) {
            // A resolution change needs a fresh session — the bitrate
            // rides along with it.
            if (!reinit_at(want.width, want.height)) {
                return plugins::kErrHardwareError;
            }
            return plugins::kOk;
        }

        // A bitrate (or GOP) change applies to the live session.
        return apply_bitrate(bitrate, gop);
    }

    plugins::VideoCodecStats stats() const noexcept override { return stats_; }
    std::uint8_t payload_type() const noexcept override {
        return cfg_.payload_type != 0 ? cfg_.payload_type
                                      : desc_.default_payload_type;
    }

    // ---- Codec telemetry (remote-desktop plan B15) ------------------------
    //
    // The backend id is what a host reads to learn *which* encoder
    // produced the bitstream it is receiving.
    std::string_view backend_id() const noexcept override { return "nvenc"; }

    bool is_hardware_accelerated() const noexcept override {
        // True only when the session is actually open — a hardware
        // backend that failed to initialise falls back to software, and
        // a closed encoder is not accelerating anything.
        return opened_ && session_ != nullptr;
    }

    /** Q1b: the parameter sets of the most recent keyframe (H.265 only).
     *  Empty for every other codec, and before the first keyframe. */
    std::optional<plugins::HevcPtsSummary> last_hevc_pts() const noexcept override {
        std::lock_guard<std::mutex> lock(pts_mtx_);
        if (!hevc_last_pts_.has_sps) return std::nullopt;
        return hevc_last_pts_;
    }

private:
    // ---- Session lifecycle -------------------------------------------------

    /** Destroy the encode session and its buffers.  Safe to call twice. */
    void destroy_session() noexcept {
        auto& lib = NvEncLib::instance();
        if (out_buf_.bitstreamBuffer && session_) {
            lib.fn.nvEncDestroyBitstreamBuffer(session_, out_buf_.bitstreamBuffer);
        }
        if (in_buf_.inputBuffer && session_) {
            lib.fn.nvEncDestroyInputBuffer(session_, in_buf_.inputBuffer);
        }
        if (session_) {
            lib.fn.nvEncDestroyEncoder(session_);
        }
        session_ = nullptr;
        in_buf_  = {};
        out_buf_ = {};
        width_   = 0;
        height_  = 0;
        frame_idx_ = 0;
    }

    /** Open a session and initialize the encoder for @p w x @p h. */
    bool init_session(uint32_t w, uint32_t h) noexcept {
        auto& lib = NvEncLib::instance();

        void* sess = nullptr;
        NVENCSTATUS s = lib.try_open_session(d3d11().dev, &sess);
        if (s != NV_ENC_SUCCESS) {
            if (s == NV_ENC_ERR_INVALID_VERSION) {
                NIMRTC_LOG_ERROR("nvenc: nvEncOpenEncodeSessionEx returned "
                                "NV_ENC_ERR_INVALID_VERSION (15) — this build "
                                "speaks the NVENCAPI "
                                << NVENCAPI_MAJOR_VERSION << "."
                                << NVENCAPI_MINOR_VERSION << " ABI, but the "
                                "installed driver supports at most "
                                << lib.driver_version_text()
                                << "; update the NVIDIA driver, or run with "
                                "--backend software");
            } else {
                NIMRTC_LOG_ERROR("nvenc: nvEncOpenEncodeSessionEx failed (status="
                                << unsigned(s) << ")");
            }
            return false;
        }
        session_ = sess;

        const uint32_t fps = cfg_.fps > 0 ? cfg_.fps : kDefaultFps;

        NV_ENC_CONFIG encode_cfg = build_encode_config(
            codec_, w, h, fps,
            cfg_.bitrate_bps > 0 ? cfg_.bitrate_bps : kDefaultBitrate,
            cfg_.keyframe_interval > 0 ? cfg_.keyframe_interval : kDefaultGopLength,
            profile_);

        NV_ENC_INITIALIZE_PARAMS init = build_init_params(codec_, w, h, fps,
                                                          &encode_cfg);

        s = lib.fn.nvEncInitializeEncoder(session_, &init);
        if (s != NV_ENC_SUCCESS) {
            NIMRTC_LOG_ERROR("nvenc: nvEncInitializeEncoder failed (status="
                            << unsigned(s) << ")");
            return false;
        }
        NIMRTC_LOG_INFO("nvenc: " << desc_.display_name << " encoder initialized "
                        << w << "x" << h
                        << " @" << init.frameRateNum << " fps, "
                        << (cfg_.bitrate_bps ? cfg_.bitrate_bps : kDefaultBitrate)
                        << " bps, preset P4");

        // Allocate I/O buffers
        NV_ENC_CREATE_INPUT_BUFFER in_buf{};
        in_buf.version   = NV_ENC_CREATE_INPUT_BUFFER_VER;
        in_buf.width    = w;
        in_buf.height   = h;
        in_buf.bufferFmt = NV_ENC_BUFFER_FORMAT_NV12;
        s = lib.fn.nvEncCreateInputBuffer(session_, &in_buf);
        if (s != NV_ENC_SUCCESS) {
            NIMRTC_LOG_ERROR("nvenc: nvEncCreateInputBuffer failed ("
                            << unsigned(s) << ")");
            return false;
        }

        NV_ENC_CREATE_BITSTREAM_BUFFER out_buf{};
        out_buf.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
        out_buf.size    = (uint32_t)kBsBufBytes;
        s = lib.fn.nvEncCreateBitstreamBuffer(session_, &out_buf);
        if (s != NV_ENC_SUCCESS) {
            NIMRTC_LOG_ERROR("nvenc: nvEncCreateBitstreamBuffer failed ("
                            << unsigned(s) << ")");
            lib.fn.nvEncDestroyInputBuffer(session_, in_buf.inputBuffer);
            return false;
        }

        in_buf_   = in_buf;
        out_buf_  = out_buf;
        width_     = w;
        height_    = h;
        frame_idx_ = 0;
        // The zero-copy path's output scratch: the bitstream is copied
        // into it, so it has to be at least as large as the bitstream
        // buffer.  (It is reserved once here rather than per frame.)
        if (out_scratch_.size() < kBsBufBytes) {
            out_scratch_.resize(kBsBufBytes);
        }
        // The first picture after a (re-)initialization must be an IDR
        // with inline SPS/PPS so the receiver can start decoding.
        force_keyframe_next_ = true;
        return true;
    }

    /** Tear the session down and re-create it for @p w x @p h. */
    bool reinit_at(uint32_t w, uint32_t h) noexcept {
        destroy_session();
        if (!init_session(w, h)) {
            destroy_session();
            broken_ = true;
            return false;
        }
        return true;
    }

    /**
     * @brief Re-open the encode session on a *different* D3D11 device.
     *
     * NVENC binds a registered resource to the session's own device, so
     * a surface that was produced on another device cannot be
     * registered at all (`NV_ENC_ERR_RESOURCE_REGISTER_FAILED`,
     * status 9).  Re-opening the session on the producer's device is the
     * only way to make the two agree.
     *
     * The device is *borrowed*: it belongs to the capture side, and this
     * encoder neither created it nor owns it.  The holder keeps the
     * foreign device alive through its keepalive.
     *
     * @return false when the session could not be re-opened (the encoder
     *         is then left without a session and the caller reports the
     *         failure).
     */
    bool reopen_on_device(ID3D11Device* device, uint32_t w, uint32_t h) noexcept {
        if (!device) return false;

        destroy_session();

        // The holder adopts the producer's device as *the* device.  It is
        // a foreign device: the encoder never created it and never
        // releases it.
        if (!d3d11().adopt_or_switch(device)) {
            NIMRTC_LOG_ERROR("nvenc: the producer's D3D11 device could not "
                             "be adopted");
            return false;
        }

        const Geometry geo = clamp_to_min_geometry(w, h);
        if (!init_session(geo.width, geo.height)) {
            destroy_session();
            broken_ = true;
            return false;
        }
        return true;
    }

    /** Apply a new bitrate / GOP length to the live session. */
    plugins::Status apply_bitrate(uint32_t bitrate_bps, uint32_t gop_length) noexcept {
        if (!session_ || !NvEncLib::instance().fn.nvEncReconfigureEncoder) {
            // No reconfigure available — the new values still take effect
            // on the next re-initialization.
            return plugins::kOk;
        }
        if (bitrate_bps == 0 && gop_length == 0) return plugins::kOk;

        auto& lib = NvEncLib::instance();

        NV_ENC_CONFIG encode_cfg = build_encode_config(
            codec_, width_, height_,
            cfg_.fps > 0 ? cfg_.fps : kDefaultFps,
            bitrate_bps > 0 ? bitrate_bps
                            : (cfg_.bitrate_bps ? cfg_.bitrate_bps : kDefaultBitrate),
            gop_length > 0 ? gop_length
                           : (cfg_.keyframe_interval ? cfg_.keyframe_interval
                                                     : kDefaultGopLength),
            profile_);

        NV_ENC_INITIALIZE_PARAMS init = build_init_params(
            codec_, width_, height_,
            cfg_.fps > 0 ? cfg_.fps : kDefaultFps, &encode_cfg);

        NV_ENC_RECONFIGURE_PARAMS rp{};
        rp.version                = NV_ENC_RECONFIGURE_PARAMS_VER;
        rp.reInitEncodeParams     = init;
        rp.resetEncoder           = 1;
        rp.forceIDR               = 1;

        const NVENCSTATUS s = lib.fn.nvEncReconfigureEncoder(session_, &rp);
        if (s != NV_ENC_SUCCESS) {
            NIMRTC_LOG_WARN("nvenc: nvEncReconfigureEncoder failed (status="
                            << unsigned(s) << ") — the new bitrate applies at "
                            "the next session re-initialization");
            return plugins::kErrHardwareError;
        }

        // The rate-control state was reset, so the next picture has to be
        // an IDR.
        force_keyframe_next_ = true;
        frame_idx_ = 0;
        NIMRTC_LOG_INFO("nvenc: reconfigured the encoder (bitrate="
                        << bitrate_bps << " bps, GOP=" << gop_length << ")");
        return plugins::kOk;
    }

    // ---- State -------------------------------------------------------------

    plugins::VideoCodecConfig cfg_;
    NvCodec             codec_      = NvCodec::kH264;
    H265Profile         profile_    = H265Profile::kMain;
    NvCodecDesc         desc_{};
    std::mutex              mtx_;
    bool                    opened_          = false;
    bool                    force_keyframe_next_ = false;
    bool                    broken_              = false;
    /** Q1b: the parameter sets of the most recent keyframe (H.265 only).
     *  Written by the encode paths, read by `last_hevc_pts()` from the
     *  engine's tick thread, so it is guarded by its own small lock
     *  rather than the encoder's (which is held across a driver call). */
    mutable std::mutex      pts_mtx_;
    plugins::HevcPtsSummary hevc_last_pts_{};
    void*                   session_        = nullptr;
    NV_ENC_CREATE_INPUT_BUFFER  in_buf_    = {};
    NV_ENC_CREATE_BITSTREAM_BUFFER out_buf_ = {};
    uint32_t                 width_       = 0;
    uint32_t                 height_      = 0;
    uint32_t                 frame_idx_   = 0;
    /** The zero-copy path's output scratch.
     *
     *  The zero-copy entry point has no caller-supplied output buffer
     *  (the seam's signature is `encode_zero_copy(gpu, encoded_out)`),
     *  so the encoder writes the bitstream into this member.  The payload
     *  in `encoded_out` therefore points into it and stays valid until
     *  the *next* zero-copy encode — which is the same lifetime the
     *  CPU path's `impl_->scratch.video_enc_buf` has. */
    std::vector<std::uint8_t> out_scratch_;
    /** Annex-B scratch for the AV1 output framing conversion.
     *
     *  NVENC emits AV1 as low-overhead OBU and the tree carries Annex-B
     *  (see av1_obu_framing.hpp), so the encoder converts before handing the
     *  frame out.  The payload in `encoded_out` points into this member for
     *  AV1 frames, so it stays valid until the next encode call. */
    std::vector<std::uint8_t> av1_scratch_;
    plugins::VideoCodecStats stats_{};
};

// ---------------------------------------------------------------------------
// Availability probe
// ---------------------------------------------------------------------------

enum class ProbeResult { Available, NoDriver, NoGpuSession, UnsupportedCodec };

/** Probe the NVENC backend for one codec family.
 *
 *  The probe is *two* steps, and both matter:
 *
 *   1. Open a GPU encode session.  This fails when the driver is
 *      missing or the D3D11 device cannot be created.
 *   2. Actually initialize an encoder for @p codec.  A GPU can have a
 *      working NVENC session and still have no HEVC or no AV1 encoder
 *      (the hardware encoder blocks differ per silicon generation),
 *      and `nvEncInitializeEncoder` is the only call that reports
 *      that honestly.
 *
 *  Step 2 also proves that the driver accepts the SDK-13.1 struct ABI,
 *  which is what the INVALID_VERSION check used to cover.  @p profile
 *  selects the H.265 profile (Q1b); the other codecs ignore it. */
ProbeResult probe_nvenc(NvCodec codec,
                        H265Profile profile = H265Profile::kMain) noexcept {
    auto& lib = NvEncLib::instance();
    if (!lib.loaded()) return ProbeResult::NoDriver;
    if (!d3d11().create()) return ProbeResult::NoDriver;

    void* sess = nullptr;
    NVENCSTATUS s = lib.try_open_session(d3d11().dev, &sess);
        if (s != NV_ENC_SUCCESS) {
            if (s == NV_ENC_ERR_INVALID_VERSION) {
                NIMRTC_LOG_WARN("nvenc: nvEncOpenEncodeSessionEx = INVALID_VERSION "
                                "(this build speaks the NVENCAPI "
                                << NVENCAPI_MAJOR_VERSION << "."
                                << NVENCAPI_MINOR_VERSION << " ABI, but the "
                                "installed driver supports at most "
                                << lib.driver_version_text() << ")");
            } else {
                NIMRTC_LOG_WARN("nvenc: nvEncOpenEncodeSessionEx failed (status="
                                << unsigned(s) << ")");
            }
            return ProbeResult::NoGpuSession;
        }

    // The session is open — now ask the driver whether it can actually
    // encode this codec family.
    constexpr uint32_t kProbeWidth  = 320;
    constexpr uint32_t kProbeHeight = 240;
    NV_ENC_CONFIG enc_cfg = build_encode_config(
        codec, kProbeWidth, kProbeHeight, kDefaultFps,
        kDefaultBitrate, kDefaultGopLength, profile);
    NV_ENC_INITIALIZE_PARAMS init = build_init_params(
        codec, kProbeWidth, kProbeHeight, kDefaultFps, &enc_cfg);

    s = lib.fn.nvEncInitializeEncoder(sess, &init);
    lib.fn.nvEncDestroyEncoder(sess);

    if (s != NV_ENC_SUCCESS) {
        const auto desc = codec_desc(codec);
        NIMRTC_LOG_WARN("nvenc: " << desc.display_name
                        << " encoding is not supported by this GPU "
                        "(nvEncInitializeEncoder status=" << unsigned(s) << ")");
        return ProbeResult::UnsupportedCodec;
    }
    return ProbeResult::Available;
}

} // namespace

} // namespace nvenc_backend

namespace nimrtc::nvcodec {

// ---------------------------------------------------------------------------
// Codec-generic entry points.
//
// The H.264, H.265 and AV1 codec modules do not re-implement the NVENC
// session code — they call these, which is the whole point of
// parameterising the encoder by codec.
// ---------------------------------------------------------------------------

bool nvenc_codec_available(NvCodec codec) noexcept {
#if defined(NIMRTC_PLUGINS_NVENC_ON) && defined(_WIN32)
    return nvenc_backend::probe_nvenc(codec) ==
           nvenc_backend::ProbeResult::Available;
#else
    (void)codec;
    return false;
#endif
}

bool nvenc_codec_available_at_profile(NvCodec codec,
                                      H265Profile profile) noexcept {
#if defined(NIMRTC_PLUGINS_NVENC_ON) && defined(_WIN32)
    return nvenc_backend::probe_nvenc(codec, profile) ==
           nvenc_backend::ProbeResult::Available;
#else
    (void)codec;
    (void)profile;
    return false;
#endif
}

std::unique_ptr<plugins::IVideoEncoder>
make_nvenc_codec(NvCodec codec, plugins::VideoCodecConfig cfg) {
#if defined(NIMRTC_PLUGINS_NVENC_ON) && defined(_WIN32)
    if (!nvenc_codec_available(codec)) {
        NIMRTC_LOG_INFO("nvenc: the " << codec_desc(codec).display_name
                        << " encoder is not available — returning nullptr "
                           "(the engine will use the next backend)");
        return nullptr;
    }
    auto enc = std::make_unique<nvenc_backend::NvEncEncoder>(
        std::move(cfg), codec);
    if (enc->open() != plugins::kOk) {
        NIMRTC_LOG_WARN("nvenc: encoder open() failed — returning nullptr");
        return nullptr;
    }
    return enc;
#else
    (void)codec;
    (void)cfg;
    return nullptr;
#endif
}

std::unique_ptr<plugins::IVideoEncoder>
make_nvenc_codec_for_profile(NvCodec codec, plugins::VideoCodecConfig cfg,
                             H265Profile profile) {
#if defined(NIMRTC_PLUGINS_NVENC_ON) && defined(_WIN32)
    // The probe answers the profile question honestly: a host whose
    // silicon has no MAIN10 encoder fails the *probe*, not the session.
    if (nvenc_backend::probe_nvenc(codec, profile) !=
        nvenc_backend::ProbeResult::Available) {
        NIMRTC_LOG_INFO("nvenc: the " << codec_desc(codec).display_name
                        << " encoder is not available at the requested "
                           "profile — returning nullptr");
        return nullptr;
    }
    auto enc = std::make_unique<nvenc_backend::NvEncEncoder>(
        std::move(cfg), codec, profile);
    if (enc->open() != plugins::kOk) {
        NIMRTC_LOG_WARN("nvenc: encoder open() failed — returning nullptr");
        return nullptr;
    }
    return enc;
#else
    (void)codec;
    (void)cfg;
    (void)profile;
    return nullptr;
#endif
}

} // namespace nimrtc::nvcodec

#else  // NIMRTC_PLUGINS_NVENC_ON

// Stub: SDK not configured at compile time.
//
// The generic entry points still exist so that the H.264 / H.265 / AV1
// codec modules need no `#if` guards of their own: a build without the
// NVIDIA SDK behaves exactly like a build on a host whose GPU cannot
// do the codec.
namespace nimrtc::nvcodec {

bool nvenc_codec_available(NvCodec) noexcept { return false; }
bool nvenc_codec_available_at_profile(NvCodec, H265Profile) noexcept {
    return false;
}
std::unique_ptr<plugins::IVideoEncoder>
make_nvenc_codec(NvCodec, plugins::VideoCodecConfig) { return nullptr; }
std::unique_ptr<plugins::IVideoEncoder>
make_nvenc_codec_for_profile(NvCodec, plugins::VideoCodecConfig,
                             H265Profile) { return nullptr; }

} // namespace nimrtc::nvcodec

#endif  // NIMRTC_PLUGINS_NVENC_ON
