/**
 * @file src/modules/fec/src/flexfec.cpp
 * @brief The RFC 8627 FlexFEC format (F=0 flexible mask, one source
 *        SSRC): the bit strings, the FEC header and the recovery of a
 *        missing member.
 *
 * The normative text (RFC 8627 §6.2): the bit string of a source packet
 * is "the first 16 bits of the RTP header", then "the unsigned
 * network-ordered 16-bit representation of the source packet length in
 * bytes minus 12", then "the timestamp of the RTP header", then "all
 * octets after the fixed 12-byte RTP header".  The FEC header's recovery
 * fields are the XOR of those bit strings, and the repair payload is the
 * XOR of everything after the 12-byte RTP header, padded to the longest
 * member with zero octets.
 *
 * FlexFEC orders the FEC header's recovery fields *differently* from
 * ULPFEC: the FEC header carries length before TS, and carries the SN
 * base in the trailing field (RFC 8627 §4.2.2.1, Figure 12).  The media
 * side of the recovery XOR therefore re-aligns the header's recovery
 * fields to the media bit-string layout — TS and length back at the
 * positions the media bit string uses (RFC 8627 §6.3.2 recovers in media
 * field order).
 */

#include <nimrtc/fec/fec.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace nimrtc::fec {

namespace {

/** The 8-byte header part of a source packet's FlexFEC bit string:
 *  the first 16 bits of the RTP header, then the 16-bit length of
 *  everything after the 12-byte header, then the 32-bit timestamp
 *  (RFC 8627 §6.2 — length before TS, no sequence number).  The FEC
 *  header's first eight bytes are the XOR of these. */
std::array<std::uint8_t, 8> source_header_string(const plugins::FecMediaPacket& m) noexcept {
    std::array<std::uint8_t, 8> s{};
    s[0] = static_cast<std::uint8_t>(
        0x80u |
        (m.padding ? 0x20u : 0x00u) |
        (m.extension ? 0x10u : 0x00u) |
        (m.csrc_count & 0x0Fu));
    s[1] = static_cast<std::uint8_t>(
        (m.marker ? 0x80u : 0x00u) | (m.payload_type & 0x7Fu));
    const std::uint16_t len = static_cast<std::uint16_t>(m.payload.size() & 0xFFFFu);
    s[2] = static_cast<std::uint8_t>((len >> 8) & 0xFFu);
    s[3] = static_cast<std::uint8_t>(len & 0xFFu);
    s[4] = static_cast<std::uint8_t>((m.timestamp >> 24) & 0xFFu);
    s[5] = static_cast<std::uint8_t>((m.timestamp >> 16) & 0xFFu);
    s[6] = static_cast<std::uint8_t>((m.timestamp >> 8) & 0xFFu);
    s[7] = static_cast<std::uint8_t>(m.timestamp & 0xFFu);
    return s;
}

/** The 80-bit string the receiver uses to recover the RTP header: the
 *  first 64 bits of the RTP header (V, P, X, CC, M, PT, SN, TS) plus the
 *  16-bit length of everything after the 12-byte header (RFC 8627
 *  §6.3.2).  This is the same field order ULPFEC uses, so the recovery
 *  below XORs these against the FEC header's recovery fields re-aligned
 *  to this layout. */
std::array<std::uint8_t, 10> protected_string(const plugins::FecMediaPacket& m) noexcept {
    std::array<std::uint8_t, 10> s{};
    s[0] = static_cast<std::uint8_t>(
        0x80u |
        (m.padding ? 0x20u : 0x00u) |
        (m.extension ? 0x10u : 0x00u) |
        (m.csrc_count & 0x0Fu));
    s[1] = static_cast<std::uint8_t>(
        (m.marker ? 0x80u : 0x00u) | (m.payload_type & 0x7Fu));
    s[2] = static_cast<std::uint8_t>((m.seq >> 8) & 0xFFu);
    s[3] = static_cast<std::uint8_t>(m.seq & 0xFFu);
    s[4] = static_cast<std::uint8_t>((m.timestamp >> 24) & 0xFFu);
    s[5] = static_cast<std::uint8_t>((m.timestamp >> 16) & 0xFFu);
    s[6] = static_cast<std::uint8_t>((m.timestamp >> 8) & 0xFFu);
    s[7] = static_cast<std::uint8_t>(m.timestamp & 0xFFu);
    const std::uint16_t len = static_cast<std::uint16_t>(m.payload.size() & 0xFFFFu);
    s[8] = static_cast<std::uint8_t>((len >> 8) & 0xFFu);
    s[9] = static_cast<std::uint8_t>(len & 0xFFu);
    return s;
}

std::uint16_t be16(core::ByteSpan b) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(b[0]) << 8) | static_cast<std::uint16_t>(b[1]));
}

void put_be16(std::vector<std::uint8_t>& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
}

void put_be32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
}

/** The lowest sequence number of @p group, taking wrap-around into
 *  account (RFC 8627 §4.2.2.1).  Group sizes are at most the mask width,
 *  so the candidate whose members' wrap-adjusted offsets are the smallest
 *  is exact. */
std::uint16_t lowest_seq(std::span<const plugins::FecMediaPacket> group) noexcept {
    std::uint16_t best = group[0].seq;
    std::uint32_t best_max = 0xFFFFu;
    for (const plugins::FecMediaPacket& cand : group) {
        std::uint32_t maxoff = 0;
        for (const plugins::FecMediaPacket& m : group) {
            const std::uint32_t off =
                (static_cast<std::uint32_t>(m.seq) - static_cast<std::uint32_t>(cand.seq)) & 0xFFFFu;
            if (off > maxoff) maxoff = off;
        }
        if (maxoff < best_max) {
            best_max = maxoff;
            best = cand.seq;
        }
    }
    return best;
}

/** The 15-bit flexible mask as an integer, with mask[j] (protects
 *  base + j) at bit 14 - j. */
std::uint16_t mask_word(std::span<const plugins::FecMediaPacket> group,
                        std::uint16_t base) noexcept {
    std::uint16_t m = 0;
    for (const plugins::FecMediaPacket& p : group) {
        const std::uint32_t offset =
            (static_cast<std::uint32_t>(p.seq) - static_cast<std::uint32_t>(base)) & 0xFFFFu;
        m = static_cast<std::uint16_t>(m | (static_cast<std::uint16_t>(1u) << (14u - offset)));
    }
    return m;
}

} // anonymous namespace

// ---------------------------------------------------------------------------
// Building a FlexFEC repair packet
// ---------------------------------------------------------------------------

core::Result<plugins::FecRepairPacket>
build_flexfec_repair(std::span<const plugins::FecMediaPacket> group) noexcept {
    if (group.empty()) {
        return core::Result<plugins::FecRepairPacket>::fail(
            core::ErrorCode::InvalidArgument,
            "flexfec: cannot build a repair packet for an empty group");
    }
    const std::uint32_t ssrc = group[0].ssrc;
    for (const plugins::FecMediaPacket& m : group) {
        if (m.ssrc != ssrc) {
            return core::Result<plugins::FecRepairPacket>::fail(
                core::ErrorCode::InvalidArgument,
                "flexfec: a group must protect a single SSRC");
        }
    }

    const std::uint16_t base = lowest_seq(group);

    // The k=0 mask can express offsets 0..14 from the SN base.
    std::uint32_t protection_length = 0;
    std::uint32_t highest_ts = group[0].timestamp;
    std::uint32_t highest_offset = 0;
    std::array<std::uint8_t, 8> xor_string{};
    for (const plugins::FecMediaPacket& m : group) {
        const std::uint32_t offset =
            (static_cast<std::uint32_t>(m.seq) - static_cast<std::uint32_t>(base)) & 0xFFFFu;
        if (offset > kFlexfecMaxGroupSize - 1) {
            return core::Result<plugins::FecRepairPacket>::fail(
                core::ErrorCode::InvalidArgument,
                "flexfec: the group spans more than 15 sequence numbers");
        }
        if (m.payload.size() > protection_length)
            protection_length = static_cast<std::uint32_t>(m.payload.size());
        if (offset >= highest_offset) {
            highest_offset = offset;
            highest_ts = m.timestamp;
        }
        const auto s = source_header_string(m);
        for (std::size_t i = 0; i < s.size(); ++i) xor_string[i] ^= s[i];
    }

    // FEC header (RFC 8627 §4.2.2.1, Figure 12): R and F are 0; the
    // first two bytes carry the recovery fields P, X, CC, M, PT (the XOR
    // of the source headers' first 16 bits); the next two the length
    // recovery; the next four the TS recovery; then the SN base and the
    // k=0 mask.
    plugins::FecRepairPacket repair;
    repair.ssrc = ssrc;
    repair.timestamp = highest_ts;
    repair.payload.reserve(kFlexfecHeaderSize + protection_length);
    repair.payload.push_back(static_cast<std::uint8_t>(xor_string[0] & 0x3Fu));
    repair.payload.push_back(xor_string[1]);
    put_be16(repair.payload, be16({xor_string.data() + 2, 2}));
    put_be32(repair.payload,
        (static_cast<std::uint32_t>(xor_string[4]) << 24) |
        (static_cast<std::uint32_t>(xor_string[5]) << 16) |
        (static_cast<std::uint32_t>(xor_string[6]) << 8) |
        static_cast<std::uint32_t>(xor_string[7]));
    put_be16(repair.payload, base);

    const std::uint16_t m = mask_word(group, base);
    repair.payload.push_back(static_cast<std::uint8_t>((m >> 10) & 0x1Fu)); // k=0 in bits 7-5
    repair.payload.push_back(static_cast<std::uint8_t>((m >> 2) & 0xFFu));
    repair.payload.push_back(static_cast<std::uint8_t>((m & 0x03u) << 6));

    // Repair payload: the XOR of the members' bytes after the 12-byte
    // RTP header, padded to the longest member with zero octets.
    std::vector<std::uint8_t> xor_payload(protection_length, 0);
    for (const plugins::FecMediaPacket& p : group) {
        for (std::size_t i = 0; i < p.payload.size(); ++i) {
            xor_payload[i] ^= p.payload[i];
        }
    }
    repair.payload.insert(repair.payload.end(), xor_payload.begin(), xor_payload.end());
    return core::Result<plugins::FecRepairPacket>::ok(std::move(repair));
}

// ---------------------------------------------------------------------------
// Recovering a missing member
// ---------------------------------------------------------------------------

core::Result<plugins::FecRecoveredPacket>
recover_flexfec(core::ByteSpan repair_payload,
                std::span<const plugins::FecMediaPacket> group) noexcept {
    if (repair_payload.size() < kFlexfecHeaderSize) {
        return core::Result<plugins::FecRecoveredPacket>::fail(
            core::ErrorCode::ProtocolError,
            "flexfec: the repair payload is too short for the FEC header (" +
                std::to_string(repair_payload.size()) + " bytes)");
    }
    if ((repair_payload[0] & 0x80u) != 0 || (repair_payload[0] & 0x40u) != 0) {
        return core::Result<plugins::FecRecoveredPacket>::fail(
            core::ErrorCode::ProtocolError,
            "flexfec: the repair packet is not a flexible-mask FEC packet "
            "(R/F bits set)");
    }
    // The FEC header's Length Recovery and TS Recovery fields (bytes
    // 2..7) are **not** read here: the recovered length and timestamp
    // come out of the XOR of the header bytes with the received
    // members' protected bit strings (recovery[4..7] below), which is
    // the value RFC 5109 §9.1 specifies.  Parsing them separately
    // would only re-read the same bytes.
    const std::uint16_t base = be16(repair_payload.subspan(8, 2));
    const std::uint8_t k = repair_payload[10] >> 5;
    if (k != 0) {
        return core::Result<plugins::FecRecoveredPacket>::fail(
            core::ErrorCode::ProtocolError,
            "flexfec: a multi-mask (k>0) repair packet is not decodable by "
            "this implementation");
    }
    const std::uint16_t mask = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(repair_payload[10] & 0x1Fu) << 10) |
        (static_cast<std::uint16_t>(repair_payload[11]) << 2) |
        (static_cast<std::uint16_t>(repair_payload[12] >> 6)));
    const core::ByteSpan xor_payload = repair_payload.subspan(kFlexfecHeaderSize);

    // The members of the group the mask names, and the members the
    // receiver actually has, both as offsets from the SN base.
    std::vector<std::uint16_t> group_offsets;
    for (std::uint16_t i = 0; i < kFlexfecMaxGroupSize; ++i) {
        if (mask & (static_cast<std::uint16_t>(0x4000u) >> i)) {
            group_offsets.push_back(i);
        }
    }
    std::vector<std::uint16_t> received_offsets;
    std::vector<const plugins::FecMediaPacket*> received;
    for (const plugins::FecMediaPacket& m : group) {
        const std::uint16_t offset = static_cast<std::uint16_t>(
            (static_cast<std::uint32_t>(m.seq) - static_cast<std::uint32_t>(base)) & 0xFFFFu);
        if (offset < kFlexfecMaxGroupSize &&
            (mask & (static_cast<std::uint16_t>(0x4000u) >> offset)) &&
            std::find(received_offsets.begin(), received_offsets.end(), offset) ==
                received_offsets.end()) {
            received_offsets.push_back(offset);
            received.push_back(&m);
        }
    }

    // Exactly one member must be missing for recovery.
    std::vector<std::uint16_t> missing_offsets;
    for (const std::uint16_t off : group_offsets) {
        if (std::find(received_offsets.begin(), received_offsets.end(), off) ==
            received_offsets.end()) {
            missing_offsets.push_back(off);
        }
    }
    if (missing_offsets.size() != 1) {
        return core::Result<plugins::FecRecoveredPacket>::fail(
            core::ErrorCode::NotFound,
            missing_offsets.empty()
                ? "flexfec: the group's mask names no missing member (all "
                  "members were received)"
                : "flexfec: the group's mask names " +
                      std::to_string(missing_offsets.size()) +
                      " missing members; recovery needs exactly one");
    }
    const std::uint16_t missing_seq = static_cast<std::uint16_t>(base + missing_offsets[0]);

    // Reconstruct the header: XOR the received members' protected bit
    // strings with the FEC header's recovery fields re-aligned to the
    // media bit-string layout (RFC 8627 §6.3.2).  The FEC header carries
    // length before TS and the SN base last, so the FEC bit string places
    // zeros at the media SN position, the TS recovery at the media TS
    // position and the length recovery at the media length position.
    std::array<std::uint8_t, 10> recovery{};
    recovery[0] = repair_payload[0];                    // R,F,P*,X*,CC* (media V,P,X,CC position)
    recovery[1] = repair_payload[1];                    // M*,PT*
    recovery[2] = 0;                                    // media SN position (skipped)
    recovery[3] = 0;
    std::copy_n(repair_payload.data() + 4, 4, recovery.data() + 4);  // TS*
    std::copy_n(repair_payload.data() + 2, 2, recovery.data() + 8);  // len*
    for (const plugins::FecMediaPacket* m : received) {
        const auto s = protected_string(*m);
        for (std::size_t i = 0; i < s.size(); ++i) recovery[i] ^= s[i];
    }
    const bool recovered_marker = (recovery[1] & 0x80u) != 0;
    const std::uint8_t recovered_pt = recovery[1] & 0x7Fu;
    const std::uint32_t recovered_ts =
        (static_cast<std::uint32_t>(recovery[4]) << 24) |
        (static_cast<std::uint32_t>(recovery[5]) << 16) |
        (static_cast<std::uint32_t>(recovery[6]) << 8) |
        static_cast<std::uint32_t>(recovery[7]);
    const std::uint16_t recovered_len = be16({recovery.data() + 8, 2});
    if (recovered_len > xor_payload.size()) {
        return core::Result<plugins::FecRecoveredPacket>::fail(
            core::ErrorCode::ProtocolError,
            "flexfec: the recovered length (" + std::to_string(recovered_len) +
                ") exceeds the repair payload (" +
                std::to_string(xor_payload.size()) + " bytes)");
    }

    // Reconstruct the payload: XOR the received members' payloads
    // (padded to the repair payload's length) with the repair payload
    // (RFC 8627 §6.3.3), then truncate to the recovered length.
    std::vector<std::uint8_t> recovered_payload(xor_payload.begin(), xor_payload.end());
    for (const plugins::FecMediaPacket* m : received) {
        for (std::size_t i = 0; i < xor_payload.size(); ++i) {
            const std::uint8_t byte =
                i < m->payload.size() ? m->payload[i] : 0x00u;
            recovered_payload[i] ^= byte;
        }
    }
    recovered_payload.resize(recovered_len);

    plugins::FecRecoveredPacket out;
    // The recovered packet belongs to the **media** stream, not to the
    // repair's stream: every member of the group shares one SSRC (a
    // group that mixed SSRCs was rejected above), and that SSRC is the
    // media stream's.  The receiver needs it to route the recovered
    // packet back into the media path.
    out.ssrc = group.empty() ? 0u : group.front().ssrc;
    out.seq = missing_seq;
    out.payload_type = recovered_pt;
    out.timestamp = recovered_ts;
    out.marker = recovered_marker;
    out.payload = std::move(recovered_payload);
    return core::Result<plugins::FecRecoveredPacket>::ok(std::move(out));
}

} // namespace nimrtc::fec
