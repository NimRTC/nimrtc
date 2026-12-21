/**
 * @file tests/test_r6_svc_receive.cpp
 * @brief R6 — VP9 SVC receive: decode only up to the requested layer
 *        (specs/slices/r6-svc-receive-vp9.md 验收标准 1–2).
 *
 * ## The gate under test
 *
 * The engine's receive path forwards each assembled frame to the
 * pipeline (`on_assembled_frame` — decode + render + NAL callback).  R6
 * adds a gate on top: with `svc_receive_enabled`, the receiver decodes
 * only the frames whose spatial layer is at or below the request —
 * ancestors must decode (the dependency closure), higher layers are
 * pure waste and are dropped before the decode.
 *
 * The tests push VP9 payloads straight into the engine's own receiver
 * (`engine.video_receiver()->push_rtp`), so the gating wrapper the
 * engine installed is the one that runs — the frame callback is never
 * replaced, and the assertions read the engine's own stats.
 *
 * ## The observation channels
 *
 * - `VideoStreamStats::decoded_frames_per_spatial_layer[i]` — the
 *   engine's per-layer decode count;
 * - `Stats::video_frames_received` — incremented by the pipeline only
 *   for frames the gate let through (a rejected frame never reaches
 *   `on_assembled_frame`).
 */

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <thread>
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
// The fake ICE transport and the connected DTLS session (the same shape
// test_r4_layer_selection uses — the receive path needs a session that
// reports open/connected and keeps the traffic plain).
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
// The VP9 wire fixture
// ---------------------------------------------------------------------------

/** A single-packet VP9 frame payload: descriptor octet (P=1, L=1, F=0,
 *  B=1, E=1 → 0x6C), the layer-info octet for `sid`
 *  (|TID=0|U=0|SID|D=0|), the non-flexible TL0PICIDX octet, then a few
 *  bitstream bytes.  Same wire the module parser pins in
 *  `test_vp9_svc.cpp`. */
std::vector<std::uint8_t> vp9_frame_payload(std::uint8_t sid) {
    return {0x6C,
            static_cast<std::uint8_t>(sid << 1),
            0x00,
            0xDE,
            0xAD,
            0x00,
            0x42};
}

/** A VP9 payload without the layer-info octet (L=0) — the single-layer
 *  shape.  First octet P|B|E = 0x4C. */
std::vector<std::uint8_t> vp9_payload_no_layer_info() {
    return {0x4C, 0xDE, 0xAD, 0x00, 0x42};
}

// ---------------------------------------------------------------------------
// The fixture
// ---------------------------------------------------------------------------

class R6SvcReceive : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        nimrtc::core::register_all_default_plugins();

        static FakeIceFactory ice_factory;
        PluginRegistry::instance().register_ice_transport("fake-ice", &ice_factory);

        static ConnectedDtlsFactory dtls_factory;
        PluginRegistry::instance().register_dtls_session("connected-dtls", &dtls_factory);
    }

    /** The config every test starts from: a VP9 stream on the default
     *  receiver, SVC receive off by default (a test turns it on).
     *
     *  The engine's codec-family map (the engine-private
     *  `video_codec_config.hpp` — outside this slice's write-set) has no
     *  VP9 entry, so `video_codec_name = "vp9"` cannot open the session.
     *  The R6 gate does not read the receiver's codec kind: it parses the
     *  VP9 descriptor from the *raw* payload.  A codec id that resolves
     *  to no codec plugin opens the session with `kUnknown` family, and
     *  the receiver then forwards each packet's payload verbatim on the
     *  generic VP8/VP9 path — exactly the bytes the gate needs. */
    static EngineConfig make_config() {
        EngineConfig cfg{};
        // Synchronous pop: these assertions are about the frame a pushed
        // packet produces, not about the playout delay policy.  Adaptive is
        // the default now, so the fixed window is asked for explicitly.
        cfg.video_receiver_tuning.adaptive_playout = false;
        cfg.transport_name          = "fake-ice";
        cfg.dtls_name               = "connected-dtls";
        cfg.video_codec_name        = "vp9-svc-receive";
        cfg.video_sender_name       = "reference";
        cfg.video_receiver_name     = "reference";
        cfg.video_source_name       = "memory";
        cfg.video_sink_name         = "headless";
        cfg.datachannel_backend     = "";
        cfg.scheduler_config.enabled = false;
        return cfg;
    }

    /** Push one VP9 frame into the engine's own receiver — the gate the
     *  test installed via `set_video_receive_max_layer` is the one that
     *  runs (the callback is never replaced). */
    static void push_frame(NimRTCEngine& engine,
                           const std::vector<std::uint8_t>& payload,
                           std::uint16_t seq,
                           std::uint32_t ts) {
        np::VideoRtpPacket pkt{};
        pkt.ssrc          = 0xDEADBEEF;
        pkt.payload_type  = 102;
        pkt.rtp_timestamp = ts;
        pkt.seq           = seq;
        pkt.marker        = true;
        pkt.payload       = np::BufferView{payload.data(), payload.size()};
        engine.video_receiver()->push_rtp(pkt, np::TimestampUs{1000});
    }

    /** The default stream's stats entry (a copy — the snapshot is
     *  local). */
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
// 验收标准 1 + 2 — request layer 1: layer 2 is NOT decoded, layer 0 IS.
// ---------------------------------------------------------------------------

TEST_F(R6SvcReceive, RequestLayerOneDecodesAncestorsRejectsHigher) {
    EngineConfig cfg = make_config();
    cfg.svc_receive_enabled = true;
    cfg.svc_max_layer       = 1;
    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);

    ASSERT_EQ(engine.set_video_receive_max_layer("default", 1), np::kOk);

    // A base layer, a layer-1 frame, and a layer-2 frame.
    push_frame(engine, vp9_frame_payload(0), 1000, 90000);
    push_frame(engine, vp9_frame_payload(1), 1001, 90100);
    push_frame(engine, vp9_frame_payload(2), 1002, 90200);

    const VideoStreamStats& s = default_stream(engine);
    // Layer 2 is pure waste at request 1 — never decoded.
    ASSERT_EQ(s.decoded_frames_per_spatial_layer.size(), 3u);
    EXPECT_GT(s.decoded_frames_per_spatial_layer[0], 0u);
    EXPECT_GT(s.decoded_frames_per_spatial_layer[1], 0u);
    EXPECT_EQ(s.decoded_frames_per_spatial_layer[2], 0u);
    EXPECT_EQ(s.decoded_layer, "sp1");

    // The rejected layer-2 frame never reached the pipeline: only the two
    // allowed frames were received.
    EXPECT_EQ(engine.stats().video_frames_received, 2u);

    engine.close();
}

// ---------------------------------------------------------------------------
// 验收标准 1 — request the base layer only: layer 1 and 2 are NOT decoded.
// ---------------------------------------------------------------------------

TEST_F(R6SvcReceive, RequestBaseDecodesBaseOnly) {
    EngineConfig cfg = make_config();
    cfg.svc_receive_enabled = true;
    cfg.svc_max_layer       = 0;
    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);

    ASSERT_EQ(engine.set_video_receive_max_layer("default", 0), np::kOk);

    push_frame(engine, vp9_frame_payload(0), 1000, 90000);
    push_frame(engine, vp9_frame_payload(1), 1001, 90100);
    push_frame(engine, vp9_frame_payload(2), 1002, 90200);

    const VideoStreamStats& s = default_stream(engine);
    ASSERT_EQ(s.decoded_frames_per_spatial_layer.size(), 3u);
    EXPECT_GT(s.decoded_frames_per_spatial_layer[0], 0u);
    EXPECT_EQ(s.decoded_frames_per_spatial_layer[1], 0u);
    EXPECT_EQ(s.decoded_frames_per_spatial_layer[2], 0u);
    EXPECT_EQ(s.decoded_layer, "sp0");

    EXPECT_EQ(engine.stats().video_frames_received, 1u);

    engine.close();
}

// ---------------------------------------------------------------------------
// svc_receive_enabled off (the default) — every layer is decoded: today's
// behaviour is preserved bit-for-bit, including the stats staying empty.
// ---------------------------------------------------------------------------

TEST_F(R6SvcReceive, SvcDisabledKeepsTodayBehavior) {
    EngineConfig cfg = make_config();   // svc_receive_enabled = false
    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);

    // Arming the wrapper while the switch is off must not change anything.
    ASSERT_EQ(engine.set_video_receive_max_layer("default", 0), np::kOk);

    push_frame(engine, vp9_frame_payload(0), 1000, 90000);
    push_frame(engine, vp9_frame_payload(1), 1001, 90100);
    push_frame(engine, vp9_frame_payload(2), 1002, 90200);

    const VideoStreamStats& s = default_stream(engine);
    EXPECT_TRUE(s.decoded_layer.empty());
    EXPECT_TRUE(s.decoded_frames_per_spatial_layer.empty());
    EXPECT_EQ(engine.stats().video_frames_received, 3u);

    engine.close();
}

// ---------------------------------------------------------------------------
// A frame without the layer-info octet (a single-layer VP9 stream) is the
// base layer: it always decodes, but it is not an SVC stream, so the SVC
// stats stay empty.
// ---------------------------------------------------------------------------

TEST_F(R6SvcReceive, FramesWithoutLayerInfoTreatedAsBase) {
    EngineConfig cfg = make_config();
    cfg.svc_receive_enabled = true;
    cfg.svc_max_layer       = 0;
    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);

    ASSERT_EQ(engine.set_video_receive_max_layer("default", 0), np::kOk);

    push_frame(engine, vp9_payload_no_layer_info(), 1000, 90000);

    // The single-layer frame decoded (base), and it did not name an SVC
    // layer.
    const VideoStreamStats& s = default_stream(engine);
    EXPECT_TRUE(s.decoded_layer.empty());
    EXPECT_TRUE(s.decoded_frames_per_spatial_layer.empty());
    EXPECT_EQ(engine.stats().video_frames_received, 1u);

    engine.close();
}
