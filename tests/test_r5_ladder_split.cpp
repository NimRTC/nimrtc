/**
 * @file tests/test_r5_ladder_split.cpp
 * @brief R5 — the multi-encoding ladder split: a stream's share, divided
 *        among its encodings by the *same* rule the session split uses
 *        (specs/slices/r5-ladder-split.md 验收标准 1–5).
 *
 * ## The model under test
 *
 * The spec's core claim is "one rule, not two": the encoding list is a
 * set of elastic demands (`weight` = `target_share`) fed to the very
 * same `allocate_bandwidth` the first-level split uses — one level down.
 * So the pure-split tests here compare the encoding split item-by-item
 * against that shared function (验收标准 2), and pin the properties the
 * spec adds on top of it:
 *
 *   - the sum of the encodings' shares equals the stream's share, no bit
 *     lost to integer division (验收标准 1);
 *   - a zero-weight encoding takes nothing and dilutes nobody
 *     (验收标准 3);
 *   - as the share tightens, the highest-resolution encoding drops first,
 *     then the next, and the lowest holds out (验收标准 4);
 *   - the resolution floor: under a collapse the lowest-resolution
 *     encoding that is still above its configured floor is topped up, so
 *     the stream never becomes unwatchable while it holds bandwidth
 *     (验收标准 5).
 *
 * One engine-level case drives the stats wiring (the split the engine
 * actually reports per encoding), using the same fake ICE + connected
 * DTLS + fake BWE harness as `test_r4_layer_selection`.
 */

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <nimrtc/core/registry.hpp>
#include <nimrtc/dtls/dtls_session_factory.hpp>
#include <nimrtc/engine/engine.hpp>
#include <nimrtc/plugins/bwe.hpp>
#include <nimrtc/plugins/ice_transport.hpp>
#include <nimrtc/plugins/video_codec.hpp>

#include "bandwidth_allocation.hpp"
#include "engine_video_state.hpp"
#include "video_stream_set.hpp"

using nimrtc::core::PluginRegistry;
using nimrtc::engine::EngineConfig;
using nimrtc::engine::NimRTCEngine;
using nimrtc::engine::VideoStreamStats;
namespace nd = nimrtc::dtls;
namespace np = nimrtc::plugins;
namespace detail = nimrtc::engine::detail;

namespace {

using detail::BandwidthDemand;
using detail::EncodingShareResult;
using detail::VideoEncoding;
using detail::allocate_bandwidth;
using detail::allocate_encoding_shares;

/** Build one encoding for the pure-split tests. */
VideoEncoding make_encoding(std::string id,
                            std::uint32_t width,
                            std::uint32_t height,
                            std::uint32_t target_share,
                            std::uint32_t resolution_floor = 0) {
    VideoEncoding e;
    e.id = std::move(id);
    e.width = width;
    e.height = height;
    e.target_share = target_share;
    e.resolution_floor = resolution_floor;
    return e;
}

/** Build an encoding list, moving each encoding in (VideoEncoding is
 *  move-only — it owns a `std::unique_ptr` sender — so an initializer
 *  list cannot copy it, exactly as the engine's own
 *  `push_back(std::move(...))` loop does). */
template <typename... Encodings>
std::vector<VideoEncoding> make_encodings(Encodings&&... encs) {
    std::vector<VideoEncoding> v;
    v.reserve(sizeof...(Encodings));
    (v.push_back(std::forward<Encodings>(encs)), ...);
    return v;
}

/** The sum of the encodings' allocations. */
std::uint64_t sum_allocated(const std::vector<EncodingShareResult>& r) {
    std::uint64_t sum = 0;
    for (const auto& e : r) sum += e.allocated_bps;
    return sum;
}

// ---------------------------------------------------------------------------
// The engine-level harness (the same fakes test_r4_layer_selection uses).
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

/** Fake BWE — the test writes the estimate the first-level split feeds on. */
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

/** The engine-level fixture: stream "cam" with the split enabled. */
class R5LadderSplitEngine : public ::testing::Test {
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

    /** The config every engine-level test starts from: the split on, two
     *  configured encodings "f" (160x120, share 2) and "h" (640x480,
     *  share 4) on stream "cam", plus the implicit primary encoding. */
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
        cfg.encoding_split_enabled  = true;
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
};

}  // namespace

// ---------------------------------------------------------------------------
// 验收标准 1: the encodings' shares sum to the stream's share — no bit lost.
// ---------------------------------------------------------------------------

TEST(R5LadderSplit, EncodingSharesSumToTheStreamShare) {
    const auto encodings = make_encodings(
        make_encoding("low", 160, 120, 1),
        make_encoding("mid", 640, 480, 2),
        make_encoding("high", 1280, 720, 4));

    for (const std::uint32_t share :
         {0u, 1u, 7u, 999u, 1000u, 1'000'000u, 8'294'401u}) {
        const auto r = allocate_encoding_shares(share, encodings, 30);
        ASSERT_EQ(r.size(), encodings.size()) << "share " << share;
        if (share == 0) {
            // No estimate, no promise: nothing is allocated at all.
            EXPECT_EQ(sum_allocated(r), 0u) << "share 0";
        } else {
            // Largest-remainder: the pool is handed out completely, so no
            // bit is lost to integer division and none is invented.
            EXPECT_EQ(sum_allocated(r), static_cast<std::uint64_t>(share))
                << "share " << share;
        }
    }
}

// ---------------------------------------------------------------------------
// 验收标准 2: the split IS the existing rule — item-by-item identical.
// ---------------------------------------------------------------------------

TEST(R5LadderSplit, IdenticalToTheExistingBandwidthRule) {
    const auto encodings = make_encodings(
        make_encoding("low", 160, 120, 1),
        make_encoding("off", 320, 240, 0),  // zero weight: excluded
        make_encoding("mid", 640, 480, 2),
        make_encoding("high", 1280, 720, 4));
    std::vector<BandwidthDemand> demands;
    demands.reserve(encodings.size());
    for (const auto& enc : encodings) {
        BandwidthDemand d;
        d.reserved = false;
        d.weight = enc.target_share;
        demands.push_back(d);
    }

    for (const std::uint32_t pool : {0u, 1u, 7u, 1000u, 2'000'000u}) {
        const auto via_split = allocate_encoding_shares(pool, encodings, 30);
        const auto via_rule  = allocate_bandwidth(pool, demands);
        ASSERT_EQ(via_split.size(), encodings.size()) << "pool " << pool;
        ASSERT_EQ(via_rule.targets.size(), demands.size()) << "pool " << pool;
        for (std::size_t i = 0; i < encodings.size(); ++i) {
            EXPECT_EQ(via_split[i].allocated_bps, via_rule.targets[i])
                << "encoding " << encodings[i].id << " at pool " << pool;
        }
    }
}

// ---------------------------------------------------------------------------
// 验收标准 3: a zero-weight encoding takes nothing and dilutes nobody.
// ---------------------------------------------------------------------------

TEST(R5LadderSplit, ZeroWeightTakesNothingAndDilutesNobody) {
    const auto with_zero = make_encodings(
        make_encoding("a", 160, 120, 1),
        make_encoding("off", 320, 240, 0),
        make_encoding("b", 640, 480, 1));
    const auto without_zero = make_encodings(
        make_encoding("a", 160, 120, 1),
        make_encoding("b", 640, 480, 1));

    for (const std::uint32_t pool : {1u, 7u, 1'000'000u}) {
        const auto rw = allocate_encoding_shares(pool, with_zero, 30);
        const auto ro = allocate_encoding_shares(pool, without_zero, 30);
        // The zero-weight encoding itself gets nothing…
        EXPECT_EQ(rw[1].allocated_bps, 0u) << "pool " << pool;
        // …and the others' allocations are unchanged by its presence.
        EXPECT_EQ(rw[0].allocated_bps, ro[0].allocated_bps) << "pool " << pool;
        EXPECT_EQ(rw[2].allocated_bps, ro[1].allocated_bps) << "pool " << pool;
    }
}

// ---------------------------------------------------------------------------
// 验收标准 4: as the bandwidth tightens, the highest rung drops first.
// ---------------------------------------------------------------------------

TEST(R5LadderSplit, TighteningBandwidthDropsTheHighestRungFirst) {
    // Three encodings of equal weight, so the split is neutral and the
    // drop order comes from the ladder itself: the highest-resolution
    // encoding needs the most bandwidth, so it falls below its nominal
    // first (spec §阶梯按序移动 — 先降最高档, 最低档不动).
    const auto encodings = make_encodings(
        make_encoding("low", 160, 120, 1),
        make_encoding("mid", 640, 480, 1),
        make_encoding("high", 1280, 720, 1));
    const std::vector<std::uint32_t> sweep = {
        8'294'400, 6'000'000, 2'800'000, 2'700'000,
        1'000'000, 172'800,   100'000,   33'000,
    };

    int high_drop_at = -1, mid_drop_at = -1, low_drop_at = -1;
    for (std::size_t k = 0; k < sweep.size(); ++k) {
        const auto r = allocate_encoding_shares(sweep[k], encodings, 30);
        const std::uint32_t low_l  = r[0].ladder_level;
        const std::uint32_t mid_l  = r[1].ladder_level;
        const std::uint32_t high_l = r[2].ladder_level;
        // The ordering invariant: the highest rung drops furthest, the
        // lowest holds out best, at every point of the sweep.
        EXPECT_LE(low_l, mid_l) << "low vs mid at share " << sweep[k];
        EXPECT_LE(mid_l, high_l) << "mid vs high at share " << sweep[k];
        if (low_drop_at < 0 && low_l > 0) low_drop_at = static_cast<int>(k);
        if (mid_drop_at < 0 && mid_l > 0) mid_drop_at = static_cast<int>(k);
        if (high_drop_at < 0 && high_l > 0) high_drop_at = static_cast<int>(k);
    }
    // The first rung to leave the top is the highest one; the lowest
    // leaves it last.
    EXPECT_GE(high_drop_at, 0);
    EXPECT_LT(high_drop_at, mid_drop_at);
    EXPECT_LT(mid_drop_at, low_drop_at);
}

// ---------------------------------------------------------------------------
// 验收标准 5: on a collapse, at least one encoding stays above its floor.
// ---------------------------------------------------------------------------

TEST(R5LadderSplit, CollapseKeepsOneEncodingAboveItsFloor) {
    // Extreme weights + a tiny share: the weight split alone would starve
    // the one encoding that is still above its configured floor.  The
    // floor rule tops it up — the stream never becomes unwatchable while
    // it still holds bandwidth — and the sum is preserved.
    const auto collapsed = make_encodings(
        make_encoding("low", 160, 120, 100'000, 0),  // no floor
        make_encoding("mid", 640, 480, 1, 480),      // floor 480p
        make_encoding("high", 1280, 720, 1, 720));   // floor 720p
    {
        const auto r = allocate_encoding_shares(1000, collapsed, 30);
        // The survivor is mid (the lowest-resolution encoding above its
        // floor); its floor nominal far exceeds the share, so it keeps
        // the whole share.  Sum preserved.
        EXPECT_EQ(sum_allocated(r), 1000u);
        EXPECT_EQ(r[1].allocated_bps, 1000u);
    }

    // A healthy pool with the survivor's weight at 0: the floor gives it
    // exactly what its floor resolution costs — the other encodings fund
    // it — so a stream that carries a floor is never left unwatchable.
    const auto healthy = make_encodings(
        make_encoding("low", 160, 120, 1, 0),
        make_encoding("mid", 640, 480, 0, 480),  // the survivor, weight 0
        make_encoding("high", 1280, 720, 1, 0));
    {
        const auto r = allocate_encoding_shares(1'000'000, healthy, 30);
        // (640*480/10)*30 — the 0.1 bpp nominal at the floor resolution.
        EXPECT_EQ(r[1].allocated_bps, 921'600u);
        EXPECT_EQ(sum_allocated(r), 1'000'000u);
    }
}

// ---------------------------------------------------------------------------
// The engine wiring: the stats report the split the engine applies.
// ---------------------------------------------------------------------------

TEST_F(R5LadderSplitEngine, StatsReportTheSplitShares) {
    EngineConfig cfg = make_config();
    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);
    ASSERT_TRUE(engine.add_video_stream("cam"));
    FakeBweFactory::last_created()->set_target(2'000'000);
    pump(engine, 2);

    const auto stats = engine.stats();
    const VideoStreamStats* cam = find_entry(stats.video_streams, "cam");
    ASSERT_NE(cam, nullptr);
    ASSERT_EQ(cam->encodings.size(), 3u);

    // The stream's share comes from the first-level split.
    EXPECT_GT(cam->bandwidth_share_bps, 0u);

    // The second-level split: the encodings' shares sum to the stream's
    // share (no bit lost), the zero-weight primary encoding takes nothing,
    // and the two configured encodings split the rest by their weights.
    std::uint64_t sum = 0;
    for (const auto& e : cam->encodings) {
        sum += e.allocated_bps;
        EXPECT_LE(e.ladder_level, detail::kMaxEncodingLadderLevel);
    }
    EXPECT_EQ(sum, static_cast<std::uint64_t>(cam->bandwidth_share_bps));
    EXPECT_EQ(cam->encodings[0].allocated_bps, 0u);  // primary, weight 0
    EXPECT_GT(cam->encodings[1].allocated_bps, 0u);  // "low", weight 2
    EXPECT_GT(cam->encodings[2].allocated_bps, 0u);  // "high", weight 4
}
