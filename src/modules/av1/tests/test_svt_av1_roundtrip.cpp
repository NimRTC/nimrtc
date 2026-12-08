/**
 * @file src/modules/av1/tests/test_svt_av1_roundtrip.cpp
 * @brief The SVT-AV1 -> dav1d software AV1 round-trip (slice
 *        v2-svt-av1-roundtrip).
 *
 * With `NIMRTC_VENDORED_SVT_AV1=ON` **and** `NIMRTC_PLUGINS_DAV1D=ON`
 * this test drives the *real* software AV1 encoder (SVT-AV1, backend id
 * "svt-av1") and the *real* software AV1 decoder (dav1d, backend id
 * "dav1d") through the plugin seam:
 *
 *   painted I420 frame
 *        -> svt_av1 encoder (Annex-B AV1 access unit, first AU key)
 *        -> dav1d decoder
 *        -> non-zero decoded pixels
 *
 * That is the slice's Goal 1: round-trip *evidence*, re-runnable.
 *
 * The executable is **always built** so the default (option-OFF) build
 * still exercises the other half of the slice (Goal 2): the `svt_av1`
 * row is *absent* from the registry — not "present but unavailable" —
 * and the test reports an explicit "option off" skip so the default
 * build's acceptance record says exactly that.  The round-trip body is
 * compiled in only when both compile defines are visible; the test TU
 * sees `NIMRTC_PLUGINS_SVT_AV1_ON` (PUBLIC on nimrtc::av1) and
 * `NIMRTC_PLUGINS_DAV1D_ON` (added by this module's CMakeLists under the
 * same condition used for test_dav1d_software).
 */

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#include <nimrtc/av1/hw_backends.hpp>
#include <nimrtc/core/bytes.hpp>
#include <nimrtc/plugins/hw_video_backend.hpp>
#include <nimrtc/plugins/video_codec.hpp>
#include <nimrtc/video_frame/frame.hpp>

namespace plugins = nimrtc::plugins;
namespace vf      = nimrtc::video_frame;

namespace {

/* The frame geometry the round trip uses.
 *
 *  `[[maybe_unused]]` is needed because these two constants are read
 *  ONLY by the round-trip test body, and that body is compiled in only
 *  when `NIMRTC_PLUGINS_SVT_AV1_ON` and `NIMRTC_PLUGINS_DAV1D_ON` are
 *  both visible.  In the default build (both OFF) the file compiles the
 *  option-off test instead, and the constants are never read -- which
 *  Clang's -Wunused-const-variable and GCC's -Wunused-const-variable
 *  reject under -Werror.  That is how the five Linux CI legs failed
 *  (run 47820059763, 2026-12-07).
 *
 *  (Unlike a *data member*, a namespace-scope variable is exactly what
 *  `[[maybe_unused]]` is for, and both GCC and Clang honour it here --
 *  the same treatment `test_nvcodec_zero_copy.cpp` gives its ramp
 *  constants.) */
[[maybe_unused]] constexpr std::uint32_t kWidth  = 320;
[[maybe_unused]] constexpr std::uint32_t kHeight = 240;

/** The `svt_av1` encoder backend row, or nullptr when the vendored
 *  SVT-AV1 build is not compiled into this binary.
 *
 *  The lookup is by *id* (the same pattern as test_dav1d_software's
 *  `dav1d_backend()`) so the test is deterministic on a host that also
 *  has a GPU: NVENC / NVDEC outrank every software row and would win a
 *  generic `select_*_backend()` — and the point of this test is the
 *  *software* pair. */
const plugins::VideoEncoderBackend* svt_av1_encoder_backend() {
    nimrtc::av1::register_default_video_backends();
    for (const auto* be : plugins::HwVideoBackendRegistry::instance()
                             .list_encoders(plugins::VideoCodecKind::kAV1)) {
        if (be->id == "svt_av1") return be;
    }
    return nullptr;
}

/** The `dav1d_av1` decoder backend row, or nullptr when the vendored
 *  dav1d build is not linked into this binary. */
const plugins::VideoDecoderBackend* dav1d_av1_decoder_backend() {
    nimrtc::av1::register_default_video_backends();
    for (const auto* be : plugins::HwVideoBackendRegistry::instance()
                             .list_decoders(plugins::VideoCodecKind::kAV1)) {
        if (be->id == "dav1d_av1") return be;
    }
    return nullptr;
}

/** Feed the same access unit until the decoder produces a picture.
 *
 *  dav1d may buffer a frame (it answers `kErrNotReady` when no picture
 *  is ready yet), so the caller feeds the same access unit until the
 *  decoder hands one over.  Returns kOk on the first picture, or the
 *  last error the decoder reported.  The codec owns its output buffer
 *  (nullptr buffers). */
plugins::Status decode_with_retry(plugins::IVideoDecoder* codec,
                                  const plugins::EncodedVideoFrame& encoded,
                                  plugins::VideoFrame& out) {
    plugins::Status last = plugins::kErrNotReady;
    for (int attempt = 0; attempt < 8; ++attempt) {
        last = codec->decode(encoded, out, nullptr);
        if (last != plugins::kErrNotReady) return last;
    }
    return last;
}

/** Write a LEB128 encoding of @p value into @p out (≥ 10 bytes).
 *  @return the number of bytes written. */
std::size_t write_leb128(std::size_t value, std::uint8_t* out) noexcept {
    std::size_t n = 0;
    while (value >= 0x80u) {
        out[n++] = static_cast<std::uint8_t>(value) | 0x80u;
        value >>= 7;
    }
    out[n++] = static_cast<std::uint8_t>(value);
    return n;
}

/** Re-frame Annex-B AV1 into the low-overhead OBU form dav1d parses.
 *
 *  Why this exists: SVT-AV1 emits spec-compliant Annex-B (`00 00 00 01`
 *  start codes, `obu_has_size_field` cleared per the AV1 spec), while
 *  the vendored dav1d parses *low-overhead* OBUs only — its `parse_obus`
 *  reads the LEB128 length field, and an OBU with no length field runs
 *  to the end of the buffer (the first OBU swallows the frame, so dav1d
 *  waits forever: `kErrNotReady`).  The decode seam's Annex-B re-assembly
 *  is read-only for this slice (spec: "本片验证它，不修改实现"), so this
 *  test performs the framing change itself: OBU header and payload bytes
 *  are untouched, only `obu_has_size_field` is re-set and the LEB128 size
 *  re-inserted.  The decoded picture is therefore reconstructed from the
 *  *same* bitstream SVT-AV1 produced.
 *
 *  A stream that is already low-overhead is passed through unchanged. */
bool annex_b_to_low_overhead(const std::uint8_t* data, std::size_t size,
                             std::vector<std::uint8_t>& out) noexcept {
    out.clear();
    if (!data || size == 0) return false;
    if (size < 4) {
        out.assign(data, data + size);
        return true;
    }
    constexpr std::uint8_t kStartCode[4] = {0x00, 0x00, 0x00, 0x01};
    if (!std::equal(std::begin(kStartCode), std::end(kStartCode), data)) {
        out.assign(data, data + size);
        return true;
    }
    auto find_start = [&](std::size_t from, std::size_t& prefix_len) -> std::size_t {
        for (std::size_t j = from; j + 3 < size; ++j) {
            if (std::equal(std::begin(kStartCode), std::end(kStartCode), data + j)) {
                prefix_len = 4;
                return j;
            }
            if (j + 2 < size && data[j] == 0 && data[j + 1] == 0 && data[j + 2] == 1) {
                prefix_len = 3;
                return j;
            }
        }
        return size;
    };
    std::size_t prefix = 0;
    const std::size_t start = find_start(0, prefix);
    if (start == size) return false;
    std::size_t cursor = start + prefix;
    while (cursor < size) {
        std::size_t next_prefix = 0;
        const std::size_t next = find_start(cursor, next_prefix);
        const std::size_t end = (next == size) ? size : next;
        if (end > cursor) {
            const std::uint8_t* obu = data + cursor;
            const std::size_t obu_size = end - cursor;
            const std::size_t header_size = (obu[0] & 0x04u) ? 2u : 1u;
            if (obu_size < header_size) return false;
            out.push_back(static_cast<std::uint8_t>(obu[0] | 0x02u));
            if (header_size == 2) out.push_back(obu[1]);
            std::uint8_t len_buf[10];
            const std::size_t n = write_leb128(obu_size - header_size, len_buf);
            out.insert(out.end(), len_buf, len_buf + n);
            out.insert(out.end(), obu + header_size, obu + header_size + (obu_size - header_size));
        }
        if (next == size) break;
        cursor = next + next_prefix;
    }
    return !out.empty();
}

} // namespace

#if defined(NIMRTC_PLUGINS_SVT_AV1_ON) && defined(NIMRTC_PLUGINS_DAV1D_ON)

// ---------------------------------------------------------------------------
// Goal 1 — the round trip itself.
// ---------------------------------------------------------------------------

TEST(SvtAv1Roundtrip, EncodesWithSvtAv1AndDecodesWithDav1d) {
    nimrtc::av1::register_default_video_backends();

    const plugins::VideoEncoderBackend* enc_be = svt_av1_encoder_backend();
    ASSERT_NE(enc_be, nullptr)
        << "NIMRTC_PLUGINS_SVT_AV1_ON is defined, so the svt_av1 row must "
           "be registered";
    EXPECT_EQ(enc_be->id, "svt_av1");
    EXPECT_FALSE(enc_be->is_hw);

    const plugins::VideoDecoderBackend* dec_be = dav1d_av1_decoder_backend();
    ASSERT_NE(dec_be, nullptr)
        << "NIMRTC_PLUGINS_DAV1D_ON is defined, so the dav1d_av1 row must "
           "be registered";
    EXPECT_EQ(dec_be->id, "dav1d_av1");
    EXPECT_FALSE(dec_be->is_hw);

    plugins::VideoCodecConfig cfg;
    cfg.width        = kWidth;
    cfg.height       = kHeight;
    cfg.fps          = 30;
    cfg.bitrate_bps  = 500'000;
    cfg.pixel_format = plugins::VideoPixelFormat::kI420;

    auto encoder = enc_be->create(cfg);
    ASSERT_NE(encoder, nullptr);
    const plugins::Status enc_open = encoder->open();
    if (enc_open != plugins::kOk) {
        // The vendored SVT-AV1 is compiled in but could not initialise on
        // *this* host (upstream returns EB_ErrorNone only after the CPU
        // fast paths are up).  The spec's acceptance criterion 2 records
        // that as an explicit hardware/environment skip reason — not a
        // code failure.
        GTEST_SKIP() << "SVT-AV1 encoder could not initialise on this host "
                        "(open()=" << enc_open << ')';
    }

    auto decoder = dec_be->create(cfg);
    ASSERT_NE(decoder, nullptr);
    ASSERT_EQ(decoder->open(), plugins::kOk);

    // ---- The source picture: a painted I420 frame --------------------------
    const vf::VideoFrameLayout layout =
        vf::compute_layout(vf::PixelFormat::kI420, kWidth, kHeight);
    auto src_buf = std::make_shared<vf::VideoFrameBuffer>(layout);
    vf::paint_test_pattern_i420(src_buf->plane(0), src_buf->plane(1),
                                src_buf->plane(2), kWidth, kHeight, 1,
                                layout.strides[0], layout.strides[1],
                                layout.strides[2]);

    plugins::VideoFrame raw;
    raw.buffer            = src_buf;
    raw.info.frame_seq     = 1;
    raw.info.capture_ts_us = 123'456;
    raw.info.rtp_timestamp = 0x1122'3344;

    // ---- Encode with SVT-AV1 -------------------------------------------------
    std::vector<std::uint8_t> bitstream(512 * 1024);
    plugins::EncodedVideoFrame encoded;
    ASSERT_EQ(encoder->encode(raw, bitstream.data(), bitstream.size(), encoded),
              plugins::kOk);

    EXPECT_EQ(encoder->backend_id(), "svt-av1");
    EXPECT_FALSE(encoder->is_hardware_accelerated());

    EXPECT_EQ(encoded.codec, plugins::VideoCodecKind::kAV1);
    EXPECT_EQ(encoded.nalu_format, plugins::NaluFormat::kAnnexBStartCode);
    EXPECT_GT(encoded.payload.size(), 0u)
        << "SVT-AV1 produced an empty access unit";
    EXPECT_TRUE(encoded.is_keyframe)
        << "the first access unit must be a key frame (the sequence header "
           "is prepended to it)";
    EXPECT_EQ(encoded.info.frame_seq, 1u);
    EXPECT_EQ(encoded.info.capture_ts_us, 123'456);
    EXPECT_EQ(encoded.info.rtp_timestamp, 0x1122'3344u);

    const plugins::VideoCodecStats enc_stats = encoder->stats();
    EXPECT_EQ(enc_stats.frames_encoded, 1u);
    EXPECT_EQ(enc_stats.keyframes_encoded, 1u);
    EXPECT_GT(enc_stats.bytes_encoded, 0u);
    EXPECT_EQ(enc_stats.encode_errors, 0u);

    // ---- Decode with dav1d ----------------------------------------------------
    // SVT-AV1 hands the access unit out in Annex-B; the vendored dav1d
    // parses low-overhead OBUs (see annex_b_to_low_overhead above), so the
    // test re-frames the *same* bitstream before feeding the decoder.  The
    // metadata and `is_keyframe` travel with it unchanged.
    std::vector<std::uint8_t> low_overhead;
    ASSERT_TRUE(annex_b_to_low_overhead(encoded.payload.data(),
                                        encoded.payload.size(), low_overhead))
        << "could not re-frame the SVT-AV1 access unit from Annex-B to "
           "low-overhead OBUs";
    plugins::EncodedVideoFrame decoder_input = encoded;
    decoder_input.payload =
        nimrtc::core::ByteSpan{low_overhead.data(), low_overhead.size()};

    plugins::VideoFrame decoded;
    ASSERT_EQ(decode_with_retry(decoder.get(), decoder_input, decoded),
              plugins::kOk);

    EXPECT_EQ(decoder->backend_id(), "dav1d");
    EXPECT_FALSE(decoder->is_hardware_accelerated());

    // The geometry comes from the sequence header, not the config.
    EXPECT_EQ(decoded.width(),  kWidth);
    EXPECT_EQ(decoded.height(), kHeight);
    EXPECT_EQ(decoded.info.frame_seq,     1u);
    EXPECT_EQ(decoded.info.capture_ts_us, 123'456);
    EXPECT_EQ(decoded.info.rtp_timestamp, 0x1122'3344u);

    auto decoded_buf = decoded.cpu_buffer();
    ASSERT_NE(decoded_buf, nullptr);
    ASSERT_NE(decoded_buf->plane(0), nullptr);

    // ---- The acceptance criterion: real, non-zero pixels ---------------------
    // The test pattern carries full-range contrast, so the decoded luma
    // cannot be all-zero or a constant grey — that would mean dav1d did
    // not reconstruct a picture from the SVT-AV1 stream.
    const std::uint8_t* base = decoded_buf->plane(0);
    const std::int32_t  stride = decoded_buf->layout().strides[0];
    std::size_t  non_zero = 0;
    std::uint8_t min_val = 0xFF;
    std::uint8_t max_val = 0x00;
    for (std::uint32_t row = 0; row < kHeight; ++row) {
        const std::uint8_t* p = base + static_cast<std::size_t>(row) * stride;
        for (std::uint32_t col = 0; col < kWidth; ++col) {
            const std::uint8_t v = p[col];
            if (v != 0) ++non_zero;
            min_val = std::min(min_val, v);
            max_val = std::max(max_val, v);
        }
    }
    EXPECT_GT(non_zero, static_cast<std::size_t>(kWidth) * kHeight / 2)
        << "decoded luma is (mostly) zero — dav1d did not reconstruct a "
           "real picture from the SVT-AV1 stream";
    EXPECT_GT(static_cast<int>(max_val) - static_cast<int>(min_val), 20)
        << "decoded luma is constant — the decoder produced no "
           "reconstructed picture";

    // ---- Stats ----------------------------------------------------------------
    const plugins::VideoCodecStats dec_stats = decoder->stats();
    EXPECT_EQ(dec_stats.frames_decoded, 1u);
    EXPECT_GT(dec_stats.bytes_decoded, 0u);
    EXPECT_EQ(dec_stats.decode_errors, 0u);

    decoder->close();
    encoder->close();
}

#else

// ---------------------------------------------------------------------------
// Goal 2 — the option-OFF default build.
// ---------------------------------------------------------------------------

TEST(SvtAv1Roundtrip, OptionOffSkipsWithExplicitReason) {
    nimrtc::av1::register_default_video_backends();

    // The plan's B11 acceptance: with the option OFF the plug-in is
    // *absent* from the registry — not "present but unavailable".  The
    // absence is asserted here (it is the registry half of slice Goal 2)
    // and then the test reports an explicit skip for the round trip.
    const plugins::VideoEncoderBackend* enc_be = svt_av1_encoder_backend();
    EXPECT_EQ(enc_be, nullptr)
        << "with NIMRTC_VENDORED_SVT_AV1=OFF the svt_av1 encoder row must "
           "be absent from the registry";

    GTEST_SKIP() << "option off: NIMRTC_VENDORED_SVT_AV1 / "
                    "NIMRTC_PLUGINS_DAV1D are not ON in this build, so the "
                    "SVT-AV1 -> dav1d round-trip is not compiled in";
}

#endif
