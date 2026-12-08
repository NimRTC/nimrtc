/**
 * @file tests/test_r4_simulcast_signaling.cpp
 * @brief R4 — the simulcast **wire signaling**: the `a=rid` / `a=simulcast`
 *        lines the engine writes, and the peer's request it honours.
 *        (specs/slices/r4-simulcast-negotiation.md 验收标准 1–2.)
 *
 * ## What this file proves
 *
 * The R4 slice shipped the layer-selection *rule* — the band table, the
 * hysteresis, the reduced send rate — and the negotiation *state* that
 * carries the rids.  But the state never reached the wire: the engine
 * wrote no `a=rid` line and no `a=simulcast` line, and it drove the
 * layer selection from its **own** BWE estimate rather than from what
 * the peer asked for.
 *
 * The observable behaviour was therefore local-only: a stats string and
 * a 50 % frame-rate reduction on the unselected layer.  In a real
 * two-party session the peer could neither tell which of the m-line's
 * SSRCs belonged to which layer, nor ask for a layer, nor learn which
 * layer the far end had chosen.
 *
 * This file pins the three wire facts that were missing:
 *
 *   1. the **offer** names every layer with an `a=rid:<id> send` line
 *      and lists them in priority order in one `a=simulcast:send` line
 *      (RFC 8853 §4 / §5);
 *   2. the **answer** names the layer it wants with one `a=rid:<id>
 *      recv` line and one `a=simulcast:recv` line (RFC 8853 §5);
 *   3. the engine **honours** the peer's `a=simulcast:recv` request —
 *      the requested rid becomes the selected one, overriding the local
 *      BWE-driven selection.
 *
 * ## The harness
 *
 * The engine opens with the fake ICE transport and a DTLS session that
 * reports the handshake complete (so the video send gate passes) and
 * exports no SRTP keys (so the traffic stays in cleartext).  The BWE is
 * the fake estimator: the test writes the estimate and the engine reads
 * it on the next tick.  With the scheduler off, each encoding's packet
 * callback hands the RTP packet straight to the fake ICE transport.
 *
 * `test_r4_simulcast_negotiation.cpp` pins the *shapes* through the SDP
 * module and the pure builders — it never runs the engine.  This file
 * runs the engine and reads the SDP it produces, so it can only assert
 * what a peer would actually see.
 */

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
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
#include <nimrtc/rtp/packet.hpp>

using nimrtc::core::PluginRegistry;
using nimrtc::engine::EngineConfig;
using nimrtc::engine::NimRTCEngine;
using nimrtc::engine::VideoStreamStats;
namespace np = nimrtc::plugins;
namespace nd = nimrtc::dtls;

namespace {

// ---------------------------------------------------------------------------
// A source frame
// ---------------------------------------------------------------------------

/** An I420 buffer the source frame points into. */
struct I420Buffer {
    std::vector<std::uint8_t> storage;
    std::int32_t stride_y = 0;
    std::int32_t stride_u = 0;
    std::int32_t stride_v = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;

    I420Buffer(std::uint32_t w, std::uint32_t h) : width(w), height(h) {
        stride_y = static_cast<std::int32_t>((w + 15u) & ~15u);
        stride_u = static_cast<std::int32_t>(((w / 2u) + 15u) & ~15u);
        stride_v = stride_u;
        const std::size_t y_size =
            static_cast<std::size_t>(stride_y) * h;
        const std::size_t uv_size =
            static_cast<std::size_t>(stride_u) * (h / 2u);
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

/** The RTP Stream Identifier an outbound packet carries, or an empty
 *  string when the packet carries none.
 *
 *  The lookup is by the *negotiated* extension id (RFC 5285 §6), so the
 *  caller passes the id the offer advertised. */
std::string wire_rid(const std::vector<std::uint8_t>& pkt,
                     std::uint16_t ext_id) {
    if (pkt.size() < 16) return {};
    // Byte 0 bit 4 is the X (extension) bit.
    if ((pkt[0] & 0x10) == 0) return {};

    nimrtc::rtp::Parser parser;
    const auto parsed = parser.parse(
        nimrtc::core::ByteSpan{pkt.data(), pkt.size()});
    if (!parsed.ok()) return {};
    const auto& pv = parsed.value();
    if (!pv.extension.has_value()) return {};

    const auto element = nimrtc::rtp::find_extension_element(
        pv.extension->data, pv.extension->type, ext_id);
    if (!element.ok()) return {};
    return std::string(reinterpret_cast<const char*>(element.value().data()),
                       element.value().size());
}

// ---------------------------------------------------------------------------
// The SDP helpers
// ---------------------------------------------------------------------------

/** The media section's `a=rid:` lines whose direction is @p direction. */
std::vector<std::string> rid_lines(const std::string& sdp,
                                    const char* direction) {
    std::vector<std::string> out;
    const std::size_t dirlen = std::strlen(direction);
    std::size_t pos = 0;
    while ((pos = sdp.find("a=rid:", pos)) != std::string::npos) {
        const std::size_t eol = sdp.find("\r\n", pos);
        if (eol == std::string::npos) break;
        const std::string line = sdp.substr(pos, eol - pos);
        // "a=rid:<id> <direction>" — the direction is the last word.
        if (line.size() > dirlen + 1 &&
            line.compare(line.size() - dirlen, dirlen, direction) == 0 &&
            line[line.size() - dirlen - 1] == ' ') {
            out.push_back(line);
        }
        pos = eol;
    }
    return out;
}

/** The `a=simulcast:` line's body (the part after "a=simulcast:"). */
std::string simulcast_body(const std::string& sdp) {
    static constexpr const char* kPrefix = "a=simulcast:";
    const std::size_t pos = sdp.find(kPrefix);
    if (pos == std::string::npos) return {};
    const std::size_t eol = sdp.find("\r\n", pos);
    if (eol == std::string::npos) return {};
    return sdp.substr(pos + std::strlen(kPrefix),
                      eol - pos - std::strlen(kPrefix));
}

/** The session id of an SDP's `o=` line (the part after "o=- ").
 *
 *  The engine recognises a remote description as an *answer* to its own
 *  offer by comparing the session ids (RFC 3264 §5.1), so a test that
 *  wants to hand the engine an answer has to echo the offer's id. */
std::string offer_session_id(const std::string& sdp) {
    static constexpr const char* kPrefix = "o=- ";
    const std::size_t pos = sdp.find(kPrefix);
    if (pos == std::string::npos) return {};
    const std::size_t start = pos + std::strlen(kPrefix);
    const std::size_t eol = sdp.find("\r\n", start);
    if (eol == std::string::npos) return {};
    return sdp.substr(start, eol - start);
}

// ---------------------------------------------------------------------------
// The harness — the same fake ICE / fake BWE / connected-DTLS trio
// `test_r4_layer_selection.cpp` uses.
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
    void set_role(nd::DtlsRole) noexcept override {
        // The real session lets the DTLS role be chosen by the engine;
        // the test's fake accepts anything.
    }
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
    std::optional<nd::SrtpKeyingMaterial> srtp_keying_material() const noexcept override {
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

/** The BWE estimator the test drives. */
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

    /** The test seam. */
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

class R4SimulcastSignaling : public ::testing::Test {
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
};

// ---------------------------------------------------------------------------
// 验收标准 1 (offer side): the offer names the layers.
// ---------------------------------------------------------------------------

// The offer must carry one `a=rid:<id> send` line per layer and one
// `a=simulcast:send` line naming the ladder.
//
// Before the fix the offer carried neither: the engine never wrote the
// RFC 8853 attributes, so the peer could not tell which of the m-line's
// SSRCs belonged to which layer.
TEST_F(R4SimulcastSignaling, TheOfferNamesEveryLayerOnTheWire) {
    NimRTCEngine engine(make_config());
    ASSERT_EQ(engine.open(), 0u);
    ASSERT_TRUE(engine.add_video_stream("cam"));
    pump(engine, 1);

    const std::string offer = engine.create_offer();
    ASSERT_FALSE(offer.empty());

    // One `a=rid:<id> send` line per configured layer.
    const auto rids = rid_lines(offer, "send");
    ASSERT_EQ(rids.size(), 2u) << "the offer must name every layer with an "
                                   "a=rid:<id> send line";
    EXPECT_NE(std::find(rids.begin(), rids.end(), "a=rid:f send"), rids.end());
    EXPECT_NE(std::find(rids.begin(), rids.end(), "a=rid:h send"), rids.end());

    // One `a=simulcast:send` line naming the ladder.
    EXPECT_EQ(simulcast_body(offer), "send f,h")
        << "the offer must list the layers in priority order in one "
           "a=simulcast:send line";
}

// With simulcast off, the m-line must be exactly as it was before the
// slice: no rid lines, no simulcast line.
TEST_F(R4SimulcastSignaling, NoSimulcastMeansNoRidLines) {
    EngineConfig cfg = make_config();
    cfg.simulcast_enabled = false;
    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);
    ASSERT_TRUE(engine.add_video_stream("cam"));
    pump(engine, 1);

    const std::string offer = engine.create_offer();
    EXPECT_EQ(rid_lines(offer, "send").size(), 0u);
    EXPECT_TRUE(simulcast_body(offer).empty());
}

// ---------------------------------------------------------------------------
// 验收标准 2 (answer side): the answer names the layer it wants, and the
// peer's request is honoured.
// ---------------------------------------------------------------------------

// The answer carries one `a=rid:<id> recv` line and one
// `a=simulcast:recv <rid>` line.
//
// This is the answerer's side of the negotiation, and it is the *only*
// way the offerer learns which layer the answerer wants.  Without it the
// offerer keeps sending its full-rate set and the answerer silently
// receives a layer nobody asked for.
TEST_F(R4SimulcastSignaling, TheAnswerNamesTheLayerItWants) {
    // The peer's offer: it names two layers.
    const std::string peer_offer =
        "v=0\r\n"
        "o=- 1 1 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 102\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=rtpmap:102 H264/90000\r\n"
        "a=rid:f send\r\n"
        "a=rid:h send\r\n"
        "a=simulcast:send f,h\r\n";

    NimRTCEngine engine(make_config());
    ASSERT_EQ(engine.open(), 0u);
    ASSERT_TRUE(engine.add_video_stream("cam"));
    pump(engine, 1);

    // `process_remote_sdp()` answers an offer and returns the answer.
    const auto answer = engine.process_remote_sdp(peer_offer);
    ASSERT_TRUE(answer.has_value());
    const std::string& sdp = answer.value();
    ASSERT_FALSE(sdp.empty());

    const auto rids = rid_lines(sdp, "recv");
    ASSERT_EQ(rids.size(), 1u)
        << "the answer must name exactly the layer it requests";
    const std::string body = simulcast_body(sdp);
    ASSERT_NE(body.find("recv "), std::string::npos)
        << "the a=simulcast: line must be the recv form";
    // The requested rid is one of the layers the peer offered.
    const std::string want = body.substr(std::strlen("recv "));
    EXPECT_TRUE(want == "f" || want == "h")
        << "the answer must request one of the peer's offered layers";
    // ...and it is the same rid the `a=rid:` line names.
    EXPECT_EQ(rids[0], "a=rid:" + want + " recv");
}

// The peer's request wins over the local BWE-driven selection.
//
// This is the heart of the defect: the engine's `enabled_rids` came from
// the *local* `selected_rid`, which the local BWE estimate drives.  The
// peer's wish — the one thing on the wire that says which layer it wants
// — was never read.
TEST_F(R4SimulcastSignaling, ThePeersRequestedLayerBecomesTheSelectedOne) {
    // The peer's answer to our offer: it asks for the low layer.
    const std::string peer_answer =
        "v=0\r\n"
        "o=- 1 1 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 102\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=rtpmap:102 H264/90000\r\n"
        "a=rid:f recv\r\n"
        "a=simulcast:recv f\r\n";

    NimRTCEngine engine(make_config());
    ASSERT_EQ(engine.open(), 0u);
    ASSERT_TRUE(engine.add_video_stream("cam"));
    pump(engine, 1);

    // Drive the local BWE *high*, so the local rule would pick the high
    // layer.  The peer's request must override it.
    ASSERT_NE(FakeBweFactory::last_created(), nullptr);
    FakeBweFactory::last_created()->set_target(8'000'000);
    pump(engine, 1);

    // Before the remote SDP is processed the selection is local.
    {
        const auto stats = engine.stats();
        const VideoStreamStats* cam = find_entry(stats.video_streams, "cam");
        ASSERT_NE(cam, nullptr);
        EXPECT_EQ(cam->active_rid, "h")
            << "the local BWE estimate drives the selection until the "
               "peer's request arrives";
    }

    ASSERT_TRUE(engine.process_remote_sdp(peer_answer).has_value());

    // After it, the peer's request wins.
    {
        const auto stats = engine.stats();
        const VideoStreamStats* cam = find_entry(stats.video_streams, "cam");
        ASSERT_NE(cam, nullptr);
        EXPECT_EQ(cam->active_rid, "f")
            << "the peer's a=simulcast:recv request must override the "
               "local BWE-driven selection";
    }
}

// ---------------------------------------------------------------------------
// 验收标准 3 (the packet level): the rid is bound to the packets.
// ---------------------------------------------------------------------------

// The `a=rid` / `a=simulcast` lines name the layers, but they do not
// bind a *packet* to one.  RFC 8853 §5.5 requires the layers to be
// related on the RTP level through the RTP Stream Identifier extension
// (RFC 8852 §3.3), and RFC 8852 §4.3 registers the extension URI.
//
// Without the extmap, the peer cannot parse the element — so the offer
// has to advertise it.  This is the "half a feature" the review found:
// the text was on the wire, the packet-level identifier was not.
TEST_F(R4SimulcastSignaling, TheOfferAdvertisesTheRtpStreamIdExtension) {
    NimRTCEngine engine(make_config());
    ASSERT_EQ(engine.open(), 0u);
    ASSERT_TRUE(engine.add_video_stream("cam"));
    pump(engine, 1);

    const std::string offer = engine.create_offer();
    ASSERT_FALSE(offer.empty());

    EXPECT_NE(offer.find("urn:ietf:params:rtp-hdrext:sdes:rtp-stream-id"),
              std::string::npos)
        << "the offer must advertise the RTP Stream Identifier extension, "
           "or the peer cannot bind a packet to a layer";

    // The id must be a legal one-byte-form id (1..14) so that the
    // element can ride in the same 0xBEDE block as abs-send-time
    // (RFC 8285 §4.1.2 forbids mixing the two header forms).
    const std::size_t at = offer.find("urn:ietf:params:rtp-hdrext:sdes:rtp-stream-id");
    ASSERT_NE(at, std::string::npos);
    // Walk back to the "a=extmap:" that carries it.
    const std::size_t line_start = offer.rfind("a=extmap:", at);
    ASSERT_NE(line_start, std::string::npos);
    const std::string line = offer.substr(line_start, at - line_start);
    EXPECT_NE(line.find("2"), std::string::npos)
        << "the extension id must be the one the engine stamps (2)";
}

// With simulcast off, the extmap must not appear either: the extension
// exists only to bind the layers, and there are none.
TEST_F(R4SimulcastSignaling, NoSimulcastMeansNoRtpStreamIdExtension) {
    EngineConfig cfg = make_config();
    cfg.simulcast_enabled = false;
    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);
    ASSERT_TRUE(engine.add_video_stream("cam"));
    pump(engine, 1);

    const std::string offer = engine.create_offer();
    EXPECT_EQ(offer.find("urn:ietf:params:rtp-hdrext:sdes:rtp-stream-id"),
              std::string::npos);
}

// The answer must echo the extension: RFC 5285 §6 says an answer that
// omits an extension the offer advertised is a *rejection* of it.
TEST_F(R4SimulcastSignaling, TheAnswerEchoesTheRtpStreamIdExtension) {
    const std::string peer_offer =
        "v=0\r\n"
        "o=- 1 1 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 102\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=rtpmap:102 H264/90000\r\n"
        "a=rid:f send\r\n"
        "a=simulcast:send f\r\n"
        "a=extmap:2 urn:ietf:params:rtp-hdrext:sdes:rtp-stream-id\r\n";

    NimRTCEngine engine(make_config());
    ASSERT_EQ(engine.open(), 0u);
    ASSERT_TRUE(engine.add_video_stream("cam"));
    pump(engine, 1);

    const auto answer = engine.process_remote_sdp(peer_offer);
    ASSERT_TRUE(answer.has_value());
    EXPECT_NE(answer.value().find(
                  "urn:ietf:params:rtp-hdrext:sdes:rtp-stream-id"),
              std::string::npos)
        << "the answer must echo the extension — dropping it is a "
           "rejection (RFC 5285 §6)";
}

// RFC 5285 §6: "Identifiers values in the valid range MUST NOT be
// altered (remapped)."  So when the peer offers the extension under a
// number of its own, the answer must echo *that* number — not the one
// we would have picked.  A remapped id is a protocol violation, and the
// peer's parser then looks for the element under a number we never
// used.
TEST_F(R4SimulcastSignaling, TheAnswerEchoesThePeersExtensionId) {
    const std::string peer_offer =
        "v=0\r\n"
        "o=- 1 1 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 102\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=rtpmap:102 H264/90000\r\n"
        "a=rid:f send\r\n"
        "a=simulcast:send f\r\n"
        "a=extmap:7 urn:ietf:params:rtp-hdrext:sdes:rtp-stream-id\r\n";

    NimRTCEngine engine(make_config());
    ASSERT_EQ(engine.open(), 0u);
    ASSERT_TRUE(engine.add_video_stream("cam"));
    pump(engine, 1);

    const auto answer = engine.process_remote_sdp(peer_offer);
    ASSERT_TRUE(answer.has_value());

    const std::string& sdp = answer.value();
    const std::size_t at = sdp.find("urn:ietf:params:rtp-hdrext:sdes:rtp-stream-id");
    ASSERT_NE(at, std::string::npos);
    const std::size_t line_start = sdp.rfind("a=extmap:", at);
    ASSERT_NE(line_start, std::string::npos);
    const std::string line = sdp.substr(line_start, at - line_start);
    EXPECT_NE(line.find("7"), std::string::npos)
        << "the answer must echo the peer's extension id (7) — RFC 5285 §6 "
           "forbids remapping an id that appeared in the valid range";
}

// The mirror case: the peer *rejects* the extension by leaving it out of
// its answer.  RFC 5285 §6: "An answerer that has no desire to receive
// the extension or does not understand the extension SHOULD remove it
// from the SDP answer."  A rejected extension must not be sent — so our
// packets must stop carrying the element.
TEST_F(R4SimulcastSignaling, ARejectedExtensionIsNotSentOnTheWire) {
    NimRTCEngine engine(make_config());
    ASSERT_EQ(engine.open(), 0u);
    ASSERT_TRUE(engine.add_video_stream("cam"));
    pump(engine, 1);

    // Our offer advertises the extension.
    const std::string offer = engine.create_offer();
    ASSERT_NE(offer.find("urn:ietf:params:rtp-hdrext:sdes:rtp-stream-id"),
              std::string::npos);

    // The peer's answer echoes the offer's session id (so the engine
    // recognises it as an answer) but drops the extension.
    const std::string peer_answer =
        "v=0\r\n"
        "o=- " + offer_session_id(offer) + " 1 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 102\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=rtpmap:102 H264/90000\r\n";

    ASSERT_TRUE(engine.process_remote_sdp(peer_answer).has_value());

    FakeIceTransport* ice = FakeIceFactory::last_created();
    ASSERT_NE(ice, nullptr);
    ice->clear_sent();

    I420Buffer buf_lo(160, 120);
    ASSERT_EQ(engine.send_video_encoding("cam", "low", make_frame(buf_lo, 1, 1000)),
              np::kOk);

    for (const auto& pkt : ice->sent()) {
        EXPECT_TRUE(wire_rid(pkt, 2).empty())
            << "the peer rejected the extension, so our packets must not "
               "carry it (RFC 5285 §6)";
    }
}

// The outbound packets of a simulcast layer must carry the layer's rid.
//
// This is the defect itself: the `a=rid` lines were on the wire, and
// nothing on the *packet* said which layer a packet belonged to.  The
// peer received three named layers and could not tell them apart.
TEST_F(R4SimulcastSignaling, TheOutboundPacketsCarryTheLayersRid) {
    NimRTCEngine engine(make_config());
    ASSERT_EQ(engine.open(), 0u);
    ASSERT_TRUE(engine.add_video_stream("cam"));
    pump(engine, 1);

    // The offer is what publishes the extension id the packets use.
    const std::string offer = engine.create_offer();
    ASSERT_FALSE(offer.empty());
    ASSERT_NE(offer.find("urn:ietf:params:rtp-hdrext:sdes:rtp-stream-id"),
              std::string::npos);

    // The sent packets are the ones the fake ICE transport captured.
    FakeIceTransport* ice = FakeIceFactory::last_created();
    ASSERT_NE(ice, nullptr);
    ice->clear_sent();

    // Drive the "low" layer, whose rid is "f" (160x120 @ 2 fps).
    I420Buffer buf_lo(160, 120);
    ASSERT_EQ(engine.send_video_encoding("cam", "low", make_frame(buf_lo, 1, 1000)),
              np::kOk);

    const auto& sent = ice->sent();
    ASSERT_FALSE(sent.empty()) << "the layer must have produced packets";

    // Every packet must carry the RTP Stream Identifier element, and the
    // element must name the layer's rid.
    int checked = 0;
    for (const auto& pkt : sent) {
        const std::string rid = wire_rid(pkt, 2);
        ASSERT_FALSE(rid.empty())
            << "the outbound packets must carry the RTP Stream Identifier — "
               "without it the peer cannot tell the layers apart";
        EXPECT_EQ(rid, "f")
            << "every packet of the 'low' layer must carry the rid 'f'";
        ++checked;
    }
    EXPECT_GT(checked, 0);
}

// The two layers carry *different* rids — that is the whole point of the
// element.  Without it both layers' packets are indistinguishable.
TEST_F(R4SimulcastSignaling, TheLayersCarryDifferentRids) {
    NimRTCEngine engine(make_config());
    ASSERT_EQ(engine.open(), 0u);
    ASSERT_TRUE(engine.add_video_stream("cam"));
    pump(engine, 1);

    FakeIceTransport* ice = FakeIceFactory::last_created();
    ASSERT_NE(ice, nullptr);
    ice->clear_sent();

    I420Buffer buf_lo(160, 120), buf_hi(640, 480);
    ASSERT_EQ(engine.send_video_encoding("cam", "low",  make_frame(buf_lo, 1, 1000)),
              np::kOk);
    ASSERT_EQ(engine.send_video_encoding("cam", "high", make_frame(buf_hi, 2, 2000)),
              np::kOk);

    const auto& sent = ice->sent();
    ASSERT_EQ(sent.size(), 2u);

    const std::string rid_lo  = wire_rid(sent[0], 2);
    const std::string rid_hi  = wire_rid(sent[1], 2);
    ASSERT_EQ(rid_lo, "f");
    ASSERT_EQ(rid_hi, "h");
    EXPECT_NE(rid_lo, rid_hi)
        << "the two layers must be distinguishable on the wire";
}

// The *primary* encoding has no rid (it is not a simulcast layer), so
// its packets must not carry the element: an element naming a layer
// that does not exist is worse than no element at all.
TEST_F(R4SimulcastSignaling, ThePrimaryEncodingCarriesNoRid) {
    NimRTCEngine engine(make_config());
    ASSERT_EQ(engine.open(), 0u);
    ASSERT_TRUE(engine.add_video_stream("cam"));
    pump(engine, 1);

    FakeIceTransport* ice = FakeIceFactory::last_created();
    ASSERT_NE(ice, nullptr);
    ice->clear_sent();

    I420Buffer buf(320, 240);
    ASSERT_EQ(engine.send_video_encoding("cam", "default", make_frame(buf, 1, 1000)),
              np::kOk);

    const auto& sent = ice->sent();
    ASSERT_FALSE(sent.empty());
    for (const auto& pkt : sent) {
        EXPECT_TRUE(wire_rid(pkt, 2).empty())
            << "the primary encoding is not a simulcast layer, so its "
               "packets must not claim to be one";
    }
}

}  // namespace
