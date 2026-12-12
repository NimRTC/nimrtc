/**
 * @file src/modules/vp9/src/libvpx_vp9_codec.cpp
 * @brief libvpx software VP9 encoder — the optional B11 backend, now with
 *        spatial SVC (slice s1-vp9-svc-send).
 *
 * ## What this is
 *
 * The remote-desktop plan's B11 asks for an *optional* software VP9
 * encoder: `libvpx` (BSD-3-Clause), vendored behind
 * `NIMRTC_VENDORED_LIBVPX`, which **defaults OFF**.
 *
 * libvpx is the reference VP9 implementation, and it is the only
 * permissively-licensed VP9 encoder that clears the plan's RD-2 licence
 * filter (the alternative, x265-style proprietary stacks, are not
 * redistributable).
 *
 * ## The seam contract
 *
 * The entry points exist on *every* platform, with the right
 * signatures.  The backend body is compiled only when
 * `NIMRTC_PLUGINS_LIBVPX_ON` is defined — which
 * `cmake/NimRTHwPlugins.cmake` sets when `NIMRTC_VENDORED_LIBVPX=ON`
 * AND the vendored source tree is present AND the build host carries a
 * `perl` interpreter (libvpx's `rtcd.pl` code generators need one; see
 * the R-11 note in `src/third_party/libvpx/CMakeLists.txt`).
 *
 * With the option OFF the row is *absent* from the backend registry —
 * the plan's B11 acceptance ("with the option OFF the build still
 * configures and the plug-in is absent"), not "the plug-in is present
 * but broken".
 *
 * ## The libvpx API shape
 *
 * libvpx is a *two-call* encoder: the caller hands it an input image
 * (`vpx_codec_encode`) and then drains the compressed packets
 * (`vpx_codec_get_cx_data`) until the "no more packets" sentinel.
 * The VP9 *frame* framing is what lands on the wire — one access unit
 * per encoded picture.
 *
 * ## Spatial SVC (slice s1)
 *
 * The encoder is configured with `spatial_layers = 2` through the
 * `VP9E` SVC controls:
 *
 *   - `VP9E_SET_SVC` (on),
 *   - `VP9E_SET_SVC_PARAMETERS` (per-layer scale factors, quantiser
 *     bounds, speed),
 *   - `VP9E_SET_SVC_LAYER_ID` (always the first layer — every layer's
 *     reference state is maintained, which is what makes a switch to a
 *     higher layer free, no keyframe request), and
 *   - `VP9E_REGISTER_CX_CALLBACK` (per-layer packet delivery).
 *
 * With the callback registered, libvpx delivers **one packet per spatial
 * layer per frame**, synchronously inside `vpx_codec_encode()`, and does
 * NOT also fill the `get_cx_data` queue — so the encode path copies the
 * layer bytes inside the callback (the buffers are reused after the call
 * returns) and never drains the packet list.
 *
 * The caller sees one `EncodedVideoFrame` per `encode()` — the packet of
 * the *active* layer (the highest emitted layer, SID == the stats'
 * `encoded_layer`) — and the full set of per-layer packets through
 * `svc::ISvcSendControl::take_last_encoded_layers()` (layers 0..active,
 * the receiver's ancestor closure).  Every packet is an RFC 9559 payload
 * descriptor (with the Scalability Structure) followed by that layer's
 * compressed bitstream, written by `svc::write_payload_descriptor()`
 * (byte-symmetric with the receive-side parser, `svc.cpp`).
 */

#include <nimrtc/vp9/hw_backends.hpp>
#include <nimrtc/vp9/svc_writer.hpp>

#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <nimrtc/core/log.hpp>
#include <nimrtc/plugins/video_codec.hpp>

#if defined(NIMRTC_PLUGINS_LIBVPX_ON)
  #include "vpx/vpx_codec.h"
  #include "vpx/vpx_encoder.h"
  #include "vpx/vpx_image.h"
  #include "vpx/vp8cx.h"
#endif

// ---------------------------------------------------------------------------
// MSVC x64 portability shim for vpx_ports.
//
// The vendored libvpx wrapper (src/third_party/libvpx/CMakeLists.txt)
// compiles the portable C path only (CONFIG_ASM 0) and never globs
// vpx_ports/*.c into the archive, so three symbols upstream normally
// provides elsewhere would be missing at link time:
//
//   - vpx_winx64_fldcw / vpx_winx64_fstcw — upstream ships these only as
//     assembly (vpx_ports/float_control_word.asm).  vpx_encoder.c's
//     FLOATING_POINT_INIT / FLOATING_POINT_RESTORE bracket every encode
//     with them.  On x64 the compiler generates SSE math (the x87 unit is
//     not used), so the helpers only need to exist and round-trip the
//     saved mode; _controlfp_s does that against the emulated control
//     word without any deprecated intrinsics.
//   - vpx_clear_system_state — upstream defines it in
//     vpx_ports/emms_mmx.c.  The portable build never executes SIMD code,
//     so there is no MMX state to clear; the symbol must exist because the
//     VP9 encoder calls it unconditionally.
//
// They live in the same translation unit as the codec body so the static
// archive link order cannot strand them: this TU's vpx_* references pull
// the vendored objects, and its definitions are already in the symbol
// table when those objects are processed.
// ---------------------------------------------------------------------------
#if defined(NIMRTC_PLUGINS_LIBVPX_ON)
extern "C" {

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_AMD64))
#include <float.h>

void vpx_winx64_fldcw(unsigned short mode) {
  // _controlfp_s replaces the control-word bits where the mask is set.
  unsigned int previous = 0;
  _controlfp_s(&previous, static_cast<unsigned int>(mode), 0xFFFFu);
}

unsigned short vpx_winx64_fstcw(void) {
  // Mask 0: query without changing anything.
  unsigned int current = 0;
  _controlfp_s(&current, 0, 0);
  return static_cast<unsigned short>(current);
}
#endif  // _MSC_VER && x64

void vpx_clear_system_state(void) {}

}  // extern "C"
#endif  // NIMRTC_PLUGINS_LIBVPX_ON

namespace nimrtc::vp9 {
namespace libvpx_backend {

#if defined(NIMRTC_PLUGINS_LIBVPX_ON)

// ---------------------------------------------------------------------------
// LibvpxVp9Codec — the real software VP9 encoder.
//
// Implements `plugins::IVideoEncoder` (the generic seam) and
// `svc::ISvcSendControl` (the send-side control surface; reachable from
// the generic seam via `svc::svc_send_control()`).
// ---------------------------------------------------------------------------
class LibvpxVp9Codec final : public plugins::IVideoEncoder,
                             public svc::ISvcSendControl {
public:
    explicit LibvpxVp9Codec(plugins::VideoCodecConfig cfg) noexcept
        : cfg_(std::move(cfg)) {}

    ~LibvpxVp9Codec() override { close(); }

    LibvpxVp9Codec(const LibvpxVp9Codec&)            = delete;
    LibvpxVp9Codec& operator=(const LibvpxVp9Codec&) = delete;

    // ---- plugins::IPlugin --------------------------------------------------

    const char* name() const noexcept override {
        return "nimrtc::vp9::LibvpxVp9Codec (vendored libvpx, CPU, SVC)";
    }

    plugins::Status open() noexcept override {
        if (open_) return plugins::kOk;

        const std::uint32_t w = cfg_.width  ? cfg_.width  : 640;
        const std::uint32_t h = cfg_.height ? cfg_.height : 480;
        width_  = w & ~1u;
        height_ = h & ~1u;
        if (width_ == 0 || height_ == 0) {
            core::log::Logger::instance().error(
                "libvpx: refusing to open with an odd or zero frame size");
            return plugins::kErrInvalidParam;
        }
        // The base layer is one half of the declared frame on each axis
        // (scale factor 1:2), so it must stay even too.
        base_width_  = width_ / 2;
        base_height_ = height_ / 2;
        if (base_width_ == 0 || base_height_ == 0) {
            core::log::Logger::instance().error(
                "libvpx: frame too small for two spatial layers");
            return plugins::kErrInvalidParam;
        }

        // ---- The one-pass VP9 SVC configuration --------------------------
        vpx_codec_enc_cfg_t cfg;
        vpx_codec_err_t err = vpx_codec_enc_config_default(
            vpx_codec_vp9_cx(), &cfg, 0);
        if (err != VPX_CODEC_OK) {
            core::log::Logger::instance().error(
                "libvpx: vpx_codec_enc_config_default failed");
            return plugins::kErrInternal;
        }

        cfg.g_w = width_;
        cfg.g_h = height_;
        cfg.g_timebase.num = 1;
        cfg.g_timebase.den = cfg_.fps ? static_cast<int>(cfg_.fps) : 30;
        cfg.g_lag_in_frames = 0;   // no lookahead: one frame in, one out
        cfg.g_error_resilient = VPX_ERROR_RESILIENT_DEFAULT;
        cfg.g_threads = 1;
        // One-pass CBR is the canonical libvpx SVC configuration; the
        // layer bitrates below sum to the total target.
        cfg.g_pass = VPX_RC_ONE_PASS;
        cfg.rc_end_usage = VPX_CBR;
        cfg.rc_target_bitrate =
            (cfg_.bitrate_bps ? cfg_.bitrate_bps
                              : width_ * height_ * 4) / 1000;
        if (cfg.rc_target_bitrate == 0) cfg.rc_target_bitrate = 1;
        // One second of buffer for the CBR rate controller.
        cfg.rc_buf_sz        = cfg.rc_target_bitrate;
        cfg.rc_buf_initial_sz = cfg.rc_target_bitrate;
        cfg.rc_buf_optimal_sz = cfg.rc_target_bitrate;
        cfg.kf_max_dist = cfg_.keyframe_interval
                              ? static_cast<unsigned int>(cfg_.keyframe_interval)
                              : 60;
        // ---- The spatial-layer split --------------------------------------
        //
        // Layer 0 gets 40% of the total bitrate, layer 1 the rest.  The
        // layer bitrates must sum to rc_target_bitrate (libvpx validates
        // it) and are expressed in kbps.
        const std::uint32_t total_kbps = cfg.rc_target_bitrate;
        std::uint32_t layer_kbps[kSpatialLayers];
        layer_kbps[0] = total_kbps * 40 / 100;
        if (layer_kbps[0] == 0) layer_kbps[0] = 1;
        layer_kbps[1] = total_kbps - layer_kbps[0];

        cfg.ss_number_layers = kSpatialLayers;
        cfg.ts_number_layers = 1;
        for (std::uint32_t i = 0; i < kSpatialLayers; ++i) {
            cfg.ss_target_bitrate[i]     = layer_kbps[i];
            cfg.layer_target_bitrate[i]  = layer_kbps[i];
        }
        cfg.ts_rate_decimator[0] = 1;
        cfg.ts_periodicity       = 1;
        cfg.ts_layer_id[0]       = 0;

        err = vpx_codec_enc_init(&codec_, vpx_codec_vp9_cx(), &cfg, 0);
        if (err != VPX_CODEC_OK) {
            core::log::Logger::instance().error(
                "libvpx: vpx_codec_enc_init failed: " +
                std::string(vpx_codec_error_detail(&codec_)));
            return plugins::kErrInternal;
        }
        codec_open_ = true;

        // ---- Apply the SVC controls (libvpx's contract: init -> controls
        // ---- -> first frame) ---------------------------------------------
        if (vpx_codec_control(&codec_, VP9E_SET_SVC, 1) != VPX_CODEC_OK) {
            core::log::Logger::instance().error(
                "libvpx: VP9E_SET_SVC failed");
            close();
            return plugins::kErrInternal;
        }

        vpx_svc_extra_cfg_t svc_params;
        std::memset(&svc_params, 0, sizeof(svc_params));
        for (std::uint32_t i = 0; i < kSpatialLayers; ++i) {
            // Layer 0 at 1:2, layer 1 at 1:1 of the declared frame.  The
            // scale factors must divide the frame dimensions exactly —
            // libvpx rejects an invalid ratio at the first frame.
            svc_params.scaling_factor_num[i] = 1;
            svc_params.scaling_factor_den[i] = (i == 0) ? 2 : 1;
            svc_params.max_quantizers[i]     = 63;
            svc_params.min_quantizers[i]     = 0;
            svc_params.speed_per_layer[i]    = 5;
            svc_params.loopfilter_ctrl[i]    = 0;
        }
        svc_params.temporal_layering_mode = 0;
        if (vpx_codec_control(&codec_, VP9E_SET_SVC_PARAMETERS, &svc_params)
                != VPX_CODEC_OK) {
            core::log::Logger::instance().error(
                "libvpx: VP9E_SET_SVC_PARAMETERS failed");
            close();
            return plugins::kErrInternal;
        }

        // Screen content: tune the encoder for the palette-mode / intra
        // block-copy tools (the same feature the plan names SVT-AV1 for).
        // This is a control, not a cfg field, in the vendored libvpx.
        if (vpx_codec_control(&codec_, VP9E_SET_TUNE_CONTENT,
                              VP9E_CONTENT_SCREEN) != VPX_CODEC_OK) {
            core::log::Logger::instance().error(
                "libvpx: VP9E_SET_TUNE_CONTENT failed");
            close();
            return plugins::kErrInternal;
        }

        // Always encode from layer 0: every layer's reference state is
        // maintained on every frame, so a switch to a higher layer never
        // needs a keyframe request.
        vpx_svc_layer_id_t layer_id = {0, 0, {0}};
        if (vpx_codec_control(&codec_, VP9E_SET_SVC_LAYER_ID, &layer_id)
                != VPX_CODEC_OK) {
            core::log::Logger::instance().error(
                "libvpx: VP9E_SET_SVC_LAYER_ID failed");
            close();
            return plugins::kErrInternal;
        }

        // The per-layer packet callback: libvpx delivers one packet per
        // spatial layer per frame, synchronously inside vpx_codec_encode,
        // and stops filling the get_cx_data queue while it is registered.
        vpx_codec_priv_output_cx_pkt_cb_pair_t cb_pair;
        cb_pair.output_cx_pkt = &svc_output_cb;
        cb_pair.user_priv     = this;
        if (vpx_codec_control(&codec_, VP9E_REGISTER_CX_CALLBACK, &cb_pair)
                != VPX_CODEC_OK) {
            core::log::Logger::instance().error(
                "libvpx: VP9E_REGISTER_CX_CALLBACK failed");
            close();
            return plugins::kErrInternal;
        }

        // The input image (the full, top-layer resolution; libvpx scales
        // the lower layer internally).  align=32 matches the libvpx SVC
        // examples; the staging copy below honours whatever stride the
        // allocator chose.
        if (!vpx_img_alloc(&image_, VPX_IMG_FMT_I420, width_, height_, 32)) {
            core::log::Logger::instance().error("libvpx: vpx_img_alloc failed");
            close();
            return plugins::kErrInternal;
        }
        image_allocated_ = true;

        // The Scalability Structure this encoder declares: n_s = layers-1,
        // the per-layer resolutions the sender is configured with, and the
        // chain dependency the receiver's `select_spatial_layer_mask`
        // expects.  Written into every emitted packet's descriptor.
        ss_.n_s = static_cast<std::uint8_t>(kSpatialLayers - 1);
        ss_.has_resolutions  = true;
        ss_.has_picture_group = false;
        ss_.spatial_layers.resize(kSpatialLayers);
        ss_.spatial_layers[0].width  = static_cast<std::uint16_t>(base_width_);
        ss_.spatial_layers[0].height = static_cast<std::uint16_t>(base_height_);
        ss_.spatial_layers[0].depends_on_spatial = 0;
        ss_.spatial_layers[1].width  = static_cast<std::uint16_t>(width_);
        ss_.spatial_layers[1].height = static_cast<std::uint16_t>(height_);
        ss_.spatial_layers[1].depends_on_spatial = 1u << 0;

        // The layered stats are sized at open; single-layer encoders leave
        // the vector empty, a layered one has one entry per declared layer.
        stats_.spatial_layers = kSpatialLayers;
        stats_.layers_encoded.assign(kSpatialLayers, plugins::VideoCodecLayerStats{});

        open_ = true;
        force_keyframe_next_ = true;
        core::log::Logger::instance().info(
            "libvpx: opened " + std::to_string(width_) + "x" +
            std::to_string(height_) + " software VP9 encoder with " +
            std::to_string(kSpatialLayers) +
            " spatial layers (" + std::to_string(base_width_) + "x" +
            std::to_string(base_height_) + " + " + std::to_string(width_) + "x" +
            std::to_string(height_) + "), screen-content tuning on");
        return plugins::kOk;
    }

    void close() noexcept override {
        if (image_allocated_) {
            vpx_img_free(&image_);
            image_ = {};
            image_allocated_ = false;
        }
        if (codec_open_) {
            vpx_codec_destroy(&codec_);
            codec_ = {};
            codec_open_ = false;
        }
        open_ = false;
        force_keyframe_next_ = true;
    }

    // ---- plugins::IVideoCodec ----------------------------------------------
    plugins::VideoCodecKind kind() const noexcept override {
        return plugins::VideoCodecKind::kVP9;
    }
    std::string_view codec_name() const noexcept override { return "vp9"; }

    plugins::Status encode(const plugins::VideoFrame& raw,
                           std::uint8_t* output, std::size_t output_capacity,
                           plugins::EncodedVideoFrame& encoded_out) noexcept override {
        if (!open_ || !codec_open_) {
            stats_.encode_errors++;
            return plugins::kErrNotReady;
        }
        if (!output || output_capacity == 0) {
            stats_.encode_errors++;
            return plugins::kErrInvalidParam;
        }

        const std::uint32_t w = raw.width()  ? raw.width()  : width_;
        const std::uint32_t h = raw.height() ? raw.height() : height_;
        if (w != width_ || h != height_) {
            stats_.encode_errors++;
            return plugins::kErrInvalidParam;
        }

        std::shared_ptr<video_frame::VideoFrameBuffer> buf = raw.cpu_buffer();
        if (!buf) {
            stats_.encode_errors++;
            return plugins::kErrInvalidParam;
        }
        const std::uint8_t* y_plane = buf->plane(0);
        const std::uint8_t* u_plane = buf->plane(1);
        const std::uint8_t* v_plane = buf->plane(2);
        if (!y_plane || !u_plane || !v_plane) {
            stats_.encode_errors++;
            return plugins::kErrInvalidParam;
        }
        const video_frame::VideoFrameLayout& layout = buf->layout();

        // ---- Stage the source picture into the libvpx image ---------------
        //
        // libvpx's planes have their own strides, so the copy is
        // row-by-row rather than a single memcpy.
        {
            unsigned char* dst_y = image_.planes[VPX_PLANE_Y];
            unsigned char* dst_u = image_.planes[VPX_PLANE_U];
            unsigned char* dst_v = image_.planes[VPX_PLANE_V];
            const std::uint32_t cw = (width_ + 1u) / 2u;
            const std::uint32_t ch = (height_ + 1u) / 2u;
            for (std::uint32_t row = 0; row < height_; ++row) {
                std::memcpy(dst_y + static_cast<std::size_t>(row) * image_.stride[VPX_PLANE_Y],
                            y_plane + static_cast<std::size_t>(row) * static_cast<std::size_t>(layout.strides[0]),
                            width_);
            }
            for (std::uint32_t row = 0; row < ch; ++row) {
                std::memcpy(dst_u + static_cast<std::size_t>(row) * image_.stride[VPX_PLANE_U],
                            u_plane + static_cast<std::size_t>(row) * static_cast<std::size_t>(layout.strides[1]),
                            cw);
                std::memcpy(dst_v + static_cast<std::size_t>(row) * image_.stride[VPX_PLANE_V],
                            v_plane + static_cast<std::size_t>(row) * static_cast<std::size_t>(layout.strides[2]),
                            cw);
            }
        }

        // ---- Submit the picture --------------------------------------------
        //
        // The callback fires synchronously here, once per spatial layer,
        // filling `last_layers_`.  The packet buffers are reused after the
        // call returns, so the callback copies the bytes.
        frame_count_++;
        picture_id_ = (picture_id_ + 1) & 0x7FFF;
        last_layers_.clear();
        last_wire_packets_.clear();

        const vpx_codec_err_t err = vpx_codec_encode(
            &codec_, &image_,
            static_cast<vpx_codec_pts_t>(frame_count_), /*pts*/
            1,                                          /*duration: 1 timebase unit*/
            force_keyframe_next_ ? VPX_EFLAG_FORCE_KF : 0,
            VPX_DL_GOOD_QUALITY);
        if (err != VPX_CODEC_OK) {
            core::log::Logger::instance().error(
                "libvpx: vpx_codec_encode failed: " +
                std::string(vpx_codec_error(&codec_)));
            stats_.encode_errors++;
            return plugins::kErrInternal;
        }
        if (force_keyframe_next_) force_keyframe_next_ = false;

        // ---- Build the wire packets for the emitted prefix (0..active) ----
        //
        // Every layer is encoded (its state is kept), but only layers up
        // to the active selection are written; the rest are discarded.
        // This is the sender's side of "switch without a keyframe": the
        // higher layers keep their reference state so the moment the
        // receiver asks for them they are available.
        std::uint32_t emitted_top = 0;
        bool any_emitted = false;
        bool any_keyframe = false;
        for (const EncodedLayer& layer : last_layers_) {
            if (layer.spatial_layer_id > active_spatial_layer_) continue;
            if (layer.data.empty()) continue;

            std::vector<std::uint8_t> packet;
            svc::PayloadDescriptor desc;
            desc.inter_picture_predicted  = !layer.is_keyframe;
            desc.start_of_frame           = true;
            desc.end_of_frame             = true;
            desc.has_picture_id           = true;
            desc.picture_id_16bit         = true;
            desc.picture_id               = static_cast<std::uint16_t>(picture_id_);
            desc.has_layer_info           = true;
            desc.temporal_id              = 0;
            desc.switching_up_point       = true;   // every frame is a
                                                    // switching point
            desc.spatial_id               = layer.spatial_layer_id;
            desc.inter_layer_dependency   = layer.spatial_layer_id > 0;
            desc.tl0_pic_idx              = static_cast<std::uint8_t>(frame_count_ & 0xFF);
            desc.scalability_data_present = true;
            desc.ss_data                  = ss_;
            packet.reserve(layer.data.size() + 64);
            svc::write_payload_descriptor(desc, packet);
            packet.insert(packet.end(), layer.data.begin(), layer.data.end());

            WireLayer wire;
            wire.spatial_layer_id = layer.spatial_layer_id;
            wire.is_keyframe      = layer.is_keyframe;
            wire.bitstream_size   = layer.data.size();
            wire.bytes            = std::move(packet);
            last_wire_packets_.push_back(std::move(wire));

            emitted_top = layer.spatial_layer_id;
            any_emitted = true;
            if (layer.is_keyframe) any_keyframe = true;
        }

        if (!any_emitted || last_wire_packets_.empty()) {
            // libvpx produced nothing for this picture (it can drop a
            // frame under rate control).  That is a skip, not an error.
            stats_.frames_skipped++;
            return plugins::kErrUnsupported;
        }

        // The caller's encoded frame is the *active* layer's packet (the
        // highest emitted SID — the same value the stats' encoded_layer
        // reports).  The full per-layer set is drained through
        // `take_last_encoded_layers()`.
        const WireLayer& top = last_wire_packets_.back();
        if (top.bytes.size() > output_capacity) {
            stats_.encode_errors++;
            return plugins::kErrBufferTooSmall;
        }
        std::memcpy(output, top.bytes.data(), top.bytes.size());

        encoded_out.codec        = plugins::VideoCodecKind::kVP9;
        encoded_out.payload      = core::ByteSpan{output, top.bytes.size()};
        encoded_out.payload_type = payload_type();
        encoded_out.is_keyframe  = top.is_keyframe;
        // VP9 has no start-code framing: descriptor + one access unit.
        encoded_out.nalu_format  = plugins::NaluFormat::kUnknown;
        encoded_out.info.capture_ts_us = raw.info.capture_ts_us;
        encoded_out.info.frame_seq     = raw.info.frame_seq;
        encoded_out.info.rtp_timestamp = raw.info.rtp_timestamp;

        // ---- Statistics ---------------------------------------------------
        stats_.frames_encoded++;
        stats_.encoded_layer = emitted_top;
        for (const WireLayer& wire : last_wire_packets_) {
            if (wire.spatial_layer_id >= stats_.layers_encoded.size()) continue;
            stats_.layers_encoded[wire.spatial_layer_id].frames_encoded++;
            stats_.layers_encoded[wire.spatial_layer_id].bytes_encoded
                += wire.bytes.size();
            stats_.bytes_encoded += wire.bytes.size();
        }
        if (any_keyframe) stats_.keyframes_encoded++;
        // libvpx consumes the CPU staging path — it has no zero-copy
        // route — so every frame it encodes is a staged one.
        stats_.frames_encoded_staged++;
        return plugins::kOk;
    }
    plugins::Status force_keyframe() noexcept override {
        if (!open_) return plugins::kErrNotReady;
        // libvpx's "force a key frame" request is a *frame property*, not
        // a flag on the encode call, so the request is honoured by
        // marking the next submitted frame.
        force_keyframe_next_ = true;
        return plugins::kOk;
    }

    plugins::VideoCodecConfig config() const noexcept override { return cfg_; }

    plugins::Status update_config(plugins::VideoCodecConfig cfg) noexcept override {
        cfg_ = std::move(cfg);
        return plugins::kOk;
    }

    plugins::VideoCodecStats stats() const noexcept override { return stats_; }

    std::uint8_t payload_type() const noexcept override {
        // VP9 has no statically-assigned payload type in RFC 3551; 98 is
        // the value RFC 9559 recommends.
        return cfg_.payload_type ? cfg_.payload_type : std::uint8_t{98};
    }

    // ---- svc::ISvcSendControl ----------------------------------------------

    plugins::Status set_active_spatial_layer(std::uint32_t layer) noexcept override {
        if (!open_) return plugins::kErrNotReady;
        // A request above the declared top clamps to the top.  The
        // selection only changes which layers are *emitted* — the encoder
        // is neither reconfigured nor reset, and no keyframe is requested.
        if (layer >= spatial_layer_count()) layer = spatial_layer_count() - 1;
        active_spatial_layer_ = layer;
        return plugins::kOk;
    }

    std::uint32_t active_spatial_layer() const noexcept override {
        return active_spatial_layer_;
    }

    std::uint32_t spatial_layer_count() const noexcept override {
        return kSpatialLayers;
    }

    std::vector<svc::EncodedLayerPacket>
    take_last_encoded_layers() noexcept override {
        std::vector<svc::EncodedLayerPacket> out;
        out.reserve(last_wire_packets_.size());
        for (const WireLayer& wire : last_wire_packets_) {
            svc::EncodedLayerPacket p;
            p.spatial_layer_id = wire.spatial_layer_id;
            p.is_keyframe      = wire.is_keyframe;
            p.payload          = core::ByteSpan{wire.bytes.data(), wire.bytes.size()};
            out.push_back(p);
        }
        return out;
    }

    // ---- Telemetry ---------------------------------------------------------

    /** The backend identity a host sees in `Stats::video_codec_backend`.
     *  "libvpx" distinguishes this from the synthetic stub
     *  ("software-stub"). */
    std::string_view backend_id() const noexcept override { return "libvpx"; }

    bool is_hardware_accelerated() const noexcept override { return false; }

private:
    // One spatial layer's compressed output, collected by the callback
    // during vpx_codec_encode().
    struct EncodedLayer {
        std::uint8_t spatial_layer_id = 0;
        bool is_keyframe = false;
        std::vector<std::uint8_t> data;   ///< the layer's bitstream (no descriptor)
    };

    // A wire packet: the RFC 9559 descriptor + the layer's bitstream.
    struct WireLayer {
        std::uint8_t spatial_layer_id = 0;
        bool is_keyframe = false;
        std::size_t bitstream_size = 0;   ///< the layer's compressed bytes (without descriptor)
        std::vector<std::uint8_t> bytes;  ///< descriptor + bitstream
    };

    /** The per-layer packet callback libvpx calls for every spatial layer
     *  of every frame, synchronously inside `vpx_codec_encode()`.
     *
     *  The current layer id is read from the encoder (VP9E_GET_SVC_LAYER_ID
     *  is documented as returning the id of the packet currently being
     *  delivered), with a fallback to the callback order for robustness.
     *  The packet data must be copied here: the buffers are reused after
     *  the encode call returns. */
    static void svc_output_cb(vpx_codec_cx_pkt_t* pkt, void* user_data) {
        LibvpxVp9Codec* self = static_cast<LibvpxVp9Codec*>(user_data);
        if (!self || !pkt || pkt->kind != VPX_CODEC_CX_FRAME_PKT) return;

        int layer_id = static_cast<int>(self->last_layers_.size());
        vpx_svc_layer_id_t lid{0, 0, {0}};
        if (vpx_codec_control(&self->codec_, VP9E_GET_SVC_LAYER_ID, &lid)
                == VPX_CODEC_OK) {
            layer_id = lid.spatial_layer_id;
        }
        if (layer_id < 0) return;

        EncodedLayer layer;
        layer.spatial_layer_id = static_cast<std::uint8_t>(layer_id);
        layer.is_keyframe =
            (pkt->data.frame.flags & VPX_FRAME_IS_KEY) != 0;
        if (pkt->data.frame.buf && pkt->data.frame.sz > 0) {
            const std::uint8_t* p =
                static_cast<const std::uint8_t*>(pkt->data.frame.buf);
            layer.data.assign(p, p + pkt->data.frame.sz);
        }
        self->last_layers_.push_back(std::move(layer));
    }

    /** The declared spatial-layer count (slice S1-1 default: two — the
     *  smallest set that proves switching; the slice deliberately does
     *  not invent a third layer). */
    static constexpr std::uint32_t kSpatialLayers = 2;

    plugins::VideoCodecConfig cfg_{};
    plugins::VideoCodecStats stats_{};
    std::uint32_t width_  = 0;
    std::uint32_t height_ = 0;
    std::uint32_t base_width_  = 0;
    std::uint32_t base_height_ = 0;
    bool open_ = false;

    vpx_codec_ctx_t codec_{};
    bool            codec_open_ = false;
    vpx_image_t     image_{};
    bool            image_allocated_ = false;
    /** True until the next submitted picture is marked as a key frame. */
    bool            force_keyframe_next_ = true;

    // ---- SVC state ---------------------------------------------------------
    std::uint32_t active_spatial_layer_ = kSpatialLayers - 1;
    std::uint32_t picture_id_ = 0;
    std::uint64_t frame_count_ = 0;
    svc::ScalabilityStructure ss_{};
    std::vector<EncodedLayer> last_layers_;
    std::vector<WireLayer>    last_wire_packets_;
};

#endif  // NIMRTC_PLUGINS_LIBVPX_ON

// ---------------------------------------------------------------------------
// Backend availability probe.
//
// The vendored libvpx is statically linked into NimRTC, so the backend is
// available whenever the translation unit was compiled with
// NIMRTC_PLUGINS_LIBVPX_ON.  The probe still has to exist because the
// registry asks every backend whether it can run.
// ---------------------------------------------------------------------------

bool libvpx_vp9_available() noexcept {
#if defined(NIMRTC_PLUGINS_LIBVPX_ON)
    return true;
#else
    return false;
#endif
}

/** Why the libvpx VP9 encoder is unavailable.
 *
 *  The plan's B11 acceptance is "with the option OFF the build still
 *  configures and the plug-in is absent" — so when the option is off
 *  the row is not registered at all.  This reason is still here for the
 *  case where the option is ON but the vendored tree is missing. */
std::string libvpx_vp9_unavailable_reason() {
#if defined(NIMRTC_PLUGINS_LIBVPX_ON)
    return "libvpx: the encoder is compiled in, so this reason should never "
           "be reported — please file a bug";
#else
    return "libvpx: the software VP9 encoder is not built into this "
           "binary (NIMRTC_VENDORED_LIBVPX is off, the vendored libvpx "
           "source tree is missing, or the build host has no perl "
           "interpreter for libvpx's code generators), so the software VP9 "
           "encoder is unavailable";
#endif
}

/** Create the libvpx VP9 encoder.
 *
 *  Returns nullptr when the encoder is not compiled in — which is what
 *  makes the registry fall through to the next backend (and eventually
 *  to the software stub). */
std::unique_ptr<plugins::IVideoEncoder>
make_libvpx_vp9_encoder(plugins::VideoCodecConfig cfg) {
#if defined(NIMRTC_PLUGINS_LIBVPX_ON)
    return std::make_unique<LibvpxVp9Codec>(std::move(cfg));
#else
    (void)cfg;
    return nullptr;
#endif
}

} // namespace libvpx_backend

bool libvpx_vp9_available() noexcept {
    return libvpx_backend::libvpx_vp9_available();
}

std::string libvpx_vp9_unavailable_reason() {
    return libvpx_backend::libvpx_vp9_unavailable_reason();
}

std::unique_ptr<plugins::IVideoEncoder>
make_libvpx_vp9_encoder(plugins::VideoCodecConfig cfg) {
    return libvpx_backend::make_libvpx_vp9_encoder(std::move(cfg));
}

} // namespace nimrtc::vp9
