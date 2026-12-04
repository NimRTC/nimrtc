/**
 * @file src/modules/fec/src/ulpfec.cpp
 * @brief The RFC 5109 ULPFEC format: the 80-bit protected strings, the
 *        FEC header and level-0 header, and the recovery of a missing
 *        member.
 *
 * The normative text (RFC 5109 §8.1): the protected bit string is "the
 * first 64 bits of the RTP header" followed by "the unsigned network-
 * ordered 16-bit representation of the length of the media packet in
 * bytes minus 12".  The FEC header's recovery fields are the XOR of the
 * members' protected bit strings (§7.3), the level-0 header carries the
 * protection length and the 16-bit mask (§7.4), and the repair payload
 * is the XOR of the members' bytes after the 12-byte RTP header, padded
 * to the longest member with zero octets (§8.2).  Recovery XORs the
 * received members' strings with the FEC header and their payloads with
 * the repair payload (§9.1, §9.2).
 */

#include <nimrtc/fec/fec.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <vector>

namespace nimrtc::fec {

namespace {

/** The protected bit string of one media packet: the first 64 bits of
 *  its RTP header plus the 16-bit length of everything after the 12-byte
 *  header (RFC 5109 §8.1).  The FEC header of ULPFEC aligns with this
 *  layout field-for-field, so the recovery XOR can use the header bytes
 *  directly. */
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
 *  account (RFC 5109 §7.3): the candidate whose members' wrap-adjusted
 *  offsets are the smallest.  Group sizes are at most the mask width, so
 *  this is exact. */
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

} // anonymous namespace

// ---------------------------------------------------------------------------
// Building a ULPFEC repair packet
// ---------------------------------------------------------------------------

core::Result<plugins::FecRepairPacket>
build_ulpfec_repair(std::span<const plugins::FecMediaPacket> group) noexcept {
    if (group.empty()) {
        return core::Result<plugins::FecRepairPacket>::fail(
            core::ErrorCode::InvalidArgument,
            "ulpfec: cannot build a repair packet for an empty group");
    }
    const std::uint32_t ssrc = group[0].ssrc;
    for (const plugins::FecMediaPacket& m : group) {
        if (m.ssrc != ssrc) {
            return core::Result<plugins::FecRepairPacket>::fail(
                core::ErrorCode::InvalidArgument,
                "ulpfec: a group must protect a single SSRC");
        }
    }

    const std::uint16_t base = lowest_seq(group);

    // The 16-bit mask can express offsets 0..15 from the SN base.  Track
    // the member with the largest offset for the repair timestamp (RFC
    // 5109 §7.2: the repair RTP header's TS is a media-clock value; the
    // deterministic stand-in is the highest-sequence member's TS).
    std::uint32_t protection_length = 0;
    std::uint16_t mask = 0;
    std::uint32_t highest_ts = group[0].timestamp;
    std::uint32_t highest_offset = 0;
    std::array<std::uint8_t, 10> xor_string{};
    for (const plugins::FecMediaPacket& m : group) {
        const std::uint32_t offset =
            (static_cast<std::uint32_t>(m.seq) - static_cast<std::uint32_t>(base)) & 0xFFFFu;
        if (offset > kUlpfecMaxGroupSize - 1) {
            return core::Result<plugins::FecRepairPacket>::fail(
                core::ErrorCode::InvalidArgument,
                "ulpfec: the group spans more than 16 sequence numbers");
        }
        mask = static_cast<std::uint16_t>(
            mask | (static_cast<std::uint16_t>(1u) << (15u - offset)));
        if (m.payload.size() > protection_length)
            protection_length = static_cast<std::uint32_t>(m.payload.size());
        if (offset >= highest_offset) {
            highest_offset = offset;
            highest_ts = m.timestamp;
        }
        const auto s = protected_string(m);
        for (std::size_t i = 0; i < s.size(); ++i) xor_string[i] ^= s[i];
    }

    // FEC header (RFC 5109 §7.3): the recovery fields are the XORed
    // protected bit string.  The E bit (0x80) and L bit (0x40) are 0
    // (no extension flag, short mask); P recovery is xor bit 5, X
    // recovery is xor bit 4, CC recovery is xor bits 3-0; M recovery is
    // xor bit 7 and PT recovery xor bits 6-0 of the second byte.
    plugins::FecRepairPacket repair;
    repair.ssrc = ssrc;
    repair.timestamp = highest_ts;
    repair.payload.reserve(kUlpfecPayloadPrefixSize + protection_length);
    repair.payload.push_back(static_cast<std::uint8_t>(xor_string[0] & 0x3Fu));
    repair.payload.push_back(xor_string[1]);
    put_be16(repair.payload, base);
    put_be32(repair.payload,
        (static_cast<std::uint32_t>(xor_string[4]) << 24) |
        (static_cast<std::uint32_t>(xor_string[5]) << 16) |
        (static_cast<std::uint32_t>(xor_string[6]) << 8) |
        static_cast<std::uint32_t>(xor_string[7]));
    put_be16(repair.payload, be16({xor_string.data() + 8, 2}));
    // Level-0 header (RFC 5109 §7.4): protection length + mask.
    put_be16(repair.payload, static_cast<std::uint16_t>(protection_length & 0xFFFFu));
    put_be16(repair.payload, mask);

    // Repair payload: the XOR of the members' bytes after the 12-byte
    // RTP header, padded to the longest member with zero octets.
    std::vector<std::uint8_t> xor_payload(protection_length, 0);
    for (const plugins::FecMediaPacket& m : group) {
        for (std::size_t i = 0; i < m.payload.size(); ++i) {
            xor_payload[i] ^= m.payload[i];
        }
    }
    repair.payload.insert(repair.payload.end(), xor_payload.begin(), xor_payload.end());
    return core::Result<plugins::FecRepairPacket>::ok(std::move(repair));
}

// ---------------------------------------------------------------------------
// Recovering a missing member
// ---------------------------------------------------------------------------

core::Result<plugins::FecRecoveredPacket>
recover_ulpfec(core::ByteSpan repair_payload,
               std::span<const plugins::FecMediaPacket> group) noexcept {
    if (repair_payload.size() < kUlpfecPayloadPrefixSize) {
        return core::Result<plugins::FecRecoveredPacket>::fail(
            core::ErrorCode::ProtocolError,
            "ulpfec: the repair payload is too short for the FEC and "
            "level-0 headers (" +
                std::to_string(repair_payload.size()) + " bytes)");
    }
    const std::uint16_t base = be16(repair_payload.subspan(2, 2));
    // The FEC header's TS Recovery and Length Recovery fields (bytes
    // 4..9) are **not** read here: the recovered timestamp and length
    // come out of the XOR of the header bytes with the received
    // members' protected bit strings (recovery[4..7] / recovery[8..9]
    // below), which is the value RFC 5109 §9.1 specifies.  Parsing them
    // separately would only re-read the same bytes.
    const std::uint16_t protection_length = be16(repair_payload.subspan(10, 2));
    const std::uint16_t mask = be16(repair_payload.subspan(12, 2));
    const core::ByteSpan xor_payload = repair_payload.subspan(kUlpfecPayloadPrefixSize);

    if (xor_payload.size() != protection_length) {
        return core::Result<plugins::FecRecoveredPacket>::fail(
            core::ErrorCode::ProtocolError,
            "ulpfec: the repair payload does not match the protection "
            "length field (" +
                std::to_string(xor_payload.size()) + " vs " +
                std::to_string(protection_length) + " bytes)");
    }

    // The members of the group the mask names, and the members the
    // receiver actually has, both as offsets from the SN base.
    std::vector<std::uint16_t> group_offsets;
    for (std::uint16_t i = 0; i < 16; ++i) {
        if (mask & (static_cast<std::uint16_t>(0x8000u) >> i)) {
            group_offsets.push_back(i);
        }
    }
    std::vector<std::uint16_t> received_offsets;
    std::vector<const plugins::FecMediaPacket*> received;
    for (const plugins::FecMediaPacket& m : group) {
        const std::uint16_t offset = static_cast<std::uint16_t>(
            (static_cast<std::uint32_t>(m.seq) - static_cast<std::uint32_t>(base)) & 0xFFFFu);
        if (offset < 16 && (mask & (static_cast<std::uint16_t>(0x8000u) >> offset)) &&
            std::find(received_offsets.begin(), received_offsets.end(), offset) == received_offsets.end()) {
            received_offsets.push_back(offset);
            received.push_back(&m);
        }
    }

    // Exactly one member must be missing for recovery.
    std::vector<std::uint16_t> missing_offsets;
    for (const std::uint16_t off : group_offsets) {
        if (std::find(received_offsets.begin(), received_offsets.end(), off) == received_offsets.end()) {
            missing_offsets.push_back(off);
        }
    }
    if (missing_offsets.size() != 1) {
        return core::Result<plugins::FecRecoveredPacket>::fail(
            core::ErrorCode::NotFound,
            missing_offsets.empty()
                ? "ulpfec: the group's mask names no missing member (all "
                  "members were received)"
                : "ulpfec: the group's mask names " +
                      std::to_string(missing_offsets.size()) +
                      " missing members; recovery needs exactly one");
    }
    const std::uint16_t missing_seq = static_cast<std::uint16_t>(base + missing_offsets[0]);

    // Reconstruct the header: XOR the received members' protected bit
    // strings with the FEC header's 80 bits (RFC 5109 §9.1).  The ULPFEC
    // FEC header aligns field-for-field with the protected bit string,
    // so the raw header bytes are the FEC bit string.
    std::array<std::uint8_t, 10> recovery{};
    std::copy_n(repair_payload.data(), kUlpfecHeaderSize, recovery.data());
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
            "ulpfec: the recovered length (" + std::to_string(recovered_len) +
                ") exceeds the protection length (" +
                std::to_string(protection_length) + ")");
    }

    // Reconstruct the payload: XOR the received members' payloads
    // (padded to the protection length) with the repair payload (RFC
    // 5109 §9.2), then truncate to the recovered length.
    std::vector<std::uint8_t> recovered_payload(xor_payload.begin(), xor_payload.end());
    for (const plugins::FecMediaPacket* m : received) {
        for (std::size_t i = 0; i < protection_length; ++i) {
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
