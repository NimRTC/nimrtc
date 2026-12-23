/**
 * @file src/modules/video_sink/src/mp4_recorder.cpp
 * @brief The MP4 recording sink and its file reader.
 *
 * The muxer is a small ISO base media file (MP4) writer, written by hand
 * rather than pulled from a library: the container this recorder needs is
 * one video track and one audio track, and the box tree is well-specified
 * structure (ISO/IEC 14496-12).
 *
 * ## Layout
 *
 * @code
 *   ftyp                     the brand ("isom", "iso5", "mp41")
 *   mdat                     the samples, in arrival order
 *   moov                     the index, written at close()
 *     mvhd                   the movie header (millisecond clock)
 *     trak (video)           avc1 / hvc1 + avcC / hvcC
 *     trak (audio)           Opus + dOps
 * @endcode
 *
 * The `mdat` box is streamed: its header carries a 64-bit largesize that
 * `close()` patches with the real payload size.  That is what keeps a long
 * recording off the heap -- only the per-sample *metadata* (size, pts,
 * keyframe flag) is kept, which is a few bytes per frame.
 *
 * ## Why one sample per chunk
 *
 * `stsc` says "one sample per chunk" and `stco`/`co64` lists every
 * sample's offset.  It is a little wasteful (4-8 bytes per sample) but it
 * is exactly the mapping the writer already knows, so the index cannot
 * drift from the data.
 *
 * ## Failure
 *
 * Every stream operation is checked.  A failure freezes the error: the
 * recorder stops accepting samples, but `close()` still patches the sizes
 * and writes the index from what *did* reach the disk -- a recording cut
 * short by a full disk stays a readable file.
 */

#include <nimrtc/video_sink/mp4_recorder.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <memory>
#include <utility>
#include <vector>

#include <nimrtc/plugins/video_sink.hpp>

namespace nimrtc::video_sink {

namespace {

// ---------------------------------------------------------------------------
// A minimal big-endian box writer
// ---------------------------------------------------------------------------

/** Accumulates one box: its type first, then its payload fields. */
class BoxWriter {
public:
    explicit BoxWriter(const char* type) {
        data_.reserve(64);
        fourcc(type);
    }

    BoxWriter& u8(std::uint8_t v) {
        data_.push_back(v);
        return *this;
    }

    BoxWriter& u16(std::uint16_t v) {
        data_.push_back(static_cast<std::uint8_t>(v >> 8));
        data_.push_back(static_cast<std::uint8_t>(v));
        return *this;
    }

    BoxWriter& u24(std::uint32_t v) {
        data_.push_back(static_cast<std::uint8_t>(v >> 16));
        data_.push_back(static_cast<std::uint8_t>(v >> 8));
        data_.push_back(static_cast<std::uint8_t>(v));
        return *this;
    }

    BoxWriter& u32(std::uint32_t v) {
        data_.push_back(static_cast<std::uint8_t>(v >> 24));
        data_.push_back(static_cast<std::uint8_t>(v >> 16));
        data_.push_back(static_cast<std::uint8_t>(v >> 8));
        data_.push_back(static_cast<std::uint8_t>(v));
        return *this;
    }

    BoxWriter& u64(std::uint64_t v) {
        u32(static_cast<std::uint32_t>(v >> 32));
        u32(static_cast<std::uint32_t>(v));
        return *this;
    }

    BoxWriter& i16(std::int16_t v) { return u16(static_cast<std::uint16_t>(v)); }

    BoxWriter& fourcc(const char* t) {
        for (int i = 0; i < 4; ++i) {
            data_.push_back(static_cast<std::uint8_t>(t[i]));
        }
        return *this;
    }

    BoxWriter& zeros(std::size_t n) {
        data_.insert(data_.end(), n, std::uint8_t{0});
        return *this;
    }

    BoxWriter& bytes(const std::uint8_t* p, std::size_t n) {
        if (p != nullptr && n != 0) {
            data_.insert(data_.end(), p, p + n);
        }
        return *this;
    }

    BoxWriter& bytes(const std::vector<std::uint8_t>& v) {
        return bytes(v.data(), v.size());
    }

    /** The version/flags prefix of a full box. */
    BoxWriter& full(std::uint8_t version, std::uint32_t flags = 0) {
        return u8(version).u24(flags);
    }

    /** The complete box: a 32-bit size in front of the accumulated bytes. */
    std::vector<std::uint8_t> finish() const {
        const std::uint32_t size = static_cast<std::uint32_t>(data_.size() + 4);
        std::vector<std::uint8_t> out;
        out.reserve(size);
        out.push_back(static_cast<std::uint8_t>(size >> 24));
        out.push_back(static_cast<std::uint8_t>(size >> 16));
        out.push_back(static_cast<std::uint8_t>(size >> 8));
        out.push_back(static_cast<std::uint8_t>(size));
        out.insert(out.end(), data_.begin(), data_.end());
        return out;
    }

private:
    std::vector<std::uint8_t> data_;
};

/** Wrap a sequence of complete child boxes in a container box. */
std::vector<std::uint8_t> container(const char* type,
                                   const std::vector<std::vector<std::uint8_t>>& children) {
    BoxWriter w(type);
    for (const auto& child : children) {
        w.bytes(child);
    }
    return w.finish();
}

// ---------------------------------------------------------------------------
// NAL unit handling
// ---------------------------------------------------------------------------

/** One NAL unit located inside a sample (borrowed pointer). */
struct NaluRef {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
};

/** True when @p p starts with an Annex B start code. */
bool looks_annex_b(const std::uint8_t* p, std::size_t n) noexcept {
    if (n >= 4 && p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 1) return true;
    if (n >= 3 && p[0] == 0 && p[1] == 0 && p[2] == 1) return true;
    return false;
}

/** The start-code length at @p at, or 0. */
std::size_t start_code_len(const std::uint8_t* p, std::size_t n,
                           std::size_t at) noexcept {
    if (at + 4 <= n && p[at] == 0 && p[at + 1] == 0 && p[at + 2] == 0
        && p[at + 3] == 1) {
        return 4;
    }
    if (at + 3 <= n && p[at] == 0 && p[at + 1] == 0 && p[at + 2] == 1) {
        return 3;
    }
    return 0;
}

/** Split Annex B framing into NAL units. */
std::vector<NaluRef> split_annex_b(const std::uint8_t* p, std::size_t n) {
    std::vector<NaluRef> out;
    std::size_t i = 0;
    while (i < n) {
        const std::size_t sc = start_code_len(p, n, i);
        if (sc == 0) {
            ++i;
            continue;
        }
        const std::size_t begin = i + sc;
        std::size_t end = begin;
        while (end < n && start_code_len(p, n, end) == 0) {
            ++end;
        }
        if (end > begin) {
            out.push_back(NaluRef{p + begin, end - begin});
        }
        i = end;
    }
    return out;
}

/** Split 4-byte length-prefixed framing into NAL units. */
std::vector<NaluRef> split_length_prefixed(const std::uint8_t* p, std::size_t n) {
    std::vector<NaluRef> out;
    std::size_t i = 0;
    while (i + 4 <= n) {
        const std::size_t len = (static_cast<std::size_t>(p[i]) << 24)
                             | (static_cast<std::size_t>(p[i + 1]) << 16)
                             | (static_cast<std::size_t>(p[i + 2]) << 8)
                             | static_cast<std::size_t>(p[i + 3]);
        i += 4;
        if (len == 0 || i + len > n) {
            break;
        }
        out.push_back(NaluRef{p + i, len});
        i += len;
    }
    return out;
}

/** Split a sample, reporting which framing was detected. */
std::vector<NaluRef> split_nalus(const std::uint8_t* p, std::size_t n,
                                Mp4NaluFormat fmt, bool* annex_b) {
    const bool ab = fmt == Mp4NaluFormat::kAnnexB
        || (fmt == Mp4NaluFormat::kAuto && looks_annex_b(p, n));
    if (annex_b != nullptr) {
        *annex_b = ab;
    }
    return ab ? split_annex_b(p, n) : split_length_prefixed(p, n);
}

/** Append @p nalu as a 4-byte length-prefixed record. */
void append_length_prefixed(std::vector<std::uint8_t>& out, const NaluRef& nalu) {
    const auto len = static_cast<std::uint32_t>(nalu.size);
    out.push_back(static_cast<std::uint8_t>(len >> 24));
    out.push_back(static_cast<std::uint8_t>(len >> 16));
    out.push_back(static_cast<std::uint8_t>(len >> 8));
    out.push_back(static_cast<std::uint8_t>(len));
    out.insert(out.end(), nalu.data, nalu.data + nalu.size);
}

/** The H.264 NAL type (the low 5 bits of the header). */
std::uint8_t h264_nalu_type(const NaluRef& n) {
    return n.size == 0 ? 0 : static_cast<std::uint8_t>(n.data[0] & 0x1F);
}

/** The H.265 NAL type ((header >> 1) & 0x3F). */
std::uint8_t h265_nalu_type(const NaluRef& n) {
    return n.size == 0 ? 0 : static_cast<std::uint8_t>((n.data[0] >> 1) & 0x3F);
}

constexpr std::uint8_t kH264Sps = 7;
constexpr std::uint8_t kH264Pps = 8;
constexpr std::uint8_t kH265Vps = 32;
constexpr std::uint8_t kH265Sps = 33;
constexpr std::uint8_t kH265Pps = 34;

/** An owned copy of a NAL unit: the parameter sets must outlive the
 *  keyframe buffer the caller handed us. */
using OwnedNalu = std::vector<std::uint8_t>;

OwnedNalu own(const NaluRef& n) {
    return n.size == 0 ? OwnedNalu{}
                       : OwnedNalu(n.data, n.data + n.size);
}

/** Microseconds into @p timescale ticks. */
std::int64_t us_to_ticks(std::int64_t us, std::uint32_t timescale) noexcept {
    return (us * static_cast<std::int64_t>(timescale)) / 1000000;
}

/** @p ticks on @p timescale into microseconds. */
std::int64_t ticks_to_us(std::int64_t ticks, std::uint32_t timescale) noexcept {
    return timescale == 0 ? 0
                         : (ticks * 1000000) / static_cast<std::int64_t>(timescale);
}

/** One recorded sample's metadata (its payload is already in the file). */
struct SampleEntry {
    std::uint32_t size = 0;
    std::int64_t pts_ticks = 0;
    bool keyframe = false;
};

}  // namespace

// ---------------------------------------------------------------------------
// Mp4Recorder::Impl
// ---------------------------------------------------------------------------

class Mp4Recorder::Impl {
public:
    explicit Impl(Mp4RecorderConfig cfg) : cfg_(std::move(cfg)) {}
    ~Impl() { (void)close(); }

    // ---- lifecycle --------------------------------------------------------

    plugins::Status open() noexcept {
        if (file_.is_open()) {
            return plugins::kErrClosed;
        }
        if (cfg_.path.empty()) {
            return plugins::kErrInvalidParam;
        }
        // `in | out` keeps the stream readable so the mdat size can be
        // patched in place at close(); trunc empties an old recording.
        file_.open(cfg_.path, std::ios::binary | std::ios::in | std::ios::out
                              | std::ios::trunc);
        if (!file_.is_open()) {
            // Distinguish "the path cannot be created" from "the path
            // exists but is not writable" -- on Windows a read-only file
            // fails this way, and a full disk reports it at write time.
            std::ofstream probe(cfg_.path, std::ios::binary | std::ios::app);
            return probe.is_open() ? plugins::kErrPermissionDenied
                                   : plugins::kErrInvalidParam;
        }

        write_raw(ftyp_box());

        // mdat: a 64-bit largesize header with the payload size patched
        // at close().
        mdat_header_pos_ = position();
        write_u32(1);  // size == 1 means "largesize follows"
        write_fourcc("mdat");
        write_u64(16); // placeholder: header only
        mdat_payload_offset_ = position();
        return error_;
    }

    plugins::Status close() noexcept {
        if (!file_.is_open()) {
            return error_;
        }
        // Patch the mdat size from the payload that actually reached the
        // disk -- also after a write error, so the box tree stays
        // consistent and the surviving samples remain readable.
        //
        // A failed sample write leaves the stream's failbit set, and *every*
        // later operation on a failed stream is a silent no-op -- including
        // the seekp/writes below.  Without this clear() a full disk would
        // produce a file with no index at all, which is exactly the outcome
        // this class promises not to have.  The sample-write error is kept
        // aside so it is still the one reported when finalising succeeds.
        const plugins::Status sample_error = error_;
        file_.clear();
        error_ = plugins::kOk;  // write_raw() refuses while an error is frozen
        // The mdat size is the payload that was actually recorded, and the
        // index is written exactly where that payload ends.  A failed write
        // may have put bytes on the disk that the accounting never saw, but
        // writing the index at the accounted position overwrites them, so
        // the box tree is consistent by construction: mdat ends where moov
        // begins.  (Reading the stream's end position instead would trust a
        // number the failed stream cannot report reliably.)
        //
        // Every seekp() below flushes first: seeking discards the stream's
        // pending output buffer, so without the flush the header patch (or
        // the index) would be silently dropped -- the exact failure this
        // method is meant to survive.
        const std::uint64_t mdat_size = 16 + mdat_payload_;
        file_.flush();
        file_.seekp(static_cast<std::streamoff>(mdat_header_pos_));
        write_u32(1);
        write_fourcc("mdat");
        write_u64(mdat_size);
        file_.flush();
        file_.seekp(static_cast<std::streamoff>(mdat_payload_offset_ + mdat_payload_));
        write_raw(moov_box());
        file_.flush();
        const bool finalised = static_cast<bool>(file_);
        file_.close();
        const plugins::Status index_error = error_;
        error_ = sample_error != plugins::kOk ? sample_error : index_error;
        if (!finalised) {
            // The index itself could not be written: the file is not a
            // playable recording, whatever happened to the samples.  This
            // is reported with its own code so a caller can tell it apart
            // from "some samples were lost" (kErrHardwareError).
            return plugins::kErrInternal;
        }
        // The first real failure wins: a sample that never reached the disk
        // is what the caller lost, and an error while patching the header or
        // writing the index after it is only the consequence.
        return error_;
    }

    [[nodiscard]] bool is_open() const noexcept { return file_.is_open(); }
    [[nodiscard]] Mp4RecorderConfig config() const noexcept { return cfg_; }
    [[nodiscard]] plugins::Status last_error() const noexcept { return error_; }
    [[nodiscard]] std::uint64_t video_samples() const noexcept {
        return video_.size();
    }
    [[nodiscard]] std::uint64_t audio_samples() const noexcept {
        return audio_.size();
    }
    [[nodiscard]] std::uint64_t bytes_written() const noexcept {
        return bytes_written_;
    }

    // ---- samples ----------------------------------------------------------

    plugins::Status write_video(const std::uint8_t* data, std::size_t size,
                                std::int64_t pts_us, bool keyframe,
                                Mp4VideoCodec codec) noexcept {
        if (!file_.is_open()) {
            return plugins::kErrClosed;
        }
        if (error_ != plugins::kOk) {
            return error_;
        }
        if (data == nullptr || size == 0) {
            return plugins::kErrInvalidParam;
        }
        video_codec_ = codec;

        bool annex_b = false;
        const std::vector<NaluRef> nalus =
            split_nalus(data, size, cfg_.nalu_format, &annex_b);
        if (nalus.empty()) {
            return plugins::kErrCorrupt;
        }

        // The parameter sets are lifted out of the first keyframe: they are
        // what the sample description (avcC / hvcC) is built from.  They
        // are *copied*, because the caller's buffer is only borrowed.
        if (keyframe && !have_params_) {
            for (const NaluRef& n : nalus) {
                if (codec == Mp4VideoCodec::kH264) {
                    const std::uint8_t type = h264_nalu_type(n);
                    if (type == kH264Sps) sps_ = own(n);
                    if (type == kH264Pps) pps_ = own(n);
                } else {
                    const std::uint8_t type = h265_nalu_type(n);
                    if (type == kH265Vps) vps_ = own(n);
                    if (type == kH265Sps) sps_ = own(n);
                    if (type == kH265Pps) pps_ = own(n);
                }
            }
            have_params_ = !sps_.empty() && !pps_.empty();
        }

        // MP4 stores length-prefixed NAL units: normalise the sample.
        std::vector<std::uint8_t> normalised;
        if (annex_b) {
            normalised.reserve(size);
            for (const NaluRef& n : nalus) {
                append_length_prefixed(normalised, n);
            }
        }
        const std::uint8_t* payload = annex_b ? normalised.data() : data;
        const std::size_t payload_size = annex_b ? normalised.size() : size;

        write_mdat(payload, payload_size);
        if (error_ != plugins::kOk) {
            return error_;
        }
        SampleEntry e;
        e.size = static_cast<std::uint32_t>(payload_size);
        e.pts_ticks = us_to_ticks(pts_us, cfg_.video_timescale);
        e.keyframe = keyframe;
        video_.push_back(e);
        return plugins::kOk;
    }

    plugins::Status write_audio(const std::uint8_t* data, std::size_t size,
                                std::int64_t pts_us, std::uint32_t sample_rate,
                                std::uint8_t channels) noexcept {
        if (!file_.is_open()) {
            return plugins::kErrClosed;
        }
        if (error_ != plugins::kOk) {
            return error_;
        }
        if (data == nullptr || size == 0) {
            return plugins::kErrInvalidParam;
        }
        audio_sample_rate_ = sample_rate == 0 ? cfg_.audio_timescale : sample_rate;
        audio_channels_ = channels == 0 ? 2 : channels;

        write_mdat(data, size);
        if (error_ != plugins::kOk) {
            return error_;
        }
        SampleEntry e;
        e.size = static_cast<std::uint32_t>(size);
        e.pts_ticks = us_to_ticks(pts_us, cfg_.audio_timescale);
        e.keyframe = true;  // every Opus packet is decodable on its own
        audio_.push_back(e);
        return plugins::kOk;
    }

private:
    // ---- stream helpers ---------------------------------------------------

    std::uint64_t position() {
        return static_cast<std::uint64_t>(file_.tellp());
    }

    void write_u32(std::uint32_t v) {
        const std::array<std::uint8_t, 4> b {
            static_cast<std::uint8_t>(v >> 24), static_cast<std::uint8_t>(v >> 16),
            static_cast<std::uint8_t>(v >> 8), static_cast<std::uint8_t>(v)};
        write_raw(b.data(), b.size());
    }

    void write_u64(std::uint64_t v) {
        write_u32(static_cast<std::uint32_t>(v >> 32));
        write_u32(static_cast<std::uint32_t>(v));
    }

    void write_fourcc(const char* t) {
        write_raw(reinterpret_cast<const std::uint8_t*>(t), 4);
    }

    /** Stream bytes without touching the mdat accounting. */
    void write_raw(const std::vector<std::uint8_t>& v) {
        write_raw(v.data(), v.size());
    }

    void write_raw(const std::uint8_t* p, std::size_t n) {
        if (error_ != plugins::kOk || n == 0) {
            return;
        }
        file_.write(reinterpret_cast<const char*>(p),
                    static_cast<std::streamsize>(n));
        if (!file_) {
            // A full disk lands here.  Freeze the error: the caller is told
            // once and the recording stops growing.
            error_ = plugins::kErrHardwareError;
            return;
        }
        bytes_written_ += n;
    }

    /** Stream sample bytes and account them to the mdat payload. */
    void write_mdat(const std::uint8_t* p, std::size_t n) {
        write_raw(p, n);
        if (error_ == plugins::kOk) {
            mdat_payload_ += n;
        }
    }

    // ---- boxes ------------------------------------------------------------

    std::vector<std::uint8_t> ftyp_box() const {
        BoxWriter w("ftyp");
        w.fourcc("isom");
        w.u32(0x200);
        w.fourcc("isom");
        w.fourcc("iso5");
        w.fourcc("mp41");
        return w.finish();
    }

    std::vector<std::uint8_t> video_sample_entry() const {
        const bool h264 = video_codec_ == Mp4VideoCodec::kH264;
        BoxWriter w(h264 ? "avc1" : "hvc1");

        // SampleEntry
        w.zeros(6).u16(1);  // reserved, data_reference_index
        // VisualSampleEntry
        w.u16(0);          // pre_defined
        w.u16(0);          // reserved
        w.zeros(12);       // pre_defined[3]
        w.u16(static_cast<std::uint16_t>(cfg_.width == 0 ? 1 : cfg_.width));
        w.u16(static_cast<std::uint16_t>(cfg_.height == 0 ? 1 : cfg_.height));
        w.u32(0x00480000); // horizresolution, 72 dpi
        w.u32(0x00480000); // vertresolution, 72 dpi
        w.u32(0);          // reserved
        w.u16(1);          // frame_count
        w.zeros(32);       // compressorname
        w.u16(0x0018);     // depth
        w.i16(-1);         // pre_defined

        w.bytes(h264 ? avcC_box() : hvcC_box());

        // pasp: square pixels -- the only aspect ratio a recorder can
        // honestly claim when it does not know the capture's.
        BoxWriter pasp("pasp");
        pasp.u32(1).u32(1);
        w.bytes(pasp.finish());

        return w.finish();
    }

    std::vector<std::uint8_t> avcC_box() const {
        BoxWriter w("avcC");
        w.u8(1);  // configurationVersion
        // profile / compatibility / level, from the SPS's bytes 1..3.
        if (sps_.size() >= 4) {
            w.u8(sps_[1]).u8(sps_[2]).u8(sps_[3]);
        } else {
            w.u8(0x42).u8(0x00).u8(0x1F);
        }
        w.u8(0xFC | 3);  // lengthSizeMinusOne = 3 (4-byte lengths)
        w.u8(0xE0 | 1);  // numOfSequenceParameterSets = 1
        w.u16(static_cast<std::uint16_t>(sps_.size()));
        w.bytes(sps_);
        w.u8(1);  // numOfPictureParameterSets
        w.u16(static_cast<std::uint16_t>(pps_.size()));
        w.bytes(pps_);
        return w.finish();
    }

    std::vector<std::uint8_t> hvcC_box() const {
        BoxWriter w("hvcC");
        w.u8(1);  // configurationVersion

        std::uint8_t profile_space = 0;
        std::uint8_t tier = 0;
        std::uint8_t profile_idc = 1;
        std::uint8_t compat = 0;
        std::uint8_t level = 0;
        if (sps_.size() >= 4) {
            profile_space = static_cast<std::uint8_t>((sps_[1] >> 6) & 0x03);
            tier = static_cast<std::uint8_t>((sps_[1] >> 5) & 0x01);
            profile_idc = static_cast<std::uint8_t>(sps_[1] & 0x1F);
            compat = sps_[2];
            level = sps_[3];
        }
        w.u8(static_cast<std::uint8_t>((profile_space << 6) | (tier << 5)
                                       | profile_idc));
        w.u32(static_cast<std::uint32_t>(compat) << 24);
        w.zeros(6);     // constraint flags
        w.u8(level);
        w.u16(0xF000);  // min_spatial_segmentation_idc (reserved bits set)
        w.u8(0xFC);     // parallelismType (reserved bits set)
        w.u8(0xFC | 1); // chromaFormat = 4:2:0
        w.u8(0xF8 | 0); // bitDepthLumaMinus8
        w.u8(0xF8 | 0); // bitDepthChromaMinus8
        w.u16(0);       // avgFrameRate
        // constantFrameRate=0, numTemporalLayers=1, temporalIdNested=1,
        // lengthSizeMinusOne=3.
        w.u8(0x03);

        std::vector<std::pair<std::uint8_t, const OwnedNalu*>> arrays {
            {kH265Vps, &vps_}, {kH265Sps, &sps_}, {kH265Pps, &pps_}};
        std::uint8_t present = 0;
        for (const auto& [type, nalu] : arrays) {
            if (!nalu->empty()) {
                ++present;
            }
        }
        w.u8(present);
        for (const auto& [type, nalu] : arrays) {
            if (nalu->empty()) {
                continue;
            }
            w.u8(static_cast<std::uint8_t>(0x80 | type));  // array_completeness
            w.u16(1);                                     // numNalus
            w.u16(static_cast<std::uint16_t>(nalu->size()));
            w.bytes(*nalu);
        }
        return w.finish();
    }

    std::vector<std::uint8_t> audio_sample_entry() const {
        BoxWriter w("Opus");
        w.zeros(6).u16(1);  // reserved, data_reference_index
        // AudioSampleEntry
        w.zeros(8);        // reserved
        w.u16(static_cast<std::uint16_t>(audio_channels_));  // channelcount
        w.u16(16);         // samplesize
        w.u16(0);          // pre_defined
        w.u16(0);          // reserved
        w.u32(audio_sample_rate_ << 16);  // samplerate, 16.16 fixed point

        // dOps: the Opus decoder configuration.
        BoxWriter ops("dOps");
        ops.u8(0);     // Version
        ops.u8(static_cast<std::uint8_t>(audio_channels_));
        ops.u16(312);  // PreSkip: the decoder delay at 48 kHz
        ops.u32(audio_sample_rate_);
        ops.i16(0);    // OutputGain
        ops.u8(0);     // ChannelMappingFamily
        w.bytes(ops.finish());
        return w.finish();
    }

    /** The sample table of one track. */
    std::vector<std::uint8_t> stbl_box(const std::vector<SampleEntry>& samples,
                                      const std::vector<std::uint8_t>& entry,
                                      std::uint64_t first_sample_offset) const {
        std::vector<std::vector<std::uint8_t>> kids;

        // stsd
        {
            BoxWriter w("stsd");
            w.full(0);
            w.u32(1);
            w.bytes(entry);
            kids.push_back(w.finish());
        }

        // stts: run-length encoded (count, delta) pairs.
        {
            BoxWriter w("stts");
            w.full(0);
            std::vector<std::pair<std::uint32_t, std::uint32_t>> runs;
            for (std::size_t i = 0; i < samples.size(); ++i) {
                // The last sample has no successor: it repeats the
                // preceding delta (a duration is needed for the track
                // length to be right).
                std::int64_t delta = 0;
                if (i + 1 < samples.size()) {
                    delta = samples[i + 1].pts_ticks - samples[i].pts_ticks;
                } else if (i > 0) {
                    delta = samples[i].pts_ticks - samples[i - 1].pts_ticks;
                }
                const auto d = static_cast<std::uint32_t>(delta > 0 ? delta : 0);
                if (!runs.empty() && runs.back().second == d) {
                    ++runs.back().first;
                } else {
                    runs.emplace_back(1, d);
                }
            }
            w.u32(static_cast<std::uint32_t>(runs.size()));
            for (const auto& [count, delta] : runs) {
                w.u32(count);
                w.u32(delta);
            }
            kids.push_back(w.finish());
        }

        // stss: the sync samples (omitted when every sample is one).
        {
            const bool all_sync = std::all_of(
                samples.begin(), samples.end(),
                [](const SampleEntry& e) { return e.keyframe; });
            std::vector<std::uint32_t> indices;
            for (std::size_t i = 0; i < samples.size(); ++i) {
                if (samples[i].keyframe) {
                    indices.push_back(static_cast<std::uint32_t>(i + 1));
                }
            }
            if (!all_sync && !indices.empty()) {
                BoxWriter w("stss");
                w.full(0);
                w.u32(static_cast<std::uint32_t>(indices.size()));
                for (const std::uint32_t idx : indices) {
                    w.u32(idx);
                }
                kids.push_back(w.finish());
            }
        }

        // stsc: one sample per chunk.
        {
            BoxWriter w("stsc");
            w.full(0);
            w.u32(1);
            w.u32(1);  // first_chunk
            w.u32(1);  // samples_per_chunk
            w.u32(1);  // sample_description_index
            kids.push_back(w.finish());
        }

        // stsz
        {
            BoxWriter w("stsz");
            w.full(0);
            w.u32(0);  // a per-sample size table follows
            w.u32(static_cast<std::uint32_t>(samples.size()));
            for (const SampleEntry& e : samples) {
                w.u32(e.size);
            }
            kids.push_back(w.finish());
        }

        // stco / co64: every sample's absolute offset.
        {
            std::vector<std::uint64_t> offsets;
            offsets.reserve(samples.size());
            std::uint64_t at = first_sample_offset;
            for (const SampleEntry& e : samples) {
                offsets.push_back(at);
                at += e.size;
            }
            const bool wide = !offsets.empty() && offsets.back() > 0xFFFFFFFFull;
            BoxWriter w(wide ? "co64" : "stco");
            w.full(0);
            w.u32(static_cast<std::uint32_t>(offsets.size()));
            for (const std::uint64_t off : offsets) {
                if (wide) {
                    w.u64(off);
                } else {
                    w.u32(static_cast<std::uint32_t>(off));
                }
            }
            kids.push_back(w.finish());
        }

        return container("stbl", kids);
    }

    /** One track: tkhd + mdia(mdhd, hdlr, minf(header, dinf, stbl)). */
    std::vector<std::uint8_t> trak_box(bool video, std::uint32_t track_id,
                                      std::uint32_t timescale,
                                      std::uint64_t duration_ticks,
                                      const std::vector<std::uint8_t>& stbl) const {
        std::vector<std::uint8_t> tkhd;
        {
            BoxWriter w("tkhd");
            w.full(0, 3);  // enabled + in movie
            w.u32(0);      // creation_time
            w.u32(0);      // modification_time
            w.u32(track_id);
            w.u32(0);      // reserved
            w.u32(static_cast<std::uint32_t>(duration_ticks));
            w.zeros(8);    // reserved
            w.u16(0);      // layer
            w.u16(0);      // alternate_group
            w.u16(video ? 0 : 0x0100);  // volume: 1.0 for audio
            w.u16(0);      // reserved
            // unity matrix
            w.u32(0x00010000).u32(0).u32(0);
            w.u32(0).u32(0x00010000).u32(0);
            w.u32(0).u32(0).u32(0x40000000);
            w.u32((video ? (cfg_.width == 0 ? 1 : cfg_.width) : 0) << 16);
            w.u32((video ? (cfg_.height == 0 ? 1 : cfg_.height) : 0) << 16);
            tkhd = w.finish();
        }

        std::vector<std::uint8_t> mdhd;
        {
            BoxWriter w("mdhd");
            w.full(0);
            w.u32(0);  // creation_time
            w.u32(0);  // modification_time
            w.u32(timescale);
            w.u32(static_cast<std::uint32_t>(duration_ticks));
            w.u16(0x55C4);  // language: "und"
            w.u16(0);
            mdhd = w.finish();
        }

        std::vector<std::uint8_t> hdlr;
        {
            BoxWriter w("hdlr");
            w.full(0);
            w.u32(0);  // pre_defined
            w.fourcc(video ? "vide" : "soun");
            w.zeros(12);
            const char* name = video ? "VideoHandler" : "SoundHandler";
            w.bytes(reinterpret_cast<const std::uint8_t*>(name),
                    std::strlen(name) + 1);
            hdlr = w.finish();
        }

        std::vector<std::uint8_t> media_header;
        if (video) {
            BoxWriter w("vmhd");
            w.full(0, 1);
            w.u16(0).u16(0).u16(0).u16(0);
            media_header = w.finish();
        } else {
            BoxWriter w("smhd");
            w.full(0);
            w.u16(0).u16(0);
            media_header = w.finish();
        }

        std::vector<std::uint8_t> dinf;
        {
            BoxWriter url("url ");
            url.full(0, 1);  // flags=1: the media is in this file
            BoxWriter dref("dref");
            dref.full(0);
            dref.u32(1);
            dref.bytes(url.finish());
            dinf = container("dinf", {dref.finish()});
        }

        const std::vector<std::uint8_t> minf =
            container("minf", {media_header, dinf, stbl});
        const std::vector<std::uint8_t> mdia =
            container("mdia", {mdhd, hdlr, minf});
        return container("trak", {tkhd, mdia});
    }

    std::vector<std::uint8_t> moov_box() const {
        // Each track's duration is the last sample's pts plus one delta,
        // in its own timescale.
        auto track_duration = [](const std::vector<SampleEntry>& s) {
            if (s.empty()) {
                return std::uint64_t{0};
            }
            const std::int64_t last = s.back().pts_ticks;
            const std::int64_t delta = s.size() > 1
                ? s.back().pts_ticks - s[s.size() - 2].pts_ticks : 0;
            return static_cast<std::uint64_t>(last + (delta > 0 ? delta : 0));
        };
        const std::uint64_t video_dur = track_duration(video_);
        const std::uint64_t audio_dur = track_duration(audio_);

        // The movie clock is milliseconds; mvhd's duration is the longest
        // track converted into it.
        constexpr std::uint32_t kMovieTimescale = 1000;
        const std::int64_t video_us = ticks_to_us(
            static_cast<std::int64_t>(video_dur), cfg_.video_timescale);
        const std::int64_t audio_us = ticks_to_us(
            static_cast<std::int64_t>(audio_dur), cfg_.audio_timescale);
        const auto movie_duration = static_cast<std::uint32_t>(
            std::max(video_us, audio_us) * kMovieTimescale / 1000000);

        std::vector<std::vector<std::uint8_t>> kids;

        // mvhd
        {
            BoxWriter w("mvhd");
            w.full(0);
            w.u32(0);  // creation_time
            w.u32(0);  // modification_time
            w.u32(kMovieTimescale);
            w.u32(movie_duration);
            w.u32(0x00010000);  // rate 1.0
            w.u16(0x0100);      // volume 1.0
            w.u16(0);           // reserved
            w.zeros(8);         // reserved
            w.u32(0x00010000).u32(0).u32(0);
            w.u32(0).u32(0x00010000).u32(0);
            w.u32(0).u32(0).u32(0x40000000);
            w.zeros(24);        // pre_defined
            w.u32(video_.empty() ? 0 : 1);
            w.u32(audio_.empty() ? 0 : (video_.empty() ? 1 : 2));
            kids.push_back(w.finish());
        }

        // The offsets are absolute, so each track starts where the samples
        // before it ended.
        std::uint64_t offset = mdat_payload_offset_;
        std::uint32_t next_track_id = 1;
        if (!video_.empty()) {
            kids.push_back(trak_box(true, next_track_id++, cfg_.video_timescale,
                                    video_dur,
                                    stbl_box(video_, video_sample_entry(), offset)));
            for (const SampleEntry& e : video_) {
                offset += e.size;
            }
        }
        if (!audio_.empty()) {
            kids.push_back(trak_box(false, next_track_id++, cfg_.audio_timescale,
                                    audio_dur,
                                    stbl_box(audio_, audio_sample_entry(), offset)));
        }

        return container("moov", kids);
    }

    // ---- state ------------------------------------------------------------

    Mp4RecorderConfig cfg_;
    std::fstream file_;
    plugins::Status error_ = plugins::kOk;

    // The mdat placeholder.
    std::uint64_t mdat_header_pos_ = 0;
    std::uint64_t mdat_payload_offset_ = 0;
    std::uint64_t mdat_payload_ = 0;
    std::uint64_t bytes_written_ = 0;

    // Samples.
    std::vector<SampleEntry> video_;
    std::vector<SampleEntry> audio_;
    Mp4VideoCodec video_codec_ = Mp4VideoCodec::kH264;

    // Parameter sets, owned copies of the first keyframe's NAL units.
    OwnedNalu vps_;
    OwnedNalu sps_;
    OwnedNalu pps_;
    bool have_params_ = false;

    // Audio.
    std::uint32_t audio_sample_rate_ = 48000;
    std::uint8_t audio_channels_ = 2;
};

// ---------------------------------------------------------------------------
// Mp4Recorder
// ---------------------------------------------------------------------------

Mp4Recorder::Mp4Recorder(Mp4RecorderConfig cfg) noexcept
    : impl_(std::make_unique<Impl>(std::move(cfg))) {}

Mp4Recorder::~Mp4Recorder() = default;

plugins::Status Mp4Recorder::open() noexcept { return impl_->open(); }
plugins::Status Mp4Recorder::close() noexcept { return impl_->close(); }
bool Mp4Recorder::is_open() const noexcept { return impl_->is_open(); }
Mp4RecorderConfig Mp4Recorder::config() const noexcept { return impl_->config(); }
plugins::Status Mp4Recorder::last_error() const noexcept {
    return impl_->last_error();
}
std::uint64_t Mp4Recorder::video_samples() const noexcept {
    return impl_->video_samples();
}
std::uint64_t Mp4Recorder::audio_samples() const noexcept {
    return impl_->audio_samples();
}
std::uint64_t Mp4Recorder::bytes_written() const noexcept {
    return impl_->bytes_written();
}

plugins::Status Mp4Recorder::write_video(const std::uint8_t* data,
                                        std::size_t size,
                                        std::int64_t pts_us,
                                        bool keyframe,
                                        Mp4VideoCodec codec) noexcept {
    return impl_->write_video(data, size, pts_us, keyframe, codec);
}

plugins::Status Mp4Recorder::write_audio_opus(const std::uint8_t* data,
                                             std::size_t size,
                                             std::int64_t pts_us,
                                             std::uint32_t sample_rate,
                                             std::uint8_t channels) noexcept {
    return impl_->write_audio(data, size, pts_us, sample_rate, channels);
}

// ---------------------------------------------------------------------------
// Read-back
// ---------------------------------------------------------------------------

namespace {

/** A cursor over the file bytes that walks the box tree. */
class BoxReader {
public:
    explicit BoxReader(const std::vector<std::uint8_t>& data) : data_(data) {}

    struct Box {
        std::string type;
        std::size_t payload = 0;  // offset of the payload
        std::size_t size = 0;     // whole box size, header included
    };

    /** Read the box at @p at.  false when the bytes do not hold one. */
    bool read(std::size_t at, Box& out) const {
        if (at + 8 > data_.size()) {
            return false;
        }
        std::uint64_t size = be32(at);
        const std::string type = fourcc(at + 4);
        std::size_t header = 8;
        if (size == 1) {
            if (at + 16 > data_.size()) {
                return false;
            }
            size = (static_cast<std::uint64_t>(be32(at + 8)) << 32) | be32(at + 12);
            header = 16;
        } else if (size == 0) {
            size = data_.size() - at;
        }
        if (size < header || at + size > data_.size()) {
            return false;
        }
        out.type = type;
        out.payload = at + header;
        out.size = static_cast<std::size_t>(size);
        return true;
    }

    std::uint32_t be32(std::size_t at) const {
        return (static_cast<std::uint32_t>(data_[at]) << 24)
             | (static_cast<std::uint32_t>(data_[at + 1]) << 16)
             | (static_cast<std::uint32_t>(data_[at + 2]) << 8)
             | static_cast<std::uint32_t>(data_[at + 3]);
    }

    std::uint64_t be64(std::size_t at) const {
        return (static_cast<std::uint64_t>(be32(at)) << 32) | be32(at + 4);
    }

    std::string fourcc(std::size_t at) const {
        return std::string(reinterpret_cast<const char*>(data_.data() + at), 4);
    }

    std::size_t size() const { return data_.size(); }

private:
    const std::vector<std::uint8_t>& data_;
};

/** Collect the child boxes in [begin, end). */
std::vector<BoxReader::Box> children(const BoxReader& r, std::size_t begin,
                                    std::size_t end) {
    std::vector<BoxReader::Box> out;
    std::size_t at = begin;
    while (at < end) {
        BoxReader::Box b;
        if (!r.read(at, b)) {
            break;
        }
        out.push_back(b);
        at += b.size;
    }
    return out;
}

/** The first child of @p parent with @p type, or nullptr. */
const BoxReader::Box* find(const std::vector<BoxReader::Box>& kids,
                           const char* type) {
    for (const auto& b : kids) {
        if (b.type == type) {
            return &b;
        }
    }
    return nullptr;
}

/** Read one track's sample summary out of its `trak`. */
bool read_track(const BoxReader& r, const BoxReader::Box& trak,
                Mp4TrackSummary& out, std::string& handler) {
    const auto trak_kids = children(r, trak.payload, trak.payload + trak.size - 8);
    const BoxReader::Box* mdia = find(trak_kids, "mdia");
    if (mdia == nullptr) {
        return false;
    }
    const auto mdia_kids = children(r, mdia->payload, mdia->payload + mdia->size - 8);
    const BoxReader::Box* mdhd = find(mdia_kids, "mdhd");
    const BoxReader::Box* hdlr = find(mdia_kids, "hdlr");
    const BoxReader::Box* minf = find(mdia_kids, "minf");
    if (mdhd == nullptr || hdlr == nullptr || minf == nullptr) {
        return false;
    }

    // mdhd: version 0 has 32-bit times after the version/flags.
    const std::uint8_t version = r.be32(mdhd->payload) >> 24;
    out.timescale = version == 1 ? r.be32(mdhd->payload + 20)
                                : r.be32(mdhd->payload + 12);

    handler = r.fourcc(hdlr->payload + 8);  // handler_type

    const auto minf_kids = children(r, minf->payload, minf->payload + minf->size - 8);
    const BoxReader::Box* stbl = find(minf_kids, "stbl");
    if (stbl == nullptr) {
        return false;
    }
    const auto stbl_kids = children(r, stbl->payload, stbl->payload + stbl->size - 8);

    // stsz: the sample count, and the per-sample sizes.
    const BoxReader::Box* stsz = find(stbl_kids, "stsz");
    if (stsz == nullptr) {
        return false;
    }
    const std::uint32_t uniform = r.be32(stsz->payload + 4);
    const std::uint32_t count = r.be32(stsz->payload + 8);
    out.sample_count = count;
    (void)uniform;

    // stts: decode the run-length table into per-sample deltas.
    std::vector<std::int64_t> deltas;
    deltas.reserve(count);
    if (const BoxReader::Box* stts = find(stbl_kids, "stts")) {
        const std::uint32_t entries = r.be32(stts->payload + 4);
        std::size_t at = stts->payload + 8;
        for (std::uint32_t i = 0; i < entries && at + 8 <= stts->payload + stts->size;
             ++i, at += 8) {
            const std::uint32_t n = r.be32(at);
            const std::uint32_t delta = r.be32(at + 4);
            for (std::uint32_t k = 0; k < n && deltas.size() < count; ++k) {
                deltas.push_back(delta);
            }
        }
    }

    // The presentation times accumulate the deltas from zero (the
    // recorder writes no `ctts`, so decode and presentation order match).
    out.pts_us.clear();
    out.pts_us.reserve(count);
    std::int64_t at_ticks = 0;
    for (std::size_t i = 0; i < count; ++i) {
        out.pts_us.push_back(ticks_to_us(at_ticks, out.timescale));
        at_ticks += i < deltas.size() ? deltas[i] : 0;
    }
    return true;
}

}  // namespace

std::optional<Mp4FileSummary> read_mp4_summary(const std::string& path) noexcept {
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        return std::nullopt;
    }
    std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(file)),
                                  std::istreambuf_iterator<char>());
    if (data.empty()) {
        return std::nullopt;
    }

    BoxReader r(data);
    BoxReader::Box ftyp;
    if (!r.read(0, ftyp) || ftyp.type != "ftyp") {
        return std::nullopt;
    }

    const auto top = children(r, 0, data.size());
    const BoxReader::Box* moov = find(top, "moov");
    if (moov == nullptr) {
        return std::nullopt;
    }

    Mp4FileSummary summary;
    const auto moov_kids =
        children(r, moov->payload, moov->payload + moov->size - 8);
    for (const auto& kid : moov_kids) {
        if (kid.type != "trak") {
            continue;
        }
        Mp4TrackSummary track;
        std::string handler;
        if (!read_track(r, kid, track, handler)) {
            continue;
        }
        if (handler == "vide") {
            summary.has_video = true;
            summary.video = std::move(track);
        } else if (handler == "soun") {
            summary.has_audio = true;
            summary.audio = std::move(track);
        }
    }
    return summary;
}

// ---------------------------------------------------------------------------
// Mp4RecorderSink
// ---------------------------------------------------------------------------

Mp4RecorderSink::Mp4RecorderSink(Mp4RecorderConfig cfg) noexcept
    : cfg_(std::move(cfg)),
      recorder_(std::make_unique<Mp4Recorder>(cfg_)) {
    // The generic sink configuration's only string field is the label; a
    // host that reads the sink back through it sees the output path.
    sink_cfg_.label = cfg_.path;
}

Mp4RecorderSink::~Mp4RecorderSink() = default;

const char* Mp4RecorderSink::name() const noexcept {
    return "nimrtc::video_sink::Mp4RecorderSink";
}

plugins::Status Mp4RecorderSink::open() noexcept {
    return recorder_->open();
}

void Mp4RecorderSink::close() noexcept {
    (void)recorder_->close();
}

plugins::Status Mp4RecorderSink::render(
    const plugins::VideoSourceFrame& /*frame*/) noexcept {
    // A decoded picture cannot be stored by a recorder that keeps the
    // encoder's bitstream: re-encoding is not this sink's job.
    ++render_errors_;
    return plugins::kErrUnsupported;
}

plugins::VideoSinkStats Mp4RecorderSink::stats() const noexcept {
    plugins::VideoSinkStats s;
    s.frames_rendered = recorder_->video_samples()
                      + recorder_->audio_samples();
    s.render_errors = render_errors_;
    return s;
}

plugins::VideoSinkConfig Mp4RecorderSink::config() const noexcept {
    return sink_cfg_;
}

plugins::Status Mp4RecorderSink::set_config(plugins::VideoSinkConfig cfg) noexcept {
    sink_cfg_ = std::move(cfg);
    return plugins::kOk;
}

Mp4Recorder* Mp4RecorderSink::recorder() noexcept {
    return recorder_.get();
}

// ---------------------------------------------------------------------------
// Factories
// ---------------------------------------------------------------------------

std::unique_ptr<plugins::IVideoSink>
create_mp4_recorder_sink(Mp4RecorderConfig cfg) noexcept {
    return std::make_unique<Mp4RecorderSink>(std::move(cfg));
}

std::string_view Mp4RecorderPluginFactory::id() const noexcept {
    return "mp4-recorder";
}

std::string_view Mp4RecorderPluginFactory::display_name() const noexcept {
    return "MP4 file recorder (H.264/H.265 + Opus; incident evidence)";
}

plugins::IVideoSink*
Mp4RecorderPluginFactory::create(plugins::VideoSinkConfig cfg) const {
    // The generic sink configuration has one string field, so the label is
    // the output path.  A host that needs the full configuration builds the
    // sink directly through create_mp4_recorder_sink().
    Mp4RecorderConfig rc;
    rc.path = std::string(cfg.label);
    rc.width = cfg.width;
    rc.height = cfg.height;
    return new Mp4RecorderSink(std::move(rc));
}

} // namespace nimrtc::video_sink
