/**
 * @file tests/test_r4_layer_selection.cpp
 * @brief R4 — the receive-side layer selection: BWE + hysteresis band,
 *        switching without renegotiation and without freeze
 *        (specs/slices/r4-simulcast-negotiation.md 验收标准 2–6).
 *
 * ## The model under test
 *
 * The engine is the *receiver*: the BWE estimate drives which simulcast
 * layer is selected, and the sender's full-rate set mirrors the
 * selection (the loopback coupling this slice documents — in a real
 * two-party session the answer's requested rid drives it).
 *
 * The ladder is two configured encodings on stream "cam" — "f"
 * (160x120) and "h" (640x480) — plus the implicit primary encoding
 * ("default", rid "").  The tests pin the *rule* — band crossing with a
 * hysteresis band — not the band *values* (the slice's 0.1 bpp model),
 * so they assert the behaviour at the boundaries the rule states.
 *
 * ## The harness
 *
 * The engine opens with the fake ICE transport and a DTLS session that
 * reports the handshake complete (so the video send gate passes) and
 * exports no SRTP keys (so the traffic stays in cleartext).  The BWE is
 * the fake estimator: the test writes the estimate and the engine reads
 * it on the next tick.  With the scheduler off, each encoding's packet
 * callback hands the RTP packet straight to the fake ICE transport,
 * whose `sent()` list is what the wire assertions read.
 */

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <nimrtc/core/registry.hpp>
#include <nimrtc/dtls/dtls_session_factory.hpp>
#include <nimrtc/engine/engine.hpp>
#include <nimrtc/plugins/bwe.hpp>
#include <nimrtc/plugins/ice_transport.hpp>
#include <nimrtc/plugins/video_codec.hpp>

using nimrtc::core::PluginRegistry;
using nimrtc::engine::EngineConfig;
using nimrtc::engine::NimRTCEngine;
using nimrtc::engine::VideoStreamStats;
namespace np = nimrtc::plugins;

namespace {

// ---------------------------------------------------------------------------
// The RTP wire helpers (the same small vocabulary test_r3_layering_model
// uses).
// ---------------------------------------------------------------------------

/** Read a big-endian 32-bit field. */
std::uint32_t be32(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

/** The SSRC of an RTP packet (bytes 8..11 of a minimal header). */
std::uint32_t rtp_ssrc(const std::vector<std::uint8_t>& pkt) noexcept {
    return pkt.size() >= 12 ? be32(pkt.data() + 8) : 0;
}

/** The distinct SSRCs present in a captured packet sequence. */
std::vector<std::uint32_t> distinct_ssrcs(
    const std::vector<std::vector<std::uint8_t>>& pkts) {
    std::vector<std::uint32_t> out;
    for (const auto& p : pkts) {
        if (p.size() < 12) continue;
        const std::uint32_t ssrc = rtp_ssrc(p);
        if (std::find(out.begin(), out.end(), ssrc) == out.end()) {
            out.push_back(ssrc);
        }
    }
    return out;
}

/** True iff the packet sequence carries the given SSRC. */
bool wire_has_ssrc(const std::vector<std::vector<std::uint8_t>>& pkts,
                   std::uint32_t ssrc) {
    for (const auto& p : pkts) {
        if (p.size() >= 12 && rtp_ssrc(p) == ssrc) return true;
    }
    return false;
}

/** The SDP with its `o=` line dropped.
 *
 *  `create_offer()` stamps a fresh session id (engine_sdp_helpers.hpp's
 *  `make_session_id()`, milliseconds since the epoch) into the `o=` line on
 *  every call, so byte-identity across two calls can never hold.  The
 *  no-renegotiation claim is about the *negotiation content* — the media,
 *  rid and simulcast lines — not the session id, so drop the line that is
 *  legitimately fresh per call. */
std::string without_o_line(const std::string& sdp) noexcept {
    std::string out;
    std::size_t line_start = 0;
    while (line_start < sdp.size()) {
        std::size_t line_end = sdp.find("\r\n", line_start);
        if (line_end == std::string::npos) line_end = sdp.size();
        const std::string_view line(sdp.data() + line_start,
                                    line_end - line_start);
        if (line.rfind("o=", 0) != 0) {
            out.append(line.data(), line.size());
            out += "\r\n";
        }
        line_start = line_end + 2;
    }
    return out;
}

// ---------------------------------------------------------------------------
// The source-frame helpers (I420, like test_r3_layering_model).
// ---------------------------------------------------------------------------

/** Align a stride to 16 bytes (the codec seam's requirement). */
std::int32_t align16(std::uint32_t v) noexcept {
    return static_cast<std::int32_t>((v + 15U) & ~15U);
}

/** An I420 buffer the test can point a source frame at. */
struct I420Buffer {
    std::vector<std::uint8_t> storage;
    std::int32_t stride_y = 0;
    std::int32_t stride_u = 0;
    std::int32_t stride_v = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;

    I420Buffer(std::uint32_t w, std::uint32_t h) : width(w), height(h) {
        stride_y = align16(w);
        stride_u = align16(w / 2);
        stride_v = stride_u;
        const std::size_t y_size =
            static_cast<std::size_t>(stride_y) * h;
        const std::size_t uv_size =
            static_cast<std::size_t>(stride_u) * (h / 2);
        storage.assign(y_size + uv_size + uv_size, 128);
    }
};

/** Build a source frame pointing into the buffer. */
np::VideoSourceFrame make_frame(I420Buffer& buf,
                                std::uint32_t frame_seq,
                                std::int64_t capture_ts_us) noexcept {
    np::VideoSourceFrame frame{};
    frame.width  = buf.width;
    frame.height = buf.height;
    frame.format = np::VideoPixelFormat::kI420;
    frame.stride_y = buf.stride_y;
    frame.stride_u = buf.stride_u;
    frame.stride_v = buf.stride_v;
    frame.plane_y = buf.storage.data();
    frame.plane_u = buf.storage.data() +
                    static_cast<std::size_t>(buf.stride_y) * buf.height;
    frame.plane_v = frame.plane_u +
                    static_cast<std::size_t>(buf.stride_u) * (buf.height / 2);
    frame.buffer_size = buf.storage.size();
    frame.capture_ts_us = capture_ts_us;
    frame.frame_seq = frame_seq;
    frame.rtp_timestamp =
        static_cast<std::uint32_t>(capture_ts_us / 1000 * 90);   // 90 kHz
    return frame;
}

// ---------------------------------------------------------------------------
// The fake ICE transport and the connected DTLS session.
// ---------------------------------------------------------------------------

class FakeIceTransport final : public np::IICETransport {
public:
    // ---- IPlugin ---------------------------------------------------------
    const char* name() const noexcept override { return "fake-ice"; }
    np::Status open() noexcept override { return np::kOk; }
    void close() noexcept override {}

    // ---- ITransport ------------------------------------------------------
    void set_callbacks(np::RecvCallback on_recv,
                       np::ErrorCallback on_error) noexcept override {
        on_recv_ = std::move(on_recv);
        on_error_ = std::move(on_error);
    }

    np::Status send(np::BufferView view, np::Addr = {}) noexcept override {
        std::vector<std::uint8_t> copy{};
        const std::uint8_t* data = view.data();
        const std::size_t size   = view.size();
        if (data && size) {
            copy.assign(data, data + size);
        }
        sent_.push_back(std::move(copy));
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
    void add_turn_server(std::string_view,
                         std::uint16_t,
                         std::string_view,
                         std::string_view) noexcept override {}
    void set_bwe(np::IBwe*) noexcept override {}
    void set_scheduler(np::IScheduler*) noexcept override {}

    // ---- Test helpers ----------------------------------------------------
    const std::vector<std::vector<std::uint8_t>>& sent() const noexcept {
        return sent_;
    }
    void clear_sent() { sent_.clear(); }

private:
    np::RecvCallback  on_recv_;
    np::ErrorCallback on_error_;
    std::vector<std::vector<std::uint8_t>> sent_;
};

class FakeIceFactory final : public np::IICETransportFactory {
public:
    std::string_view id() const noexcept override { return "fake-ice"; }
    std::string_view display_name() const noexcept override {
        return "Fake ICE transport (test)";
    }
    np::IICETransport* create_ice() const override {
        auto* t = new FakeIceTransport();
        last_created() = t;
        return t;
    }
    static FakeIceTransport*& last_created() {
        static FakeIceTransport* instance = nullptr;
        return instance;
    }
};

namespace nd = nimrtc::dtls;

/** A DTLS session that reports the handshake as complete and exports no
 *  SRTP keys — the video send gate passes and the traffic stays plain. */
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
// Fake BWE — the test writes the estimate the receiver switches on.
// ---------------------------------------------------------------------------

class FakeBwe final : public np::IBwe {
public:
    FakeBwe(np::BweConfig cfg, std::uint32_t initial_target)
        : cfg_(cfg), target_(initial_target) {}

    const char* name() const noexcept override { return "fake-bwe"; }
    np::Status open() noexcept override { return np::kOk; }
    void close() noexcept override {}

    void on_feedback(np::BweFeedback) noexcept override {}

    np::BweEstimate estimate() const noexcept override {
        np::BweEstimate e;
        e.target_bitrate_bps = target_;
        e.pacing_bitrate_bps = target_;
        return e;
    }

    void update_config(np::BweConfig config) noexcept override { cfg_ = config; }
    np::BweConfig config() const noexcept override { return cfg_; }
    void reset() noexcept override {}

    // ---- Test seam -------------------------------------------------------
    void set_target(std::uint32_t bps) noexcept { target_ = bps; }

private:
    np::BweConfig    cfg_;
    std::uint32_t    target_ = 0;
};

class FakeBweFactory final : public np::IBweFactory {
public:
    std::string_view id() const noexcept override { return "fake-bwe"; }
    std::string_view display_name() const noexcept override {
        return "Fake BWE (test)";
    }
    np::IBwe* create(np::BweConfig config) const override {
        auto* bwe = new FakeBwe(config, initial_target_);
        last_created() = bwe;
        return bwe;
    }

    static FakeBwe*& last_created() {
        static FakeBwe* instance = nullptr;
        return instance;
    }

private:
    std::uint32_t initial_target_ = 1'000'000;
};

// ---------------------------------------------------------------------------
// The fixture
// ---------------------------------------------------------------------------

class R4LayerSelection : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        nimrtc::core::register_all_default_plugins();

        static FakeIceFactory ice_factory;
        PluginRegistry::instance().register_ice_transport("fake-ice", &ice_factory);

        static ConnectedDtlsFactory dtls_factory;
        PluginRegistry::instance().register_dtls_session("connected-dtls", &dtls_factory);

        static FakeBweFactory bwe_factory;
        PluginRegistry::instance().register_bwe("fake-bwe", &bwe_factory);
    }

    /** The config every test starts from: two simulcast layers "f" and
     *  "h" on stream "cam", plus the implicit primary encoding. */
    EngineConfig make_config() {
        EngineConfig cfg{};
        cfg.transport_name          = "fake-ice";
        cfg.dtls_name               = "connected-dtls";
        cfg.video_codec_name        = "h264";
        cfg.video_sender_name       = "reference";
        cfg.video_receiver_name     = "reference";
        cfg.video_source_name       = "memory";
        cfg.video_sink_name         = "headless";
        cfg.video_width             = 320;
        cfg.video_height            = 240;
        cfg.video_fps               = 30;
        cfg.datachannel_backend     = "";
        cfg.bwe_name                = "fake-bwe";
        cfg.scheduler_config.enabled = false;
        cfg.simulcast_enabled       = true;
        cfg.video_encodings.push_back({"cam", "low",  "f", 160, 120, 2});
        cfg.video_encodings.push_back({"cam", "high", "h", 640, 480, 4});
        return cfg;
    }

    /** Run `steps` ticks, sleeping past the tick cadence so each tick's
     *  decision is fully settled before the next one starts. */
    static void pump(NimRTCEngine& engine, int steps) {
        for (int i = 0; i < steps; ++i) {
            engine.tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }

    /** Find a statistics entry by stream id (nullptr when there is none). */
    static const VideoStreamStats* find_entry(
        const std::vector<VideoStreamStats>& stats, std::string_view id) {
        for (const auto& s : stats) {
            if (s.stream_id == id) return &s;
        }
        return nullptr;
    }

    /** The named stream's active rid ("" when the stream is absent). */
    static std::string active_rid_of(const std::vector<VideoStreamStats>& stats,
                                     std::string_view id) {
        const VideoStreamStats* s = find_entry(stats, id);
        return s ? s->active_rid : std::string{};
    }
};

}  // namespace

// ---------------------------------------------------------------------------
// 验收标准 6 (+ 2): the selected layer is named in the stats, and the
// requested rid's SSRC is on the wire.
// ---------------------------------------------------------------------------

TEST_F(R4LayerSelection, TheSelectedLayerIsNamedInTheStats) {
    EngineConfig cfg = make_config();
    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);
    ASSERT_TRUE(engine.add_video_stream("cam"));
    // The first tick lazily initialises the negotiation state; the fake
    // estimate is 1 Mbps, which keeps the initial selection (the highest
    // layer) where it is.
    pump(engine, 1);

    const auto stats = engine.stats();
    const VideoStreamStats* cam = find_entry(stats.video_streams, "cam");
    ASSERT_NE(cam, nullptr);
    ASSERT_EQ(cam->encodings.size(), 3u);

    // The initial selection is the highest layer ("h").
    EXPECT_EQ(cam->active_rid, "h");
    EXPECT_EQ(cam->active_encoding_id, "high");

    // The per-encoding entries point at the same layer: is_active names
    // it, and the send-rate is 100 % for the selected layer, halved for
    // the unselected one, and 100 % for the primary (non-ladder) encoding.
    EXPECT_EQ(cam->encodings[0].encoding_id, "default");
    EXPECT_FALSE(cam->encodings[0].is_active);
    EXPECT_EQ(cam->encodings[0].send_rate_percent, 100u);

    EXPECT_EQ(cam->encodings[1].encoding_id, "low");
    EXPECT_FALSE(cam->encodings[1].is_active);
    EXPECT_EQ(cam->encodings[1].send_rate_percent, 50u);

    EXPECT_EQ(cam->encodings[2].encoding_id, "high");
    EXPECT_TRUE(cam->encodings[2].is_active);
    EXPECT_EQ(cam->encodings[2].send_rate_percent, 100u);

    engine.close();
}

TEST_F(R4LayerSelection, TheRequestedRidsSsrcIsOnTheWire) {
    EngineConfig cfg = make_config();
    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);
    ASSERT_TRUE(engine.add_video_stream("cam"));
    pump(engine, 1);

    FakeIceTransport* ice = FakeIceFactory::last_created();
    ASSERT_NE(ice, nullptr);
    ice->clear_sent();

    // One frame through each encoding: the ladder layers plus the primary.
    I420Buffer buf_hi(640, 480), buf_primary(320, 240), buf_lo(160, 120);
    ASSERT_EQ(engine.send_video_encoding("cam", "high",  make_frame(buf_hi, 1, 1000)),
              np::kOk);
    ASSERT_EQ(engine.send_video_encoding("cam", "default", make_frame(buf_primary, 2, 2000)),
              np::kOk);
    ASSERT_EQ(engine.send_video_encoding("cam", "low",   make_frame(buf_lo, 3, 3000)),
              np::kOk);

    // The selection is "h"; its encoding is "high"; the wire carries the
    // SSRC of the requested layer — 验收标准 2's outbound half — and all
    // three layers are still present (the unrequested one is reduced,
    // not stopped).
    const auto stats = engine.stats();
    const VideoStreamStats* cam = find_entry(stats.video_streams, "cam");
    ASSERT_NE(cam, nullptr);
    ASSERT_EQ(cam->active_encoding_id, "high");
    const auto& e_high = cam->encodings[2];
    const auto& e_low  = cam->encodings[1];

    const auto& pkts = ice->sent();
    ASSERT_EQ(distinct_ssrcs(pkts).size(), 3u);
    EXPECT_TRUE(wire_has_ssrc(pkts, e_high.ssrc))
        << "the selected layer's SSRC must be on the wire";
    EXPECT_TRUE(wire_has_ssrc(pkts, e_low.ssrc))
        << "the unselected layer must still be sent (reduced, not stopped)";

    engine.close();
}

// ---------------------------------------------------------------------------
// 验收标准 3: a BWE change moves the selection, one layer at a time,
// without renegotiating and without freezing.
// ---------------------------------------------------------------------------

TEST_F(R4LayerSelection, AChangingEstimateMovesTheSelectionOneStep) {
    EngineConfig cfg = make_config();
    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);
    ASSERT_TRUE(engine.add_video_stream("cam"));
    pump(engine, 1);
    {
        const auto stats = engine.stats();
        EXPECT_EQ(active_rid_of(stats.video_streams, "cam"), "h");
    }

    // The link collapses: a 100 kbps estimate is far below "h"'s band,
    // so the selection drops one layer.
    ASSERT_NE(FakeBweFactory::last_created(), nullptr);
    FakeBweFactory::last_created()->set_target(100'000);
    pump(engine, 1);
    {
        const auto stats = engine.stats();
        const VideoStreamStats* cam = find_entry(stats.video_streams, "cam");
        ASSERT_NE(cam, nullptr);
        EXPECT_EQ(active_rid_of(stats.video_streams, "cam"), "f");
        EXPECT_EQ(cam->active_encoding_id, "low");
        EXPECT_TRUE(cam->encodings[1].is_active);
        EXPECT_FALSE(cam->encodings[2].is_active);
    }

    // The link recovers: back above the band, the selection rises again.
    FakeBweFactory::last_created()->set_target(1'000'000);
    pump(engine, 1);
    {
        const auto stats = engine.stats();
        const VideoStreamStats* cam = find_entry(stats.video_streams, "cam");
        ASSERT_NE(cam, nullptr);
        EXPECT_EQ(active_rid_of(stats.video_streams, "cam"), "h");
        EXPECT_TRUE(cam->encodings[2].is_active);
    }

    engine.close();
}

TEST_F(R4LayerSelection, TheSwitchDoesNotRenegotiateAndDoesNotFreeze) {
    EngineConfig cfg = make_config();
    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);
    ASSERT_TRUE(engine.add_video_stream("cam"));
    pump(engine, 1);

    FakeIceTransport* ice = FakeIceFactory::last_created();
    ASSERT_NE(ice, nullptr);

    // The pre-switch state: an offer, and one frame through every
    // encoding so the wire carries the whole SSRC set.
    const std::string offer_before = engine.create_offer();
    I420Buffer buf_hi(640, 480), buf_primary(320, 240), buf_lo(160, 120);
    ASSERT_EQ(engine.send_video_encoding("cam", "high",  make_frame(buf_hi, 1, 1000)),
              np::kOk);
    ASSERT_EQ(engine.send_video_encoding("cam", "default", make_frame(buf_primary, 2, 2000)),
              np::kOk);
    ASSERT_EQ(engine.send_video_encoding("cam", "low",   make_frame(buf_lo, 3, 3000)),
              np::kOk);
    std::vector<std::uint32_t> ssrcs_before = distinct_ssrcs(ice->sent());
    ASSERT_EQ(ssrcs_before.size(), 3u);
    {
        const auto stats = engine.stats();
        ASSERT_EQ(active_rid_of(stats.video_streams, "cam"), "h");
    }

    // The switch: a collapsing estimate moves the selection to "f".
    ASSERT_NE(FakeBweFactory::last_created(), nullptr);
    FakeBweFactory::last_created()->set_target(100'000);
    pump(engine, 1);
    {
        const auto stats = engine.stats();
        ASSERT_EQ(active_rid_of(stats.video_streams, "cam"), "f");
    }

    // 不重协商 — the negotiation content (everything but the per-call
    // `o=` session id) is unchanged.
    EXPECT_EQ(without_o_line(engine.create_offer()), without_o_line(offer_before));

    // 不重协商, on the wire too — the SSRC set is unchanged, and every
    // layer is still sent (reduced for the layer that just lost the
    // selection, full for the one that gained it).
    ice->clear_sent();
    ASSERT_EQ(engine.send_video_encoding("cam", "high",  make_frame(buf_hi, 4, 4000)),
              np::kOk);
    ASSERT_EQ(engine.send_video_encoding("cam", "default", make_frame(buf_primary, 5, 5000)),
              np::kOk);
    ASSERT_EQ(engine.send_video_encoding("cam", "low",   make_frame(buf_lo, 6, 6000)),
              np::kOk);
    std::vector<std::uint32_t> ssrcs_after = distinct_ssrcs(ice->sent());
    ASSERT_EQ(ssrcs_after.size(), 3u);
    std::sort(ssrcs_before.begin(), ssrcs_before.end());
    std::sort(ssrcs_after.begin(), ssrcs_after.end());
    EXPECT_EQ(ssrcs_after, ssrcs_before);

    // 不冻结 — media kept flowing through the switch: the post-switch
    // push produced packets for every layer.
    EXPECT_EQ(ice->sent().size(), 3u);

    engine.close();
}

// ---------------------------------------------------------------------------
// 验收标准 4: the hysteresis band — an estimate jittering across a band
// edge by less than the band does not flip the selection.
// ---------------------------------------------------------------------------

TEST_F(R4LayerSelection, InBandJitterDoesNotFlipTheSelection) {
    EngineConfig cfg = make_config();
    cfg.simulcast_hysteresis_bps = 100'000;
    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);
    ASSERT_TRUE(engine.add_video_stream("cam"));
    pump(engine, 1);
    {
        const auto stats = engine.stats();
        ASSERT_EQ(active_rid_of(stats.video_streams, "cam"), "h");
    }

    // "h"'s band starts at 489 600 bps; with a 100 kbps hysteresis band
    // a drop needs an estimate below 389 600 bps.  Jittering across the
    // band edge without crossing that threshold leaves the selection
    // alone — the whole point of the hysteresis band.
    ASSERT_NE(FakeBweFactory::last_created(), nullptr);
    FakeBweFactory::last_created()->set_target(450'000);
    pump(engine, 1);
    {
        const auto stats = engine.stats();
        EXPECT_EQ(active_rid_of(stats.video_streams, "cam"), "h");
    }
    FakeBweFactory::last_created()->set_target(400'000);
    pump(engine, 1);
    {
        const auto stats = engine.stats();
        EXPECT_EQ(active_rid_of(stats.video_streams, "cam"), "h");
    }
    FakeBweFactory::last_created()->set_target(480'000);
    pump(engine, 1);
    {
        const auto stats = engine.stats();
        EXPECT_EQ(active_rid_of(stats.video_streams, "cam"), "h");
    }
    FakeBweFactory::last_created()->set_target(420'000);
    pump(engine, 1);
    {
        const auto stats = engine.stats();
        EXPECT_EQ(active_rid_of(stats.video_streams, "cam"), "h");
    }

    // The estimate finally crosses the band by more than the hysteresis:
    // the selection drops.
    FakeBweFactory::last_created()->set_target(300'000);
    pump(engine, 1);
    {
        const auto stats = engine.stats();
        EXPECT_EQ(active_rid_of(stats.video_streams, "cam"), "f");
    }

    engine.close();
}

// ---------------------------------------------------------------------------
// 验收标准 5: a layer the peer did not request is not sent at full rate.
// ---------------------------------------------------------------------------

TEST_F(R4LayerSelection, AnUnrequestedLayerIsNotSentAtFullRate) {
    EngineConfig cfg = make_config();
    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);
    ASSERT_TRUE(engine.add_video_stream("cam"));
    pump(engine, 1);
    {
        const auto stats = engine.stats();
        ASSERT_EQ(active_rid_of(stats.video_streams, "cam"), "h");
    }

    FakeIceTransport* ice = FakeIceFactory::last_created();
    ASSERT_NE(ice, nullptr);
    ice->clear_sent();

    // Four frames through the unrequested layer "f", four through the
    // requested layer "h", four through the primary.  The unrequested
    // layer is decimated to half rate; the requested one and the primary
    // send every frame.
    I420Buffer buf_hi(640, 480), buf_primary(320, 240), buf_lo(160, 120);
    for (std::uint32_t i = 1; i <= 4; ++i) {
        ASSERT_EQ(engine.send_video_encoding("cam", "low", make_frame(buf_lo, i, i * 1000)),
                  np::kOk);
    }
    for (std::uint32_t i = 5; i <= 8; ++i) {
        ASSERT_EQ(engine.send_video_encoding("cam", "high", make_frame(buf_hi, i, i * 1000)),
                  np::kOk);
    }
    for (std::uint32_t i = 9; i <= 12; ++i) {
        ASSERT_EQ(engine.send_video_encoding("cam", "default", make_frame(buf_primary, i, i * 1000)),
                  np::kOk);
    }

    const auto stats = engine.stats();
    const VideoStreamStats* cam = find_entry(stats.video_streams, "cam");
    ASSERT_NE(cam, nullptr);
    ASSERT_EQ(cam->encodings.size(), 3u);

    // The unrequested layer carried half the pushed frames — every other
    // frame dropped — while the requested layer and the primary carried
    // all of theirs.
    EXPECT_EQ(cam->encodings[1].frames_sent, 2u)   // "low" (rid f)
        << "the unrequested layer must be sent at a reduced rate";
    EXPECT_EQ(cam->encodings[2].frames_sent, 4u);  // "high" (rid h)
    EXPECT_EQ(cam->encodings[0].frames_sent, 4u);  // "default"
    EXPECT_LT(cam->encodings[1].frames_sent, cam->encodings[2].frames_sent);

    // Reduced, not stopped: the unrequested layer's SSRC is still on the
    // wire, and the wire carries exactly the three negotiated SSRCs.
    const auto& pkts = ice->sent();
    EXPECT_EQ(distinct_ssrcs(pkts).size(), 3u);
    EXPECT_TRUE(wire_has_ssrc(pkts, cam->encodings[1].ssrc));

    engine.close();
}
