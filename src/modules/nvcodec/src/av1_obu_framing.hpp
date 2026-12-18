/**
 * @file src/modules/nvcodec/src/av1_obu_framing.hpp
 * @brief AV1 OBU framing conversions shared by every hardware AV1 backend.
 *
 * ## The two framings
 *
 * AV1 has two ways to delimit its OBUs (AV1 spec §5.2 / §5.3):
 *
 *   - **Low-overhead**: each OBU carries `obu_has_size_field = 1`, so its
 *     length is an explicit LEB128 field right after the OBU header.  This
 *     is what an AV1 encoder emits natively (NVENC, VideoToolbox, SVT-AV1)
 *     and what most AV1 decoders consume (dav1d, the CUVID AV1 parser).
 *
 *   - **Annex-B**: each OBU is prefixed with a `00 00 00 01` start code and
 *     `obu_has_size_field` is cleared (the spec requires the bit to be 0).
 *
 * NimRTC carries AV1 internally in **Annex-B** framing: the RTP packetizer
 * (`video_payload::av1::parse_annex_b_obus`) splits frames on the start
 * codes, so every encoder backend must hand it Annex-B and every decoder
 * backend receives Annex-B.
 *
 * ## Why the conversions live here
 *
 * Hardware encoders do not all honour a request for Annex-B output.  The
 * NVIDIA driver, in particular, accepts `NV_ENC_CONFIG_AV1::outputAnnexBFormat
 * = 1` but does not produce a well-formed Annex-B stream for it (measured
 * on an RTX 4060 Ti / driver 610.88, 2026-12-17: the bytes it emitted could
 * not be parsed as OBUs at all, and NVDEC rejected them).  Requesting the
 * native low-overhead output and converting in software is the portable
 * answer, and it is the same code the VideoToolbox backend already needs.
 *
 * The conversions are pure byte manipulation, so they compile and are
 * unit-tested on every host, not only where a given backend exists.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace nimrtc::nvcodec::av1_detail {

/** The size of the OBU header (before the `obu_size` field).
 *
 *  The header is one byte, plus one more when `obu_extension_flag` is
 *  set (AV1 spec §5.3.1). */
inline std::size_t obu_header_size(std::uint8_t header_byte) noexcept {
    return (header_byte & 0x04u) ? 2u : 1u;
}

/** Read a LEB128 value from @p data at @p pos.
 *
 *  @param data  The buffer.
 *  @param size  The buffer's size.
 *  @param pos   In/out cursor — advanced past the value on success.
 *  @param value Receives the decoded value.
 *  @return true on success; false when the buffer is truncated or the
 *          encoding is longer than 8 bytes (which cannot happen in a
 *          legal OBU). */
inline bool read_leb128(const std::uint8_t* data,
                        std::size_t size,
                        std::size_t& pos,
                        std::size_t& value) noexcept {
    value = 0;
    for (int i = 0; i < 8; ++i) {
        if (pos >= size) return false;
        const std::uint8_t byte = data[pos++];
        value |= static_cast<std::size_t>(byte & 0x7Fu) << (i * 7);
        if ((byte & 0x80u) == 0) return true;
    }
    return false;
}

/** Write a LEB128 encoding of @p value into @p out (which must hold at
 *  least 10 bytes).  @return the number of bytes written. */
inline std::size_t write_leb128(std::size_t value, std::uint8_t* out) noexcept {
    std::size_t n = 0;
    while (value >= 0x80u) {
        out[n++] = static_cast<std::uint8_t>(value) | 0x80u;
        value >>= 7;
    }
    out[n++] = static_cast<std::uint8_t>(value);
    return n;
}

/** Convert a low-overhead AV1 bitstream into Annex-B.
 *
 *  Each OBU's LEB128 size field is dropped and replaced by a
 *  `00 00 00 01` start code, and the `obu_has_size_field` bit is cleared.
 *
 *  A buffer that already *is* Annex-B is passed through unchanged, so the
 *  conversion is idempotent on its own output.
 *
 *  @param data  The bitstream.
 *  @param size  Its size in bytes.
 *  @param out   Receives the Annex-B bytes.
 *  @return true on success; false when the stream is neither Annex-B nor a
 *          well-formed low-overhead OBU stream (and therefore cannot be
 *          converted). */
inline bool low_overhead_to_annex_b(const std::uint8_t* data,
                                    std::size_t size,
                                    std::vector<std::uint8_t>& out) noexcept {
    out.clear();
    if (!data || size == 0) return false;

    // Already Annex-B?  Then there is nothing to do.
    if (size >= 4 && data[0] == 0 && data[1] == 0 && data[2] == 0 && data[3] == 1) {
        out.assign(data, data + size);
        return true;
    }

    constexpr std::uint8_t kStartCode[4] = {0x00, 0x00, 0x00, 0x01};

    std::size_t pos = 0;
    while (pos < size) {
        const std::uint8_t header = data[pos];
        const std::size_t header_size = obu_header_size(header);
        if (pos + header_size > size) return false;

        // The size field must be present — without it the OBU's length
        // is not knowable, so the stream cannot be split.
        if ((header & 0x02u) == 0) return false;

        // The extension byte follows the header when `obu_extension_flag`
        // is set.
        std::uint8_t extension = 0;
        if (header_size == 2) extension = data[pos + 1];

        std::size_t payload_size = 0;
        std::size_t size_pos = pos + header_size;
        if (!read_leb128(data, size, size_pos, payload_size)) return false;

        const std::size_t payload_pos = size_pos;
        if (payload_pos + payload_size > size) return false;

        // Annex-B: start code, then the header with the size bit cleared.
        out.insert(out.end(), kStartCode, kStartCode + 4);
        out.push_back(static_cast<std::uint8_t>(header & ~0x02u));
        if (header_size == 2) out.push_back(extension);
        out.insert(out.end(), data + payload_pos,
                   data + payload_pos + payload_size);
        pos = payload_pos + payload_size;
    }
    return !out.empty();
}

/** Convert an Annex-B AV1 bitstream into the low-overhead form.
 *
 *  The inverse of `low_overhead_to_annex_b()`: each OBU's payload length
 *  is recovered from the Annex-B framing, and the OBU is rewritten with
 *  `obu_has_size_field = 1` and an explicit LEB128 size.  This is the form
 *  the CUVID AV1 parser and dav1d expect.
 *
 *  @param data  The Annex-B bitstream.
 *  @param size  Its size in bytes.
 *  @param out   Receives the low-overhead bytes.
 *  @return true on success; false when the stream is not Annex-B. */
inline bool annex_b_to_low_overhead(const std::uint8_t* data,
                                    std::size_t size,
                                    std::vector<std::uint8_t>& out) noexcept {
    out.clear();
    if (!data || size < 4) return false;
    if (!(data[0] == 0 && data[1] == 0 && data[2] == 0 && data[3] == 1)) return false;

    std::size_t pos = 0;
    while (pos < size) {
        // Locate the start code.
        std::size_t start = 0;
        if (pos + 3 < size && data[pos] == 0 && data[pos + 1] == 0 &&
            data[pos + 2] == 0 && data[pos + 3] == 1) {
            start = pos + 4;
        } else if (pos + 2 < size && data[pos] == 0 && data[pos + 1] == 0 &&
                   data[pos + 2] == 1) {
            start = pos + 3;
        } else {
            return false;
        }

        // Find the next start code (or the end of the buffer).
        std::size_t end = start;
        bool found = false;
        while (end < size) {
            if (end + 2 < size && data[end] == 0 && data[end + 1] == 0 &&
                (data[end + 2] == 1 ||
                 (end + 3 < size && data[end + 2] == 0 && data[end + 3] == 1))) {
                found = true;
                break;
            }
            ++end;
        }
        if (!found) end = size;

        const std::size_t obu_size = end - start;
        if (obu_size == 0) return false;

        const std::uint8_t header = data[start];
        const std::size_t header_size = obu_header_size(header);
        if (obu_size < header_size) return false;

        // Low-overhead form: the size bit is set and the LEB128 size
        // follows the header.
        out.push_back(static_cast<std::uint8_t>(header | 0x02u));
        if (header_size == 2) out.push_back(data[start + 1]);

        std::uint8_t leb[10] = {};
        const std::size_t payload_size = obu_size - header_size;
        const std::size_t leb_len = write_leb128(payload_size, leb);
        out.insert(out.end(), leb, leb + leb_len);
        out.insert(out.end(), data + start + header_size, data + start + obu_size);

        pos = end;
    }
    return !out.empty();
}

} // namespace nimrtc::nvcodec::av1_detail
