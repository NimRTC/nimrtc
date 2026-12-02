/**
 * @file src/modules/fec/tests/test_flexfec.cpp
 * @brief v1.4 R2 (FEC slice, acceptance #2) — the RFC 8627 FlexFEC format
 *        (F=0 flexible mask, one source SSRC), pinned byte-exact against a
 *        golden repair packet.
 *
 * The golden vector: the same four-member group as the ULPFEC test (SNs
 * 100..103, PT 0x66, markers 1/0/0/0, TSs 1..4), producing the repair
 * payload
 *
 *   00 80 00 07 00 00 00 04 00 64 1E 00 00 99 BB BB 99
 *
 *   | field            | bytes    | value              |
 *   |------------------|----------|--------------------|
 *   | R F P* X* CC*    | [0]      | 00                 |
 *   | M* PT*           | [1]      | 80                 |
 *   | length recovery  | [2-3]    | 0007 (XOR 3,2,4,2) |
 *   | TS recovery      | [4-7]    | 00000004 (XOR 1..4)|
 *   | SN base          | [8-9]    | 0064 (100)         |
 *   | k | mask         | [10-12]  | 1E 00 00           |
 *   | XOR payload      | [13..]   | 99 BB BB 99        |
 *
 * (RFC 8627 §4.2.2.1 Figure 12: FlexFEC carries length recovery *before*
 * TS recovery and the SN base last, unlike ULPFEC; the k=0 flexible mask
 * is 15 bits, mask[j] protecting base+j at bit 14-j.)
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

/** The four-member group the golden vectors pin (same group as the ULPFEC
 *  test, so the XOR payloads agree).  The payload buffers are owned here. */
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

/** The RFC 8627 golden repair payload for GoldenGroup. */
constexpr std::array<std::uint8_t, 17> kFlexfecGolden{
    0x00, 0x80, 0x00, 0x07, 0x00, 0x00, 0x00, 0x04, 0x00,
    0x64, 0x1E, 0x00, 0x00, 0x99, 0xBB, 0xBB, 0x99};

TEST(FlexfecFormat, RepairPacketMatchesRfc8627Golden) {
    GoldenGroup g;
    const auto repair = nimrtc::fec::build_flexfec_repair(g.group());
    ASSERT_TRUE(repair.ok()) << repair.error().message();

    EXPECT_EQ(repair.value().ssrc, GoldenGroup::kSsrc);
    EXPECT_EQ(repair.value().timestamp, 4u);
    ASSERT_EQ(repair.value().payload.size(), kFlexfecGolden.size());
    EXPECT_TRUE(std::equal(repair.value().payload.begin(), repair.value().payload.end(),
                           kFlexfecGolden.begin()));
}

TEST(FlexfecFormat, RecoveryRestoresTheMissingMember) {
    GoldenGroup g;
    const auto members = g.group();
    const auto repair  = nimrtc::fec::build_flexfec_repair(members);
    ASSERT_TRUE(repair.ok());

    const std::array<FecMediaPacket, 3> received{members[0], members[1], members[3]};
    const auto recovered = nimrtc::fec::recover_flexfec(repair.value().payload, received);
    ASSERT_TRUE(recovered.ok()) << recovered.error().message();

    EXPECT_EQ(recovered.value().seq, 102u);
    EXPECT_EQ(recovered.value().payload_type, 0x66u);
    EXPECT_EQ(recovered.value().timestamp, 3u);
    EXPECT_FALSE(recovered.value().marker);
    EXPECT_EQ(recovered.value().payload,
              (std::vector<std::uint8_t>{0x66, 0x77, 0x88, 0x99}));
}

TEST(FlexfecFormat, EverySingleMissingMemberIsRecoverable) {
    GoldenGroup g;
    const auto members = g.group();
    const auto repair  = nimrtc::fec::build_flexfec_repair(members);
    ASSERT_TRUE(repair.ok());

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
        const auto recovered = nimrtc::fec::recover_flexfec(repair.value().payload, received);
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

TEST(FlexfecFormat, EmptyGroupIsRejected) {
    const std::array<FecMediaPacket, 0> empty{};
    const auto repair = nimrtc::fec::build_flexfec_repair(empty);
    ASSERT_FALSE(repair.ok());
    EXPECT_EQ(repair.error().code(), nimrtc::core::ErrorCode::InvalidArgument);
}

TEST(FlexfecFormat, MixedSsrcGroupIsRejected) {
    GoldenGroup g;
    auto members = g.group();
    members[2].ssrc = 0xDEADBEEFu;
    const auto repair = nimrtc::fec::build_flexfec_repair(members);
    ASSERT_FALSE(repair.ok());
    EXPECT_EQ(repair.error().code(), nimrtc::core::ErrorCode::InvalidArgument);
}

TEST(FlexfecFormat, GroupSpanningMoreThan15SequenceNumbersIsRejected) {
    // 16 members, SNs 100..115: the top offset (15) exceeds the 15-bit
    // flexible mask width.
    std::vector<std::uint8_t> pl{0x10};
    std::array<FecMediaPacket, 16> members{};
    for (std::size_t i = 0; i < members.size(); ++i) {
        FecMediaPacket m{};
        m.ssrc         = 1;
        m.seq          = static_cast<std::uint16_t>(100 + i);
        m.payload_type = 0x60;
        m.payload      = nimrtc::core::ByteSpan{pl.data(), pl.size()};
        members[i]     = m;
    }
    const auto repair = nimrtc::fec::build_flexfec_repair(members);
    ASSERT_FALSE(repair.ok());
    EXPECT_EQ(repair.error().code(), nimrtc::core::ErrorCode::InvalidArgument);
}

TEST(FlexfecFormat, TruncatedRepairPayloadIsAProtocolError) {
    GoldenGroup g;
    const std::array<std::uint8_t, 12> too_short{0};
    const auto recovered = nimrtc::fec::recover_flexfec(too_short, g.group());
    ASSERT_FALSE(recovered.ok());
    EXPECT_EQ(recovered.error().code(), nimrtc::core::ErrorCode::ProtocolError);
}

TEST(FlexfecFormat, RepairPacketWithRFBitsIsAProtocolError) {
    // The R or F bit set means the repair packet is a different FlexFEC
    // shape (non-flexible mask / FEC reordering), which this slice's
    // implementation does not decode.
    GoldenGroup g;
    const auto members = g.group();
    const auto repair  = nimrtc::fec::build_flexfec_repair(members);
    ASSERT_TRUE(repair.ok());
    auto payload = repair.value().payload;
    payload[0] = static_cast<std::uint8_t>(payload[0] | 0xC0u);
    const auto recovered = nimrtc::fec::recover_flexfec(payload, members);
    ASSERT_FALSE(recovered.ok());
    EXPECT_EQ(recovered.error().code(), nimrtc::core::ErrorCode::ProtocolError);
}

TEST(FlexfecFormat, MultiMaskRepairPacketIsAProtocolError) {
    GoldenGroup g;
    const auto members = g.group();
    const auto repair  = nimrtc::fec::build_flexfec_repair(members);
    ASSERT_TRUE(repair.ok());
    auto payload = repair.value().payload;
    payload[10] = static_cast<std::uint8_t>(payload[10] | 0xE0u);  // k=7
    const auto recovered = nimrtc::fec::recover_flexfec(payload, members);
    ASSERT_FALSE(recovered.ok());
    EXPECT_EQ(recovered.error().code(), nimrtc::core::ErrorCode::ProtocolError);
}

TEST(FlexfecFormat, RecoveredLengthBeyondRepairPayloadIsAProtocolError) {
    // Corrupt the length-recovery field (bytes 2-3) to 0x00FF.  XORing the
    // received members' lengths (3^2^2 = 3) recovers 0xFC — far beyond the
    // 4-byte XOR payload the repair packet carries.
    GoldenGroup g;
    const auto members = g.group();
    const auto repair  = nimrtc::fec::build_flexfec_repair(members);
    ASSERT_TRUE(repair.ok());
    auto payload = repair.value().payload;
    payload[2] = 0x00;
    payload[3] = 0xFF;
    const std::array<FecMediaPacket, 3> received{members[0], members[1], members[3]};
    const auto recovered = nimrtc::fec::recover_flexfec(payload, received);
    ASSERT_FALSE(recovered.ok());
    EXPECT_EQ(recovered.error().code(), nimrtc::core::ErrorCode::ProtocolError);
}

TEST(FlexfecFormat, TwoMissingMembersAreNotFound) {
    GoldenGroup g;
    const auto members = g.group();
    const auto repair  = nimrtc::fec::build_flexfec_repair(members);
    ASSERT_TRUE(repair.ok());

    const std::array<FecMediaPacket, 2> received{members[0], members[1]};
    const auto recovered = nimrtc::fec::recover_flexfec(repair.value().payload, received);
    ASSERT_FALSE(recovered.ok());
    EXPECT_EQ(recovered.error().code(), nimrtc::core::ErrorCode::NotFound);
}

TEST(FlexfecFormat, AllMembersReceivedIsNotFound) {
    GoldenGroup g;
    const auto members = g.group();
    const auto repair  = nimrtc::fec::build_flexfec_repair(members);
    ASSERT_TRUE(repair.ok());

    const auto recovered = nimrtc::fec::recover_flexfec(repair.value().payload, members);
    ASSERT_FALSE(recovered.ok());
    EXPECT_EQ(recovered.error().code(), nimrtc::core::ErrorCode::NotFound);
}

}  // namespace
