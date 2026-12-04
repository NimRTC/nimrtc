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

using nimrtc::core::PluginRegistry;
using nimrtc::engine::EngineConfig;
using nimrtc::engine::NimRTCEngine;
using nimrtc::engine::VideoStreamStats;
namespace np = nimrtc::plugins;
namespace nd = nimrtc::dtls;

namespace {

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

}  // namespace
