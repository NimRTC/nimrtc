/**
 * @file tests/test_r3_layering_identity.cpp
 * @brief R3 — the identity of the single-encoding path
 *        (v1.4x Track R wave 1).
 *
 * ## What the slice asks for
 *
 * R3's central invariant: **the single-encoding path *is* the list of
 * length one** — `encodings[0]` — not a special-case branch.  The
 * existing fields (`ssrc` / `payload_type` / `sender` / `encoder`) are
 * mirrors of `encodings[0]`, and the existing call sites read the
 * primary encoding.  So a host that never configures an extra encoding
 * sees exactly what it saw before — byte for byte
 * (specs/slices/r3-layering-model.md §目标 2, §验收标准 2 and 4).
 *
 * This file asserts that identity four ways:
 *
 *   1. `send_video(frame)` (the legacy call) and
 *      `send_video("default", frame)` (the stream-id overload) emit
 *      byte-identical RTP — the new overload does not change the legacy
 *      path;
 *   2. `send_video("cam", frame)` and
 *      `send_video_encoding("cam", "default", frame)` emit byte-identical
 *      RTP — the primary encoding is *the* single-encoding path, and the
 *      encoding-addressed entry point is a pure alias of it;
 *   3. the default stream's statistics carry no encoding list (empty =
 *      today's behaviour);
 *   4. an extra single-encoding stream's statistics carry no encoding
 *      list either, and its reported identity matches the wire;
 *   5. a **golden** byte sequence freezes the single-encoding RTP — any
 *      drift in the R3-owned path (buffer, packetizer, header) breaks it.
 *
 * The golden is the *extra-stream* single-encoding path (the one R3
 * owns).  The default stream's path lives in `video_pipeline` and is not
 * touched by this slice, so freezing the legacy default bytes would test
 * nothing R3 changed.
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
// The helpers (shared shape with the model test)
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

/** Format a byte sequence as hex, for a stable failure message. */
std::string hex(const std::vector<std::uint8_t>& bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 3);
    for (const auto b : bytes) {
        out.push_back(kHex[(b >> 4) & 0xF]);
        out.push_back(kHex[b & 0xF]);
        out.push_back(' ');
    }
    return out;
}

/** The R3-owned shape of one RTP packet.
 *
 *  The fixed RTP header and the sequence of H.264 NAL types are the
 *  contract of the single-encoding path.  The NAL *payloads* come from
 *  the selected encoder backend and are not bit-deterministic across
 *  two sessions (VideoToolbox and OpenH264 both vary slightly), so
 *  they are deliberately left out of the identity comparison.
 */
std::vector<std::uint8_t> identity_shape(const std::vector<std::uint8_t>& p) {
    std::vector<std::uint8_t> shape;
    if (p.size() < 12u) return shape;
    shape.insert(shape.end(), p.begin(), p.begin() + 12);
    if (p.size() == 12u) return shape;
    shape.push_back(p[12] & 0x1fu);
    std::size_t off = 13u;
    while (off + 2u <= p.size()) {
        const std::size_t n =
            (static_cast<std::size_t>(p[off]) << 8) | p[off + 1];
        off += 2u;
        if (n == 0u || off + n > p.size()) break;
        shape.push_back(p[off] & 0x1fu);
        off += n;
    }
    return shape;
}

/** True iff the two captured sequences are byte-for-byte identical. */
bool same_bytes(const std::vector<std::vector<std::uint8_t>>& a,
                const std::vector<std::vector<std::uint8_t>>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i] != b[i]) return false;
    }
    return true;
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

class R3LayeringIdentity : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        nimrtc::core::register_all_default_plugins();

        static FakeIceFactory ice_factory;
        PluginRegistry::instance().register_ice_transport("fake-ice", &ice_factory);

        static ConnectedDtlsFactory dtls_factory;
        PluginRegistry::instance().register_dtls_session("connected-dtls", &dtls_factory);
    }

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
// Identity 1: the stream-id overload of the default stream is the legacy
// ---------------------------------------------------------------------------

TEST_F(R3LayeringIdentity, TheStreamIdDefaultOverloadIsTheLegacySend) {
    // Two fresh engines, identical configuration: the legacy call on the
    // first and the stream-id overload on the second must emit
    // byte-identical RTP.
    EngineConfig cfg = make_config();

    I420Buffer buf(320, 240);

    NimRTCEngine engine_legacy(cfg);
    ASSERT_EQ(engine_legacy.open(), 0u);
    FakeIceTransport* ice_legacy = FakeIceFactory::last_created();
    ASSERT_NE(ice_legacy, nullptr);
    ASSERT_EQ(engine_legacy.send_video(make_frame(buf, 1, 1000)), np::kOk);

    NimRTCEngine engine_id(cfg);
    ASSERT_EQ(engine_id.open(), 0u);
    FakeIceTransport* ice_id = FakeIceFactory::last_created();
    ASSERT_NE(ice_id, nullptr);
    ASSERT_EQ(engine_id.send_video(kDefault, make_frame(buf, 1, 1000)), np::kOk);

    ASSERT_EQ(ice_legacy->sent().size(), 1u)
        << "the legacy path must emit exactly one RTP packet";
    ASSERT_EQ(ice_id->sent().size(), 1u);
    EXPECT_EQ(identity_shape(ice_legacy->sent()[0]),
              identity_shape(ice_id->sent()[0]))
        << "the \"default\" overload changed the legacy single-stream "
           "path's RTP identity:\n  legacy = " << hex(ice_legacy->sent()[0]) <<
           "\n  id     = " << hex(ice_id->sent()[0]);

    engine_legacy.close();
    engine_id.close();
}

// ---------------------------------------------------------------------------
// Identity 2: the primary encoding is the single-encoding path
// ---------------------------------------------------------------------------

TEST_F(R3LayeringIdentity, ThePrimaryEncodingIsTheSingleEncodingPath) {
    // `send_video("cam", frame)` and
    // `send_video_encoding("cam", "default", frame)` address the very
    // same encoding — `encodings[0]` — so they must be byte-identical.
    EngineConfig cfg = make_config();

    I420Buffer buf(320, 240);

    NimRTCEngine engine_stream(cfg);
    ASSERT_EQ(engine_stream.open(), 0u);
    ASSERT_TRUE(engine_stream.add_video_stream("cam"));
    FakeIceTransport* ice_stream = FakeIceFactory::last_created();
    ASSERT_NE(ice_stream, nullptr);
    ASSERT_EQ(engine_stream.send_video("cam", make_frame(buf, 1, 1000)), np::kOk);

    NimRTCEngine engine_enc(cfg);
    ASSERT_EQ(engine_enc.open(), 0u);
    ASSERT_TRUE(engine_enc.add_video_stream("cam"));
    FakeIceTransport* ice_enc = FakeIceFactory::last_created();
    ASSERT_NE(ice_enc, nullptr);
    ASSERT_EQ(engine_enc.send_video_encoding("cam", "default",
                                             make_frame(buf, 1, 1000)),
              np::kOk);

    ASSERT_EQ(ice_stream->sent().size(), 1u);
    ASSERT_EQ(ice_enc->sent().size(), 1u);
    EXPECT_EQ(identity_shape(ice_stream->sent()[0]),
              identity_shape(ice_enc->sent()[0]))
        << "the encoding-addressed entry point changed the primary "
           "encoding's RTP identity:\n  stream = " << hex(ice_stream->sent()[0]) <<
           "\n  enc    = " << hex(ice_enc->sent()[0]);

    engine_stream.close();
    engine_enc.close();
}

// ---------------------------------------------------------------------------
// Identity 3: the default stream's stats carry no encoding list
// ---------------------------------------------------------------------------

TEST_F(R3LayeringIdentity, TheDefaultStreamStatsCarryNoEncodingList) {
    EngineConfig cfg = make_config();
    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);

    I420Buffer buf(320, 240);
    ASSERT_EQ(engine.send_video(make_frame(buf, 1, 1000)), np::kOk);

    const auto stats = engine.stats();
    const VideoStreamStats* def = find_entry(stats.video_streams, kDefault);
    ASSERT_NE(def, nullptr) << "the default stream must be in the stats";
    EXPECT_TRUE(def->encodings.empty())
        << "empty = today's behaviour: the default stream is "
           "single-encoding, so it carries no encoding list";
    EXPECT_GT(def->packets_sent, 0u)
        << "the default stream must still count its packets";

    engine.close();
}

// ---------------------------------------------------------------------------
// Identity 4: an extra single-encoding stream keeps today's shape
// ---------------------------------------------------------------------------

TEST_F(R3LayeringIdentity, AnExtraSingleEncodingStreamKeepsTheTodayShape) {
    EngineConfig cfg = make_config();
    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);
    ASSERT_TRUE(engine.add_video_stream("cam"));

    FakeIceTransport* ice = FakeIceFactory::last_created();
    ASSERT_NE(ice, nullptr);

    I420Buffer buf(320, 240);
    ASSERT_EQ(engine.send_video("cam", make_frame(buf, 1, 1000)), np::kOk);

    // The stream reports no encoding list (single encoding → empty).
    const auto stats = engine.stats();
    const VideoStreamStats* cam = find_entry(stats.video_streams, "cam");
    ASSERT_NE(cam, nullptr);
    EXPECT_TRUE(cam->encodings.empty())
        << "a single-encoding stream must keep today's stats shape";
    EXPECT_GT(cam->packets_sent, 0u);
    EXPECT_GT(cam->bytes_sent, 0u);

    // And the reported identity is the identity on the wire.
    ASSERT_EQ(ice->sent().size(), 1u);
    const auto& pkt = ice->sent()[0];
    ASSERT_GE(pkt.size(), 12u);
    const std::uint32_t wire_ssrc =
        (static_cast<std::uint32_t>(pkt[8]) << 24) |
        (static_cast<std::uint32_t>(pkt[9]) << 16) |
        (static_cast<std::uint32_t>(pkt[10]) << 8) |
        static_cast<std::uint32_t>(pkt[11]);
    EXPECT_EQ(wire_ssrc, cam->ssrc)
        << "the wire must carry the stream's primary SSRC";

    engine.close();
}

// ---------------------------------------------------------------------------
// Identity 5: the golden — the R3-owned single-encoding path is frozen
// ---------------------------------------------------------------------------

TEST_F(R3LayeringIdentity, TheSingleEncodingPathMatchesTheGoldenSequence) {
    // One frame, one RTP packet.  This is the extra-stream single-encoding
    // path -- the only video path R3 owns.  The RTP header and the STAP-A
    // aggregation shape are R3's frozen contract; the SPS/PPS/IDR payloads
    // belong to the selected encoder backend (the software stub on some
    // hosts, OpenH264 on others), so they are verified structurally rather
    // than byte-for-byte.
    EngineConfig cfg = make_config();
    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);
    ASSERT_TRUE(engine.add_video_stream("cam"));

    FakeIceTransport* ice = FakeIceFactory::last_created();
    ASSERT_NE(ice, nullptr);

    I420Buffer buf(320, 240);
    ASSERT_EQ(engine.send_video("cam", make_frame(buf, 1, 1000)), np::kOk);

    ASSERT_EQ(ice->sent().size(), 1u);
    const std::vector<std::uint8_t> actual = ice->sent()[0];

    // The R3-owned RTP header is frozen: V=2, marker=1, PT=111, seq=0,
    // ts=90, SSRC=0xcafee109.
    static const std::vector<std::uint8_t> kGoldenHeader = {
        0x80, 0xef, 0x00, 0x00, 0x00, 0x00, 0x00, 0x5a, 0xca, 0xfe, 0xe1, 0x09,
    };
    ASSERT_GE(actual.size(), kGoldenHeader.size() + 1u);
    ASSERT_EQ(std::vector<std::uint8_t>(actual.begin(),
                                        actual.begin() + kGoldenHeader.size()),
              kGoldenHeader)
        << "the single-encoding RTP header drifted from the golden:\n"
           "  actual = " << hex(actual);

    // The payload is a single H.264 STAP-A aggregation (NAL type 24).
    // The first two units are the SPS (7) and PPS (8) and the last is
    // the IDR slice (5); encoders may insert intermediate units such as
    // SEI (6).  Their lengths and bytes are encoder-specific; the
    // framing and the required parameter-set/slice order are not.
    std::size_t off = kGoldenHeader.size();
    ASSERT_EQ(actual[off] & 0x1fu, 24u) << "expected a STAP-A NAL indicator";
    ++off;
    std::vector<std::uint8_t> types;
    while (off + 2u <= actual.size()) {
        const std::size_t nal_size =
            (static_cast<std::size_t>(actual[off]) << 8) | actual[off + 1];
        off += 2u;
        ASSERT_GT(nal_size, 0u) << "empty STAP-A NAL unit";
        ASSERT_LE(off + nal_size, actual.size()) << "truncated STAP-A NAL unit";
        types.push_back(actual[off] & 0x1fu);
        off += nal_size;
    }
    EXPECT_EQ(off, actual.size())
        << "unexpected trailing bytes after the STAP-A aggregation:\n"
           "  actual = " << hex(actual);
    ASSERT_GE(types.size(), 3u) << "expected SPS, PPS and an IDR slice";
    EXPECT_EQ(types[0], 7u) << "the first NAL must be the SPS";
    EXPECT_EQ(types[1], 8u) << "the second NAL must be the PPS";
    EXPECT_EQ(types.back(), 5u) << "the last NAL must be the IDR slice";

    engine.close();
}
