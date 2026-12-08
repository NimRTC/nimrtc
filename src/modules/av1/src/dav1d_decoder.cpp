/**
 * @file src/modules/av1/src/dav1d_decoder.cpp
 * @brief dav1d software AV1 decoder plugin.
 *
 * A *real* software AV1 decoder: it feeds the incoming OBU stream to
 * dav1d and converts the decoded pictures into I420 planes.  This is the
 * CPU bring-up baseline the remote-desktop plan asks for (WP-B).
 *
 * WHY THIS FILE EXISTS ALONGSIDE THE STUB
 * ---------------------------------------
 * The stub codec (`CodecPluginAdapter` in codec_plugin.cpp) recognises
 * the *shape* of an AV1 OBU stream but reconstructs nothing — it paints a
 * synthetic pattern.  It exists so the RTP / SRTP / ICE / OBU
 * reassembly pipeline can be exercised without a codec.  It is NOT a
 * video codec, and it reports `backend_id() == "software-stub"` so a host
 * can tell the two apart.
 *
 * The dav1d backend reports `backend_id() == "dav1d"`.
 *
 * BUILD
 * -----
 * The implementation is compiled only when `NIMRTC_PLUGINS_DAV1D_ON` is
 * defined, which cmake/NimRTHwPlugins.cmake sets when
 * `NIMRTC_PLUGINS_DAV1D=ON` AND the vendored dav1d source tree is
 * present under `src/third_party/dav1d/src`.  Without it the file
 * compiles to the "unavailable" stub and the registry falls through to
 * the software-stub backend.
 *
 * NOTE ON HONESTY
 * ---------------
 * The H.265 backend remains a stub: there is no vendored HEVC decoder
 * in the tree, and faking one would violate the "no pretending to decode"
 * rule the remote-desktop plan sets.  Likewise, AV1 *encoding* stays a
 * stub — dav1d is a decoder only.
 */

#include <nimrtc/av1/hw_backends.hpp>

#include <cstdint>
#include <cstring>
#include <memory>

#include <nimrtc/core/log.hpp>
#include <nimrtc/core/bytes.hpp>
#include <nimrtc/av1/codec_plugin.hpp>
#include <nimrtc/plugins/video_codec.hpp>
#include <nimrtc/video_payload/av1.hpp>

#include <vector>

#if defined(NIMRTC_PLUGINS_DAV1D_ON)
  #include "dav1d/dav1d.h"
  #include "dav1d/data.h"
  #include "dav1d/picture.h"
#endif

namespace nimrtc::av1 {

#if defined(NIMRTC_PLUGINS_DAV1D_ON)

// ---------------------------------------------------------------------------
// Annex-B -> low-overhead OBU conversion.
//
// dav1d parses a *low-overhead* OBU stream: every OBU carries its length
// in an `obu_size` leb128 field.  NimRTC carries AV1 in *Annex-B* framing,
// where the OBU header has `obu_has_size_field == 0` and the length is
// implied by the next start code.
//
// Stripping the start codes alone is therefore not enough: the OBUs handed
// to dav1d would carry no length, so dav1d could not find the OBU
// boundaries and would never emit a picture (it answers `EAGAIN`
// forever).  This helper re-inserts the `obu_size` field, turning the
// Annex-B OBUs back into the low-overhead form dav1d expects.
//
// The OBU header is one byte plus an optional extension byte; the header
// layout is the one `video_payload::av1` (the module that owns the
// Annex-B side of the seam) parses.
// ---------------------------------------------------------------------------

/** The size of the OBU header at @p header: 1 byte, or 2 when the
 *  `obu_extension_flag` (0x04) is set. */
inline std::size_t obu_header_bytes(std::uint8_t header) noexcept {
    return (header & 0x04u) ? 2u : 1u;
}

/** Append @p value as an leb128 to @p out (the AV1 `obu_size` encoding). */
inline void append_leb128(std::size_t value, std::vector<std::uint8_t>& out) {
    do {
        std::uint8_t byte = static_cast<std::uint8_t>(value & 0x7Fu);
        value >>= 7;
        if (value) byte |= 0x80u;
        out.push_back(byte);
    } while (value);
}

/** Convert the Annex-B OBUs in @p obus into a low-overhead OBU stream.
 *
 *  dav1d needs every OBU to carry its length in an `obu_size` leb128
 *  field.  Two Annex-B dialects exist in this tree:
 *
 *    - the OBU header has `obu_has_size_field == 0` (the AV1 spec
 *      requires that in Annex-B; this is what SVT-AV1's Annex-B
 *      conversion produces) — the length is the rest of the OBU and has
 *      to be written back here;
 *    - the OBU header has `obu_has_size_field == 1` (the size field is
 *      still present behind the start code) — the OBU is already in the
 *      form dav1d wants and is passed through unchanged.
 *
 *  @return the low-overhead stream, or an empty vector when an OBU is
 *          malformed (the caller then feeds the payload unchanged and
 *          lets dav1d report the error). */
inline std::vector<std::uint8_t> annex_b_to_low_overhead(
    const std::vector<video_payload::av1::Obu>& obus) noexcept {
    std::vector<std::uint8_t> out;
    std::size_t total = 0;
    for (const auto& o : obus) total += o.data.size() + 10u;
    out.reserve(total);

    for (const auto& o : obus) {
        if (o.data.empty()) continue;
        const std::uint8_t header = o.data[0];
        const std::size_t header_size = obu_header_bytes(header);
        if (o.data.size() < header_size) return {};

        if (header & 0x02u) {
            // The OBU already carries its size — nothing to do.
            out.insert(out.end(), o.data.begin(), o.data.end());
            continue;
        }

        // No size field: the payload is the rest of the OBU, and the
        // length has to be written back for dav1d.
        const std::size_t payload_size = o.data.size() - header_size;
        out.push_back(static_cast<std::uint8_t>(header | 0x02u));
        if (header_size == 2) out.push_back(o.data[1]);
        append_leb128(payload_size, out);
        out.insert(out.end(),
                   o.data.begin() + static_cast<std::ptrdiff_t>(header_size),
                   o.data.end());
    }
    return out;
}

// ---------------------------------------------------------------------------
// Dav1dCodec — the real software AV1 decoder.
//
// dav1d is decode-only, so this codec reports `can_encode() == false`.
// The AV1 plugin factory pairs it with the stub encoder (or an NVENC
// encoder) through `plugins::HwCompositeCodec`.
// ---------------------------------------------------------------------------
class Dav1dCodec final : public plugins::IVideoDecoder {
public:
    explicit Dav1dCodec(plugins::VideoCodecConfig cfg) noexcept
        : cfg_(std::move(cfg)) {}

    ~Dav1dCodec() override { close(); }

    Dav1dCodec(const Dav1dCodec&)            = delete;
    Dav1dCodec& operator=(const Dav1dCodec&) = delete;

    // ---- plugins::IPlugin --------------------------------------------------

    const char* name() const noexcept override {
        return "nimrtc::av1::Dav1dCodec (vendored dav1d, CPU)";
    }

    plugins::Status open() noexcept override {
        if (open_) return plugins::kOk;

        Dav1dSettings settings;
        dav1d_default_settings(&settings);
        // Single-threaded decode keeps the codec deterministic (the tests
        // compare decoded pixels) and avoids spawning a thread pool per
        // session.  A host that wants throughput can raise this.
        settings.n_threads = 1;
        settings.max_frame_delay = 1;
        // NimRTC routes codec diagnostics through its own logger; dav1d's
        // stderr callback would bypass it.
        settings.apply_grain = 0;

        if (dav1d_open(&decoder_, &settings) != 0 || !decoder_) {
            core::log::Logger::instance().error("dav1d: dav1d_open failed");
            decoder_ = nullptr;
            return plugins::kErrInternal;
        }
        open_ = true;
        core::log::Logger::instance().info("dav1d: opened software AV1 decoder");
        return plugins::kOk;
    }

    void close() noexcept override {
        if (decoder_) {
            dav1d_close(&decoder_);
            decoder_ = nullptr;
        }
        open_ = false;
    }

    // ---- plugins::IVideoCodec ----------------------------------------------

    // dav1d is decode-only: it cannot encode AV1.
    //
    // `can_decode()` answers the *capability* question, not "is the
    // session open yet" — the same contract the other backends follow
    // (see `plugins::IVideoCodec`).  The decode path itself checks the
    // decoder handle and reports kErrNotReady when it is not open yet.
    plugins::VideoCodecKind kind() const noexcept override {
        return plugins::VideoCodecKind::kAV1;
    }
    std::string_view codec_name() const noexcept override { return "av1"; }
    plugins::Status decode(const plugins::EncodedVideoFrame& encoded,
                           plugins::VideoFrame& raw_out,
                           std::uint8_t* const* output_buffers) noexcept override {
        if (!decoder_) {
            stats_.decode_errors++;
            return plugins::kErrNotReady;
        }
        if (encoded.payload.empty() || encoded.payload.data() == nullptr) {
            stats_.decode_errors++;
            return plugins::kErrInvalidParam;
        }

        // ---- Feed the OBU stream to dav1d ----------------------------------
        //
        // NimRTC carries AV1 OBUs in Annex-B framing (`00 00 00 01`
        // before each OBU — see `video_payload::av1::parse_annex_b_obus`),
        // while dav1d expects a low-overhead OBU stream (raw OBUs
        // concatenated, no start codes, *with* the `obu_size` field).
        //
        // So the conversion is not just "drop the start codes": the OBU
        // length has to be written back, otherwise dav1d cannot find the
        // OBU boundaries and never emits a picture.  If the payload has
        // no start code it is already low-overhead and is fed as-is
        // (this is also what the unit test's embedded fixture uses).
        //
        // dav1d takes ownership of the Dav1dData on success, so the
        // payload is copied into a dav1d-owned buffer (dav1d_data_create)
        // and handed over.  The copy is unavoidable: dav1d keeps the
        // buffer alive across calls, while the caller's payload lives in
        // the engine's frame buffer.
        core::ByteSpan obu_stream{encoded.payload.data(), encoded.payload.size()};
        std::vector<std::uint8_t> stripped;
        {
            std::vector<video_payload::av1::Obu> obus;
            if (video_payload::av1::parse_annex_b_obus(
                    core::ByteSpan{encoded.payload.data(), encoded.payload.size()},
                    obus)) {
                stripped = annex_b_to_low_overhead(obus);
                if (!stripped.empty()) {
                    obu_stream = core::ByteSpan{stripped.data(), stripped.size()};
                }
            }
        }
        Dav1dData data;
        memset(&data, 0, sizeof(data));
        std::uint8_t* buf = dav1d_data_create(&data, obu_stream.size());
        if (!buf) {
            stats_.decode_errors++;
            return plugins::kErrInternal;
        }
        std::memcpy(buf, obu_stream.data(), obu_stream.size());

        int res = dav1d_send_data(decoder_, &data);
        if (res < 0 && res != DAV1D_ERR(EAGAIN)) {
            dav1d_data_unref(&data);
            stats_.decode_errors++;
            return plugins::kErrCorrupt;
        }

        // ---- Pull the decoded picture ---------------------------------------
        Dav1dPicture picture;
        memset(&picture, 0, sizeof(picture));
        res = dav1d_get_picture(decoder_, &picture);
        if (res < 0) {
            dav1d_data_unref(&data);
            if (res == DAV1D_ERR(EAGAIN)) {
                // The frame was buffered — not an error, the picture will
                // come out on a later call.
                return plugins::kErrNotReady;
            }
            stats_.decode_errors++;
            return plugins::kErrCorrupt;
        }

        const plugins::Status status = emit_picture(picture, encoded, raw_out,
                                                     output_buffers);
        dav1d_picture_unref(&picture);
        dav1d_data_unref(&data);

        if (status == plugins::kOk) {
            stats_.frames_decoded++;
            stats_.bytes_decoded += encoded.payload.size();
        } else {
            stats_.decode_errors++;
        }
        return status;
    }

    plugins::VideoCodecConfig config() const noexcept override { return cfg_; }

    plugins::Status update_config(plugins::VideoCodecConfig cfg) noexcept override {
        cfg_ = std::move(cfg);
        return plugins::kOk;
    }

    plugins::VideoCodecStats stats() const noexcept override { return stats_; }

    // ---- Telemetry ---------------------------------------------------------

    /** The backend identity a host sees in `Stats::video_codec_backend`.
     *  "dav1d" distinguishes this from the synthetic stub, which reports
     *  "software-stub". */
    std::string_view backend_id() const noexcept override { return "dav1d"; }

    bool is_hardware_accelerated() const noexcept override { return false; }

private:
    /** Copy one decoded I420 picture into the caller's buffers (or into a
     *  freshly allocated buffer owned by @p raw_out). */
    plugins::Status emit_picture(const Dav1dPicture& picture,
                                 const plugins::EncodedVideoFrame& encoded,
                                 plugins::VideoFrame& raw_out,
                                 std::uint8_t* const* output_buffers) noexcept {
        const int w = picture.p.w;
        const int h = picture.p.h;
        if (w <= 0 || h <= 0 || !picture.data[0]) return plugins::kErrCorrupt;

        // dav1d is configured for 8-bit output (the vendored build sets
        // CONFIG_8BPC), so the planes are byte-addressable.
        if (picture.p.bpc != 8) {
            core::log::Logger::instance().warn(
                "dav1d: expected an 8-bit picture, got " +
                std::to_string(picture.p.bpc) + " bpc");
            return plugins::kErrUnsupported;
        }

        const int stride_y = static_cast<int>(picture.stride[0]);
        const int stride_c = static_cast<int>(picture.stride[1]);
        const auto* src_y = static_cast<const std::uint8_t*>(picture.data[0]);
        const auto* src_u = static_cast<const std::uint8_t*>(picture.data[1]);
        const auto* src_v = static_cast<const std::uint8_t*>(picture.data[2]);

        const bool caller_supplied = (output_buffers && output_buffers[0]);
        std::shared_ptr<video_frame::VideoFrameBuffer> cpu_buf;

        if (caller_supplied) {
            if (auto existing = raw_out.cpu_buffer();
                existing && existing->data() == output_buffers[0]) {
                cpu_buf = std::move(existing);
            }
        }
        if (!cpu_buf) {
            const video_frame::VideoFrameLayout layout =
                video_frame::compute_layout(video_frame::PixelFormat::kI420,
                                            static_cast<std::uint32_t>(w),
                                            static_cast<std::uint32_t>(h));
            cpu_buf = std::make_shared<video_frame::VideoFrameBuffer>(layout);
        }

        const std::uint32_t out_w = static_cast<std::uint32_t>(w);
        const std::uint32_t out_h = static_cast<std::uint32_t>(h);
        const std::uint32_t cw = out_w / 2;
        const std::uint32_t ch = out_h / 2;

        if (caller_supplied) {
            copy_plane(output_buffers[0], static_cast<std::int32_t>(out_w),
                       src_y, stride_y, out_w, out_h);
            copy_plane(output_buffers[1], static_cast<std::int32_t>(cw),
                       src_u, stride_c, cw, ch);
            copy_plane(output_buffers[2], static_cast<std::int32_t>(cw),
                       src_v, stride_c, cw, ch);
        } else {
            const video_frame::VideoFrameLayout& layout = cpu_buf->layout();
            copy_plane(cpu_buf->plane(0), layout.strides[0], src_y, stride_y, out_w, out_h);
            copy_plane(cpu_buf->plane(1), layout.strides[1], src_u, stride_c, cw, ch);
            copy_plane(cpu_buf->plane(2), layout.strides[2], src_v, stride_c, cw, ch);
        }

        raw_out.buffer = std::move(cpu_buf);
        raw_out.info.capture_ts_us = encoded.info.capture_ts_us;
        raw_out.info.frame_seq     = encoded.info.frame_seq;
        raw_out.info.rtp_timestamp = encoded.info.rtp_timestamp;
        return plugins::kOk;
    }

    /** Copy a `w`x`h` 8-bit plane from `src` (stride `src_stride`) to `dst`
     *  (stride `dst_stride`). */
    static void copy_plane(std::uint8_t* dst, std::int32_t dst_stride,
                           const std::uint8_t* src, int src_stride,
                           std::uint32_t w, std::uint32_t h) noexcept {
        if (!dst || !src || w == 0 || h == 0) return;
        for (std::uint32_t row = 0; row < h; ++row) {
            std::memcpy(dst + static_cast<std::size_t>(row) * dst_stride,
                        src + static_cast<std::size_t>(row) * src_stride,
                        static_cast<std::size_t>(w));
        }
    }

    plugins::VideoCodecConfig cfg_{};
    plugins::VideoCodecStats stats_{};
    bool open_ = false;
    Dav1dContext* decoder_ = nullptr;
};

// ---------------------------------------------------------------------------
// Backend availability probe.
//
// The vendored dav1d is statically linked into NimRTC, so the backend is
// available whenever the translation unit was compiled with
// NIMRTC_PLUGINS_DAV1D_ON.
// ---------------------------------------------------------------------------

bool dav1d_av1_available() noexcept {
    return true;
}

std::unique_ptr<plugins::IVideoDecoder>
make_dav1d_av1_decoder(plugins::VideoCodecConfig cfg) {
    return std::make_unique<Dav1dCodec>(std::move(cfg));
}

#else   // NIMRTC_PLUGINS_DAV1D_ON not defined

bool dav1d_av1_available() noexcept { return false; }

std::unique_ptr<plugins::IVideoDecoder>
make_dav1d_av1_decoder(plugins::VideoCodecConfig) { return nullptr; }

#endif

} // namespace nimrtc::av1
