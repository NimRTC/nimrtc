/**
 * @file tests/test_r6_layer_switch.cpp
 * @brief R6 — VP9 SVC receive: up/down layer switching does not freeze
 *        (no reset, no keyframe request) and the stats follow the request
 *        (specs/slices/r6-svc-receive-vp9.md 验收标准 3–4).
 *
 * ## What the switch changes
 *
 * `set_video_receive_max_layer` raises or lowers the request on the next
 * inbound frame.  The decoder state is never reset and no key-frame
 * request is sent: the VP9 SS chain decodes up to the request, so
 * switching up just starts decoding the higher layer and switching down
 * just stops.  The decode counters are cumulative across the switch —
 * that is the observable "no reset".
 *
 * The tests push complete frames (contiguous sequence numbers, marker
 * set), so the jitter buffer never sees a loss and never asks for a
 * key frame — `video_feedback_tx_pli` / `video_keyframes_q` stay at
 * zero across the whole switch.
 */

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <nimrtc/core/registry.hpp>
#include <nimrtc/dtls/dtls_session_factory.hpp>
#include <nimrtc/engine/engine.hpp>
#include <nimrtc/plugins/ice_transport.hpp>

using nimrtc::core::PluginRegistry;
using nimrtc::engine::EngineConfig;
using nimrtc::engine::NimRTCEngine;
using nimrtc::engine::VideoStreamStats;
namespace np = nimrtc::plugins;

namespace {

// ---------------------------------------------------------------------------
// The fake ICE transport and the connected DTLS session (same shape as
// test_r6_svc_receive.cpp).
// ---------------------------------------------------------------------------

class FakeIceTransport final : public np::IICETransport {
public:
    const char* name() const noexcept override { return "fake-ice"; }
    np::Status open() noexcept override { return np::kOk; }
    void close() noexcept override {}

    void set_callbacks(np::RecvCallback, np::ErrorCallback) noexcept override {}
    np::Status send(np::BufferView, np::Addr = {}) noexcept override {
        return np::kOk;
    }
    int recv() noexcept override { return 0; }
    np::Addr local_addr() const noexcept override { return {}; }
    np::Addr remote_addr() const noexcept override { return {}; }

    np::IceState state() const noexcept override { return np::IceState::Connected; }
    std::string local_ufrag() const noexcept override { return "fakeufrag"; }
    std::string local_password() const noexcept override { return "fakepassword"; }
    bool wait_for_gathering(int) noexcept override { return true; }
    std::vector<std::string> gathered_local_candidates() const noexcept override {
        return {};
    }
    np::Status set_remote_description(std::string_view) noexcept override {
        return np::kOk;
    }
    np::Status add_remote_candidate(std::string_view) noexcept override {
        return np::kOk;
    }
    void set_bind_address(std::string_view) noexcept override {}
    void set_stun_server(std::string_view, std::uint16_t) noexcept override {}
    void set_local_port_range(std::uint16_t, std::uint16_t) noexcept override {}
    void add_turn_server(std::string_view, std::uint16_t,
                         std::string_view, std::string_view) noexcept override {}
    void set_bwe(np::IBwe*) noexcept override {}
    void set_scheduler(np::IScheduler*) noexcept override {}
};

class FakeIceFactory final : public np::IICETransportFactory {
public:
    std::string_view id() const noexcept override { return "fake-ice"; }
    std::string_view display_name() const noexcept override {
        return "Fake ICE transport (test)";
    }
    np::IICETransport* create_ice() const override { return new FakeIceTransport(); }
};

namespace nd = nimrtc::dtls;

class ConnectedDtlsSession final : public nd::IDtlsSession {
public:
    void set_role(nd::Role) noexcept override {}
    void set_peer_fingerprint(std::span<const std::uint8_t>) noexcept override {}
    void start() noexcept override {}
    void pump() noexcept override {}
    void on_handshake_complete(OnCompleteCb) noexcept override {}
    np::Status export_srtp_key_material(std::span<std::uint8_t, 60>) noexcept override {
        return np::kErrNotReady;
    }

    nimrtc::core::Result<void> open() noexcept override {
        return nimrtc::core::Result<void>::make_ok();
    }
    void set_role(nd::DtlsRole) noexcept override {}
    void set_peer_fingerprint(std::string, std::vector<std::uint8_t>) noexcept override {}
    std::size_t feed_inbound(std::span<const std::uint8_t>,
                             const nd::DtlsAddr&) noexcept override {
        return 0;
    }
    std::vector<nd::DtlsRecord> take_outbound() noexcept override { return {}; }
    void tick() noexcept override {}

    nd::DtlsState state() const noexcept override { return nd::DtlsState::Connected; }
    bool is_connected() const noexcept override { return true; }
    const nd::Fingerprint& local_fingerprint() const noexcept override {
        return fingerprint_;
    }
    std::optional<nd::SrtpKeyingMaterial>
    srtp_keying_material() const noexcept override {
        return std::nullopt;
    }

private:
    nd::Fingerprint fingerprint_{"sha-256", {}, {}, ""};
};

class ConnectedDtlsFactory final : public nd::IDtlsSessionFactory {
public:
    std::string_view id() const noexcept override { return "connected-dtls"; }
    std::string_view display_name() const noexcept override {
        return "Connected DTLS session (test)";
    }
    std::unique_ptr<nd::IDtlsSession> create(const nd::DtlsConfig&) const override {
        return std::make_unique<ConnectedDtlsSession>();
    }
};

// ---------------------------------------------------------------------------
// The VP9 wire fixture (same as test_r6_svc_receive.cpp)
// ---------------------------------------------------------------------------

/** A single-packet VP9 frame payload at spatial layer `sid`. */
std::vector<std::uint8_t> vp9_frame_payload(std::uint8_t sid) {
    return {0x6C,
            static_cast<std::uint8_t>(sid << 1),
            0x00,
            0xDE,
            0xAD,
            0x00,
            0x42};
}

// ---------------------------------------------------------------------------
// The fixture
// ---------------------------------------------------------------------------

class R6LayerSwitch : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        nimrtc::core::register_all_default_plugins();

        static FakeIceFactory ice_factory;
        PluginRegistry::instance().register_ice_transport("fake-ice", &ice_factory);

        static ConnectedDtlsFactory dtls_factory;
        PluginRegistry::instance().register_dtls_session("connected-dtls", &dtls_factory);
    }

    static EngineConfig make_config() {
        EngineConfig cfg{};
        // Synchronous pop: these assertions are about the frame a pushed
        // packet produces, not about the playout delay policy.  Adaptive is
        // the default now, so the fixed window is asked for explicitly.
        cfg.video_receiver_tuning.adaptive_playout = false;
        cfg.transport_name          = "fake-ice";
        cfg.dtls_name               = "connected-dtls";
        // The engine's codec-family map has no VP9 entry, so "vp9"
        // cannot open; this id resolves to no codec plugin, the receiver
        // forwards the VP9 payload raw (the generic VP8/VP9 path), and
        // the R6 gate parses the descriptor from the raw bytes.
        cfg.video_codec_name        = "vp9-svc-receive";
        cfg.video_sender_name       = "reference";
        cfg.video_receiver_name     = "reference";
        cfg.video_source_name       = "memory";
        cfg.video_sink_name         = "headless";
        cfg.datachannel_backend     = "";
        cfg.scheduler_config.enabled = false;
        cfg.svc_receive_enabled     = true;
        return cfg;
    }

    static void push_frame(NimRTCEngine& engine, std::uint8_t sid,
                           std::uint16_t seq, std::uint32_t ts) {
        const std::vector<std::uint8_t> payload = vp9_frame_payload(sid);
        np::VideoRtpPacket pkt{};
        pkt.ssrc          = 0xDEADBEEF;
        pkt.payload_type  = 102;
        pkt.rtp_timestamp = ts;
        pkt.seq           = seq;
        pkt.marker        = true;
        pkt.payload       = np::BufferView{payload.data(), payload.size()};
        engine.video_receiver()->push_rtp(pkt, np::TimestampUs{1000});
    }

    static VideoStreamStats default_stream(NimRTCEngine& engine) {
        const auto stats = engine.stats();
        for (const auto& s : stats.video_streams) {
            if (s.stream_id == "default") return s;
        }
        return VideoStreamStats{};
    }
};

}  // namespace

// ---------------------------------------------------------------------------
// 验收标准 3 + 4 — switch up 0 → 2, then down 2 → 0: no freeze, no
// keyframe request, and decoded_layer follows the request.
// ---------------------------------------------------------------------------

TEST_F(R6LayerSwitch, SwitchUpDownWithoutFreezeAndReportsLayer) {
    NimRTCEngine engine(make_config());
    ASSERT_EQ(engine.open(), 0u);
    ASSERT_EQ(engine.set_video_receive_max_layer("default", 0), np::kOk);

    // ---- Request 0: base only ------------------------------------------
    push_frame(engine, 0, 1000, 90000);
    push_frame(engine, 1, 1001, 90100);

    VideoStreamStats s = default_stream(engine);
    ASSERT_EQ(s.decoded_frames_per_spatial_layer.size(), 2u);
    EXPECT_EQ(s.decoded_frames_per_spatial_layer[0], 1u);
    EXPECT_EQ(s.decoded_frames_per_spatial_layer[1], 0u);
    EXPECT_EQ(s.decoded_layer, "sp0");

    // ---- Switch up to 2: the higher layers start decoding --------------
    ASSERT_EQ(engine.set_video_receive_max_layer("default", 2), np::kOk);
    push_frame(engine, 0, 1002, 90200);
    push_frame(engine, 1, 1003, 90300);
    push_frame(engine, 2, 1004, 90400);

    s = default_stream(engine);
    ASSERT_EQ(s.decoded_frames_per_spatial_layer.size(), 3u);
    EXPECT_EQ(s.decoded_frames_per_spatial_layer[0], 2u);
    EXPECT_EQ(s.decoded_frames_per_spatial_layer[1], 1u);
    EXPECT_EQ(s.decoded_frames_per_spatial_layer[2], 1u);
    EXPECT_EQ(s.decoded_layer, "sp2");

    // ---- Switch down to 0: the higher layers stop decoding, the base
    //      keeps decoding (no reset — the counters are cumulative) ------
    ASSERT_EQ(engine.set_video_receive_max_layer("default", 0), np::kOk);
    push_frame(engine, 0, 1005, 90500);
    push_frame(engine, 1, 1006, 90600);

    s = default_stream(engine);
    EXPECT_EQ(s.decoded_frames_per_spatial_layer[0], 3u);
    EXPECT_EQ(s.decoded_frames_per_spatial_layer[1], 1u);
    EXPECT_EQ(s.decoded_frames_per_spatial_layer[2], 1u);
    EXPECT_EQ(s.decoded_layer, "sp0");

    // ---- No freeze, no keyframe request --------------------------------
    //
    // The decode counts grew monotonically across the switch (nothing was
    // reset), and a switch never asked the peer for a key frame.
    const auto stats = engine.stats();
    EXPECT_EQ(stats.video_feedback_tx_pli, 0u);
    EXPECT_EQ(stats.video_keyframes_q, 0u);
    // Every frame that arrived was either decoded or dropped as higher
    // than the request — none were dropped for loss.
    EXPECT_EQ(stats.video_frames_received, 5u);

    engine.close();
}

// ---------------------------------------------------------------------------
// 验收标准 3 — a switch that goes up again after coming down stays smooth
// (the same decoder state keeps decoding; the counters never reset).
// ---------------------------------------------------------------------------

TEST_F(R6LayerSwitch, RepeatedSwitchIsMonotonic) {
    NimRTCEngine engine(make_config());
    ASSERT_EQ(engine.open(), 0u);
    ASSERT_EQ(engine.set_video_receive_max_layer("default", 0), np::kOk);

    push_frame(engine, 0, 1000, 90000);
    push_frame(engine, 2, 1001, 90100);   // rejected at request 0

    EXPECT_EQ(default_stream(engine).decoded_frames_per_spatial_layer[0], 1u);

    // Up to 1, then up to 2, then back down to 1.
    ASSERT_EQ(engine.set_video_receive_max_layer("default", 1), np::kOk);
    push_frame(engine, 1, 1002, 90200);
    ASSERT_EQ(engine.set_video_receive_max_layer("default", 2), np::kOk);
    push_frame(engine, 2, 1003, 90300);
    ASSERT_EQ(engine.set_video_receive_max_layer("default", 1), np::kOk);
    push_frame(engine, 2, 1004, 90400);   // rejected again at request 1

    const VideoStreamStats s = default_stream(engine);
    ASSERT_EQ(s.decoded_frames_per_spatial_layer.size(), 3u);
    EXPECT_EQ(s.decoded_frames_per_spatial_layer[0], 1u);
    EXPECT_EQ(s.decoded_frames_per_spatial_layer[1], 1u);
    EXPECT_EQ(s.decoded_frames_per_spatial_layer[2], 1u);
    EXPECT_EQ(s.decoded_layer, "sp1");
    EXPECT_EQ(engine.stats().video_feedback_tx_pli, 0u);

    engine.close();
}
