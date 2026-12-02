/**
 * @file src/modules/fec/tests/test_ulpfec.cpp
 * @brief v1.4 R2 (FEC slice, acceptance #1) — the RFC 5109 ULPFEC format,
 *        pinned byte-exact against a golden repair packet.
 *
 * The golden vector: a four-member group (all one SSRC, PT 0x66)
 *
 *   | member | SN  | marker | TS | payload (after the 12-byte RTP header) |
 *   |--------|-----|--------|----|-----------------------------------------|
 *   | P0     | 100 | 1      | 1  | 11 22 33                                |
 *   | P1     | 101 | 0      | 2  | 44 55                                   |
 *   | P2     | 102 | 0      | 3  | 66 77 88 99                             |
 *   | P3     | 103 | 0      | 4  | AA BB                                   |
 *
 * produces the repair payload
 *
 *   00 80 00 64 00 00 00 04 00 07 00 04 F0 00 99 BB BB 99
 *
 *   | field              | bytes    | value              |
 *   |--------------------|----------|--------------------|
 *   | P* X* CC*          | [0]      | 00 (E=L=0, P=X=0)  |
 *   | M* PT*             | [1]      | 80 (M*=1, PT*=0)   |
 *   | SN base            | [2-3]    | 0064 (100)         |
 *   | TS recovery        | [4-7]    | 00000004 (XOR 1..4)|
 *   | length recovery    | [8-9]    | 0007 (XOR 3,2,4,2) |
 *   | protection length  | [10-11]  | 0004 (the longest) |
 *   | mask               | [12-13]  | F000 (SNs 100..103)|
 *   | XOR payload        | [14..]   | 99 BB BB 99        |
 *
 * (RFC 5109 §7.3 FEC header, §7.4 level-0 header, §8.2 repair payload.)
 */

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

#include <nimrtc/core/bytes.hpp>
#include <nimrtc/fec/fec.hpp>
#include <nimrtc/plugins/redundancy_codec.hpp>

namespace {

using nimrtc::plugins::FecMediaPacket;

/** The four-member group the golden vectors pin.  The payload buffers are
 *  owned here so the non-owning `FecMediaPacket::payload` spans stay valid
 *  for the duration of each test. */
class GoldenGroup {
public:
    std::array<FecMediaPacket, 4> group() {
        std::array<FecMediaPacket, 4> out{};
        out[0] = member(kSsrc, 100, 0x66, 1, true,  p0_);
        out[1] = member(kSsrc, 101, 0x66, 2, false, p1_);
        out[2] = member(kSsrc, 102, 0x66, 3, false, p2_);
        out[3] = member(kSsrc, 103, 0x66, 4, false, p3_);
        return out;
    }

    static constexpr std::uint32_t kSsrc = 0x11223344u;

private:
    static FecMediaPacket member(std::uint32_t ssrc, std::uint16_t seq,
                                 std::uint8_t pt, std::uint32_t ts,
                                 bool marker, const std::vector<std::uint8_t>& pl) {
        FecMediaPacket m{};
        m.ssrc         = ssrc;
        m.seq          = seq;
        m.payload_type = pt;
        m.timestamp    = ts;
        m.marker       = marker;
        m.payload      = nimrtc::core::ByteSpan{pl.data(), pl.size()};
        return m;
    }

    std::vector<std::uint8_t> p0_{0x11, 0x22, 0x33};
    std::vector<std::uint8_t> p1_{0x44, 0x55};
    std::vector<std::uint8_t> p2_{0x66, 0x77, 0x88, 0x99};
    std::vector<std::uint8_t> p3_{0xAA, 0xBB};
};

/** The RFC 5109 golden repair payload for GoldenGroup. */
constexpr std::array<std::uint8_t, 18> kUlpfecGolden{
    0x00, 0x80, 0x00, 0x64, 0x00, 0x00, 0x00, 0x04, 0x00,
    0x07, 0x00, 0x04, 0xF0, 0x00, 0x99, 0xBB, 0xBB, 0x99};

/** The recovered payload of the missing member (SN 102). */
constexpr std::array<std::uint8_t, 4> kRecoveredPayload{0x66, 0x77, 0x88, 0x99};

TEST(UlpfecFormat, RepairPacketMatchesRfc5109Golden) {
    GoldenGroup g;
    const auto repair = nimrtc::fec::build_ulpfec_repair(g.group());
    ASSERT_TRUE(repair.ok()) << repair.error().message();

    EXPECT_EQ(repair.value().ssrc, GoldenGroup::kSsrc);
    // The repair header TS is the highest-sequence member's media TS.
    EXPECT_EQ(repair.value().timestamp, 4u);
    ASSERT_EQ(repair.value().payload.size(), kUlpfecGolden.size());
    EXPECT_TRUE(std::equal(repair.value().payload.begin(), repair.value().payload.end(),
                           kUlpfecGolden.begin()));
}

TEST(UlpfecFormat, RecoveryRestoresTheMissingMember) {
    GoldenGroup g;
    const auto members = g.group();
    const auto repair  = nimrtc::fec::build_ulpfec_repair(members);
    ASSERT_TRUE(repair.ok());

    // Drop SN 102 (the third member): the receiver holds 100, 101 and 103.
    const std::array<FecMediaPacket, 3> received{members[0], members[1], members[3]};
    const auto recovered = nimrtc::fec::recover_ulpfec(repair.value().payload, received);
    ASSERT_TRUE(recovered.ok()) << recovered.error().message();

    EXPECT_EQ(recovered.value().seq, 102u);
    EXPECT_EQ(recovered.value().payload_type, 0x66u);
    EXPECT_EQ(recovered.value().timestamp, 3u);
    EXPECT_FALSE(recovered.value().marker);
    EXPECT_EQ(recovered.value().payload,
              std::vector<std::uint8_t>(kRecoveredPayload.begin(), kRecoveredPayload.end()));
}

TEST(UlpfecFormat, EverySingleMissingMemberIsRecoverable) {
    GoldenGroup g;
    const auto members = g.group();
    const auto repair  = nimrtc::fec::build_ulpfec_repair(members);
    ASSERT_TRUE(repair.ok());

    // Drop each of the four members in turn.  Each member has its own
    // payload, timestamp and marker, so every drop must recover *that*
    // member's bytes exactly.
    struct Expected { std::uint16_t seq; std::uint32_t ts; bool marker; std::vector<std::uint8_t> pl; };
    const std::array<Expected, 4> expected{
        Expected{100, 1, true,  {0x11, 0x22, 0x33}},
        Expected{101, 2, false, {0x44, 0x55}},
        Expected{102, 3, false, {0x66, 0x77, 0x88, 0x99}},
        Expected{103, 4, false, {0xAA, 0xBB}},
    };
    for (std::size_t drop = 0; drop < members.size(); ++drop) {
        std::vector<FecMediaPacket> received;
        for (std::size_t i = 0; i < members.size(); ++i) {
            if (i != drop) received.push_back(members[i]);
        }
        const auto recovered = nimrtc::fec::recover_ulpfec(repair.value().payload, received);
        ASSERT_TRUE(recovered.ok())
            << "dropping member " << drop << " must be recoverable: "
            << recovered.error().message();
        EXPECT_EQ(recovered.value().seq, expected[drop].seq);
        EXPECT_EQ(recovered.value().payload_type, 0x66u);
        EXPECT_EQ(recovered.value().timestamp, expected[drop].ts);
        EXPECT_EQ(recovered.value().marker, expected[drop].marker);
        EXPECT_EQ(recovered.value().payload, expected[drop].pl)
            << "the payload of dropped member " << drop;
    }
}

// ---------------------------------------------------------------------------
// Error paths
// ---------------------------------------------------------------------------

TEST(UlpfecFormat, EmptyGroupIsRejected) {
    const std::array<FecMediaPacket, 0> empty{};
    const auto repair = nimrtc::fec::build_ulpfec_repair(empty);
    ASSERT_FALSE(repair.ok());
    EXPECT_EQ(repair.error().code(), nimrtc::core::ErrorCode::InvalidArgument);
}

TEST(UlpfecFormat, MixedSsrcGroupIsRejected) {
    GoldenGroup g;
    auto members = g.group();
    members[2].ssrc = 0xDEADBEEFu;
    const auto repair = nimrtc::fec::build_ulpfec_repair(members);
    ASSERT_FALSE(repair.ok());
    EXPECT_EQ(repair.error().code(), nimrtc::core::ErrorCode::InvalidArgument);
}

TEST(UlpfecFormat, GroupSpanningMoreThan16SequenceNumbersIsRejected) {
    // 17 members, SNs 100..116: the top offset (16) exceeds the 16-bit
    // mask width, so no repair packet can name every member.
    std::vector<std::uint8_t> pl{0x10};
    std::array<FecMediaPacket, 17> members{};
    for (std::size_t i = 0; i < members.size(); ++i) {
        FecMediaPacket m{};
        m.ssrc         = 1;
        m.seq          = static_cast<std::uint16_t>(100 + i);
        m.payload_type = 0x60;
        m.payload      = nimrtc::core::ByteSpan{pl.data(), pl.size()};
        members[i]     = m;
    }
    const auto repair = nimrtc::fec::build_ulpfec_repair(members);
    ASSERT_FALSE(repair.ok());
    EXPECT_EQ(repair.error().code(), nimrtc::core::ErrorCode::InvalidArgument);
}

TEST(UlpfecFormat, TruncatedRepairPayloadIsAProtocolError) {
    GoldenGroup g;
    const std::array<std::uint8_t, 4> too_short{0, 0, 0, 0};
    const auto recovered = nimrtc::fec::recover_ulpfec(too_short, g.group());
    ASSERT_FALSE(recovered.ok());
    EXPECT_EQ(recovered.error().code(), nimrtc::core::ErrorCode::ProtocolError);
}

TEST(UlpfecFormat, RepairPayloadMismatchingProtectionLengthIsAProtocolError) {
    // The header declares protection length 4 but the trailing XOR payload
    // is one byte short.
    std::vector<std::uint8_t> payload(kUlpfecGolden.begin(), kUlpfecGolden.end());
    payload.pop_back();
    GoldenGroup g;
    const auto recovered = nimrtc::fec::recover_ulpfec(payload, g.group());
    ASSERT_FALSE(recovered.ok());
    EXPECT_EQ(recovered.error().code(), nimrtc::core::ErrorCode::ProtocolError);
}

TEST(UlpfecFormat, RecoveredLengthBeyondProtectionLengthIsAProtocolError) {
    // Corrupt the length-recovery field (bytes 8-9) to 0x00FF.  XORing the
    // received members' lengths (3^2^2 = 3) recovers 0xFC — far beyond the
    // protection length of 4.
    std::vector<std::uint8_t> payload(kUlpfecGolden.begin(), kUlpfecGolden.end());
    payload[8] = 0x00;
    payload[9] = 0xFF;
    GoldenGroup g;
    const auto members = g.group();
    const std::array<FecMediaPacket, 3> received{members[0], members[1], members[3]};
    const auto recovered = nimrtc::fec::recover_ulpfec(payload, received);
    ASSERT_FALSE(recovered.ok());
    EXPECT_EQ(recovered.error().code(), nimrtc::core::ErrorCode::ProtocolError);
}

TEST(UlpfecFormat, TwoMissingMembersAreNotFound) {
    GoldenGroup g;
    const auto members = g.group();
    const auto repair  = nimrtc::fec::build_ulpfec_repair(members);
    ASSERT_TRUE(repair.ok());

    const std::array<FecMediaPacket, 2> received{members[0], members[1]};
    const auto recovered = nimrtc::fec::recover_ulpfec(repair.value().payload, received);
    ASSERT_FALSE(recovered.ok());
    EXPECT_EQ(recovered.error().code(), nimrtc::core::ErrorCode::NotFound);
}

TEST(UlpfecFormat, AllMembersReceivedIsNotFound) {
    GoldenGroup g;
    const auto members = g.group();
    const auto repair  = nimrtc::fec::build_ulpfec_repair(members);
    ASSERT_TRUE(repair.ok());

    const auto recovered = nimrtc::fec::recover_ulpfec(repair.value().payload, members);
    ASSERT_FALSE(recovered.ok());
    EXPECT_EQ(recovered.error().code(), nimrtc::core::ErrorCode::NotFound);
}

}  // namespace
