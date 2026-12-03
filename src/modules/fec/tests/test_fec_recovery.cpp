/**
 * @file src/modules/fec/tests/test_fec_recovery.cpp
 * @brief v1.4 R2 (FEC slice, acceptance #3) — recovery: drop one media
 *        packet, recover it from the FEC stream, for both schemes, through
 *        the `plugins::IRedundancyCodec` seam (the only way the engine
 *        reaches FEC).
 *
 * The format functions are pinned byte-exact by the ULPFEC / FlexFEC
 * golden tests.  This file drives the *seam*: it resolves "ulpfec" and
 * "flexfec" through `plugins::resolve_redundancy_codec()`, builds the
 * repair packet with `encode_fec_repair()` and recovers the dropped member
 * with `decode_fec_repair()` — the exact calls the engine makes — and pins
 * the negative controls (a corrupt repair packet is a `ProtocolError`, two
 * missing members are `NotFound`).
 */

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

#include <nimrtc/core/bytes.hpp>
#include <nimrtc/core/registry.hpp>
#include <nimrtc/fec/fec.hpp>
#include <nimrtc/plugins/redundancy_codec.hpp>

namespace {

using nimrtc::plugins::FecMediaPacket;
using nimrtc::plugins::IRedundancyCodec;
using nimrtc::plugins::IRedundancyCodecFactory;

/** The four-member group the golden tests pin.  The payload buffers are
 *  owned here so the non-owning spans stay valid. */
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

class FecRecoveryTest : public ::testing::TestWithParam<std::string_view> {
protected:
    static void SetUpTestSuite() {
        // Force fec_codec.o into this binary so the "ulpfec" / "flexfec"
        // static registrars run (Q1-a).  The engine's full registration
        // chain is not referenced here: this is a module-only binary (it
        // links nimrtc::fec + nimrtc::core, not the engine), and the seam's
        // `resolve_redundancy_codec()` needs only the codec registry slot.
        nimrtc::fec::register_default_plugins();
    }

    /** The codec registered under the scheme under test. */
    const IRedundancyCodec* codec() {
        const IRedundancyCodecFactory* factory =
            nimrtc::plugins::resolve_redundancy_codec(GetParam());
        EXPECT_NE(factory, nullptr) << "the \"" << GetParam()
                                    << "\" factory must be registered";
        return factory ? factory->create() : nullptr;
    }
};

TEST_P(FecRecoveryTest, TheSchemeIsResolvableAndAnswersItsSchemeId) {
    const IRedundancyCodec* c = codec();
    ASSERT_NE(c, nullptr);
    EXPECT_EQ(c->scheme_id(), GetParam());
}

TEST_P(FecRecoveryTest, ADroppedMemberIsRecoveredFromTheFecStream) {
    const IRedundancyCodec* c = codec();
    ASSERT_NE(c, nullptr);

    GoldenGroup g;
    const auto members = g.group();
    const auto repair  = c->encode_fec_repair(members);
    ASSERT_TRUE(repair.ok()) << repair.error().message();
    EXPECT_EQ(repair.value().ssrc, GoldenGroup::kSsrc);

    struct Expected { std::uint16_t seq; std::uint32_t ts; bool marker; std::vector<std::uint8_t> pl; };
    const std::array<Expected, 4> expected{
        Expected{100, 1, true,  {0x11, 0x22, 0x33}},
        Expected{101, 2, false, {0x44, 0x55}},
        Expected{102, 3, false, {0x66, 0x77, 0x88, 0x99}},
        Expected{103, 4, false, {0xAA, 0xBB}},
    };

    // Drop each member in turn; the receiver holds the other three plus the
    // repair packet, and recovers the dropped one.
    for (std::size_t drop = 0; drop < members.size(); ++drop) {
        std::vector<FecMediaPacket> received;
        for (std::size_t i = 0; i < members.size(); ++i) {
            if (i != drop) received.push_back(members[i]);
        }
        const auto recovered = c->decode_fec_repair(repair.value().payload, received);
        ASSERT_TRUE(recovered.ok())
            << GetParam() << ": dropping member " << drop << " must be recoverable: "
            << recovered.error().message();
        EXPECT_EQ(recovered.value().seq, expected[drop].seq);
        EXPECT_EQ(recovered.value().payload_type, 0x66u);
        EXPECT_EQ(recovered.value().timestamp, expected[drop].ts);
        EXPECT_EQ(recovered.value().marker, expected[drop].marker);
        EXPECT_EQ(recovered.value().payload, expected[drop].pl)
            << GetParam() << ": the payload of dropped member " << drop;
    }
}

TEST_P(FecRecoveryTest, ACorruptRepairPayloadIsAProtocolError) {
    const IRedundancyCodec* c = codec();
    ASSERT_NE(c, nullptr);

    GoldenGroup g;
    const auto members = g.group();
    const auto repair  = c->encode_fec_repair(members);
    ASSERT_TRUE(repair.ok());

    // A repair payload truncated to the FEC header(s) — no XOR repair
    // payload — is malformed: ULPFEC's protection-length field disagrees
    // with the trailing bytes, and FlexFEC's recovered length exceeds the
    // empty repair payload.  The recovery must reject it, not fabricate a
    // media packet.
    const std::size_t header_size = GetParam() == "ulpfec"
                                        ? nimrtc::fec::kUlpfecPayloadPrefixSize
                                        : nimrtc::fec::kFlexfecHeaderSize;
    const nimrtc::core::ByteSpan truncated{repair.value().payload.data(), header_size};
    const std::array<FecMediaPacket, 3> received{members[0], members[1], members[2]};
    const auto recovered = c->decode_fec_repair(truncated, received);
    ASSERT_FALSE(recovered.ok());
    EXPECT_EQ(recovered.error().code(), nimrtc::core::ErrorCode::ProtocolError);
}

TEST_P(FecRecoveryTest, TwoMissingMembersCannotBeRecovered) {
    const IRedundancyCodec* c = codec();
    ASSERT_NE(c, nullptr);

    GoldenGroup g;
    const auto members = g.group();
    const auto repair  = c->encode_fec_repair(members);
    ASSERT_TRUE(repair.ok());

    const std::array<FecMediaPacket, 2> received{members[0], members[1]};
    const auto recovered = c->decode_fec_repair(repair.value().payload, received);
    ASSERT_FALSE(recovered.ok());
    EXPECT_EQ(recovered.error().code(), nimrtc::core::ErrorCode::NotFound);
}

INSTANTIATE_TEST_SUITE_P(Schemes, FecRecoveryTest,
                         ::testing::Values("ulpfec", "flexfec"));

}  // namespace
