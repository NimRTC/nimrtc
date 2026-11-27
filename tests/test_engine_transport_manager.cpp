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
#include <optional>
#include <sstream>
#include <span>
#include <string>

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

}  // namespace
}  // namespace nimrtc::engine::detail
