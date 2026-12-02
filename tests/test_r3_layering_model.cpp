/**
 * @file tests/test_r3_layering_model.cpp
 * @brief R3 — the layering model: one stream, an encoding list
 *        (v1.4x Track R wave 1).
 *
 * ## What the slice asks for
 *
 * A `VideoStream` carries a **list** of encodings, each with its own
 * stable id / rid / SSRC / payload type / resolution / target share
 * (specs/slices/r3-layering-model.md §目标 1–4).  The single-encoding
 * path *is* the list of length one — `encodings[0]` — not a special-case
 * branch, so the acceptance criteria are:
 *
 *   1. three synthetic encodings on one stream produce **three distinct
 *      SSRCs**, all present in the outbound packet sequence;
 *   3. the per-encoding statistics do not mix, and their sum equals the
 *      stream-level counts;
 *   4. the public surface is additive (the config key and the stats
 *      fields default to today's behaviour).
 *
 * This file covers the *model* (criteria 1 and 3).  The byte-for-byte
 * identity of the single-encoding path is `test_r3_layering_identity.cpp`.
 *
 * ## No networking
 *
 * The engine opens with the fake ICE transport and a DTLS session that
 * reports the handshake as complete (so the video send gate passes) and
 * exports no SRTP keys (so the traffic stays in cleartext).  With the
 * scheduler off, each encoding's packet callback hands the RTP packet
 * straight to the fake ICE transport, whose `sent()` list is what the
 * wire assertions read.
 */

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <nimrtc/core/registry.hpp>
#include <nimrtc/dtls/dtls_session_factory.hpp>
#include <nimrtc/engine/engine.hpp>
#include <nimrtc/plugins/ice_transport.hpp>
#include <nimrtc/plugins/video_codec.hpp>

#include <gtest/gtest.h>

using nimrtc::core::PluginRegistry;
using nimrtc::engine::EngineConfig;
using nimrtc::engine::NimRTCEngine;
using nimrtc::engine::VideoStreamStats;
namespace np = nimrtc::plugins;

namespace {

// ---------------------------------------------------------------------------
// The helpers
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

/** The id of the default (legacy single) stream. */
constexpr std::string_view kDefault = "default";

/** Find a statistics entry by stream id (nullptr when there is none). */
const VideoStreamStats* find_entry(const std::vector<VideoStreamStats>& stats,
                                   std::string_view id) {
    for (const auto& s : stats) {
        if (s.stream_id == id) return &s;
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// The RTP wire helpers
// ---------------------------------------------------------------------------

/** Read a big-endian 16-bit field. */
std::uint16_t be16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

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

}  // namespace

// ---------------------------------------------------------------------------
// The fake ICE transport and the connected DTLS session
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
// The fixture
// ---------------------------------------------------------------------------

class R3LayeringModel : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        nimrtc::core::register_all_default_plugins();

        static FakeIceFactory ice_factory;
        PluginRegistry::instance().register_ice_transport("fake-ice", &ice_factory);

        static ConnectedDtlsFactory dtls_factory;
        PluginRegistry::instance().register_dtls_session("connected-dtls", &dtls_factory);
    }

    /** The config every test starts from — no extra encodings by default. */
    EngineConfig make_config() {
        EngineConfig cfg{};
        // No strategy override: the default ICE path resolves the
        // fake-ice transport (the "shell" strategy would skip ICE).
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
        cfg.bwe_name                = "";
        cfg.scheduler_config.enabled = false;
        return cfg;
    }
};

// ---------------------------------------------------------------------------
// Acceptance criterion 1: three encodings, three distinct SSRCs on the wire
// ---------------------------------------------------------------------------

TEST_F(R3LayeringModel, ThreeEncodingsProduceThreeDistinctSsrcs) {
    EngineConfig cfg = make_config();
    // One stream "cam", three encodings: the primary (implicit, id
    // "default") plus two configured extras.
    cfg.video_encodings.push_back({"cam", "low",  "f", 160, 120, 2});
    cfg.video_encodings.push_back({"cam", "high", "h", 640, 480, 4});

    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);
    ASSERT_TRUE(engine.add_video_stream("cam"));

    FakeIceTransport* ice = FakeIceFactory::last_created();
    ASSERT_NE(ice, nullptr);
    ice->clear_sent();

    // Push one frame through each encoding.  The host provides each
    // layer's frames directly (R3 does no capture-side splitting — that
    // is R5).
    I420Buffer buf_hi(640, 480), buf_primary(320, 240), buf_lo(160, 120);
    ASSERT_EQ(engine.send_video_encoding("cam", "high",  make_frame(buf_hi, 1, 1000)),
              np::kOk);
    ASSERT_EQ(engine.send_video_encoding("cam", "default", make_frame(buf_primary, 2, 2000)),
              np::kOk);
    ASSERT_EQ(engine.send_video_encoding("cam", "low",   make_frame(buf_lo, 3, 3000)),
              np::kOk);

    // The three encodings' identities, as the engine reports them.
    const auto stats = engine.stats();
    const VideoStreamStats* cam = find_entry(stats.video_streams, "cam");
    ASSERT_NE(cam, nullptr) << "the stream must appear in the stats";
    ASSERT_EQ(cam->encodings.size(), 3u)
        << "a multi-encoding stream must carry one per-encoding entry";

    const auto& e_default = cam->encodings[0];
    const auto& e_low     = cam->encodings[1];
    const auto& e_high    = cam->encodings[2];
    EXPECT_EQ(e_default.encoding_id, "default");
    EXPECT_EQ(e_low.encoding_id, "low");
    EXPECT_EQ(e_high.encoding_id, "high");
    EXPECT_EQ(e_low.rid, "f");
    EXPECT_EQ(e_high.rid, "h");

    // R3-1: each encoding has its own SSRC.
    EXPECT_NE(e_default.ssrc, e_low.ssrc);
    EXPECT_NE(e_default.ssrc, e_high.ssrc);
    EXPECT_NE(e_low.ssrc, e_high.ssrc);

    // And its own payload type (the packetizer is addressed by it).
    EXPECT_NE(e_default.payload_type, e_low.payload_type);
    EXPECT_NE(e_default.payload_type, e_high.payload_type);
    EXPECT_NE(e_low.payload_type, e_high.payload_type);

    // Every encoding's SSRC appears on the wire, and the wire carries no
    // other video SSRC — three packets, three encodings, one sequence
    // each.
    const auto& pkts = ice->sent();
    ASSERT_EQ(pkts.size(), 3u)
        << "one frame per encoding must produce one RTP packet each";
    const std::vector<std::uint32_t> wire_ssrcs = distinct_ssrcs(pkts);
    ASSERT_EQ(wire_ssrcs.size(), 3u)
        << "the outbound sequence must carry exactly three distinct SSRCs";
    EXPECT_TRUE(wire_has_ssrc(pkts, e_default.ssrc))
        << "the primary encoding's SSRC must be on the wire";
    EXPECT_TRUE(wire_has_ssrc(pkts, e_low.ssrc))
        << "the low encoding's SSRC must be on the wire";
    EXPECT_TRUE(wire_has_ssrc(pkts, e_high.ssrc))
        << "the high encoding's SSRC must be on the wire";

    engine.close();
}

// ---------------------------------------------------------------------------
// Acceptance criterion 3: the per-encoding statistics do not mix
// ---------------------------------------------------------------------------

TEST_F(R3LayeringModel, PerEncodingStatsDoNotMixAndSumToTheStreamLevel) {
    EngineConfig cfg = make_config();
    cfg.video_encodings.push_back({"cam", "low",  "f", 160, 120, 2});
    cfg.video_encodings.push_back({"cam", "high", "h", 640, 480, 4});

    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);
    ASSERT_TRUE(engine.add_video_stream("cam"));

    FakeIceTransport* ice = FakeIceFactory::last_created();
    ASSERT_NE(ice, nullptr);
    ice->clear_sent();

    // Push several frames through each encoding — the primary most of
    // all, so a wrongly shared counter would be obvious.
    I420Buffer buf_hi(640, 480), buf_primary(320, 240), buf_lo(160, 120);
    for (std::uint32_t i = 1; i <= 3; ++i) {
        ASSERT_EQ(engine.send_video_encoding("cam", "high", make_frame(buf_hi, i, i * 1000)),
                  np::kOk);
    }
    for (std::uint32_t i = 4; i <= 9; ++i) {
        ASSERT_EQ(engine.send_video_encoding("cam", "default", make_frame(buf_primary, i, i * 1000)),
                  np::kOk);
    }
    for (std::uint32_t i = 10; i <= 12; ++i) {
        ASSERT_EQ(engine.send_video_encoding("cam", "low", make_frame(buf_lo, i, i * 1000)),
                  np::kOk);
    }

    const auto stats = engine.stats();
    const VideoStreamStats* cam = find_entry(stats.video_streams, "cam");
    ASSERT_NE(cam, nullptr);
    ASSERT_EQ(cam->encodings.size(), 3u);

    // Each encoding reports its own frame / packet / byte / keyframe
    // counts — the values the host actually pushed through it.
    EXPECT_EQ(cam->encodings[0].frames_sent, 6u);   // "default"
    EXPECT_EQ(cam->encodings[1].frames_sent, 3u);   // "low"
    EXPECT_EQ(cam->encodings[2].frames_sent, 3u);   // "high"

    for (const auto& e : cam->encodings) {
        EXPECT_GT(e.packets_sent, 0u) << e.encoding_id << " must emit packets";
        EXPECT_GE(e.bytes_sent, e.packets_sent * 12u)
            << e.encoding_id << " must carry at least a 12-byte RTP header per packet";
        EXPECT_GT(e.keyframes_sent, 0u)
            << e.encoding_id << " must count its keyframes";
        EXPECT_EQ(e.frames_encoded, e.frames_sent)
            << e.encoding_id << " must encode exactly the frames the host pushed";
    }

    // The stream-level counts are the sum over the encodings — the
    // single-encoding invariant extended to the multi-encoding case.
    std::uint64_t sum_packets = 0, sum_bytes = 0, sum_frames = 0, sum_keyframes = 0;
    for (const auto& e : cam->encodings) {
        sum_packets   += e.packets_sent;
        sum_bytes     += e.bytes_sent;
        sum_frames    += e.frames_sent;
        sum_keyframes += e.keyframes_sent;
    }
    EXPECT_EQ(cam->packets_sent, sum_packets);
    EXPECT_EQ(cam->bytes_sent, sum_bytes);
    EXPECT_EQ(cam->frames_sent, sum_frames);
    EXPECT_EQ(cam->keyframes_sent, sum_keyframes);

    engine.close();
}

// ---------------------------------------------------------------------------
// The wire and the stats agree on the encoding identities
// ---------------------------------------------------------------------------

TEST_F(R3LayeringModel, TheWireSsrcsMatchTheReportedEncodingSsrcs) {
    EngineConfig cfg = make_config();
    cfg.video_encodings.push_back({"cam", "low", "f", 160, 120, 2});

    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);
    ASSERT_TRUE(engine.add_video_stream("cam"));

    FakeIceTransport* ice = FakeIceFactory::last_created();
    ASSERT_NE(ice, nullptr);
    ice->clear_sent();

    I420Buffer buf_primary(320, 240), buf_lo(160, 120);
    ASSERT_EQ(engine.send_video_encoding("cam", "default", make_frame(buf_primary, 1, 1000)),
              np::kOk);
    ASSERT_EQ(engine.send_video_encoding("cam", "low", make_frame(buf_lo, 2, 2000)),
              np::kOk);

    const auto stats = engine.stats();
    const VideoStreamStats* cam = find_entry(stats.video_streams, "cam");
    ASSERT_NE(cam, nullptr);
    ASSERT_EQ(cam->encodings.size(), 2u);

    // The stream's reported primary identity is the primary encoding's.
    EXPECT_EQ(cam->ssrc, cam->encodings[0].ssrc);
    EXPECT_EQ(cam->payload_type, cam->encodings[0].payload_type);

    // And the wire carried exactly those two SSRCs.
    const std::vector<std::uint32_t> wire_ssrcs = distinct_ssrcs(ice->sent());
    ASSERT_EQ(wire_ssrcs.size(), 2u);
    EXPECT_TRUE(wire_has_ssrc(ice->sent(), cam->encodings[0].ssrc));
    EXPECT_TRUE(wire_has_ssrc(ice->sent(), cam->encodings[1].ssrc));

    engine.close();
}
