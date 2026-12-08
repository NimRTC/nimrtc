/**
 * @file src/modules/rtp/src/builder.cpp
 * @brief RTP PacketBuilder — builds raw RTP packets from fields (RFC 3550).
 *
 * One-shot builder with fluent API. Call setters, then build().
 * Preserves state across builds; call reset() to clear.
 *
 * @note P1 — RFC 3550 + RFC 5285 extensions.
 */

#include <nimrtc/rtp/packet.hpp>

#include <algorithm>
#include <cstring>

#include <nimrtc/core/bytes.hpp>
#include <nimrtc/core/error.hpp>

namespace nimrtc::rtp {

namespace {

// RFC 3550 fixed header size
constexpr std::size_t kFixedHeaderSize = 12;

// Write big-endian uint16 to buffer
inline void write_be16(std::uint8_t* out, std::uint16_t v) noexcept {
    out[0] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
    out[1] = static_cast<std::uint8_t>(v & 0xFF);
}

// Write big-endian uint32 to buffer
inline void write_be32(std::uint8_t* out, std::uint32_t v) noexcept {
    out[0] = static_cast<std::uint8_t>((v >> 24) & 0xFF);
    out[1] = static_cast<std::uint8_t>((v >> 16) & 0xFF);
    out[2] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
    out[3] = static_cast<std::uint8_t>(v & 0xFF);
}

// Write big-endian uint64 (used by SR/RR NTP timestamps).
inline void write_be64(std::uint8_t* out, std::uint64_t v) noexcept {
    write_be32(out,     static_cast<std::uint32_t>((v >> 32) & 0xFFFFFFFFu));
    write_be32(out + 4, static_cast<std::uint32_t>(v & 0xFFFFFFFFu));
}

// Serialise one RFC 3550 §6.4.3 report block. Mirrors the parser-side
// parse_report_block. 24 bytes written.
inline void serialise_report_block(std::uint8_t* p, const ReportBlock& rb) {
    write_be32(p,      rb.ssrc);
    p[4] = rb.fraction_lost;
    // cumulative_packets_lost is 24-bit two's complement.
    const std::uint32_t lost24 =
        static_cast<std::uint32_t>(rb.cumulative_packets_lost) & 0xFFFFFFu;
    p[5] = static_cast<std::uint8_t>((lost24 >> 16) & 0xFF);
    p[6] = static_cast<std::uint8_t>((lost24 >> 8)  & 0xFF);
    p[7] = static_cast<std::uint8_t>(lost24 & 0xFF);
    write_be32(p + 8,  rb.extended_highest_seq);
    write_be32(p + 12, rb.interarrival_jitter);
    write_be32(p + 16, rb.last_sr_ntp);
    write_be32(p + 20, rb.delay_since_last_sr);
}

// ---------------------------------------------------------------------------
// The composed extension block
// ---------------------------------------------------------------------------
//
// RFC 8285 §4.1.2: "A stream MUST contain only one-byte headers or only
// two-byte headers" -- so the abs-send-time element and the
// rtp-stream-id element cannot use different forms in one packet.  They
// have to share a profile.
//
// The one-byte form is preferred (RFC 8285 §4.1.2: "Transmitters SHOULD
// NOT use the two-byte header form when all extensions are small enough
// for the one-byte header form"), and it is used whenever every element
// fits it: the element id must be 1..14 and the element data 1..16
// bytes (RFC 8285 §4.2).  The two-byte form (RFC 8285 §4.3) is the
// fallback, for a negotiated id above 14.
//
// The two forms' element headers:
//
//   one-byte:  [ (id << 4) | (len - 1) ][ len bytes of data ]
//              RFC 8285 §4.2: the 4-bit length is "the number, minus
//              one, of data bytes", so a 0 length field means ONE
//              byte of data follows and a 15 means sixteen.
//   two-byte:  [ id ][ len ][ len bytes of data ]
//              RFC 8285 §4.3: the 8-bit length is the data length
//              itself, and zero means no data follows.
//
// Padding: RFC 8285 §4.1 -- "In both forms, padding bytes have the
// value of 0 (zero) ... A padding byte does not supply the ID of an
// element, nor does it supply the length field.  When a padding byte
// is found, it is ignored, and the parser moves on to interpreting the
// next byte."  So a pad is ONE byte in either form, and the block is
// padded up to a 32-bit boundary with such bytes.

enum class ExtForm {
    kRaw,      ///< a caller-supplied block, used verbatim
    kOneByte,  ///< the RFC 8285 §4.2 form (profile 0xBEDE)
    kTwoByte,  ///< the RFC 8285 §4.3 form (profile 0x1000)
};

/** One element of the composed block. */
struct ExtElement {
    std::uint16_t id = 0;
    const std::uint8_t* data = nullptr;
    std::size_t len = 0;
};

/** The extension block a builder will emit. */
struct ExtLayout {
    /** Whether there is an extension block at all. */
    bool present = false;

    /** The form the block uses. */
    ExtForm form = ExtForm::kRaw;

    /** The elements (at most two: abs-send-time and the stream id). */
    ExtElement elements[2];
    std::size_t element_count = 0;

    /** The raw block (the `kRaw` form only). */
    std::uint16_t raw_profile = 0;
    core::ByteSpan raw_data{};

    /** The element bytes, before padding. */
    std::size_t data_bytes = 0;

    /** The element bytes, padded up to a 32-bit boundary. */
    std::size_t block_bytes = 0;
};

/** Round `n` up to the next 32-bit boundary. */
inline std::size_t round_up_4(std::size_t n) noexcept {
    return (n + 3u) & ~static_cast<std::size_t>(3u);
}

/** Compute the block the builder's current state describes.
 *
 *  The three extension sources are mutually exclusive except for the
 *  abs-send-time / stream-id pair: `set_extension()` supplies the whole
 *  block verbatim (so there is no room beside it), while
 *  `set_abs_send_time()` and `set_rtp_stream_id()` contribute *elements*
 *  to a composed block.
 *
 *  @param ast_data  The caller's 3-byte abs-send-time value.  It is
 *                  passed as a pointer (not a value) because the layout
 *                  refers to it, and the caller's buffer has to outlive
 *                  the layout. */
ExtLayout build_ext_layout(bool has_raw,
                           std::uint16_t raw_profile,
                           core::ByteSpan raw_data,
                           bool has_ast,
                           std::uint16_t ast_id,
                           const std::uint8_t* ast_data,
                           bool has_rid,
                           std::uint16_t rid_id,
                           const char* rid_data,
                           std::size_t rid_len) {
    ExtLayout out;

    // The raw block IS the block: the caller supplied the bytes, so
    // there is no room for a composed element beside it.
    if (has_raw) {
        out.present     = true;
        out.form        = ExtForm::kRaw;
        out.raw_profile = raw_profile;
        out.raw_data    = raw_data;
        out.data_bytes  = raw_data.size();
        out.block_bytes = round_up_4(out.data_bytes);
        return out;
    }

    // The abs-send-time element: 3 bytes of 24-bit send instant
    // (RFC 8285 §4.2's length-3 element).
    if (has_ast) {
        out.elements[out.element_count++] =
            ExtElement{ast_id, ast_data, 3u};
    }

    // The RTP Stream Identifier element (RFC 8852 §3.3): the rid
    // itself, ASCII encoded and not null terminated.
    if (has_rid) {
        out.elements[out.element_count++] = ExtElement{
            rid_id, reinterpret_cast<const std::uint8_t*>(rid_data), rid_len};
    }

    if (out.element_count == 0) return out;

    // The profile every element has to share.  The one-byte form is
    // used when every element fits it; otherwise the two-byte form,
    // which carries ids 1..255 and data lengths 0..255.
    bool one_byte = true;
    for (std::size_t i = 0; i < out.element_count; ++i) {
        const ExtElement& e = out.elements[i];
        if (e.id < 1 || e.id > kExtProfileOneByteMaxId) { one_byte = false; break; }
        if (e.len < 1 || e.len > 16) { one_byte = false; break; }
    }
    out.form = one_byte ? ExtForm::kOneByte : ExtForm::kTwoByte;

    const std::size_t header_bytes = (out.form == ExtForm::kOneByte) ? 1u : 2u;
    for (std::size_t i = 0; i < out.element_count; ++i) {
        out.data_bytes += header_bytes + out.elements[i].len;
    }
    out.block_bytes = round_up_4(out.data_bytes);

    out.present = true;
    return out;
}

} // anonymous namespace

// ---------------------------------------------------------------------------
// PacketBuilder
// ---------------------------------------------------------------------------

PacketBuilder& PacketBuilder::set_ssrc(std::uint32_t v) noexcept {
    ssrc_ = v;
    return *this;
}

PacketBuilder& PacketBuilder::set_seq(std::uint16_t v) noexcept {
    seq_ = v;
    return *this;
}

PacketBuilder& PacketBuilder::set_timestamp(std::uint32_t v) noexcept {
    timestamp_ = v;
    return *this;
}

PacketBuilder& PacketBuilder::set_payload_type(std::uint8_t v) noexcept {
    payload_type_ = v;
    return *this;
}

PacketBuilder& PacketBuilder::set_marker(bool v) noexcept {
    marker_ = v;
    return *this;
}

PacketBuilder& PacketBuilder::add_csrc(std::uint32_t v) {
    csrc_.push_back(v);
    return *this;
}

PacketBuilder& PacketBuilder::set_extension(std::uint16_t type, core::ByteSpan data) {
    extension_ = Extension{};
    extension_->type = type;
    extension_->data = data;
    abs_send_time_ = std::nullopt;  // disambiguate: explicit extension wins
    abs_send_time_id_ = 1;
    // A raw extension *is* the whole block, so the composed elements
    // cannot ride alongside it: the caller supplied the bytes, and
    // there is no room left for an element the caller did not ask for.
    rid_len_ = 0;
    rid_id_  = 0;
    return *this;
}

PacketBuilder& PacketBuilder::set_abs_send_time(AbsSendTime t) noexcept {
    // Historical default: RFC 5285 one-byte-form element with id 1.
    return set_abs_send_time(t, 1);
}

PacketBuilder& PacketBuilder::set_abs_send_time(AbsSendTime t,
                                                 std::uint16_t id) noexcept {
    abs_send_time_ = t;
    abs_send_time_id_ = (id == 0) ? 1 : id;
    extension_     = std::nullopt;  // disambiguate: fast-path override (see build())
    return *this;
}

PacketBuilder& PacketBuilder::set_rtp_stream_id(std::string_view rid,
                                                 std::uint16_t id) noexcept {
    // An empty rid or a zero id means "no stream id": the element is
    // absent, and the packet carries whatever else was set.  (A zero id
    // is not a legal extension id — RFC 8285 §4.1 reserves id 0 for
    // padding — so it cannot mean "id 0".)
    if (rid.empty() || id == 0) {
        rid_len_ = 0;
        rid_id_  = 0;
        return *this;
    }

    // RFC 8285 §4.2: the one-byte header form carries at most 16 bytes
    // of element data.  A longer rid cannot ride in that form, so it is
    // truncated to the form's limit rather than emitted malformed: the
    // two-byte form *could* carry it, but the block's profile is decided
    // by the *other* elements too (RFC 8285 §4.1.2 forbids mixing the
    // forms in one packet), so a rid that does not fit the one-byte form
    // would force the whole block into the two-byte form — including the
    // abs-send-time element, whose id Chrome has used for years.
    //
    // The truncation is a *defensive* measure: RFC 8851 §10's grammar
    // (`1*(alpha-numeric / "-" / "_")`) already caps a conforming
    // rid-id at what fits, so a longer value is a caller error and the
    // engine never produces one.
    const std::size_t n =
        (rid.size() < kRtpStreamIdMaxLen) ? rid.size() : kRtpStreamIdMaxLen;
    for (std::size_t i = 0; i < n; ++i) {
        rid_[i] = rid[i];
    }
    rid_len_ = n;
    rid_id_  = id;

    // A raw extension is the whole block, so it cannot coexist with the
    // composed elements — the same disambiguation `set_abs_send_time`
    // does.  The *stream id* wins here because it is the element that
    // RFC 8853 §5.5 makes mandatory for simulcast.
    extension_ = std::nullopt;
    return *this;
}

PacketBuilder& PacketBuilder::clear_extension() noexcept {
    extension_     = std::nullopt;
    abs_send_time_ = std::nullopt;
    abs_send_time_id_ = 1;
    rid_len_ = 0;
    rid_id_  = 0;
    return *this;
}

PacketBuilder& PacketBuilder::set_payload(core::ByteSpan data) {
    payload_ = data;
    return *this;
}

PacketBuilder& PacketBuilder::set_padding(std::size_t bytes) {
    padding_bytes_ = bytes;
    return *this;
}

std::size_t PacketBuilder::compute_size() const noexcept {
    std::size_t size = kFixedHeaderSize;  // fixed header

    // CSRC list
    size += csrc_.size() * 4;

    // Extension header (4 bytes: profile + length) + the extension
    // block, padded up to a 32-bit boundary.
    //
    // The block's *content* depends on which elements the builder holds:
    //
    //   * a raw block (the caller supplied the bytes) — used verbatim,
    //     padded to the boundary;
    //   * the abs-send-time element alone (RFC 8285 §4.2 one-byte form:
    //     1 header byte + 3 data bytes = 4 bytes, already 4-aligned);
    //   * the abs-send-time element *and* the rtp-stream-id element —
    //     one composed block, because RFC 8285 §4.1.2 forbids mixing
    //     the one-byte and the two-byte header form in one packet;
    //   * the rtp-stream-id element alone.
    //
    // The two-byte form's element header is 2 bytes (RFC 8285 §4.3),
    // which is why a two-byte block is generally *not* the same size as
    // the one-byte one — the layout is computed once, here, and reused
    // by build_into().
    // The abs-send-time element: 3 bytes of 24-bit send instant
    // (RFC 8285 §4.2's length-3 element).  The bytes live in this
    // function's frame, so the layout's pointer to them stays valid for
    // as long as the layout is used.
    const std::uint32_t ast24 =
        (abs_send_time_.has_value() ? abs_send_time_->send_time_24mhz : 0u) &
        0x00FFFFFFu;
    const std::uint8_t ast_bytes[3] = {
        static_cast<std::uint8_t>((ast24 >> 16) & 0xFFu),
        static_cast<std::uint8_t>((ast24 >>  8) & 0xFFu),
        static_cast<std::uint8_t>( ast24        & 0xFFu),
    };
    const ExtLayout layout = build_ext_layout(
        extension_.has_value(),
        extension_.has_value() ? extension_->type : 0,
        extension_.has_value() ? extension_->data : core::ByteSpan{},
        abs_send_time_.has_value(),
        abs_send_time_id_,
        ast_bytes,
        rid_len_ > 0,
        rid_id_,
        rid_.data(),
        rid_len_);

    if (layout.present) {
        size += 4;  // 2 bytes profile + 2 bytes length
        size += layout.block_bytes;
    }

    // Payload
    size += payload_.size();

    // Padding region (only present when padding_bytes_ > 0).
    // Per RFC 3550 §5.1: set_padding(N) → N zero bytes + 1 count byte (value N).
    if (padding_bytes_ > 0) {
        size += padding_bytes_ + 1;
    }

    return size;
}

core::ByteBuffer PacketBuilder::build() const {
    core::ByteBuffer out;
    out.resize(compute_size());

    const std::size_t written = build_into(out.data(), out.size());
    // `build_into` can only fail when the buffer is too small, and the
    // buffer was sized from `compute_size()` — the two agree by
    // construction.  If they ever disagreed the packet would be
    // truncated, so shrink to what was actually written rather than
    // shipping zero padding.
    if (written != out.size()) {
        out.resize(written);
    }
    return out;
}

std::size_t PacketBuilder::build_into(std::uint8_t* buf,
                                      std::size_t capacity) const noexcept {
    const std::size_t needed = compute_size();
    if (!buf || capacity < needed) return 0;

    // The same layout compute_size() used -- the two agree by
    // construction, which is what lets build_into() write without
    // re-deriving the sizes.
    // The abs-send-time element: 3 bytes of 24-bit send instant
    // (RFC 8285 §4.2's length-3 element).  The bytes live in this
    // function's frame, so the layout's pointer to them stays valid for
    // as long as the layout is used.
    const std::uint32_t ast24 =
        (abs_send_time_.has_value() ? abs_send_time_->send_time_24mhz : 0u) &
        0x00FFFFFFu;
    const std::uint8_t ast_bytes[3] = {
        static_cast<std::uint8_t>((ast24 >> 16) & 0xFFu),
        static_cast<std::uint8_t>((ast24 >>  8) & 0xFFu),
        static_cast<std::uint8_t>( ast24        & 0xFFu),
    };
    const ExtLayout layout = build_ext_layout(
        extension_.has_value(),
        extension_.has_value() ? extension_->type : 0,
        extension_.has_value() ? extension_->data : core::ByteSpan{},
        abs_send_time_.has_value(),
        abs_send_time_id_,
        ast_bytes,
        rid_len_ > 0,
        rid_id_,
        rid_.data(),
        rid_len_);

    std::size_t offset = 0;

    // Byte 0: version=2 (bits 6-7), padding flag, extension flag, CSRC count
    std::uint8_t byte0 = (kVersion << 6);
    if (padding_bytes_ > 0) byte0 |= 0x20;
    if (layout.present) byte0 |= 0x10;
    byte0 |= static_cast<std::uint8_t>(csrc_.size() & 0x0F);
    buf[offset++] = byte0;

    // Byte 1: marker bit + payload type
    std::uint8_t byte1 = (marker_ ? 0x80 : 0x00) | (payload_type_ & 0x7F);
    buf[offset++] = byte1;

    // Bytes 2-3: sequence number
    write_be16(buf + offset, seq_);
    offset += 2;

    // Bytes 4-7: timestamp
    write_be32(buf + offset, timestamp_);
    offset += 4;

    // Bytes 8-11: SSRC
    write_be32(buf + offset, ssrc_);
    offset += 4;

    // CSRC list
    for (std::uint32_t csrc : csrc_) {
        write_be32(buf + offset, csrc);
        offset += 4;
    }

    // Extension header + block
    if (layout.present) {
        if (layout.form == ExtForm::kRaw) {
            // Generic extension (caller-supplied profile + raw payload).
            write_be16(buf + offset, layout.raw_profile);
            offset += 2;
            write_be16(buf + offset,
                       static_cast<std::uint16_t>(layout.block_bytes / 4));
            offset += 2;

            std::memcpy(buf + offset, layout.raw_data.data(),
                        layout.raw_data.size());
            offset += layout.raw_data.size();
            // Pad up to the 32-bit boundary with zero bytes.
            const std::size_t pad = layout.block_bytes - layout.data_bytes;
            if (pad > 0) {
                std::memset(buf + offset, 0, pad);
                offset += pad;
            }
        } else {
            // The composed block: a profile, a length in 32-bit words,
            // then the elements back to back, then zero-byte padding
            // up to the 32-bit boundary (RFC 8285 §4.1).
            const bool one_byte = (layout.form == ExtForm::kOneByte);
            write_be16(buf + offset,
                       one_byte ? kExtProfileOneByte : kExtProfileTwoByte);
            offset += 2;
            write_be16(buf + offset,
                       static_cast<std::uint16_t>(layout.block_bytes / 4));
            offset += 2;

            for (std::size_t i = 0; i < layout.element_count; ++i) {
                const ExtElement& e = layout.elements[i];
                if (one_byte) {
                    // RFC 8285 §4.2: one header byte, [id | len-1], and
                    // the length is the data length MINUS one.
                    buf[offset++] = static_cast<std::uint8_t>(
                        (static_cast<std::uint32_t>(e.id) << 4) |
                        static_cast<std::uint32_t>(e.len - 1u));
                } else {
                    // RFC 8285 §4.3: two header bytes, [id][len], and the
                    // length is the data length itself.
                    buf[offset++] = static_cast<std::uint8_t>(e.id);
                    buf[offset++] = static_cast<std::uint8_t>(e.len);
                }
                if (e.len > 0 && e.data != nullptr) {
                    std::memcpy(buf + offset, e.data, e.len);
                    offset += e.len;
                }
            }

            // Pad up to the 32-bit boundary.  RFC 8285 §4.1: a padding
            // byte carries neither an id nor a length -- it is a single
            // zero byte the parser steps over.
            const std::size_t pad = layout.block_bytes - layout.data_bytes;
            if (pad > 0) {
                std::memset(buf + offset, 0, pad);
                offset += pad;
            }
        }
    }

    // Payload
    if (payload_.data() && !payload_.empty()) {
        std::memcpy(buf + offset, payload_.data(), payload_.size());
        offset += payload_.size();
    }

    // Padding
    // Padding: see compute_size() for the layout reasoning.
    // set_padding(N) → N zero bytes + 1 count byte (value N).
    if (padding_bytes_ > 0) {
        std::memset(buf + offset, 0, padding_bytes_);
        buf[offset + padding_bytes_] = static_cast<std::uint8_t>(padding_bytes_);
        offset += padding_bytes_ + 1;
    }

    return offset;
}

void PacketBuilder::reset() noexcept {
    ssrc_ = 0;
    seq_ = 0;
    timestamp_ = 0;
    payload_type_ = 0;
    marker_ = false;
    csrc_.clear();
    extension_ = std::nullopt;
    abs_send_time_ = std::nullopt;
    abs_send_time_id_ = 1;
    rid_len_ = 0;
    rid_id_  = 0;
    payload_ = {};
    padding_bytes_ = 0;
}

// ============================================================================
// RTCP builders — Sender Report / Receiver Report / Generic NACK
// ============================================================================

namespace {

inline std::uint8_t rtcp_byte0(std::uint8_t padding,
                               std::uint8_t rc_or_fmt) noexcept {
    // V=2 in bits 6-7
    return static_cast<std::uint8_t>((2u << 6) |
                                     ((padding & 1u) << 5) |
                                     (rc_or_fmt & 0x1Fu));
}

}  // anonymous namespace

// ---------------------------------------------------------------------------
// SrBuilder
// ---------------------------------------------------------------------------

SrBuilder& SrBuilder::set_ssrc(std::uint32_t v) noexcept {
    ssrc_ = v; return *this;
}
SrBuilder& SrBuilder::set_ntp_timestamp(std::uint64_t v) noexcept {
    ntp_timestamp_ = v; return *this;
}
SrBuilder& SrBuilder::set_rtp_timestamp(std::uint32_t v) noexcept {
    rtp_timestamp_ = v; return *this;
}
SrBuilder& SrBuilder::set_sender_packet_count(std::uint32_t v) noexcept {
    sender_packet_count_ = v; return *this;
}
SrBuilder& SrBuilder::set_sender_octet_count(std::uint32_t v) noexcept {
    sender_octet_count_ = v; return *this;
}
SrBuilder& SrBuilder::add_report_block(ReportBlock rb) {
    if (report_blocks_.size() >= 31) return *this;  // RC max = 31
    report_blocks_.push_back(std::move(rb));
    return *this;
}

std::size_t SrBuilder::compute_size() const noexcept {
    return kRtcpHeaderSize + 4u /*ssrc*/ + 20u /*sender info*/ +
           report_blocks_.size() * kReportBlockSize;
}

core::ByteBuffer SrBuilder::build() const {
    core::ByteBuffer buf(compute_size(), 0);
    const std::uint8_t rc = static_cast<std::uint8_t>(report_blocks_.size());
    buf[0] = rtcp_byte0(/*padding*/ 0, rc);
    buf[1] = static_cast<std::uint8_t>(RtcpType::SR);
    const std::uint16_t length_words =
        static_cast<std::uint16_t>((buf.size() / 4u) - 1u);
    buf[2] = static_cast<std::uint8_t>((length_words >> 8) & 0xFF);
    buf[3] = static_cast<std::uint8_t>(length_words & 0xFF);

    std::uint8_t* p = buf.data();
    write_be32(p + kRtcpHeaderSize,      ssrc_);
    write_be64(p + kRtcpHeaderSize + 4,  ntp_timestamp_);
    write_be32(p + kRtcpHeaderSize + 12, rtp_timestamp_);
    write_be32(p + kRtcpHeaderSize + 16, sender_packet_count_);
    write_be32(p + kRtcpHeaderSize + 20, sender_octet_count_);

    std::uint8_t* bp = p + kRtcpHeaderSize + 4 + 20;
    for (std::size_t i = 0; i < report_blocks_.size(); ++i) {
        serialise_report_block(bp + i * kReportBlockSize,
                               report_blocks_[i]);
    }
    return buf;
}

void SrBuilder::reset() noexcept {
    ssrc_ = 0; ntp_timestamp_ = 0; rtp_timestamp_ = 0;
    sender_packet_count_ = 0; sender_octet_count_ = 0;
    report_blocks_.clear();
}

// ---------------------------------------------------------------------------
// RrBuilder
// ---------------------------------------------------------------------------

RrBuilder& RrBuilder::set_ssrc(std::uint32_t v) noexcept {
    ssrc_ = v; return *this;
}
RrBuilder& RrBuilder::add_report_block(ReportBlock rb) {
    if (report_blocks_.size() >= 31) return *this;
    report_blocks_.push_back(std::move(rb));
    return *this;
}

std::size_t RrBuilder::compute_size() const noexcept {
    return kRtcpHeaderSize + 4u /*ssrc*/ +
           report_blocks_.size() * kReportBlockSize;
}

core::ByteBuffer RrBuilder::build() const {
    core::ByteBuffer buf(compute_size(), 0);
    const std::uint8_t rc = static_cast<std::uint8_t>(report_blocks_.size());
    buf[0] = rtcp_byte0(0, rc);
    buf[1] = static_cast<std::uint8_t>(RtcpType::RR);
    const std::uint16_t length_words =
        static_cast<std::uint16_t>((buf.size() / 4u) - 1u);
    buf[2] = static_cast<std::uint8_t>((length_words >> 8) & 0xFF);
    buf[3] = static_cast<std::uint8_t>(length_words & 0xFF);

    std::uint8_t* p = buf.data();
    write_be32(p + kRtcpHeaderSize, ssrc_);

    std::uint8_t* bp = p + kRtcpHeaderSize + 4;
    for (std::size_t i = 0; i < report_blocks_.size(); ++i) {
        serialise_report_block(bp + i * kReportBlockSize,
                               report_blocks_[i]);
    }
    return buf;
}

void RrBuilder::reset() noexcept {
    ssrc_ = 0;
    report_blocks_.clear();
}

// ---------------------------------------------------------------------------
// NackBuilder
// ---------------------------------------------------------------------------

NackBuilder& NackBuilder::set_sender_ssrc(std::uint32_t v) noexcept {
    sender_ssrc_ = v; return *this;
}
NackBuilder& NackBuilder::set_media_ssrc(std::uint32_t v) noexcept {
    media_ssrc_ = v; return *this;
}
NackBuilder& NackBuilder::add_entry(std::uint16_t pid, std::uint16_t blp) {
    entries_.push_back(NackEntry{pid, blp});
    return *this;
}

std::size_t NackBuilder::compute_size() const noexcept {
    return kRtcpHeaderSize + 8u /*sender + media ssr*/ +
           entries_.size() * kNackFciSize;
}

core::ByteBuffer NackBuilder::build() const {
    core::ByteBuffer buf(compute_size(), 0);
    // For RTPFB, FMT replaces RC in the same byte. FMT=1 for Generic NACK.
    buf[0] = rtcp_byte0(/*padding*/ 0,
                        /*FMT*/ static_cast<std::uint8_t>(RtcpFbKind::GenericNACK));
    buf[1] = static_cast<std::uint8_t>(RtcpType::RTPFB);
    const std::uint16_t length_words =
        static_cast<std::uint16_t>((buf.size() / 4u) - 1u);
    buf[2] = static_cast<std::uint8_t>((length_words >> 8) & 0xFF);
    buf[3] = static_cast<std::uint8_t>(length_words & 0xFF);

    std::uint8_t* p = buf.data();
    write_be32(p + kRtcpHeaderSize,     sender_ssrc_);
    write_be32(p + kRtcpHeaderSize + 4, media_ssrc_);

    std::uint8_t* fp = p + kRtcpHeaderSize + 8;
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        write_be16(fp + i * kNackFciSize,     entries_[i].packet_id);
        write_be16(fp + i * kNackFciSize + 2, entries_[i].blp);
    }
    return buf;
}

void NackBuilder::reset() noexcept {
    sender_ssrc_ = 0;
    media_ssrc_  = 0;
    entries_.clear();
}

} // namespace nimrtc::rtp
