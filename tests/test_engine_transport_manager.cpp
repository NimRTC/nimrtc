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

    transport.drain_dtls(state);
    transport.maybe_install_srtp_keys(state);

    transport.update_ice_send_gate(state);
    transport.poll_ice_recovery(state);

    transport.on_transport_recv(state);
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
    plugins::BweEstimate estimate() const noexcept override { return {}; }
    void update_config(plugins::BweConfig cfg) noexcept override { cfg_ = std::move(cfg); }
    plugins::BweConfig config() const noexcept override { return cfg_; }
    void reset() noexcept override {}

    std::shared_ptr<FakeLifecycleCounters> counters() const noexcept {
        return counters_;
    }
    std::vector<plugins::BweFeedback> feedbacks;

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

    std::shared_ptr<FakeLifecycleCounters> counters() const noexcept {
        return counters_;
    }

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

}  // namespace
}  // namespace nimrtc::engine::detail
