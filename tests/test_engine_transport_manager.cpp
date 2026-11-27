/**
 * @file tests/test_engine_transport_manager.cpp
 * @brief A4a + A4b1 — the `detail::TransportManager` collaborator skeleton
 *        and its injected state facade.
 *
 * A4a (v1-transport-manager-scaffold) shipped the shell: every public
 * method is an empty implementation, and nothing is wired into the engine
 * yet.  A4b1 (v1-transport-manager-facade) turns the class into a *facade*
 * over the engine's transport state: the constructor receives references
 * to the five transport members the engine still owns (`dtls` / `srtp` /
 * `session` / `security` / `feedback`), and the narrow accessors hand them
 * back as writable references.
 *
 * The tests therefore verify:
 *
 *   - the object constructs (with injected state) and every public method
 *     is callable without crashing (spec acceptance §三.8);
 *   - the five accessors return the **same** objects that were injected
 *     (by address) and that writes through them land in those objects —
 *     the "state did not move" criterion (spec acceptance §一.1/§一.2);
 *   - the header honours the discipline the spec pins (§一): it never
 *     names a concrete backend type in code, never includes
 *     `engine_impl.hpp`, and never reaches into the engine's `Impl`.
 */
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "transport_manager.hpp"

#include <nimrtc/core/engine_errors.hpp>
#include <nimrtc/core/registry.hpp>
#include <nimrtc/dtls/dtls_session_iface.hpp>
#include <nimrtc/srtp/srtp.hpp>

namespace nimrtc::engine::detail {
namespace {

// The concrete backend names the header must never name *in code*.  A
// doc-comment mention (the header's own "Contains **no** `ice::IceTransport`
// ..." note) is not a naming, so the checks below run against a
// comment/string-stripped copy of the text.
//
// A4b1: `SrtpContext` and `IDtlsSession` are *allowed* as forward
// declarations (spec §二), so they are no longer forbidden; the concrete
// backends and the libsrtp implementation still are.
constexpr const char* kForbiddenBackendTypes[] = {
    "ice::IceTransport", "DtlsSessionWolfSSL", "libsrtp",
};

/** Strip comments and string/character literals from `src` (keeping line
 *  structure), so a doc-comment mention does not count as the header
 *  *naming* a type.  Same idea as the acceptance test's `sanitized()`. */
std::string sanitize(const std::string& src) {
    std::string out;
    out.reserve(src.size());
    bool in_block = false;
    for (std::size_t i = 0; i < src.size();) {
        if (in_block) {
            if (src.compare(i, 2, "*/") == 0) {
                in_block = false;
                i += 2;
            } else {
                out.push_back(' ');
                ++i;
            }
            continue;
        }
        if (src.compare(i, 2, "//") == 0) {
            while (i < src.size() && src[i] != '\n') {
                out.push_back(' ');
                ++i;
            }
            continue;
        }
        if (src.compare(i, 2, "/*") == 0) {
            in_block = true;
            i += 2;
            continue;
        }
        if (src[i] == '"' || src[i] == '\'') {
            const char q = src[i];
            out.push_back(' ');
            ++i;
            while (i < src.size()) {
                if (src[i] == '\\' && i + 1 < src.size()) {
                    i += 2;
                    continue;
                }
                if (src[i] == q) {
                    ++i;
                    break;
                }
                ++i;
            }
            continue;
        }
        out.push_back(src[i]);
        ++i;
    }
    return out;
}

std::string read_transport_manager_hpp() {
    const std::string path =
        std::string(NIMRTC_SOURCE_ROOT) + "/src/engine/src/transport_manager.hpp";
    std::ifstream in(path);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

TEST(TransportManagerFacade, ConstructsAndEveryPublicMethodIsCallable) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);
    SessionState state;
    EngineConfig config;
    EngineErrorCallback on_error;
    plugins::IICETransport* ice = nullptr;
    std::string dc_factory_id;
    std::unique_ptr<plugins::IVideoCodec> video_codec;
    const bool is_open_state = false;
    plugins::BufferView dummy;

    // v1-transport-manager-bwe: the three BWE / scheduler methods now take
    // the engine members they used to reach as parameters (A4b2's "参数传入"
    // pattern).  With no plugins registered these are all null/disabled, so
    // the calls exercise the null-safety paths.
    std::unique_ptr<plugins::IBwe> bwe;
    std::unique_ptr<plugins::INetFeedback> net_feedback;
    std::unique_ptr<plugins::IXrReport> xr_report;
    std::unique_ptr<plugins::IScheduler> scheduler;

    transport.init_bwe_scheduler(config, on_error, ice, bwe, net_feedback, xr_report, scheduler);
    transport.feed_bwe_from_net_feedback(net_feedback, bwe);
    transport.shutdown_bwe_scheduler(ice, bwe, net_feedback, xr_report, scheduler);

    transport.init_transport_strategy(state, config, on_error);
    transport.init_transport_session(
        state, config, on_error, ice, plugins::OnIceRestart{},
        NimRTCEngine::EnginePeerRestartCallback{},
        [] { return std::optional<IceCandidatePairInfo>{}; },
        [](std::span<const std::uint8_t>) {});
    transport.init_datachannel_registry(state, config, on_error, dc_factory_id);
    transport.init_dtls_handshake(
        state, config, on_error, ice,
        [](const plugins::BufferView&) {});

    transport.drain_dtls(
        state, ice, video_codec, is_open_state,
        [](NimRTCEngine::CallFailure, std::string_view) {},
        [](std::span<const std::uint8_t>) {});
    transport.maybe_install_srtp_keys(state, video_codec, is_open_state);

    transport.update_ice_send_gate(state, ice);
    transport.poll_ice_recovery(
        state, ice,
        [] { return std::optional<IceCandidatePairInfo>{}; },
        [](std::string_view, std::string_view) {},
        [] {},
        [](std::string_view, bool, std::string_view) {},
        [](NimRTCEngine::CallStateReport) {});

    transport.on_transport_recv(
        state, ice, dummy, [] { return false; }, [] { return false; },
        video_codec, is_open_state, [](plugins::BufferView) {},
        [](const rtp::PacketView&) {},
        [](NimRTCEngine::CallFailure, std::string_view) {},
        [](std::span<const std::uint8_t>) {});
}

TEST(TransportManagerFacade, AccessorsReturnTheInjectedObjects) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);

    EXPECT_EQ(&transport.dtls_session(), &dtls);
    EXPECT_EQ(&transport.srtp_context(), &srtp);
    EXPECT_EQ(&transport.transport_session(), &session);
    EXPECT_EQ(&transport.security_state(), &security);
    EXPECT_EQ(&transport.feedback_state(), &feedback);
}

TEST(TransportManagerFacade, WritesThroughTheAccessorsLandInTheInjectedState) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);

    transport.security_state().srtp_installed = true;
    EXPECT_TRUE(security.srtp_installed);

    transport.feedback_state().net_feedback_blocks = 7;
    EXPECT_EQ(feedback.net_feedback_blocks, 7u);

    transport.transport_session().media_stack_id = "webrtc-classic";
    EXPECT_EQ(session.media_stack_id, "webrtc-classic");

    // The srtp facade slot starts empty (the engine owns the context); a
    // write through the accessor must land in the injected unique_ptr.
    EXPECT_TRUE(transport.srtp_context() == nullptr);
    transport.srtp_context() = std::unique_ptr<nimrtc::srtp::SrtpContext>();
    EXPECT_TRUE(transport.srtp_context() == nullptr);
}

TEST(TransportManagerFacade, HeaderNamesNoConcreteBackendTypeInCode) {
    const std::string code = sanitize(read_transport_manager_hpp());
    for (const char* type : kForbiddenBackendTypes) {
        EXPECT_EQ(code.find(type), std::string::npos)
            << type << " must not appear in transport_manager.hpp code";
    }
    // `SrtpContext` / `IDtlsSession` may appear *only* as forward
    // declarations, never as a definition (spec acceptance §一.4).
    EXPECT_NE(code.find("class SrtpContext;"), std::string::npos)
        << "transport_manager.hpp must forward-declare SrtpContext";
    EXPECT_EQ(code.find("SrtpContext {"), std::string::npos)
        << "transport_manager.hpp must not define SrtpContext";
}

TEST(TransportManagerFacade, HeaderNeverIncludesEngineImplNorNamesItsImpl) {
    const std::string code = sanitize(read_transport_manager_hpp());
    EXPECT_EQ(code.find("#include \"engine_impl.hpp\""), std::string::npos)
        << "transport_manager.hpp must not include the engine impl header";
    EXPECT_EQ(code.find("NimRTCEngine::Impl"), std::string::npos)
        << "transport_manager.hpp must not name NimRTCEngine::Impl";
    EXPECT_EQ(code.find("impl_->"), std::string::npos)
        << "transport_manager.hpp must not reach into impl_";
}

TEST(TransportManagerFacade, HeaderOmitsVideoStateIncludeAndVideoStateParams) {
    // ADR-080 (v1-transport-manager-pacing): `engine_video_state.hpp` drags in
    // `video_stats_bridge.hpp`, which sizes `detail::VideoState` differently
    // under `NIMRTC_HAS_VIDEO_STATS` — a `VideoState&` crossing the
    // engine/test TU boundary would be an ODR violation.  The header must
    // neither include that state header nor take the aggregate as a parameter.
    const std::string code = sanitize(read_transport_manager_hpp());
    EXPECT_EQ(code.find("engine_video_state.hpp"), std::string::npos)
        << "transport_manager.hpp must not include engine_video_state.hpp";
    EXPECT_EQ(code.find("VideoState&"), std::string::npos)
        << "TransportManager methods must not take detail::VideoState&";
}

// ---------------------------------------------------------------------------
// v1-transport-manager-session (A4b2): the four moved methods' behaviour.
//
// The return-code contract is preserved by the move, so these pin the
// engine's `kEngine*` codes at the TransportManager seam.  Every failure
// path below is reached before any plugin lookup; the success path uses
// the "shell" strategy, whose stack factory (id="default") ships in
// `nimrtc::transport` and is published by
// `core::register_all_default_plugins()`.
// ---------------------------------------------------------------------------

TEST(TransportManagerSession, UnknownStrategyNameFailsWithInvalidParam) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);
    SessionState state;
    EngineConfig config;
    EngineErrorCallback on_error;
    config.transport_strategy_name = "no-such-strategy";

    const auto rc = transport.init_transport_strategy(state, config, on_error);

    EXPECT_EQ(rc, core::kEngineInvalidParam);
    EXPECT_EQ(state.last_open_rc, core::kEngineInvalidParam);
}

TEST(TransportManagerSession, NullMediaStackFailsWithInternal) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);
    SessionState state;
    EngineConfig config;
    EngineErrorCallback on_error;
    plugins::IICETransport* ice = nullptr;

    const auto rc = transport.init_transport_session(
        state, config, on_error, ice, plugins::OnIceRestart{},
        NimRTCEngine::EnginePeerRestartCallback{},
        [] { return std::optional<IceCandidatePairInfo>{}; },
        [](std::span<const std::uint8_t>) {});

    EXPECT_EQ(rc, core::kEngineInternal);
    EXPECT_EQ(state.last_open_rc, core::kEngineInternal);
    EXPECT_EQ(ice, nullptr);  // the handle must not be extracted on failure
}

TEST(TransportManagerSession, SctpDatachannelBackendIsRejected) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);
    SessionState state;
    EngineConfig config;
    EngineErrorCallback on_error;
    std::string dc_factory_id;
    config.datachannel_backend = "sctp";

    const auto rc = transport.init_datachannel_registry(state, config, on_error, dc_factory_id);

    EXPECT_EQ(rc, core::kEngineInternal);
    EXPECT_EQ(state.last_open_rc, core::kEngineInternal);
    EXPECT_TRUE(dc_factory_id.empty());
}

TEST(TransportManagerSession, UnknownDatachannelBackendFailsWithInternal) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);
    SessionState state;
    EngineConfig config;
    EngineErrorCallback on_error;
    std::string dc_factory_id;
    config.datachannel_backend = "bogus";

    const auto rc = transport.init_datachannel_registry(state, config, on_error, dc_factory_id);

    EXPECT_EQ(rc, core::kEngineInternal);
    EXPECT_EQ(state.last_open_rc, core::kEngineInternal);
    EXPECT_TRUE(dc_factory_id.empty());
}

TEST(TransportManagerSession, UnknownSrtpBackendFailsWithInvalidParam) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);
    SessionState state;
    EngineConfig config;
    EngineErrorCallback on_error;
    config.srtp_backend_name = "no-such-crypto";

    const auto rc = transport.init_dtls_handshake(state, config, on_error, nullptr,
                                                  [](const plugins::BufferView&) {});

    EXPECT_EQ(rc, core::kEngineInvalidParam);
    EXPECT_EQ(state.last_open_rc, core::kEngineInvalidParam);
}

TEST(TransportManagerSession, DtlsRequiredButMissingFailsWithInternal) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);
    SessionState state;
    EngineConfig config;
    EngineErrorCallback on_error;
    config.srtp_backend_name = "";   // skip the crypto-backend resolution
    config.dtls_name = "wolfssl";    // only feeds the diagnostic message
    state.resolved_media_factory_id = "webrtc-classic";  // DTLS is required

    const auto rc = transport.init_dtls_handshake(state, config, on_error, nullptr,
                                                  [](const plugins::BufferView&) {});

    EXPECT_EQ(rc, core::kEngineInternal);
    EXPECT_EQ(state.last_open_rc, core::kEngineInternal);
}

TEST(TransportManagerSession, ShellStrategyWiresTheWholeSessionWithDefaultPlugins) {
    // Only the transport stack registrar is needed for the "shell" path:
    // it publishes the shell stack factory (id="default").  The SRTP and
    // DataChannel steps below are exercised with their plugin lookups
    // skipped on purpose, so this test needs no other module on the link
    // line.
    nimrtc::transport::register_default_plugins();
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);
    SessionState state;
    EngineConfig config;
    EngineErrorCallback on_error;
    config.transport_strategy_name = "shell";
    config.srtp_backend_name = "";   // skip the crypto-backend resolution

    const auto rc1 = transport.init_transport_strategy(state, config, on_error);
    ASSERT_EQ(rc1, 0u);
    EXPECT_EQ(state.resolved_strategy_name, "shell");
    EXPECT_EQ(state.resolved_media_factory_id, "default");

    plugins::IICETransport* ice = nullptr;
    const auto rc2 = transport.init_transport_session(
        state, config, on_error, ice, plugins::OnIceRestart{},
        NimRTCEngine::EnginePeerRestartCallback{},
        [] { return std::optional<IceCandidatePairInfo>{}; },
        [](std::span<const std::uint8_t>) {});
    ASSERT_EQ(rc2, 0u);
    EXPECT_NE(ice, nullptr);
    EXPECT_EQ(state.ice_recovery_policy, detail::IceRecoveryPolicy::kAuto);

    std::string dc_factory_id;
    const auto rc3 = transport.init_datachannel_registry(state, config, on_error, dc_factory_id);
    ASSERT_EQ(rc3, 0u);
    EXPECT_EQ(dc_factory_id, "web_transport");

    const auto rc4 = transport.init_dtls_handshake(state, config, on_error, ice,
                                                   [](const plugins::BufferView&) {});
    ASSERT_EQ(rc4, 0u);
}

// ---------------------------------------------------------------------------
// v1-transport-manager-bwe (A4b3): the three BWE / scheduler methods.
//
// The moved bodies are exercised with recording test doubles that derive
// from the plugins::I* interfaces only — no concrete backend type is named
// in this TU.  The fakes that need to be created by `pal::make_plugin` are
// registered in the process-wide registry under test-only ids ("test_rec_*"),
// so they never collide with the built-in "aimd" / "nimrtc_net_feedback" /
// "nimrtc_xr" / "strict_priority" ids the engine's default config names.
// ---------------------------------------------------------------------------

// Open/close counters kept in shared_ptr so a test can observe close() even
// after shutdown_bwe_scheduler resets the owning unique_ptr slots (which
// destroys the fake — reading a plain member there would be use-after-free).
struct FakeLifecycleCounters {
    int opens = 0;
    int closes = 0;
};

class RecordingBwe final : public plugins::IBwe {
public:
    explicit RecordingBwe(
        plugins::BweConfig cfg = {},
        std::shared_ptr<FakeLifecycleCounters> counters =
            std::make_shared<FakeLifecycleCounters>())
        : cfg_(std::move(cfg)), counters_(std::move(counters)) {}

    const char* name() const noexcept override { return "recording_bwe"; }
    plugins::Status open() noexcept override { ++counters_->opens; return plugins::kOk; }
    void close() noexcept override { ++counters_->closes; }

    void on_feedback(plugins::BweFeedback feedback) noexcept override {
        feedbacks.push_back(feedback);
    }
    plugins::BweEstimate estimate() const noexcept override { return est; }
    void update_config(plugins::BweConfig cfg) noexcept override { cfg_ = std::move(cfg); }
    plugins::BweConfig config() const noexcept override { return cfg_; }
    void reset() noexcept override {}

    std::shared_ptr<FakeLifecycleCounters> counters() const noexcept {
        return counters_;
    }
    std::vector<plugins::BweFeedback> feedbacks;
    plugins::BweEstimate est;

private:
    plugins::BweConfig cfg_;
    std::shared_ptr<FakeLifecycleCounters> counters_;
};

class ScriptedNetFeedback final : public plugins::INetFeedback {
public:
    explicit ScriptedNetFeedback(
        std::shared_ptr<FakeLifecycleCounters> counters =
            std::make_shared<FakeLifecycleCounters>())
        : counters_(std::move(counters)) {}

    const char* name() const noexcept override { return "recording_net_feedback"; }
    plugins::Status open() noexcept override { ++counters_->opens; return plugins::kOk; }
    void close() noexcept override { ++counters_->closes; }

    void on_rtcp_block(std::uint8_t, std::uint8_t, core::ByteSpan,
                       core::TimePoint) noexcept override {}
    void on_local_sender_report(std::uint32_t, core::TimePoint) noexcept override {}
    void set_stream_clock_rate(std::uint32_t hz) noexcept override { clock_rate = hz; }
    plugins::NetFeedbackSnapshot snapshot() const noexcept override { return snap; }
    void set_config(const plugins::NetFeedbackConfig& cfg) noexcept override {
        applied_config = cfg;
        ++config_sets;
    }
    plugins::NetFeedbackConfig config() const noexcept override { return applied_config; }
    void set_peer_capabilities(const plugins::NetFeedbackCapabilities&) noexcept override {}
    plugins::NetFeedbackCapabilities peer_capabilities() const noexcept override { return {}; }
    bool transport_cc_unavailable() const noexcept override { return unavailable; }
    void evaluate(core::TimePoint) noexcept override {}
    void reset() noexcept override {}

    std::shared_ptr<FakeLifecycleCounters> counters() const noexcept {
        return counters_;
    }
    int config_sets = 0;
    std::uint32_t clock_rate = 0;
    plugins::NetFeedbackConfig applied_config;
    plugins::NetFeedbackSnapshot snap;
    bool unavailable = false;

private:
    std::shared_ptr<FakeLifecycleCounters> counters_;
};

class RecordingNetFeedbackFactory final : public plugins::INetFeedbackFactory {
public:
    std::string_view id() const noexcept override { return "test_rec_net_feedback"; }
    std::string_view display_name() const noexcept override { return "recording net-feedback"; }
    plugins::INetFeedback* create() const override { return new ScriptedNetFeedback(); }
};

class RecordingXrReport final : public plugins::IXrReport {
public:
    explicit RecordingXrReport(
        std::shared_ptr<FakeLifecycleCounters> counters =
            std::make_shared<FakeLifecycleCounters>())
        : counters_(std::move(counters)) {}

    const char* name() const noexcept override { return "recording_xr"; }
    plugins::Status open() noexcept override { ++counters_->opens; return plugins::kOk; }
    void close() noexcept override { ++counters_->closes; }

    void on_rtcp_block(std::uint8_t, core::ByteSpan, core::TimePoint) noexcept override {}
    plugins::XrReportSnapshot snapshot() const noexcept override { return {}; }
    void reset() noexcept override {}

    std::shared_ptr<FakeLifecycleCounters> counters() const noexcept {
        return counters_;
    }

private:
    std::shared_ptr<FakeLifecycleCounters> counters_;
};

class RecordingScheduler final : public plugins::IScheduler {
public:
    explicit RecordingScheduler(
        plugins::SchedulerConfig cfg = {},
        std::shared_ptr<FakeLifecycleCounters> counters =
            std::make_shared<FakeLifecycleCounters>())
        : cfg_(std::move(cfg)), counters_(std::move(counters)) {}

    const char* name() const noexcept override { return "recording_scheduler"; }
    plugins::Status open() noexcept override { ++counters_->opens; return plugins::kOk; }
    void close() noexcept override { ++counters_->closes; }

    void enqueue(plugins::Priority, core::ByteSpan, plugins::Addr) noexcept override {}
    void enqueue_owned(plugins::Priority, std::vector<std::uint8_t>&&,
                       plugins::Addr) noexcept override {}
    int drain(int) noexcept override { return 0; }
    int drain_with(int, plugins::DrainCallback) noexcept override { return 0; }
    void on_bwe_update(std::uint32_t) noexcept override {}
    void reset() noexcept override {}
    plugins::SchedulerStats stats() const noexcept override { return {}; }
    plugins::SchedulerConfig config() const noexcept override { return cfg_; }

    // Per-class pacing (the members under test)
    void set_pacing_rate(plugins::PacedClass cls, std::uint32_t bps) noexcept override {
        pacing_rates[static_cast<std::size_t>(cls)] = bps;
        ++pacing_rate_calls;
    }
    std::uint32_t pacing_rate(plugins::PacedClass cls) const noexcept override {
        return pacing_rates[static_cast<std::size_t>(cls)];
    }

    std::shared_ptr<FakeLifecycleCounters> counters() const noexcept {
        return counters_;
    }
    std::uint32_t pacing_rates[plugins::kPacedClassCount] = {0, 0, 0};
    int pacing_rate_calls = 0;

private:
    plugins::SchedulerConfig cfg_;
    std::shared_ptr<FakeLifecycleCounters> counters_;
};

/** Recording ICE transport: captures set_bwe / set_scheduler injection. */
class RecordingIce final : public plugins::IICETransport {
public:
    const char* name() const noexcept override { return "recording_ice"; }
    plugins::Status open() noexcept override { return plugins::kOk; }
    void close() noexcept override {}

    // ITransport
    void set_callbacks(plugins::RecvCallback, plugins::ErrorCallback) noexcept override {}
    plugins::Status send(plugins::BufferView, plugins::Addr = {}) noexcept override {
        return plugins::kOk;
    }
    int recv() noexcept override { return 0; }
    plugins::Addr local_addr() const noexcept override { return {}; }
    plugins::Addr remote_addr() const noexcept override { return {}; }

    // IICETransport
    plugins::IceState state() const noexcept override { return plugins::IceState::Disconnected; }
    std::string local_ufrag() const noexcept override { return {}; }
    std::string local_password() const noexcept override { return {}; }
    bool wait_for_gathering(int) noexcept override { return false; }
    std::vector<std::string> gathered_local_candidates() const noexcept override { return {}; }
    plugins::Status set_remote_description(std::string_view) noexcept override { return plugins::kOk; }
    plugins::Status add_remote_candidate(std::string_view) noexcept override { return plugins::kOk; }
    void set_bind_address(std::string_view) noexcept override {}
    void set_stun_server(std::string_view, std::uint16_t) noexcept override {}
    void set_local_port_range(std::uint16_t, std::uint16_t) noexcept override {}
    void add_turn_server(std::string_view, std::uint16_t, std::string_view,
                         std::string_view) noexcept override {}

    // BWE / scheduler injection (the members under test)
    void set_bwe(plugins::IBwe* b) noexcept override {
        injected_bwe = b;
        ++set_bwe_calls;
    }
    void set_scheduler(plugins::IScheduler* s) noexcept override {
        injected_scheduler = s;
        ++set_scheduler_calls;
    }

    plugins::IBwe* injected_bwe = nullptr;
    plugins::IScheduler* injected_scheduler = nullptr;
    int set_bwe_calls = 0;
    int set_scheduler_calls = 0;
};

/** Register the recording fakes once (static factories live for the whole
 *  process, so the registry never holds a dangling pointer).  The ids are
 *  test-only and never collide with the built-in plugin ids. */
void ensure_bwe_test_plugins_registered() {
    static const plugins::SimpleBweFactory<RecordingBwe> bwe_factory{
        "test_rec_bwe", "recording bwe"};
    static const RecordingNetFeedbackFactory nf_factory;
    static const plugins::SimpleXrReportFactory<RecordingXrReport> xr_factory{
        "test_rec_xr", "recording xr"};
    static const plugins::SimpleSchedulerFactory<RecordingScheduler> sched_factory{
        "test_rec_sched", "recording scheduler"};
    static bool registered = false;
    if (registered) return;
    registered = true;
    auto& reg = core::PluginRegistry::instance();
    reg.register_bwe("test_rec_bwe", &bwe_factory);
    reg.register_net_feedback("test_rec_net_feedback", &nf_factory);
    reg.register_xr_report("test_rec_xr", &xr_factory);
    reg.register_scheduler("test_rec_sched", &sched_factory);
}

TEST(TransportManagerBwe, InitBweSchedulerCreatesAndInjectsPluginsWhenConfigured) {
    ensure_bwe_test_plugins_registered();
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);

    EngineConfig config;
    EngineErrorCallback on_error;
    config.bwe_name = "test_rec_bwe";
    config.net_feedback_name = "test_rec_net_feedback";
    config.xr_report_name = "test_rec_xr";
    config.scheduler_name = "test_rec_sched";
    config.scheduler_config.enabled = true;
    config.audio_codec.clock_rate = 48000;

    RecordingIce ice;
    std::unique_ptr<plugins::IBwe> bwe;
    std::unique_ptr<plugins::INetFeedback> net_feedback;
    std::unique_ptr<plugins::IXrReport> xr_report;
    std::unique_ptr<plugins::IScheduler> scheduler;

    transport.init_bwe_scheduler(config, on_error, &ice, bwe, net_feedback, xr_report, scheduler);

    // All four plugins were created and opened through the registry.
    ASSERT_NE(bwe, nullptr);
    ASSERT_NE(net_feedback, nullptr);
    ASSERT_NE(xr_report, nullptr);
    ASSERT_NE(scheduler, nullptr);
    EXPECT_EQ(static_cast<RecordingBwe*>(bwe.get())->counters()->opens, 1);
    EXPECT_EQ(static_cast<ScriptedNetFeedback*>(net_feedback.get())->counters()->opens, 1);

    // Injected into the ICE transport (the engine never re-assigns ice_t_,
    // so the injection happens here, not in the stub).
    EXPECT_EQ(ice.set_bwe_calls, 1);
    EXPECT_EQ(ice.set_scheduler_calls, 1);
    EXPECT_EQ(ice.injected_bwe, bwe.get());
    EXPECT_EQ(ice.injected_scheduler, scheduler.get());

    // The collector got the stream clock rate and the parsed signal policy
    // (ADR-018 Decision 2: the host only states intent; the collector owns
    // the decision).
    auto* nf = static_cast<ScriptedNetFeedback*>(net_feedback.get());
    EXPECT_EQ(nf->clock_rate, 48000u);
    EXPECT_EQ(nf->config_sets, 1);
    EXPECT_EQ(nf->applied_config.policy, plugins::NetFeedbackPolicy::kAuto);
    EXPECT_EQ(nf->applied_config.transport_cc_timeout, core::Milliseconds{3000});
}

TEST(TransportManagerBwe, InitBweSchedulerSkipsPluginsWhenNamesEmptyOrDisabled) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);

    EngineConfig config;
    EngineErrorCallback on_error;
    config.bwe_name = "";
    config.net_feedback_name = "";
    config.xr_report_name = "";
    config.scheduler_config.enabled = false;

    RecordingIce ice;
    std::unique_ptr<plugins::IBwe> bwe;
    std::unique_ptr<plugins::INetFeedback> net_feedback;
    std::unique_ptr<plugins::IXrReport> xr_report;
    std::unique_ptr<plugins::IScheduler> scheduler;

    transport.init_bwe_scheduler(config, on_error, &ice, bwe, net_feedback, xr_report, scheduler);

    // Nothing was created ...
    EXPECT_EQ(bwe, nullptr);
    EXPECT_EQ(net_feedback, nullptr);
    EXPECT_EQ(xr_report, nullptr);
    EXPECT_EQ(scheduler, nullptr);

    // ... but the (null) plugin slots are still injected into ICE — the
    // original body injected unconditionally and the move keeps that.
    EXPECT_EQ(ice.set_bwe_calls, 1);
    EXPECT_EQ(ice.injected_bwe, nullptr);
    EXPECT_EQ(ice.set_scheduler_calls, 1);
    EXPECT_EQ(ice.injected_scheduler, nullptr);
}

TEST(TransportManagerBwe, FeedBweForwardsSnapshotAndDedups) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);

    std::unique_ptr<plugins::INetFeedback> net_feedback =
        std::make_unique<ScriptedNetFeedback>();
    std::unique_ptr<plugins::IBwe> bwe = std::make_unique<RecordingBwe>();
    auto* nf = static_cast<ScriptedNetFeedback*>(net_feedback.get());
    auto* rb = static_cast<RecordingBwe*>(bwe.get());

    const core::TimePoint t0 = core::TimePoint{core::Milliseconds{1000}};
    nf->snap.source = plugins::NetFeedbackSource::kLossRtt;
    nf->snap.has_loss_rtt = true;
    nf->snap.has_rtt = true;
    nf->snap.timestamp = t0;
    nf->snap.loss_rate = 0.05;
    nf->snap.packets_received = 100;
    nf->snap.packets_lost = 5;
    nf->snap.rtt = core::Milliseconds{20};

    transport.feed_bwe_from_net_feedback(net_feedback, bwe);

    ASSERT_EQ(rb->feedbacks.size(), 1u);
    EXPECT_EQ(rb->feedbacks[0].signal_source, plugins::NetFeedbackSource::kLossRtt);
    EXPECT_EQ(rb->feedbacks[0].loss_rate, 0.05);
    EXPECT_EQ(rb->feedbacks[0].packets_received, 100u);
    EXPECT_EQ(rb->feedbacks[0].packets_lost, 5u);
    EXPECT_EQ(rb->feedbacks[0].rtt, core::Milliseconds{20});
    EXPECT_EQ(feedback.bwe_feedback_samples, 1u);
    EXPECT_TRUE(feedback.has_fed_feedback);
    EXPECT_EQ(feedback.last_fed_feedback_ts, t0);

    // The snapshot timestamp did not move — the estimator is fed once per
    // report, not once per engine tick.
    transport.feed_bwe_from_net_feedback(net_feedback, bwe);
    EXPECT_EQ(rb->feedbacks.size(), 1u);

    // A new report (new timestamp) feeds again.
    const core::TimePoint t1 = core::TimePoint{core::Milliseconds{2000}};
    nf->snap.timestamp = t1;
    nf->snap.loss_rate = 0.10;
    transport.feed_bwe_from_net_feedback(net_feedback, bwe);
    ASSERT_EQ(rb->feedbacks.size(), 2u);
    EXPECT_EQ(rb->feedbacks[1].loss_rate, 0.10);
    EXPECT_EQ(feedback.bwe_feedback_samples, 2u);
    EXPECT_EQ(feedback.last_fed_feedback_ts, t1);
}

TEST(TransportManagerBwe, FeedBweMapsTransportCcSnapshot) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);

    std::unique_ptr<plugins::INetFeedback> net_feedback =
        std::make_unique<ScriptedNetFeedback>();
    std::unique_ptr<plugins::IBwe> bwe = std::make_unique<RecordingBwe>();
    auto* nf = static_cast<ScriptedNetFeedback*>(net_feedback.get());
    auto* rb = static_cast<RecordingBwe*>(bwe.get());

    nf->snap.source = plugins::NetFeedbackSource::kTransportCc;
    nf->snap.has_transport_cc = true;
    nf->snap.timestamp = core::TimePoint{core::Milliseconds{1000}};
    nf->snap.tc_packets_received = 90;
    nf->snap.tc_packets_lost = 10;
    nf->snap.tc_base_seq = 4000;
    nf->snap.tc_packet_count = 100;
    nf->snap.tc_arrival_deltas_ms = {5.0, 6.0, 7.0};

    transport.feed_bwe_from_net_feedback(net_feedback, bwe);

    ASSERT_EQ(rb->feedbacks.size(), 1u);
    EXPECT_EQ(rb->feedbacks[0].signal_source, plugins::NetFeedbackSource::kTransportCc);
    EXPECT_EQ(rb->feedbacks[0].packets_received, 90u);
    EXPECT_EQ(rb->feedbacks[0].packets_lost, 10u);
    EXPECT_DOUBLE_EQ(rb->feedbacks[0].loss_rate, 0.1);
    EXPECT_EQ(rb->feedbacks[0].ack_base_seq, 4000u);
    EXPECT_EQ(rb->feedbacks[0].ack_seq_span, 100u);
    EXPECT_EQ(rb->feedbacks[0].arrival_deltas_ms.size(), 3u);
}

TEST(TransportManagerBwe, FeedBweSkipsSnapshotWithoutSignals) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);

    std::unique_ptr<plugins::INetFeedback> net_feedback =
        std::make_unique<ScriptedNetFeedback>();
    std::unique_ptr<plugins::IBwe> bwe = std::make_unique<RecordingBwe>();
    auto* nf = static_cast<ScriptedNetFeedback*>(net_feedback.get());
    auto* rb = static_cast<RecordingBwe*>(bwe.get());

    // No loss/RTT, no transport-cc, no REMB: the collector has not seen
    // any signal yet.  The de-dup state is still stamped (the original
    // body updates it before the signal check), so a later signal on the
    // same timestamp would be de-duplicated.
    nf->snap.timestamp = core::TimePoint{core::Milliseconds{1000}};
    transport.feed_bwe_from_net_feedback(net_feedback, bwe);
    EXPECT_EQ(rb->feedbacks.size(), 0u);
    EXPECT_TRUE(feedback.has_fed_feedback);

    // A real signal on a new timestamp feeds.
    nf->snap.timestamp = core::TimePoint{core::Milliseconds{2000}};
    nf->snap.has_loss_rtt = true;
    nf->snap.loss_rate = 0.01;
    transport.feed_bwe_from_net_feedback(net_feedback, bwe);
    ASSERT_EQ(rb->feedbacks.size(), 1u);
    EXPECT_EQ(rb->feedbacks[0].loss_rate, 0.01);
}

TEST(TransportManagerBwe, FeedBweNeedsBothCollectorAndEstimator) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);

    // No collector → nothing to aggregate, no feed, no state touched.
    std::unique_ptr<plugins::INetFeedback> net_feedback;
    std::unique_ptr<plugins::IBwe> bwe = std::make_unique<RecordingBwe>();
    transport.feed_bwe_from_net_feedback(net_feedback, bwe);
    EXPECT_EQ(feedback.has_fed_feedback, false);

    // No estimator → the snapshot is not consumed.
    net_feedback = std::make_unique<ScriptedNetFeedback>();
    bwe.reset();
    transport.feed_bwe_from_net_feedback(net_feedback, bwe);
    EXPECT_EQ(feedback.has_fed_feedback, false);
}

TEST(TransportManagerBwe, FeedBweReportsTransportCcUnavailableOncePerSession) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);

    std::unique_ptr<plugins::INetFeedback> net_feedback =
        std::make_unique<ScriptedNetFeedback>();
    std::unique_ptr<plugins::IBwe> bwe = std::make_unique<RecordingBwe>();
    auto* nf = static_cast<ScriptedNetFeedback*>(net_feedback.get());
    auto* rb = static_cast<RecordingBwe*>(bwe.get());

    // kRequireTransportCc reports the broken path once per session
    // (ADR-018 Decision 2's "fail loudly"); the estimator keeps running on
    // the loss/RTT path.
    nf->unavailable = true;
    nf->snap.has_loss_rtt = true;
    nf->snap.loss_rate = 0.02;
    nf->snap.timestamp = core::TimePoint{core::Milliseconds{1000}};
    transport.feed_bwe_from_net_feedback(net_feedback, bwe);
    EXPECT_TRUE(feedback.transport_cc_unavailable_reported);
    EXPECT_EQ(rb->feedbacks.size(), 1u);

    // The report is made once: the flag is already set, so a later feed
    // only advances the estimate.
    nf->snap.timestamp = core::TimePoint{core::Milliseconds{2000}};
    transport.feed_bwe_from_net_feedback(net_feedback, bwe);
    EXPECT_EQ(rb->feedbacks.size(), 2u);
}

TEST(TransportManagerBwe, ShutdownBweSchedulerClosesPluginsAndDetachesIce) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);

    // shutdown only closes and detaches — creation belongs to
    // init_bwe_scheduler (covered by the Init* tests) — so the fakes are
    // constructed directly.  Their counters live in shared_ptrs that survive
    // the reset, so close() stays observable after the objects are gone.
    std::unique_ptr<plugins::IBwe> bwe = std::make_unique<RecordingBwe>();
    std::unique_ptr<plugins::INetFeedback> net_feedback =
        std::make_unique<ScriptedNetFeedback>();
    std::unique_ptr<plugins::IXrReport> xr_report =
        std::make_unique<RecordingXrReport>();
    std::unique_ptr<plugins::IScheduler> scheduler =
        std::make_unique<RecordingScheduler>();
    auto* rb = static_cast<RecordingBwe*>(bwe.get());
    auto* nf = static_cast<ScriptedNetFeedback*>(net_feedback.get());
    auto* rx = static_cast<RecordingXrReport*>(xr_report.get());
    auto* rs = static_cast<RecordingScheduler*>(scheduler.get());

    // Mimic what init_bwe_scheduler does before shutdown: open each plugin
    // and inject them into the ICE transport.
    ASSERT_EQ(rb->open(), plugins::kOk);
    ASSERT_EQ(nf->open(), plugins::kOk);
    ASSERT_EQ(rx->open(), plugins::kOk);
    ASSERT_EQ(rs->open(), plugins::kOk);
    RecordingIce ice;
    ice.set_bwe(bwe.get());
    ice.set_scheduler(scheduler.get());

    // Hold the counters past the reset so close() is still observable.
    const auto bwe_counts = rb->counters();
    const auto nf_counts = nf->counters();
    const auto xr_counts = rx->counters();
    const auto sched_counts = rs->counters();

    transport.shutdown_bwe_scheduler(&ice, bwe, net_feedback, xr_report, scheduler);

    // Each plugin was closed exactly once and the owning slots were reset.
    EXPECT_EQ(bwe, nullptr);
    EXPECT_EQ(net_feedback, nullptr);
    EXPECT_EQ(xr_report, nullptr);
    EXPECT_EQ(scheduler, nullptr);
    EXPECT_EQ(bwe_counts->opens, 1);
    EXPECT_EQ(bwe_counts->closes, 1);
    EXPECT_EQ(nf_counts->opens, 1);
    EXPECT_EQ(nf_counts->closes, 1);
    EXPECT_EQ(xr_counts->opens, 1);
    EXPECT_EQ(xr_counts->closes, 1);
    EXPECT_EQ(sched_counts->opens, 1);
    EXPECT_EQ(sched_counts->closes, 1);

    // The ICE transport is detached.
    EXPECT_EQ(ice.set_bwe_calls, 2);          // inject + detach
    EXPECT_EQ(ice.injected_bwe, nullptr);
    EXPECT_EQ(ice.set_scheduler_calls, 2);
    EXPECT_EQ(ice.injected_scheduler, nullptr);
}

// ---------------------------------------------------------------------------
// v1-transport-manager-pacing (A4b4): the three moved pacing methods.
//
// The moved bodies are exercised with the recording fakes above plus the
// video-side doubles below.  The tests pin the *behaviour* the move must
// preserve: the audio / video class split and the "encoder rate wins over
// the allocation, the peer TMMBR limit wins over both" rule; the per-stream
// measured-bitrate fan-out; and the share write-back.
// ---------------------------------------------------------------------------

/** Video codec double: reports a configurable encoder ceiling.  Only the
 *  pure virtuals are implemented; the split-seam defaults (set_params,
 *  params, capabilities, ...) are inherited. */
NIMRTC_SUPPRESS_DEPRECATION_BEGIN
class FakeVideoCodec final : public plugins::IVideoCodec {
public:
    const char* name() const noexcept override { return "fake_video_codec"; }
    plugins::Status open() noexcept override { return plugins::kOk; }
    void close() noexcept override {}

    bool can_encode() const noexcept override { return true; }
    bool can_decode() const noexcept override { return true; }

    plugins::VideoCodecKind kind() const noexcept override {
        return plugins::VideoCodecKind::kH264;
    }
    std::string_view codec_name() const noexcept override { return "fake-h264"; }

    plugins::Status encode(const plugins::VideoFrame&, std::uint8_t*, std::size_t,
                           plugins::EncodedVideoFrame&) noexcept override {
        return plugins::kOk;
    }
    plugins::Status decode(const plugins::EncodedVideoFrame&, plugins::VideoFrame&,
                           std::uint8_t* const*) noexcept override {
        return plugins::kOk;
    }
    plugins::Status force_keyframe() noexcept override { return plugins::kOk; }
    plugins::Status update_config(plugins::VideoCodecConfig cfg) noexcept override {
        cfg_ = cfg;
        return plugins::kOk;
    }
    plugins::VideoCodecConfig config() const noexcept override { return cfg_; }
    plugins::VideoCodecStats stats() const noexcept override { return {}; }
    std::uint8_t payload_type() const noexcept override { return cfg_.payload_type; }

    plugins::VideoCodecConfig cfg_{};
};
NIMRTC_SUPPRESS_DEPRECATION_END

/** Video rate-controller double: records every measured bitrate. */
class FakeVideoBitrateController final : public plugins::IVideoBitrateController {
public:
    const char* name() const noexcept override { return "fake_video_bitrate_controller"; }
    plugins::Status open() noexcept override { return plugins::kOk; }
    void close() noexcept override {}

    plugins::Status set_config(plugins::VideoBitrateControllerConfig cfg) noexcept override {
        cfg_ = cfg;
        return plugins::kOk;
    }
    plugins::VideoBitrateControllerConfig config() const noexcept override { return cfg_; }
    void on_bandwidth_estimate(std::uint32_t) noexcept override {}
    void on_measured_bitrate(std::uint32_t bps) noexcept override {
        measured_bps.push_back(bps);
    }
    void on_keyframe_requested() noexcept override {}
    plugins::VideoLadderLevel current_level() const noexcept override { return {}; }
    plugins::VideoBitrateControllerStats stats() const noexcept override { return {}; }
    plugins::Status set_level(std::uint32_t) noexcept override { return plugins::kOk; }

    std::vector<std::uint32_t> measured_bps;

private:
    plugins::VideoBitrateControllerConfig cfg_{};
};

/** Build an extra stream with a configurable weight and encoder ceiling. */
std::unique_ptr<VideoStream> make_extra_stream(VideoStreamId id,
                                               std::uint32_t weight,
                                               std::uint32_t codec_ceiling_bps) {
    auto stream = std::make_unique<VideoStream>();
    stream->id = std::move(id);
    stream->weight = weight;
    if (codec_ceiling_bps > 0) {
        stream->codec = std::make_unique<FakeVideoCodec>();
        static_cast<FakeVideoCodec*>(stream->codec.get())->cfg_.bitrate_bps =
            codec_ceiling_bps;
    }
    return stream;
}

/** The monotonic now, in microseconds — the same clock the moved bodies
 *  use, so a pre-seeded anchor sits exactly one window in the past. */
std::int64_t now_us() {
    return static_cast<std::int64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            core::SteadyClock::now().time_since_epoch()).count());
}

TEST(TransportManagerPacing, UpdatePacingRatesSplitsAudioAndVideoClassRates) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);

    EngineConfig config;
    config.media_pacing_enabled = true;
    XrState xr;
    std::unique_ptr<plugins::IScheduler> scheduler = std::make_unique<RecordingScheduler>();
    std::unique_ptr<plugins::IBwe> bwe = std::make_unique<RecordingBwe>();
    auto* rs = static_cast<RecordingScheduler*>(scheduler.get());
    auto* rb = static_cast<RecordingBwe*>(bwe.get());

    // The split was already computed (compute_video_stream_shares) — the
    // pacer reads the result rather than recomputing it.
    rb->est.target_bitrate_bps = 1'000'000;
    transport.feedback_state().pacing_allocation_.targets = {32000u, 193600u, 193600u, 580800u};
    transport.feedback_state().video_ceiling_total_bps = 968000u;

    transport.update_pacing_rates(config, scheduler, bwe, 0, xr);

    // The audio class runs at its allocation; the video class at the sum of
    // the streams' shares of what the audio left.
    ASSERT_EQ(rs->pacing_rate_calls, 2);
    EXPECT_EQ(rs->pacing_rates[static_cast<std::size_t>(plugins::PacedClass::kAudio)],
              32000u);
    EXPECT_EQ(rs->pacing_rates[static_cast<std::size_t>(plugins::PacedClass::kVideo)],
              968000u);
}

TEST(TransportManagerPacing, UpdatePacingRatesEncoderRateWinsAndPeerLimitWinsOverBoth) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);

    EngineConfig config;
    config.media_pacing_enabled = true;
    XrState xr;
    std::unique_ptr<plugins::IScheduler> scheduler = std::make_unique<RecordingScheduler>();
    std::unique_ptr<plugins::IBwe> bwe = std::make_unique<RecordingBwe>();
    auto* rs = static_cast<RecordingScheduler*>(scheduler.get());
    auto* rb = static_cast<RecordingBwe*>(bwe.get());

    rb->est.target_bitrate_bps = 1'000'000;
    transport.feedback_state().pacing_allocation_.targets = {32000u, 968000u, 0u};
    transport.feedback_state().video_ceiling_total_bps = 968000u;
    xr.peer_tmmbr_limit_bps = 40000u;

    // The encoder is still producing 50 kbps while the allocation is 32 kbps;
    // pacing the audio below what it is still sending would add latency.
    transport.update_pacing_rates(config, scheduler, bwe, 50000, xr);

    // ...but never above the peer's TMMBR limit: the tighter of the two wins.
    ASSERT_EQ(rs->pacing_rate_calls, 2);
    EXPECT_EQ(rs->pacing_rates[static_cast<std::size_t>(plugins::PacedClass::kAudio)],
              40000u);
    EXPECT_EQ(rs->pacing_rates[static_cast<std::size_t>(plugins::PacedClass::kVideo)],
              968000u);
}

TEST(TransportManagerPacing, UpdatePacingRatesSkipsWhenOffNullOrNoEstimate) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);

    EngineConfig config;
    XrState xr;

    // Pacing disabled: even with a full allocation and estimate, no rate is
    // pushed.
    {
        std::unique_ptr<plugins::IScheduler> scheduler = std::make_unique<RecordingScheduler>();
        std::unique_ptr<plugins::IBwe> bwe = std::make_unique<RecordingBwe>();
        auto* rs = static_cast<RecordingScheduler*>(scheduler.get());
        static_cast<RecordingBwe*>(bwe.get())->est.target_bitrate_bps = 1'000'000;
        transport.feedback_state().pacing_allocation_.targets = {32000u, 968000u};
        config.media_pacing_enabled = false;
        transport.update_pacing_rates(config, scheduler, bwe, 0, xr);
        EXPECT_EQ(rs->pacing_rate_calls, 0);
    }

    // No estimate yet: reading it as "no bandwidth at all" would freeze the
    // stream, so the pacer keeps the rates it has.
    {
        std::unique_ptr<plugins::IScheduler> scheduler = std::make_unique<RecordingScheduler>();
        std::unique_ptr<plugins::IBwe> bwe = std::make_unique<RecordingBwe>();
        auto* rs = static_cast<RecordingScheduler*>(scheduler.get());
        config.media_pacing_enabled = true;
        transport.feedback_state().pacing_allocation_.targets = {32000u, 968000u};
        transport.update_pacing_rates(config, scheduler, bwe, 0, xr);
        EXPECT_EQ(rs->pacing_rate_calls, 0);
    }

    // No estimator: there is nothing to read the budget from.
    {
        std::unique_ptr<plugins::IScheduler> scheduler = std::make_unique<RecordingScheduler>();
        auto* rs = static_cast<RecordingScheduler*>(scheduler.get());
        std::unique_ptr<plugins::IBwe> bwe;
        transport.feedback_state().pacing_allocation_.targets = {32000u, 968000u};
        transport.update_pacing_rates(config, scheduler, bwe, 0, xr);
        EXPECT_EQ(rs->pacing_rate_calls, 0);
    }
}

TEST(TransportManagerPacing, FeedVideoMeasuredBitrateFeedsDefaultAndExtraControllers) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);

    // The engine's `video_state` is a large per-engine blob; the
    // TransportManager seam takes the unconditionally-compiled pieces of it
    // (ADR-080 decision 2), which are small enough for the test stack.
    detail::VideoStreamSet video_streams;
    detail::RateWindow video_rate_window;
    std::uint64_t video_bytes_sent = 0;
    std::unique_ptr<plugins::IVideoBitrateController> controller =
        std::make_unique<FakeVideoBitrateController>();
    auto* default_ctrl = static_cast<FakeVideoBitrateController*>(controller.get());

    auto extra = make_extra_stream("screen", 1, 0);
    auto* extra_ctrl = new FakeVideoBitrateController();
    extra->controller.reset(extra_ctrl);
    video_streams.streams.push_back(std::move(extra));

    // Pre-seed both windows so this single call closes them (no sleep: the
    // anchor sits exactly one window in the past).
    constexpr std::uint64_t kDefaultDeltaBytes = 100'000;
    constexpr std::uint64_t kExtraDeltaBytes = 50'000;
    const std::int64_t t = now_us();
    video_rate_window.have_anchor = true;
    video_rate_window.anchor_bytes = 10'000;
    video_rate_window.anchor_us = t - detail::RateWindow::kWindowUs;
    video_bytes_sent = 10'000 + kDefaultDeltaBytes;

    auto* extra_raw = video_streams.streams[0].get();
    extra_raw->rate_window.have_anchor = true;
    extra_raw->rate_window.anchor_bytes = 5'000;
    extra_raw->rate_window.anchor_us = t - detail::RateWindow::kWindowUs;
    extra_raw->bytes_sent = 5'000 + kExtraDeltaBytes;

    transport.feed_video_measured_bitrate(controller, video_streams,
                                          video_bytes_sent, video_rate_window);

    // Each stream is handed its own measured rate (bytes * 8 over one second).
    ASSERT_EQ(default_ctrl->measured_bps.size(), 1u);
    EXPECT_NEAR(default_ctrl->measured_bps[0],
                static_cast<std::uint32_t>(kDefaultDeltaBytes * 8),
                static_cast<std::uint32_t>(kDefaultDeltaBytes * 8 / 20));
    ASSERT_EQ(extra_ctrl->measured_bps.size(), 1u);
    EXPECT_NEAR(extra_ctrl->measured_bps[0],
                static_cast<std::uint32_t>(kExtraDeltaBytes * 8),
                static_cast<std::uint32_t>(kExtraDeltaBytes * 8 / 20));
}

TEST(TransportManagerPacing, FeedVideoMeasuredBitrateFeedsOnlyStreamsWithControllers) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);

    detail::VideoStreamSet video_streams;
    detail::RateWindow video_rate_window;
    std::uint64_t video_bytes_sent = 0;
    std::unique_ptr<plugins::IVideoBitrateController> controller;  // default absent

    auto no_ctrl = make_extra_stream("no-ctrl", 1, 0);
    auto ctrl_stream = make_extra_stream("ctrl", 1, 0);
    auto* ctrl = new FakeVideoBitrateController();
    ctrl_stream->controller.reset(ctrl);
    video_streams.streams.push_back(std::move(no_ctrl));
    video_streams.streams.push_back(std::move(ctrl_stream));

    constexpr std::uint64_t kNoCtrlDeltaBytes = 20'000;
    constexpr std::uint64_t kCtrlDeltaBytes = 40'000;
    const std::int64_t t = now_us();
    auto* no_ctrl_raw = video_streams.streams[0].get();
    no_ctrl_raw->rate_window.have_anchor = true;
    no_ctrl_raw->rate_window.anchor_bytes = 1'000;
    no_ctrl_raw->rate_window.anchor_us = t - detail::RateWindow::kWindowUs;
    no_ctrl_raw->bytes_sent = 1'000 + kNoCtrlDeltaBytes;
    auto* ctrl_raw = video_streams.streams[1].get();
    ctrl_raw->rate_window.have_anchor = true;
    ctrl_raw->rate_window.anchor_bytes = 2'000;
    ctrl_raw->rate_window.anchor_us = t - detail::RateWindow::kWindowUs;
    ctrl_raw->bytes_sent = 2'000 + kCtrlDeltaBytes;

    transport.feed_video_measured_bitrate(controller, video_streams,
                                          video_bytes_sent, video_rate_window);

    // Only the stream that owns a controller is measured.
    EXPECT_EQ(ctrl->measured_bps.size(), 1u);
    EXPECT_NEAR(ctrl->measured_bps[0],
                static_cast<std::uint32_t>(kCtrlDeltaBytes * 8),
                static_cast<std::uint32_t>(kCtrlDeltaBytes * 8 / 20));
}

TEST(TransportManagerPacing, ComputeVideoStreamSharesWritesDefaultAndExtraShares) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);

    EngineConfig config;
    config.audio_bitrate_bps = 0;      // mono: default audio ceiling 32 kbps
    config.pcm_channels = 1;
    config.audio_bwe_share = 0.1;
    config.audio_min_bitrate_bps = 8000;
    XrState xr;
    detail::VideoStreamSet video_streams;
    video_streams.default_weight = 1;

    // The default stream's encoder ceiling is the engine's own codec member.
    std::unique_ptr<plugins::IVideoCodec> video_codec = std::make_unique<FakeVideoCodec>();
    static_cast<FakeVideoCodec*>(video_codec.get())->cfg_.bitrate_bps = 200'000;

    // The extra streams: a screen (weight 1) and a camera (weight 3), both
    // without a ceiling of their own.
    video_streams.streams.push_back(make_extra_stream("screen", 1, 0));
    video_streams.streams.push_back(make_extra_stream("camera", 3, 0));

    transport.compute_video_stream_shares(1'000'000, config, video_codec, xr, video_streams);

    // Reserved audio: clamp(1,000,000 * 0.1, 8,000, 32,000) = 32,000.  The
    // elastic pool is 968,000, split 1:1:3 — the default stream keeps
    // targets[1], each extra stream its own targets[2+i].
    const auto& alloc = transport.feedback_state().pacing_allocation_;
    ASSERT_EQ(alloc.targets.size(), 4u);
    EXPECT_EQ(alloc.targets[0], 32000u);
    EXPECT_EQ(video_streams.default_share_bps, 193600u);
    EXPECT_EQ(video_streams.streams[0]->share_bps, 193600u);
    EXPECT_EQ(video_streams.streams[1]->share_bps, 580800u);
    EXPECT_EQ(transport.feedback_state().video_ceiling_total_bps, 200'000u);
}

TEST(TransportManagerPacing, ComputeVideoStreamSharesClampsToPeerTmmbrLimit) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);

    EngineConfig config;
    config.audio_bitrate_bps = 0;
    config.pcm_channels = 1;
    config.audio_bwe_share = 0.1;
    config.audio_min_bitrate_bps = 8000;
    XrState xr;
    xr.peer_tmmbr_limit_bps = 20'000;   // below the mono ceiling of 32 kbps
    detail::VideoStreamSet video_streams;
    video_streams.default_weight = 1;
    std::unique_ptr<plugins::IVideoCodec> video_codec;

    transport.compute_video_stream_shares(1'000'000, config, video_codec, xr, video_streams);

    // The peer's limit caps the reserved audio at 20,000; the video keeps
    // the whole 980,000 the audio left.
    const auto& alloc = transport.feedback_state().pacing_allocation_;
    ASSERT_EQ(alloc.targets.size(), 2u);
    EXPECT_EQ(alloc.targets[0], 20'000u);
    EXPECT_EQ(video_streams.default_share_bps, 980'000u);
}

TEST(TransportManagerPacing, ComputeVideoStreamSharesReportsDeficitWhenAudioFloorExceedsEstimate) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);

    EngineConfig config;
    config.audio_bitrate_bps = 0;
    config.pcm_channels = 1;
    config.audio_bwe_share = 0.1;
    config.audio_min_bitrate_bps = 8000;
    XrState xr;
    detail::VideoStreamSet video_streams;
    video_streams.default_weight = 1;
    std::unique_ptr<plugins::IVideoCodec> video_codec;

    transport.compute_video_stream_shares(5'000, config, video_codec, xr, video_streams);

    // The audio keeps its hard floor even in deficit; the elastic stream is
    // starved and the session reports the deficit rather than hiding it.
    const auto& alloc = transport.feedback_state().pacing_allocation_;
    ASSERT_EQ(alloc.targets.size(), 2u);
    EXPECT_TRUE(alloc.deficit);
    EXPECT_EQ(alloc.targets[0], 8'000u);
    EXPECT_EQ(video_streams.default_share_bps, 0u);
}

TEST(TransportManagerPacing, ComputeVideoStreamSharesZeroEstimateClearsTargets) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);

    EngineConfig config;
    XrState xr;
    detail::VideoStreamSet video_streams;
    video_streams.default_share_bps = 12345;   // survives
    std::unique_ptr<plugins::IVideoCodec> video_codec;

    transport.compute_video_stream_shares(0, config, video_codec, xr, video_streams);

    // No estimate: no promise.  The allocation is cleared and the shares are
    // not touched — the controller falls back to the raw estimate.
    EXPECT_TRUE(transport.feedback_state().pacing_allocation_.targets.empty());
    EXPECT_EQ(video_streams.default_share_bps, 12345u);
}

}  // namespace
}  // namespace nimrtc::engine::detail
