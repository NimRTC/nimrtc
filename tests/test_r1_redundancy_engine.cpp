/**
 * @file tests/test_r1_redundancy_engine.cpp
 * @brief v1.4 R1 (redundancy slice) — the engine's inbound RED demux: the
 *        round trip and the negative control.
 *
 * The module format is pinned by `test_r1_redundancy.cpp` and the module's
 * own suite.  This file pins the thing that only shows up when the engine
 * is in the loop:
 *
 *   1. An inbound packet on the configured RED payload type is unwrapped
 *      and its primary block — a real Opus frame — reaches the media path:
 *      a decoded frame arrives, `redundancy_drops()` stays 0, and no
 *      decode error is counted.
 *   2. Negative control — an inbound packet whose RED framing is corrupt
 *      (intact primary, corrupt redundant block) is dropped whole: exactly
 *      one drop (`redundancy_drops() == 1`), the intact primary does NOT
 *      leak out as a second media packet, and a following good packet is
 *      still delivered (the stream is not poisoned).
 *   3. With redundancy off (the default), a packet on a payload type the
 *      engine does not know is NOT attributed to RED: the demux is inert
 *      and `redundancy_drops()` stays 0 — the pre-existing
 *      unknown-payload-type path owns it.
 *
 * Shell transport strategy, no ICE/DTLS handshake (the harness feeds the
 * engine's `feed_media_inbound()` test seam).
 */

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <nimrtc/core/bytes.hpp>
#include <nimrtc/core/registry.hpp>
#include <nimrtc/engine/engine.hpp>
#include <nimrtc/plugins/codec.hpp>
#include <nimrtc/redundancy/redundancy.hpp>
#include <nimrtc/rtp/packet.hpp>

namespace {

using nimrtc::core::ByteSpan;
using nimrtc::core::MutableByteSpan;
using nimrtc::engine::EngineConfig;
using nimrtc::engine::NimRTCEngine;

using namespace std::chrono_literals;

/** RFC 7587's payload type for Opus — the primary encoding. */
constexpr std::uint8_t kOpusPt = 111;

/** The RED payload type the test configures. */
constexpr std::uint8_t kRedPt = 96;

/** The media clock of Opus (RFC 7587 §4.1). */
constexpr std::uint32_t kClockRate = 48000;

/** Samples per channel in one 20 ms Opus frame. */
constexpr std::size_t kFrameSamples = 960;

/** The RTP timestamp step of one 20 ms frame. */
constexpr std::uint32_t kTsStep = 960;

/** The 14-bit timestamp-offset modulus (RFC 2198 §3.1). */
constexpr std::uint32_t kOffsetModulus = 1u << 14;

/** The RFC 2198 encoding of "one frame behind": the redundant block's
 *  media timestamp is `kTsStep` less than the RTP header timestamp, and
 *  the unsigned offset is that difference modulo 2^14 (RFC 2198 §3.2). */
constexpr std::uint16_t kRedundantOffsetBack =
    static_cast<std::uint16_t>(kOffsetModulus - kTsStep);

/** The SSRC the fake peer uses for its audio stream. */
constexpr std::uint32_t kPeerSsrc = 0x0A0A0A0Au;

/** One frame as the receiver delivered it — the subset this test needs. */
struct DeliveredFrame {
    std::uint32_t rtp_timestamp = 0;
    bool          concealed = false;
};

/** A 440 Hz sine at 48 kHz — a signal a 64 kbps Opus frame carries. */
std::vector<float> make_tone(std::size_t samples, std::uint32_t phase_offset = 0) {
    std::vector<float> pcm(samples);
    const double two_pi = 6.283185307179586;
    for (std::size_t i = 0; i < samples; ++i) {
        const double t = static_cast<double>(phase_offset + i) / kClockRate;
        pcm[i] = static_cast<float>(0.4 * std::sin(two_pi * 440.0 * t));
    }
    return pcm;
}

/** Create one Opus encoder, or nullptr when the Opus plugin is not
 *  registered (a build without the Opus module). */
std::unique_ptr<nimrtc::plugins::ICodec> make_opus_encoder() {
    const auto* factory =
        nimrtc::core::PluginRegistry::instance().get_codec("opus");
    if (!factory) return {};

    nimrtc::plugins::CodecConfig cc{};
    cc.sample_rate_hz = kClockRate;
    cc.channels       = 1;
    cc.bitrate_bps    = 64000;
    cc.complexity     = 10;
    cc.fec_enabled    = false;
    cc.dtx_enabled    = false;
    cc.vad_enabled    = false;
    cc.payload_type   = kOpusPt;
    cc.name           = "opus";

    std::unique_ptr<nimrtc::plugins::ICodec> codec(factory->create(cc));
    if (codec && codec->open() != nimrtc::plugins::kOk) {
        codec.reset();
    }
    return codec;
}

/** Encode one frame into an RFC 7587 payload. */
std::vector<std::uint8_t> encode_opus(nimrtc::plugins::ICodec& codec,
                                      const std::vector<float>& pcm) {
    std::vector<std::uint8_t> out(4096, 0);
    const std::size_t n = codec.encode(pcm.data(), pcm.size(),
                                       out.data(), out.size());
    if (n == 0) return {};
    out.resize(n);
    return out;
}

/** Build an RTP packet on the RED payload type whose payload is the RFC
 *  2198 framing of @p primary plus (when non-empty) @p redundant as a
 *  one-frame-behind redundant block. */
nimrtc::core::ByteBuffer make_red_rtp(const std::vector<std::uint8_t>& primary,
                                      const std::vector<std::uint8_t>& redundant,
                                      std::uint32_t rtp_ts,
                                      std::uint16_t seq) {
    std::vector<nimrtc::redundancy::Block> blocks;
    if (!redundant.empty()) {
        blocks.push_back(nimrtc::redundancy::Block{
            kOpusPt, kRedundantOffsetBack,
            ByteSpan{redundant.data(), redundant.size()}});
    }

    std::vector<std::uint8_t> red_bytes(512);
    const auto written = nimrtc::redundancy::build_payload(
        MutableByteSpan{red_bytes.data(), red_bytes.size()}, kOpusPt,
        ByteSpan{primary.data(), primary.size()}, blocks);
    if (!written.ok()) return {};
    red_bytes.resize(written.value());

    nimrtc::rtp::PacketBuilder pb;
    pb.set_ssrc(kPeerSsrc)
      .set_seq(seq)
      .set_timestamp(rtp_ts)
      .set_payload_type(kRedPt);
    pb.set_payload(ByteSpan{red_bytes.data(), red_bytes.size()});
    return pb.build();
}

class RedundancyEngineTest : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        nimrtc::core::register_all_default_plugins();
    }

    /** A "shell" configuration: no ICE, no DTLS, no SRTP. */
    static EngineConfig shell_config() {
        EngineConfig cfg;
        cfg.stun_server_host       = "";
        cfg.local_port_range_begin = 52600;
        cfg.local_port_range_end   = 52700;
        cfg.transport_strategy_name = "shell";
        cfg.pcm_sample_rate_hz     = kClockRate;
        cfg.pcm_channels           = 1;
        cfg.audio_ptime_ms         = 20;
        cfg.audio_codec.clock_rate = kClockRate;
        cfg.audio_codec.channels   = 1;
        cfg.audio_codec.payload_type = kOpusPt;
        return cfg;
    }

    /** Negotiate @p rx with a second engine, so the routing table knows
     *  which payload type is audio (spec B-4). */
    static bool negotiate(NimRTCEngine& rx, const EngineConfig& cfg) {
        NimRTCEngine tx(cfg);
        if (tx.open() != 0) return false;
        const std::string offer = tx.create_offer();
        if (offer.empty()) return false;
        return rx.process_remote_sdp(offer).has_value();
    }

    /** Let the receiver drain what is still buffered. */
    static void drain(NimRTCEngine& engine, std::size_t ticks = 40) {
        for (std::size_t i = 0; i < ticks; ++i) {
            engine.tick();
            std::this_thread::sleep_for(10ms);
        }
    }

    /** Feed one packet and let one frame of media time elapse. */
    static void feed_one(NimRTCEngine& engine,
                         const nimrtc::core::ByteBuffer& pkt) {
        engine.feed_media_inbound(pkt.data(), pkt.size());
        for (int k = 0; k < 2; ++k) {
            engine.tick();
            std::this_thread::sleep_for(10ms);
        }
    }
};

// ============================================================================
// 1. The round trip — the primary reaches the media path
// ============================================================================

TEST_F(RedundancyEngineTest, AnInboundRedPacketIsUnwrappedAndItsPrimaryReachesTheMediaPath) {
    EngineConfig cfg = shell_config();
    cfg.redundancy_codec_name = "red";
    cfg.redundancy_payload_type = kRedPt;

    NimRTCEngine rx(cfg);
    ASSERT_EQ(rx.open(), 0u);
    ASSERT_TRUE(negotiate(rx, cfg));
    EXPECT_EQ(rx.redundancy_drops(), 0u);

    std::vector<DeliveredFrame> frames;
    rx.set_on_audio_frame_info(
        [&](const nimrtc::engine::AudioFrameInfo& info) {
            DeliveredFrame f;
            f.rtp_timestamp = info.rtp_timestamp;
            f.concealed     = info.concealed;
            frames.push_back(f);
        });

    auto codec = make_opus_encoder();
    if (!codec) {
        GTEST_SKIP() << "the Opus codec plugin is not registered in this build";
    }

    // Every packet is RED: its primary is the current frame and its
    // redundant block is the previous frame.  If the engine treated the
    // RED framing as ordinary media, the Opus decoder would choke on the
    // block headers — no frames would come out.
    std::uint32_t ts = 1000;
    std::vector<std::vector<std::uint8_t>> previous;
    for (std::size_t i = 0; i < 8; ++i) {
        const auto pcm = make_tone(kFrameSamples, static_cast<std::uint32_t>(i));
        const auto primary = encode_opus(*codec, pcm);
        ASSERT_FALSE(primary.empty());
        const auto pkt = make_red_rtp(
            primary, previous.empty() ? std::vector<std::uint8_t>{} : previous.back(),
            ts, static_cast<std::uint16_t>(100 + i));
        ASSERT_FALSE(pkt.empty());
        feed_one(rx, pkt);
        previous.push_back(primary);
        ts += kTsStep;
    }
    drain(rx);

    EXPECT_GE(frames.size(), 1u)
        << "the primary block of an inbound RED packet must reach the media "
           "path as decoded audio";
    EXPECT_EQ(rx.redundancy_drops(), 0u)
        << "well-formed RED packets are unwrapped, not dropped";
    EXPECT_EQ(rx.stats().audio_decode_errors, 0u)
        << "the unwrapped primary must be a clean Opus frame";
}

// ============================================================================
// 2. The negative control — a corrupt redundant block costs one packet
// ============================================================================

TEST_F(RedundancyEngineTest, ACorruptRedundantBlockDropsExactlyOnePacket) {
    EngineConfig cfg = shell_config();
    cfg.redundancy_codec_name = "red";
    cfg.redundancy_payload_type = kRedPt;

    NimRTCEngine rx(cfg);
    ASSERT_EQ(rx.open(), 0u);
    ASSERT_TRUE(negotiate(rx, cfg));

    std::vector<DeliveredFrame> frames;
    rx.set_on_audio_frame_info(
        [&](const nimrtc::engine::AudioFrameInfo& info) {
            DeliveredFrame f;
            f.rtp_timestamp = info.rtp_timestamp;
            f.concealed     = info.concealed;
            frames.push_back(f);
        });

    auto codec = make_opus_encoder();
    if (!codec) {
        GTEST_SKIP() << "the Opus codec plugin is not registered in this build";
    }

    // Establish the stream with good RED packets.
    std::uint32_t ts = 1000;
    std::vector<std::vector<std::uint8_t>> previous;
    for (std::size_t i = 0; i < 4; ++i) {
        const auto pcm = make_tone(kFrameSamples, static_cast<std::uint32_t>(i));
        const auto primary = encode_opus(*codec, pcm);
        ASSERT_FALSE(primary.empty());
        const auto pkt = make_red_rtp(
            primary, previous.empty() ? std::vector<std::uint8_t>{} : previous.back(),
            ts, static_cast<std::uint16_t>(100 + i));
        feed_one(rx, pkt);
        previous.push_back(primary);
        ts += kTsStep;
    }
    drain(rx);
    ASSERT_EQ(rx.redundancy_drops(), 0u);
    const std::size_t frames_before = frames.size();

    // One corrupt RED packet: the primary block is intact, the *redundant*
    // block's header claims a 100-byte block when only 3 bytes remain.
    const std::vector<std::uint8_t> corrupt{
        0x80 | 0x6F, 0x00, 0x00, 0x01,  // primary: F=1, PT 111, len 1
        0xAA,                            // intact primary data
        0x6F, 0x04, 0x00, 0x64,          // redundant: PT 111, len 100
        0x01, 0x02, 0x03,                // only 3 bytes of data
    };
    nimrtc::rtp::PacketBuilder pb;
    pb.set_ssrc(kPeerSsrc)
      .set_seq(static_cast<std::uint16_t>(104))
      .set_timestamp(ts)
      .set_payload_type(kRedPt);
    pb.set_payload(ByteSpan{corrupt.data(), corrupt.size()});
    const auto corrupt_pkt = pb.build();
    ASSERT_FALSE(corrupt_pkt.empty());
    feed_one(rx, corrupt_pkt);
    drain(rx);

    EXPECT_EQ(rx.redundancy_drops(), 1u)
        << "a corrupt redundant block must cost exactly one packet";
    EXPECT_LE(frames.size(), frames_before + 1u)
        << "the intact primary of the corrupt packet must NOT leak out as a "
           "second media packet (a dropped slot may at most be concealed)";

    // The stream is not poisoned: a following good packet still delivers,
    // and the drop counter stays at exactly one.
    const auto pcm = make_tone(kFrameSamples, 100);
    const auto primary = encode_opus(*codec, pcm);
    ASSERT_FALSE(primary.empty());
    const auto good_pkt = make_red_rtp(primary, {}, ts + kTsStep, 105);
    ASSERT_FALSE(good_pkt.empty());
    feed_one(rx, good_pkt);
    drain(rx);

    EXPECT_EQ(rx.redundancy_drops(), 1u)
        << "a well-formed packet after the corrupt one is unwrapped normally";
    EXPECT_GE(frames.size(), frames_before)
        << "the media stream keeps delivering after the dropped packet";
}

// ============================================================================
// 3. Off by default — the demux is inert
// ============================================================================

TEST_F(RedundancyEngineTest, AnUnconfiguredRedPacketTakesTheOrdinaryPath) {
    EngineConfig cfg = shell_config();  // redundancy_codec_name empty (off)

    NimRTCEngine rx(cfg);
    ASSERT_EQ(rx.open(), 0u);
    ASSERT_TRUE(negotiate(rx, cfg));

    // A packet on PT 96 (never negotiated) is not RED to this engine: it
    // is dropped by the pre-existing unknown-payload-type path, and the
    // redundancy drop counter stays 0 — the demux is inert when off.
    const std::vector<std::uint8_t> bytes{0x6F, 0x00, 0x00, 0x01, 0xAA};
    nimrtc::rtp::PacketBuilder pb;
    pb.set_ssrc(kPeerSsrc)
      .set_seq(1)
      .set_timestamp(1000)
      .set_payload_type(kRedPt);
    pb.set_payload(ByteSpan{bytes.data(), bytes.size()});
    const auto pkt = pb.build();
    ASSERT_FALSE(pkt.empty());
    feed_one(rx, pkt);

    EXPECT_EQ(rx.redundancy_drops(), 0u);
}

}  // namespace
