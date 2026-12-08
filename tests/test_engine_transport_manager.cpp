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

#include <cstring>
#include <string_view>

#include <gtest/gtest.h>

#include "transport_manager.hpp"

#include <nimrtc/core/engine_errors.hpp>
#include <nimrtc/core/registry.hpp>
#include <nimrtc/dtls/dtls_session_iface.hpp>
#include <nimrtc/srtp/srtp.hpp>
#include <nimrtc/srtp/srtp_plugin.hpp>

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
    std::shared_ptr<plugins::IVideoEncoder> video_codec;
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
    // under `IMRTC_HAS_VIDEO_STATS` — a `VideoState&` crossing the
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
// v1-gm-srtp-profile (A8b): the SRTP profile resolution.
//
// `EngineConfig::srtp_profile` is a **wire profile name** (RFC 5764 §4.1.2).
// The engine resolves it to a (backend, suite, DTLS profile) triple; an
// unknown name is a **hard failure** at open() time.
//
// The reason for the hard failure is worth restating, because it is the
// whole point of the slice: the profile is negotiated in the DTLS
// handshake, and the SRTP layer installs the derived keys under the
// matching suite.  If the engine silently fell back to AES-128-CM on a
// typo, the host would believe it had negotiated (say) SM4-GCM while the
// media was actually protected with AES -- a fail-open, and one with no
// diagnosable cause at the media layer.
// ---------------------------------------------------------------------------

TEST(TransportManagerSrtpProfile, DefaultProfileResolvesToAes128Cm) {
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

    const auto rc = transport.init_transport_strategy(state, config, on_error);
    ASSERT_EQ(rc, 0u);
    EXPECT_EQ(state.resolved_srtp_profile, nimrtc::dtls::SrtpProfile::Aes128CmSha1_80);
    EXPECT_EQ(state.resolved_srtp_suite, nimrtc::srtp::CryptoSuite::Aes128CmSha1_80);
    EXPECT_EQ(state.resolved_srtp_backend_id, "libsrtp");
}

TEST(TransportManagerSrtpProfile, UnknownProfileFailsWithInvalidParam) {
    nimrtc::transport::register_default_plugins();
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);
    SessionState state;
    EngineConfig config;
    config.transport_strategy_name = "shell";
    config.srtp_profile = "SRTP_BOGUS";

    // The failure must reach the host's error callback too, with a
    // message that names the offending profile -- otherwise the host
    // only learns "open() failed" and has to guess why.
    std::uint32_t  seen_code = 0;
    std::string    seen_msg;
    EngineErrorCallback on_error = [&](std::uint32_t err, std::string_view msg) {
        seen_code = err;
        seen_msg  = std::string(msg);
    };

    const auto rc = transport.init_transport_strategy(state, config, on_error);

    EXPECT_EQ(rc, core::kEngineInvalidParam);
    EXPECT_EQ(state.last_open_rc, core::kEngineInvalidParam);
    EXPECT_EQ(seen_code, core::kEngineInvalidParam);
    EXPECT_NE(seen_msg.find("SRTP_BOGUS"), std::string::npos)
        << "the error message must name the unknown profile: " << seen_msg;
}

TEST(TransportManagerSrtpProfile, MisSpelledProfileFailsLikeAnUnknownOne) {
    // The wire profile name is a protocol string; matching must be exact.
    // A case- or separator-variant is an unknown name, not a near miss.
    for (const char* name : {"srtp_sm4_gcm", "SRTP-SM4-GCM", "sm4-gcm", ""}) {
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
        config.srtp_profile = name;

        const auto rc = transport.init_transport_strategy(state, config, on_error);

        EXPECT_EQ(rc, core::kEngineInvalidParam) << "profile name: " << name;
    }
}

TEST(TransportManagerSrtpProfile, KnownProfileResolvesToItsBackendAndSuite) {
    // `SRTP_SM4_GCM` is a known profile whose backend is the
    // national-crypto one.  Resolving it must NOT require the
    // "gmssl-sm4" backend to be registered -- the registration is the
    // SRTP module's business (the v1-gm-srtp-backend slice), and the
    // engine's resolution table is a pure mapping.  Whether the backend
    // is actually available is a separate, later check.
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
    config.srtp_profile = "SRTP_SM4_GCM";

    const auto rc = transport.init_transport_strategy(state, config, on_error);
    ASSERT_EQ(rc, 0u);
    EXPECT_EQ(state.resolved_srtp_profile, nimrtc::dtls::SrtpProfile::Sm4Gcm);
    EXPECT_EQ(state.resolved_srtp_suite, nimrtc::srtp::CryptoSuite::Sm4Gcm);
    EXPECT_EQ(state.resolved_srtp_backend_id, "gmssl-sm4");
}

TEST(TransportManagerSrtpProfile, ProfileDecidesTheBackendNotTheBackendName) {
    // When a known profile is selected, the profile decides the backend;
    // `EngineConfig::srtp_backend_name` is ignored for it.  (The engine
    // cannot tell "the user explicitly set libsrtp" from "the user left
    // the default alone", so it does not attempt to detect the
    // contradiction -- the profile wins, and the documentation says so.)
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
    config.srtp_profile = "SRTP_SM4_GCM";
    config.srtp_backend_name = "libsrtp";   // contradicts the profile

    const auto rc = transport.init_transport_strategy(state, config, on_error);
    ASSERT_EQ(rc, 0u);
    EXPECT_EQ(state.resolved_srtp_backend_id, "gmssl-sm4");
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
    int drain_with(int, plugins::DrainCallback cb) noexcept override {
        ++drain_with_calls;
        if (drive_drain) {
            for (const auto& bytes : drain_packets) {
                core::ByteSpan span{bytes.data(), bytes.size()};
                if (!cb(plugins::Priority::kVideo, span)) break;
            }
        }
        return 0;
    }
    void on_bwe_update(std::uint32_t bps) noexcept override {
        bwe_updates.push_back(bps);
    }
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
    std::vector<std::uint32_t> bwe_updates;
    int drain_with_calls = 0;
    bool drive_drain = false;
    std::vector<std::vector<std::uint8_t>> drain_packets;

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

/** Scriptable ICE transport: a test drives `state()` directly and the fake
 *  records `restart()` calls (the N3 reconnection seam) and answers
 *  `remote_addr()` with a text-encoded "host:port" (the DTLS peer-address
 *  derivation in `on_transport_recv`).  Everything else is inert. */
class ScriptedIce final : public plugins::IICETransport {
public:
    plugins::IceState state_val = plugins::IceState::Disconnected;
    plugins::Status send_status = plugins::kOk;
    std::string remote_host_port = "1.2.3.4:5678";
    int restart_calls = 0;
    int send_calls = 0;

    static plugins::Addr make_addr(std::string_view host_port) {
        plugins::Addr a;
        a.len = static_cast<std::uint32_t>(host_port.size());
        std::memcpy(a.data, host_port.data(), host_port.size());
        return a;
    }

    const char* name() const noexcept override { return "scripted_ice"; }
    plugins::Status open() noexcept override { return plugins::kOk; }
    void close() noexcept override {}

    // ITransport
    void set_callbacks(plugins::RecvCallback, plugins::ErrorCallback) noexcept override {}
    plugins::Status send(plugins::BufferView, plugins::Addr = {}) noexcept override {
        ++send_calls;
        return send_status;
    }
    int recv() noexcept override { return 0; }
    plugins::Addr local_addr() const noexcept override { return {}; }
    plugins::Addr remote_addr() const noexcept override {
        return make_addr(remote_host_port);
    }

    // IICETransport
    plugins::IceState state() const noexcept override { return state_val; }
    std::string local_ufrag() const noexcept override { return {}; }
    std::string local_password() const noexcept override { return {}; }
    bool wait_for_gathering(int) noexcept override { return true; }
    std::vector<std::string> gathered_local_candidates() const noexcept override { return {}; }
    plugins::Status set_remote_description(std::string_view) noexcept override { return plugins::kOk; }
    plugins::Status add_remote_candidate(std::string_view) noexcept override { return plugins::kOk; }
    void set_bind_address(std::string_view) noexcept override {}
    void set_stun_server(std::string_view, std::uint16_t) noexcept override {}
    void set_local_port_range(std::uint16_t, std::uint16_t) noexcept override {}
    void add_turn_server(std::string_view, std::uint16_t, std::string_view,
                         std::string_view) noexcept override {}
    void set_bwe(plugins::IBwe*) noexcept override {}
    void set_scheduler(plugins::IScheduler*) noexcept override {}

    // ---- N3 reconnection seam (the member under test) ---------------------
    plugins::Status restart() noexcept override {
        ++restart_calls;
        return plugins::kOk;
    }
};

/** Scriptable DTLS session: lets a test drive `state()`, record the
 *  rehandshake / feed_inbound seams `poll_ice_flap_for_rehandshake()` and
 *  `on_transport_recv()` drive, and feed `drain_dtls()` with outbound
 *  records / app data. */
class FakeDtlsSession final : public nimrtc::dtls::IDtlsSession {
public:
    nimrtc::dtls::DtlsState state_val = nimrtc::dtls::DtlsState::Connected;
    std::optional<nimrtc::dtls::SrtpKeyingMaterial> keying_material;
    std::vector<nimrtc::dtls::DtlsRecord> outbound;
    std::vector<std::vector<std::uint8_t>> app_data;
    int rehandshake_calls = 0;
    int feed_inbound_calls = 0;
    int tick_calls = 0;

    // ---- The seam surface ------------------------------------------------
    void set_role(nimrtc::dtls::Role) noexcept override {}
    void set_peer_fingerprint(std::span<const std::uint8_t>) noexcept override {}
    void start() noexcept override {}
    void pump() noexcept override {}
    void on_handshake_complete(OnCompleteCb) noexcept override {}
    plugins::Status export_srtp_key_material(std::span<std::uint8_t, 60>) noexcept override {
        return plugins::kErrNotReady;
    }

    // ---- The legacy engine-facing surface --------------------------------
    nimrtc::core::Result<void> open() noexcept override {
        return nimrtc::core::Result<void>::make_ok();
    }
    void set_role(nimrtc::dtls::DtlsRole) noexcept override {}
    void set_peer_fingerprint(std::string, std::vector<std::uint8_t>) noexcept override {}
    std::size_t feed_inbound(std::span<const std::uint8_t> bytes,
                             const nimrtc::dtls::DtlsAddr&) noexcept override {
        ++feed_inbound_calls;
        return bytes.size();
    }
    std::vector<nimrtc::dtls::DtlsRecord> take_outbound() noexcept override {
        return outbound;
    }
    void tick() noexcept override { ++tick_calls; }
    nimrtc::dtls::DtlsState state() const noexcept override { return state_val; }
    bool is_connected() const noexcept override {
        return state_val == nimrtc::dtls::DtlsState::Connected;
    }
    const nimrtc::dtls::Fingerprint& local_fingerprint() const noexcept override {
        return fingerprint_;
    }
    std::optional<nimrtc::dtls::SrtpKeyingMaterial>
    srtp_keying_material() const noexcept override {
        return keying_material;
    }

    // ---- The v1.1 / v0.14 additive seams the moved bodies drive ----------
    plugins::Status rehandshake() noexcept override {
        ++rehandshake_calls;
        return plugins::kOk;
    }
    std::vector<std::vector<std::uint8_t>> take_app_data() noexcept override {
        return app_data;
    }

private:
    nimrtc::dtls::Fingerprint fingerprint_{"sha-256", {}, {}, ""};
};

/** A minimal valid RTP header (version 2, no extension / CSRC) so the
 *  receive-side parser accepts the packet. */
std::vector<std::uint8_t> make_rtp_packet(std::uint8_t payload_type = 96) {
    return {0x80, payload_type, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
            0x11, 0x22, 0x33, 0x44};
}

/** A minimal RTCP packet (version 2, payload type 200 = sender report,
 *  which the RFC 3550 §6.1 demux recognises in 192..223). */
std::vector<std::uint8_t> make_rtcp_packet() {
    return {0x80, 200, 0x00, 0x01, 0x11, 0x22, 0x33, 0x44};
}

/** Fill a DTLS-SRTP keying material with non-zero client / server halves
 *  (RFC 5764 §4.2 layout), so a real SrtpContext accepts it. */
nimrtc::dtls::SrtpKeyingMaterial make_keying_material() {
    nimrtc::dtls::SrtpKeyingMaterial km;
    for (std::size_t i = 0; i < km.client_master_key.size(); ++i) {
        km.client_master_key[i] = static_cast<std::uint8_t>(i + 1);
        km.server_master_key[i] = static_cast<std::uint8_t>(i + 0x40);
    }
    for (std::size_t i = 0; i < km.client_master_salt.size(); ++i) {
        km.client_master_salt[i] = static_cast<std::uint8_t>(i + 0x80);
        km.server_master_salt[i] = static_cast<std::uint8_t>(i + 0xC0);
    }
    return km;
}

// ---------------------------------------------------------------------------
// A recording SRTP crypto backend.
//
// The `plugins::ISrtpSessionBackend` seam is the **only** place where the
// master key / salt spans the engine hands down are observable verbatim.
// The libsrtp backend consumes them internally, so a test that wants to
// assert "the engine passed exactly 12 bytes of salt" needs a backend
// that keeps what it was given.
//
// This backend records the spans; it does not actually protect anything
// (the tests that use it only assert on the install path).
// ---------------------------------------------------------------------------

/// The shared sink the recording backend writes into.
///
/// The factory hands out a **fresh** backend instance per SRTP session
/// (one per direction), so the recording cannot live in the instance —
/// it lives here, and the instances write into it.
struct SrtpBackendRecording {
    std::optional<std::vector<std::uint8_t>> outbound_key;
    std::optional<std::vector<std::uint8_t>> outbound_salt;
    std::optional<std::vector<std::uint8_t>> inbound_key;
    std::optional<std::vector<std::uint8_t>> inbound_salt;
    std::optional<std::uint32_t>           outbound_suite;
    std::optional<std::uint32_t>           inbound_suite;
};

SrtpBackendRecording& recording_srtp_backend() noexcept {
    static SrtpBackendRecording instance;
    return instance;
}

void reset_recording_srtp_backend() noexcept {
    recording_srtp_backend() = SrtpBackendRecording{};
}

struct RecordingSrtpBackend : plugins::ISrtpSessionBackend {
    core::Result<void> init_outbound(std::span<const std::uint8_t> master_key,
                                     std::span<const std::uint8_t> master_salt,
                                     std::uint32_t suite_id) noexcept override {
        auto& rec = recording_srtp_backend();
        rec.outbound_key = std::vector<std::uint8_t>(master_key.begin(), master_key.end());
        rec.outbound_salt = std::vector<std::uint8_t>(master_salt.begin(), master_salt.end());
        rec.outbound_suite = suite_id;
        return core::Result<void>::make_ok();
    }

    core::Result<void> init_inbound(std::span<const std::uint8_t> master_key,
                                    std::span<const std::uint8_t> master_salt,
                                    std::uint32_t suite_id) noexcept override {
        auto& rec = recording_srtp_backend();
        rec.inbound_key = std::vector<std::uint8_t>(master_key.begin(), master_key.end());
        rec.inbound_salt = std::vector<std::uint8_t>(master_salt.begin(), master_salt.end());
        rec.inbound_suite = suite_id;
        return core::Result<void>::make_ok();
    }

    core::Result<core::ByteSpan> protect_rtp(core::ByteSpan) noexcept override {
        return core::Result<core::ByteSpan>::fail(
            core::ErrorCode::NotImplemented, "recording SRTP backend");
    }
    core::Result<core::ByteSpan> unprotect_rtp(core::ByteSpan) noexcept override {
        return core::Result<core::ByteSpan>::fail(
            core::ErrorCode::NotImplemented, "recording SRTP backend");
    }
    core::Result<core::ByteSpan> protect_rtcp(core::ByteSpan) noexcept override {
        return core::Result<core::ByteSpan>::fail(
            core::ErrorCode::NotImplemented, "recording SRTP backend");
    }
    core::Result<core::ByteSpan> unprotect_rtcp(core::ByteSpan) noexcept override {
        return core::Result<core::ByteSpan>::fail(
            core::ErrorCode::NotImplemented, "recording SRTP backend");
    }

    std::uint32_t current_roc() const noexcept override { return 0; }
    void reset() noexcept override {}
};

class RecordingSrtpBackendFactory final : public plugins::ISrtpBackendFactory {
public:
    std::string_view id() const noexcept override { return "recording-srtp"; }
    std::string_view name() const noexcept override { return "recording SRTP"; }
    std::unique_ptr<plugins::ISrtpSessionBackend> create() const noexcept override {
        return std::make_unique<RecordingSrtpBackend>();
    }
};

void ensure_recording_srtp_backend_registered() {
    static const RecordingSrtpBackendFactory factory;
    static bool registered = false;
    if (registered) return;
    registered = true;
    core::PluginRegistry::instance().register_srtp_backend(
        "recording-srtp", &factory);
}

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

TEST(TransportManagerBwe, FeedBweCarriesTheWindowsCounts) {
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
    nf->snap.tc_packets_received = 49;
    nf->snap.tc_packets_lost = 1;
    // The windowed ratio and the window's counts.
    nf->snap.tc_loss_ratio = 0.02;
    nf->snap.has_tc_loss_ratio = true;
    nf->snap.tc_window_packets_lost = 1;
    nf->snap.tc_window_packets_total = 50;

    transport.feed_bwe_from_net_feedback(net_feedback, bwe);

    ASSERT_EQ(rb->feedbacks.size(), 1u);
    // The counts must reach the estimator: they are what gives the
    // loss criterion its resolution back (a ratio over 50 packets
    // resolves to 2 % — one packet — so the ratio alone cannot tell
    // one jittered packet from a fifth of the window dropped).
    EXPECT_EQ(rb->feedbacks[0].windowed_packets_lost, 1u);
    EXPECT_EQ(rb->feedbacks[0].windowed_packets_total, 50u);
    EXPECT_TRUE(rb->feedbacks[0].has_windowed_loss_rate);
    EXPECT_DOUBLE_EQ(rb->feedbacks[0].windowed_loss_rate, 0.02);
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

/** Video encoder double: reports a configurable encoder ceiling.  Only the
 *  pure virtuals are implemented; the split-seam defaults (set_params,
 *  capabilities, ...) are inherited.
 *
 *  The deprecated combined `IVideoCodec` was split into an encoder / a
 *  decoder half (remote-desktop plan B1, ADR-015 Decision 3); the
 *  transport plane needs the *encoder* half, because the encoder's
 *  configured bitrate is what bounds a video stream's share. */
class FakeVideoEncoder final : public plugins::IVideoEncoder {
public:
    const char* name() const noexcept override { return "fake_video_encoder"; }
    plugins::Status open() noexcept override { return plugins::kOk; }
    void close() noexcept override {}

    plugins::VideoCodecKind kind() const noexcept override {
        return plugins::VideoCodecKind::kH264;
    }
    std::string_view codec_name() const noexcept override { return "fake-h264"; }

    plugins::Status encode(const plugins::VideoFrame&, std::uint8_t*, std::size_t,
                           plugins::EncodedVideoFrame&) noexcept override {
        return plugins::kOk;
    }
    plugins::Status force_keyframe() noexcept override { return plugins::kOk; }
    plugins::VideoCodecStats stats() const noexcept override { return {}; }
    plugins::Status update_config(plugins::VideoCodecConfig cfg) noexcept override {
        cfg_ = cfg;
        return plugins::kOk;
    }
    plugins::VideoCodecConfig config() const noexcept override { return cfg_; }

    plugins::VideoCodecConfig cfg_{};
};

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
        stream->encoder = std::make_shared<FakeVideoEncoder>();
        static_cast<FakeVideoEncoder*>(stream->encoder.get())->cfg_.bitrate_bps =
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
    std::unique_ptr<plugins::IScheduler> scheduler = std::make_unique<RecordingScheduler>();
    std::unique_ptr<plugins::IBwe> bwe = std::make_unique<RecordingBwe>();
    auto* rs = static_cast<RecordingScheduler*>(scheduler.get());
    auto* rb = static_cast<RecordingBwe*>(bwe.get());

    // The split was already computed (compute_video_stream_shares) — the
    // pacer reads the result rather than recomputing it.
    rb->est.target_bitrate_bps = 1'000'000;
    transport.feedback_state().pacing_allocation_.targets = {32000u, 193600u, 193600u, 580800u};
    transport.feedback_state().video_ceiling_total_bps = 968000u;

    const std::uint32_t peer_limit = 0u;

    transport.update_pacing_rates(config, scheduler, bwe, 0, peer_limit);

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
    std::unique_ptr<plugins::IScheduler> scheduler = std::make_unique<RecordingScheduler>();
    std::unique_ptr<plugins::IBwe> bwe = std::make_unique<RecordingBwe>();
    auto* rs = static_cast<RecordingScheduler*>(scheduler.get());
    auto* rb = static_cast<RecordingBwe*>(bwe.get());

    rb->est.target_bitrate_bps = 1'000'000;
    transport.feedback_state().pacing_allocation_.targets = {32000u, 968000u, 0u};
    transport.feedback_state().video_ceiling_total_bps = 968000u;
    const std::uint32_t peer_limit = 40000u;

    // The encoder is still producing 50 kbps while the allocation is 32 kbps;
    // pacing the audio below what it is still sending would add latency.
    transport.update_pacing_rates(config, scheduler, bwe, 50000, peer_limit);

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

    // Pacing disabled: even with a full allocation and estimate, no rate is
    // pushed.
    {
        std::unique_ptr<plugins::IScheduler> scheduler = std::make_unique<RecordingScheduler>();
        std::unique_ptr<plugins::IBwe> bwe = std::make_unique<RecordingBwe>();
        auto* rs = static_cast<RecordingScheduler*>(scheduler.get());
        static_cast<RecordingBwe*>(bwe.get())->est.target_bitrate_bps = 1'000'000;
        transport.feedback_state().pacing_allocation_.targets = {32000u, 968000u};
        config.media_pacing_enabled = false;
        const std::uint32_t peer_limit = 0u;
        transport.update_pacing_rates(config, scheduler, bwe, 0, peer_limit);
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
        const std::uint32_t peer_limit = 0u;
        transport.update_pacing_rates(config, scheduler, bwe, 0, peer_limit);
        EXPECT_EQ(rs->pacing_rate_calls, 0);
    }

    // No estimator: there is nothing to read the budget from.
    {
        std::unique_ptr<plugins::IScheduler> scheduler = std::make_unique<RecordingScheduler>();
        auto* rs = static_cast<RecordingScheduler*>(scheduler.get());
        std::unique_ptr<plugins::IBwe> bwe;
        transport.feedback_state().pacing_allocation_.targets = {32000u, 968000u};
        const std::uint32_t peer_limit = 0u;
        transport.update_pacing_rates(config, scheduler, bwe, 0, peer_limit);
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
    detail::VideoStreamSet video_streams;
    video_streams.default_weight = 1;

    // The default stream's encoder ceiling is the engine's own codec member.
    std::shared_ptr<plugins::IVideoEncoder> video_encoder = std::make_shared<FakeVideoEncoder>();
    static_cast<FakeVideoEncoder*>(video_encoder.get())->cfg_.bitrate_bps = 200'000;
    const std::uint32_t peer_limit = 0u;   // no TMMBR received

    // The extra streams: a screen (weight 1) and a camera (weight 3), both
    // without a ceiling of their own.
    video_streams.streams.push_back(make_extra_stream("screen", 1, 0));
    video_streams.streams.push_back(make_extra_stream("camera", 3, 0));

    transport.compute_video_stream_shares(1'000'000, config, video_encoder, peer_limit, video_streams);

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
    const std::uint32_t peer_limit = 20'000u;   // below the mono ceiling of 32 kbps
    detail::VideoStreamSet video_streams;
    video_streams.default_weight = 1;
    std::shared_ptr<plugins::IVideoEncoder> video_encoder;

    transport.compute_video_stream_shares(1'000'000, config, video_encoder, peer_limit, video_streams);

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
    detail::VideoStreamSet video_streams;
    video_streams.default_weight = 1;
    std::shared_ptr<plugins::IVideoEncoder> video_encoder;
    const std::uint32_t peer_limit = 0u;   // no TMMBR received

    transport.compute_video_stream_shares(5'000, config, video_encoder, peer_limit, video_streams);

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
    detail::VideoStreamSet video_streams;
    video_streams.default_share_bps = 12345;   // survives
    std::shared_ptr<plugins::IVideoEncoder> video_encoder;
    const std::uint32_t peer_limit = 0u;   // no TMMBR received

    transport.compute_video_stream_shares(0, config, video_encoder, peer_limit, video_streams);

    // No estimate: no promise.  The allocation is cleared and the shares are
    // not touched — the controller falls back to the raw estimate.
    EXPECT_TRUE(transport.feedback_state().pacing_allocation_.targets.empty());
    EXPECT_EQ(video_streams.default_share_bps, 12345u);
}

// ---------------------------------------------------------------------------
// v1-transport-manager-tick (A4b6): the three tick() delegations.
//
// The tick() body kept the engine-level flow and delegated the three
// transport-plane steps to TransportManager (push_bwe_estimate_to_scheduler /
// compute_video_stream_shares_from_bwe / drain_scheduler).  These tests
// drive the new seam directly and assert the behaviour the inlined tick()
// used to have: the TMMBR-clamped BWE→scheduler push, the pre-clamped split
// wrapper, and the Q5-gated scheduler drain.
// ---------------------------------------------------------------------------

TEST(TransportManagerTick, PushBweEstimateToSchedulerPushesUnclampedEstimate) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);
    std::unique_ptr<plugins::IBwe> bwe = std::make_unique<RecordingBwe>();
    std::unique_ptr<plugins::IScheduler> scheduler = std::make_unique<RecordingScheduler>();
    auto* rb = static_cast<RecordingBwe*>(bwe.get());
    auto* rs = static_cast<RecordingScheduler*>(scheduler.get());
    rb->est.target_bitrate_bps = 1'000'000;
    const std::uint32_t peer_limit = 0u;   // no TMMBR received

    transport.push_bwe_estimate_to_scheduler(bwe, scheduler, peer_limit);

    ASSERT_EQ(rs->bwe_updates.size(), 1u);
    EXPECT_EQ(rs->bwe_updates[0], 1'000'000u);
}

TEST(TransportManagerTick, PushBweEstimateToSchedulerClampsToPeerTmmbrLimit) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);
    std::unique_ptr<plugins::IBwe> bwe = std::make_unique<RecordingBwe>();
    std::unique_ptr<plugins::IScheduler> scheduler = std::make_unique<RecordingScheduler>();
    auto* rb = static_cast<RecordingBwe*>(bwe.get());
    auto* rs = static_cast<RecordingScheduler*>(scheduler.get());
    rb->est.target_bitrate_bps = 1'000'000;
    const std::uint32_t peer_limit = 40'000u;

    transport.push_bwe_estimate_to_scheduler(bwe, scheduler, peer_limit);

    // The peer's TMMBR limit is a hard cap, not a hint: the pacer never
    // runs above it.
    ASSERT_EQ(rs->bwe_updates.size(), 1u);
    EXPECT_EQ(rs->bwe_updates[0], 40'000u);
}

TEST(TransportManagerTick, PushBweEstimateToSchedulerSkipsZeroOrNull) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);
    const std::uint32_t peer_limit = 0u;   // no TMMBR received

    // Zero estimate (no peer limit): reading it as "no bandwidth at all"
    // would freeze the pacer, so nothing is pushed.
    {
        std::unique_ptr<plugins::IBwe> bwe = std::make_unique<RecordingBwe>();
        std::unique_ptr<plugins::IScheduler> scheduler = std::make_unique<RecordingScheduler>();
        auto* rs = static_cast<RecordingScheduler*>(scheduler.get());
        transport.push_bwe_estimate_to_scheduler(bwe, scheduler, peer_limit);
        EXPECT_TRUE(rs->bwe_updates.empty());
    }

    // Zero estimate WITH a peer limit: the peer's limit takes over.
    {
        std::unique_ptr<plugins::IBwe> bwe = std::make_unique<RecordingBwe>();
        std::unique_ptr<plugins::IScheduler> scheduler = std::make_unique<RecordingScheduler>();
        auto* rb = static_cast<RecordingBwe*>(bwe.get());
        auto* rs = static_cast<RecordingScheduler*>(scheduler.get());
        rb->est.target_bitrate_bps = 0;
        // A *different* limit than the outer scope's, so the name is
        // not reused: -Wshadow rejects a local that hides an outer one.
        const std::uint32_t peer_limit_with_cap = 40'000u;
        transport.push_bwe_estimate_to_scheduler(bwe, scheduler, peer_limit_with_cap);
        ASSERT_EQ(rs->bwe_updates.size(), 1u);
        EXPECT_EQ(rs->bwe_updates[0], 40'000u);
    }

    // No estimator / no scheduler: there is nothing to read or push to.
    {
        std::unique_ptr<plugins::IScheduler> scheduler = std::make_unique<RecordingScheduler>();
        auto* rs = static_cast<RecordingScheduler*>(scheduler.get());
        std::unique_ptr<plugins::IBwe> bwe;
        transport.push_bwe_estimate_to_scheduler(bwe, scheduler, peer_limit);
        EXPECT_TRUE(rs->bwe_updates.empty());
    }
    {
        std::unique_ptr<plugins::IBwe> bwe = std::make_unique<RecordingBwe>();
        static_cast<RecordingBwe*>(bwe.get())->est.target_bitrate_bps = 1'000'000;
        std::unique_ptr<plugins::IScheduler> scheduler;
        transport.push_bwe_estimate_to_scheduler(bwe, scheduler, peer_limit);  // no-op
    }
}

TEST(TransportManagerTick, ComputeVideoStreamSharesFromBweSplitsLikeTheDirectCall) {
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
    detail::VideoStreamSet video_streams;
    video_streams.default_weight = 1;
    std::shared_ptr<plugins::IVideoEncoder> video_encoder = std::make_shared<FakeVideoEncoder>();
    static_cast<FakeVideoEncoder*>(video_encoder.get())->cfg_.bitrate_bps = 200'000;
    video_streams.streams.push_back(make_extra_stream("screen", 1, 0));
    video_streams.streams.push_back(make_extra_stream("camera", 3, 0));

    std::unique_ptr<plugins::IBwe> bwe = std::make_unique<RecordingBwe>();
    static_cast<RecordingBwe*>(bwe.get())->est.target_bitrate_bps = 1'000'000;
    const std::uint32_t peer_limit = 0u;   // no TMMBR received

    transport.compute_video_stream_shares_from_bwe(
        bwe, config, video_encoder, peer_limit, video_streams);

    // The wrapper only pre-clamps the budget from the BWE estimate, so with
    // no peer limit it lands on the same split as the direct call: audio
    // 32k, elastic 968k split 1:1:3.
    const auto& alloc = transport.feedback_state().pacing_allocation_;
    ASSERT_EQ(alloc.targets.size(), 4u);
    EXPECT_EQ(alloc.targets[0], 32'000u);
    EXPECT_EQ(video_streams.default_share_bps, 193'600u);
    EXPECT_EQ(video_streams.streams[0]->share_bps, 193'600u);
    EXPECT_EQ(video_streams.streams[1]->share_bps, 580'800u);
}

TEST(TransportManagerTick, ComputeVideoStreamSharesFromBweClampsBudgetToPeerLimit) {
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
    const std::uint32_t peer_limit = 20'000u;
    detail::VideoStreamSet video_streams;
    video_streams.default_weight = 1;
    std::shared_ptr<plugins::IVideoEncoder> video_encoder;
    std::unique_ptr<plugins::IBwe> bwe = std::make_unique<RecordingBwe>();
    static_cast<RecordingBwe*>(bwe.get())->est.target_bitrate_bps = 1'000'000;

    transport.compute_video_stream_shares_from_bwe(
        bwe, config, video_encoder, peer_limit, video_streams);

    // The wrapper clamps the *budget* to the peer limit before the split:
    // audio keeps its 8k floor out of the 20k budget, the elastic stream
    // takes the remaining 12k.
    const auto& alloc = transport.feedback_state().pacing_allocation_;
    ASSERT_EQ(alloc.targets.size(), 2u);
    EXPECT_EQ(alloc.targets[0], 8'000u);
    EXPECT_EQ(video_streams.default_share_bps, 12'000u);
}

TEST(TransportManagerTick, ComputeVideoStreamSharesFromBweSkipsZeroEstimateAndNullBwe) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);

    EngineConfig config;
    std::shared_ptr<plugins::IVideoEncoder> video_encoder;
    const std::uint32_t peer_limit = 0u;   // no TMMBR received

    // Zero estimate (no peer limit): no promise — targets cleared, shares
    // untouched.
    {
        std::unique_ptr<plugins::IBwe> bwe = std::make_unique<RecordingBwe>();
        detail::VideoStreamSet video_streams;
        video_streams.default_share_bps = 12345;
        transport.compute_video_stream_shares_from_bwe(
            bwe, config, video_encoder, peer_limit, video_streams);
        EXPECT_TRUE(transport.feedback_state().pacing_allocation_.targets.empty());
        EXPECT_EQ(video_streams.default_share_bps, 12345u);
    }

    // Null estimator: there is nothing to read the budget from.
    {
        std::unique_ptr<plugins::IBwe> bwe;
        detail::VideoStreamSet video_streams;
        video_streams.default_share_bps = 9999;
        transport.compute_video_stream_shares_from_bwe(
            bwe, config, video_encoder, peer_limit, video_streams);
        EXPECT_TRUE(transport.feedback_state().pacing_allocation_.targets.empty());
        EXPECT_EQ(video_streams.default_share_bps, 9999u);
    }
}

TEST(TransportManagerTick, DrainSchedulerSendsDrainedPacketsOverIce) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);

    SessionState state;
    ScriptedIce ice;
    std::unique_ptr<plugins::IScheduler> scheduler = std::make_unique<RecordingScheduler>();
    auto* rs = static_cast<RecordingScheduler*>(scheduler.get());
    rs->drive_drain = true;
    rs->drain_packets = {{0x80, 0x01, 0x02, 0x03}, {0x80, 0x04, 0x05, 0x06}};

    transport.drain_scheduler(state, &ice, scheduler);

    // Each drained packet is handed to ICE; the callback returns true so
    // the scheduler keeps draining.
    ASSERT_EQ(rs->drain_with_calls, 1);
    EXPECT_EQ(ice.send_calls, 2);
}

TEST(TransportManagerTick, DrainSchedulerSkipsWhenSendBlockedOrNull) {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport(dtls, srtp, session, security, feedback);

    SessionState state;
    ScriptedIce ice;
    std::unique_ptr<plugins::IScheduler> scheduler = std::make_unique<RecordingScheduler>();
    auto* rs = static_cast<RecordingScheduler*>(scheduler.get());
    rs->drive_drain = true;
    rs->drain_packets = {{0x80, 0x01, 0x02, 0x03}};

    // Q5: once the transport is gone, no packet is drained at all.
    state.ice_send_blocked.store(true);
    transport.drain_scheduler(state, &ice, scheduler);
    EXPECT_EQ(rs->drain_with_calls, 0);
    EXPECT_EQ(ice.send_calls, 0);

    // Null scheduler: a no-op.
    state.ice_send_blocked.store(false);
    std::unique_ptr<plugins::IScheduler> empty;
    transport.drain_scheduler(state, &ice, empty);

    // Null ICE with a driving scheduler: the callback refuses immediately,
    // so nothing reaches the wire.
    transport.drain_scheduler(state, nullptr, scheduler);
    EXPECT_EQ(rs->drain_with_calls, 1);
    EXPECT_EQ(ice.send_calls, 0);
}

// ---------------------------------------------------------------------------
// v1-transport-manager-ice (A4b5): the 16 moved methods' behaviour.
//
// The bodies moved here verbatim from `engine_transport.cpp` (spec §一: the
// 判定逻辑 sinks into TransportManager, the host-facing report points stay
// engine-side).  The tests drive the TransportManager seam directly with
// scriptable ICE / DTLS fakes and assert the moved behaviour — the latch,
// the machine feeding, the demux, the null-safety — without touching the
// engine.
// ---------------------------------------------------------------------------

/** Shared fixture: a TransportManager with scriptable ICE / DTLS fakes
 *  injected.  The transport holds references into the members, so the
 *  harness outlives the transport. */
struct IceHarness {
    std::shared_ptr<FakeDtlsSession> dtls = std::make_shared<FakeDtlsSession>();
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls_w = dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext> srtp;
    nimrtc::TransportSession session;
    detail::SecurityState security;
    detail::FeedbackState feedback;
    TransportManager transport{dtls_w, srtp, session, security, feedback};
};

TEST(TransportManagerIce, UpdateIceSendGateIgnoresPreConnectionOutages) {
    IceHarness h;
    ScriptedIce ice;
    SessionState state;

    // Never connected: Disconnected is the normal startup phase, not an
    // outage — the gate stays closed and says nothing.
    ice.state_val = plugins::IceState::Disconnected;
    h.transport.update_ice_send_gate(state, &ice);
    EXPECT_FALSE(state.ice_ever_connected.load());
    EXPECT_FALSE(state.ice_send_blocked.load());
    EXPECT_EQ(state.ice_send_blocked_events.load(), 0u);
}

TEST(TransportManagerIce, UpdateIceSendGateLatchesOncePerOutageAndResumesOnRecovery) {
    IceHarness h;
    ScriptedIce ice;
    SessionState state;

    ice.state_val = plugins::IceState::Connected;
    h.transport.update_ice_send_gate(state, &ice);
    EXPECT_TRUE(state.ice_ever_connected.load());
    EXPECT_FALSE(state.ice_send_blocked.load());

    // Outage #1: the block latches and is reported once.
    ice.state_val = plugins::IceState::Disconnected;
    h.transport.update_ice_send_gate(state, &ice);
    EXPECT_TRUE(state.ice_send_blocked.load());
    EXPECT_EQ(state.ice_send_blocked_events.load(), 1u);
    h.transport.update_ice_send_gate(state, &ice);
    EXPECT_EQ(state.ice_send_blocked_events.load(), 1u);

    // Recovery clears the latch, so outage #2 is reported again.
    ice.state_val = plugins::IceState::Completed;
    h.transport.update_ice_send_gate(state, &ice);
    EXPECT_FALSE(state.ice_send_blocked.load());
    ice.state_val = plugins::IceState::Failed;
    h.transport.update_ice_send_gate(state, &ice);
    EXPECT_TRUE(state.ice_send_blocked.load());
    EXPECT_EQ(state.ice_send_blocked_events.load(), 2u);
}

TEST(TransportManagerIce, PollIceFlapArmsAndTriggersRehandshakeOnSecondReconnect) {
    IceHarness h;
    ScriptedIce ice;
    SessionState state;
    h.security.srtp_installed = true;

    // disconnected -> connected: the first up only records ice_connected_once.
    ice.state_val = plugins::IceState::Connected;
    h.transport.poll_ice_flap_for_rehandshake(state, &ice);
    EXPECT_TRUE(state.ice_connected_once);
    EXPECT_FALSE(state.ice_rehandshake_armed);
    EXPECT_EQ(h.dtls->rehandshake_calls, 0);

    // connected -> disconnected: arms the rehandshake.
    ice.state_val = plugins::IceState::Disconnected;
    h.transport.poll_ice_flap_for_rehandshake(state, &ice);
    EXPECT_TRUE(state.ice_rehandshake_armed);

    // disconnected -> connected again: fires the rehandshake and clears the
    // SRTP-installed flag (the new handshake produces fresh keys).
    ice.state_val = plugins::IceState::Connected;
    h.transport.poll_ice_flap_for_rehandshake(state, &ice);
    EXPECT_EQ(h.dtls->rehandshake_calls, 1);
    EXPECT_FALSE(state.ice_rehandshake_armed);
    EXPECT_FALSE(h.security.srtp_installed);
}

TEST(TransportManagerIce, PollIceFlapSkipsRehandshakeWithoutConnectedDtls) {
    IceHarness h;
    ScriptedIce ice;
    SessionState state;
    state.ice_connected_once = true;

    // Bring the flap detector to "connected" first so the down→up edge is a
    // transition (its observation register starts at Disconnected).
    ice.state_val = plugins::IceState::Connected;
    h.transport.poll_ice_flap_for_rehandshake(state, &ice);
    EXPECT_FALSE(state.ice_rehandshake_armed);

    // DTLS not Connected: the armed flap is consumed but no rehandshake runs.
    h.dtls->state_val = nimrtc::dtls::DtlsState::HelloSent;
    ice.state_val = plugins::IceState::Disconnected;
    h.transport.poll_ice_flap_for_rehandshake(state, &ice);
    ASSERT_TRUE(state.ice_rehandshake_armed);
    ice.state_val = plugins::IceState::Connected;
    h.transport.poll_ice_flap_for_rehandshake(state, &ice);
    EXPECT_EQ(h.dtls->rehandshake_calls, 0);
    EXPECT_FALSE(state.ice_rehandshake_armed);

    // Expired DTLS weak_ptr (engine closed): same skip, no crash.
    h.dtls_w.reset();
    ice.state_val = plugins::IceState::Disconnected;
    h.transport.poll_ice_flap_for_rehandshake(state, &ice);
    ASSERT_TRUE(state.ice_rehandshake_armed);
    ice.state_val = plugins::IceState::Connected;
    h.transport.poll_ice_flap_for_rehandshake(state, &ice);
    EXPECT_EQ(h.dtls->rehandshake_calls, 0);
    EXPECT_FALSE(state.ice_rehandshake_armed);
}

TEST(TransportManagerIce, PollIceRecoveryOffPolicyDoesNothing) {
    IceHarness h;
    ScriptedIce ice;
    SessionState state;
    state.ice_recovery_policy = IceRecoveryPolicy::kOff;
    state.ice_connected_once = true;

    ice.state_val = plugins::IceState::Failed;
    h.transport.poll_ice_recovery(
        state, &ice, [] { return std::optional<IceCandidatePairInfo>{}; },
        [](std::string_view, std::string_view) {}, [] {},
        [](std::string_view, bool, std::string_view) {},
        [](NimRTCEngine::CallStateReport) {});

    EXPECT_EQ(ice.restart_calls, 0);
    EXPECT_EQ(state.ice_recovery.state(), IceRecovery::State::kIdle);
}

TEST(TransportManagerIce, PollIceRecoveryFeedsMachineOnTransitions) {
    IceHarness h;
    ScriptedIce ice;
    SessionState state;
    state.ice_connected_once = true;

    auto poll = [&] {
        h.transport.poll_ice_recovery(
            state, &ice, [] { return std::optional<IceCandidatePairInfo>{}; },
            [](std::string_view, std::string_view) {}, [] {},
            [](std::string_view, bool, std::string_view) {},
            [](NimRTCEngine::CallStateReport) {});
    };

    // Same state as the machine's register: no feed.
    ice.state_val = plugins::IceState::Disconnected;
    poll();
    EXPECT_EQ(state.ice_recovery.state(), IceRecovery::State::kIdle);

    // Up: note_up (no-op from idle).
    ice.state_val = plugins::IceState::Connected;
    poll();
    EXPECT_EQ(state.ice_recovery.state(), IceRecovery::State::kIdle);

    // Down after connected-once: Disconnected enters the grace window.
    ice.state_val = plugins::IceState::Disconnected;
    poll();
    EXPECT_EQ(state.ice_recovery.state(), IceRecovery::State::kGrace);

    // Explicit failure skips grace and backs off directly.
    ice.state_val = plugins::IceState::Failed;
    poll();
    EXPECT_EQ(state.ice_recovery.state(), IceRecovery::State::kBackoff);

    // Up again: back to idle (the executed restart keeps its budget slot).
    ice.state_val = plugins::IceState::Connected;
    poll();
    EXPECT_EQ(state.ice_recovery.state(), IceRecovery::State::kIdle);
    EXPECT_EQ(ice.restart_calls, 0);  // the 1 s backoff never lapsed
}

TEST(TransportManagerIce, PollIceRecoveryIgnoresNullIce) {
    IceHarness h;
    SessionState state;
    state.ice_recovery_policy = IceRecoveryPolicy::kAuto;

    h.transport.poll_ice_recovery(
        state, nullptr, [] { return std::optional<IceCandidatePairInfo>{}; },
        [](std::string_view, std::string_view) {}, [] {},
        [](std::string_view, bool, std::string_view) {},
        [](NimRTCEngine::CallStateReport) {});

    EXPECT_EQ(state.ice_recovery.state(), IceRecovery::State::kIdle);
}

TEST(TransportManagerIce, ExecuteIceRecoveryRestartRestartsIceAndFiresReports) {
    IceHarness h;
    ScriptedIce ice;
    SessionState state;
    int report_calls = 0;
    int terminal_calls = 0;
    int refresh_calls = 0;
    int call_state_calls = 0;
    const std::int64_t now_us = 123456789;

    h.transport.execute_ice_recovery_restart(
        state, &ice, now_us,
        [] { return std::optional<IceCandidatePairInfo>{}; },
        [&](std::string_view, std::string_view) { ++terminal_calls; },
        [&] { ++refresh_calls; },
        [&](std::string_view, bool terminal, std::string_view) {
            ++report_calls;
            EXPECT_FALSE(terminal);
        },
        [&](NimRTCEngine::CallStateReport report) {
            ++call_state_calls;
            EXPECT_EQ(report.state, NimRTCEngine::CallState::kReconnecting);
        });

    EXPECT_EQ(ice.restart_calls, 1);
    EXPECT_EQ(refresh_calls, 1);       // N7: the provider is re-consulted
    EXPECT_EQ(report_calls, 1);
    EXPECT_EQ(terminal_calls, 0);
    EXPECT_EQ(call_state_calls, 1);    // D7: the call entered reconnecting
    EXPECT_EQ(state.ice_recovery.restarts_used(now_us), 1u);
    EXPECT_EQ(state.ice_recovery.remaining_budget(now_us), 4u);
}

TEST(TransportManagerIce, ExecuteIceRecoveryRestartReportsTerminalWhenBudgetSpent) {
    IceHarness h;
    ScriptedIce ice;
    SessionState state;
    bool terminal_reported = false;
    std::string terminal_reason;
    int report_calls = 0;
    const std::int64_t now_us = 123456789;

    auto execute = [&] {
        h.transport.execute_ice_recovery_restart(
            state, &ice, now_us,
            [] { return std::optional<IceCandidatePairInfo>{}; },
            [&](std::string_view, std::string_view reason) {
                terminal_reported = true;
                terminal_reason = std::string(reason);
            },
            [] {},
            [&](std::string_view, bool, std::string_view) { ++report_calls; },
            [](NimRTCEngine::CallStateReport) {});
    };

    for (int i = 0; i < 5; ++i) execute();
    EXPECT_EQ(ice.restart_calls, 5);
    EXPECT_EQ(report_calls, 5);
    EXPECT_FALSE(terminal_reported);

    // The sixth attempt hits the sliding budget: terminal, no restart.
    execute();
    EXPECT_TRUE(terminal_reported);
    EXPECT_EQ(terminal_reason, "budget-exhausted");
    EXPECT_EQ(ice.restart_calls, 5);
    EXPECT_TRUE(state.ice_recovery.terminal());
    EXPECT_EQ(state.ice_recovery.remaining_budget(now_us), 0u);
}

TEST(TransportManagerIce, IceRecoveryActiveTracksGraceAndBackoff) {
    IceHarness h;
    SessionState state;
    EXPECT_FALSE(h.transport.ice_recovery_active(state));

    const std::int64_t now_us = 1000;
    state.ice_recovery.note_disconnected(now_us);
    EXPECT_TRUE(h.transport.ice_recovery_active(state));  // grace

    state.ice_recovery.note_grace_expired(now_us + 5'000'000);
    EXPECT_TRUE(h.transport.ice_recovery_active(state));  // backoff

    state.ice_recovery.note_up(now_us + 5'000'001);
    EXPECT_FALSE(h.transport.ice_recovery_active(state));
}

TEST(TransportManagerIce, PollCallStateIgnoresNullIce) {
    IceHarness h;
    SessionState state;
    int calls = 0;

    h.transport.poll_call_state(state, nullptr, [] { return std::string{}; },
                                [&](NimRTCEngine::CallStateReport) { ++calls; });

    EXPECT_EQ(calls, 0);
}

TEST(TransportManagerIce, PollCallStateFirstObservationReportsConnecting) {
    IceHarness h;
    ScriptedIce ice;
    SessionState state;
    int calls = 0;
    NimRTCEngine::CallStateReport last;

    ice.state_val = plugins::IceState::Connected;
    h.transport.poll_call_state(
        state, &ice, [] { return std::string{}; },
        [&](NimRTCEngine::CallStateReport report) {
            ++calls;
            last = report;
        });

    EXPECT_EQ(calls, 1);
    EXPECT_EQ(last.state, NimRTCEngine::CallState::kConnecting);
}

TEST(TransportManagerIce, PollCallStateReportsConnectedThenFailedOnce) {
    IceHarness h;
    ScriptedIce ice;
    SessionState state;
    std::vector<NimRTCEngine::CallStateReport> reports;

    auto fire = [&](NimRTCEngine::CallStateReport report) {
        reports.push_back(report);
    };
    auto poll = [&] {
        h.transport.poll_call_state(state, &ice,
                                    [] { return std::string{"checks-failed"}; },
                                    fire);
    };

    ice.state_val = plugins::IceState::Connected;
    poll();
    ice.state_val = plugins::IceState::Connected;
    poll();
    ice.state_val = plugins::IceState::Failed;
    poll();
    ice.state_val = plugins::IceState::Failed;  // kFailed is absorbing
    poll();

    ASSERT_EQ(reports.size(), 3u);
    EXPECT_EQ(reports[0].state, NimRTCEngine::CallState::kConnecting);
    EXPECT_EQ(reports[1].state, NimRTCEngine::CallState::kConnected);
    EXPECT_EQ(reports[2].state, NimRTCEngine::CallState::kFailed);
    EXPECT_EQ(reports[2].failure, NimRTCEngine::CallFailure::kIceFailed);
    EXPECT_EQ(reports[2].failure_reason, "checks-failed");
}

TEST(TransportManagerIce, PollCallStateAbsorbsIceDownDuringRecovery) {
    IceHarness h;
    ScriptedIce ice;
    SessionState state;
    std::vector<NimRTCEngine::CallStateReport> reports;

    auto fire = [&](NimRTCEngine::CallStateReport report) {
        reports.push_back(report);
    };
    auto poll = [&] {
        h.transport.poll_call_state(state, &ice, [] { return std::string{}; },
                                    fire);
    };

    // Build the machine to kConnected (two observations).
    ice.state_val = plugins::IceState::Connected;
    poll();
    poll();
    ASSERT_EQ(reports.size(), 2u);
    EXPECT_EQ(reports[1].state, NimRTCEngine::CallState::kConnected);

    // The N3 machine is mid-recovery (grace): the ICE-down observation is
    // absorbed into the ongoing reconnecting episode — no kConnecting echo.
    const std::int64_t now_us = 1000;
    state.ice_recovery.note_disconnected(now_us);
    ASSERT_TRUE(h.transport.ice_recovery_active(state));
    ice.state_val = plugins::IceState::Disconnected;
    poll();
    EXPECT_EQ(reports.size(), 2u);
}

TEST(TransportManagerIce, BuildIceRecoveryReportFillsFieldsAndPathContext) {
    IceHarness h;
    SessionState state;

    IceCandidatePairInfo before;
    before.local.address = "192.168.1.5";
    before.local.port = 5000;
    before.remote.address = "203.0.113.9";
    before.remote.port = 9000;
    state.path_change.note_before(before);

    IceCandidatePairInfo after = before;
    after.remote.port = 9001;

    NimRTCEngine::IceRecoveryReport report;
    h.transport.build_ice_recovery_report(
        state, "local-address-changed", false, "", report,
        [&] { return std::optional<IceCandidatePairInfo>{after}; });

    EXPECT_EQ(report.reason, "local-address-changed");
    EXPECT_EQ(report.restart_count, 0u);
    EXPECT_EQ(report.remaining_budget, 5u);
    EXPECT_FALSE(report.terminal);
    ASSERT_TRUE(report.old_pair.has_value());
    EXPECT_EQ(report.old_pair->remote.port, 9000);
    ASSERT_TRUE(report.new_pair.has_value());
    EXPECT_EQ(report.new_pair->remote.port, 9001);
    EXPECT_EQ(state.last_path_change_reason, "local-address-changed");
    EXPECT_TRUE(state.last_path_change_new_pair.has_value());
}

TEST(TransportManagerIce, BuildIceRecoveryReportRefinesReasonToRelayFallback) {
    IceHarness h;
    SessionState state;

    IceCandidatePairInfo before;
    before.remote.type = "host";
    before.remote.address = "203.0.113.9";
    state.path_change.note_before(before);

    IceCandidatePairInfo after = before;
    after.remote.type = "relay";  // the relay bit flipped

    NimRTCEngine::IceRecoveryReport report;
    h.transport.build_ice_recovery_report(
        state, "ice-failed", false, "", report,
        [&] { return std::optional<IceCandidatePairInfo>{after}; });

    EXPECT_EQ(report.reason, "relay-fallback");
}

TEST(TransportManagerIce, BeginTerminalEpisodeFiresOncePerEpisode) {
    IceHarness h;
    SessionState state;

    EXPECT_TRUE(h.transport.begin_terminal_episode(state, "budget-exhausted"));
    EXPECT_TRUE(state.ice_recovery_terminal_reported);
    EXPECT_FALSE(h.transport.begin_terminal_episode(state, "budget-exhausted"));
}

TEST(TransportManagerIce, TryFailCallStateFailsOnceThenAbsorbs) {
    IceHarness h;
    SessionState state;
    NimRTCEngine::CallStateReport report;

    EXPECT_TRUE(h.transport.try_fail_call_state(
        state, NimRTCEngine::CallFailure::kDtlsFailed, "dtls-handshake-failed",
        report));
    EXPECT_EQ(report.state, NimRTCEngine::CallState::kFailed);
    EXPECT_EQ(report.failure, NimRTCEngine::CallFailure::kDtlsFailed);
    EXPECT_EQ(report.failure_reason, "dtls-handshake-failed");

    // kFailed is absorbing: a repeat failure reports nothing.
    report = NimRTCEngine::CallStateReport{};
    EXPECT_FALSE(h.transport.try_fail_call_state(
        state, NimRTCEngine::CallFailure::kMediaFailed, "codec-error", report));
    EXPECT_EQ(report.failure, NimRTCEngine::CallFailure::kNone);
}

TEST(TransportManagerIce, AttachCallStateContextCarriesN3AndN8Details) {
    IceHarness h;
    SessionState state;

    IceCandidatePairInfo before;
    before.remote.address = "203.0.113.9";
    state.path_change.note_before(before);
    state.last_path_change_reason = "local-address-changed";
    state.last_path_change_new_pair = before;

    NimRTCEngine::CallStateReport report;
    h.transport.attach_call_state_context(state, report);

    // Fresh N3 machine: nothing reconnecting, no budget spent.
    EXPECT_EQ(report.restart_count, 0u);
    EXPECT_EQ(report.remaining_budget, 5u);
    EXPECT_FALSE(report.terminal);
    // The N8 detail of the last path change rides along.
    EXPECT_EQ(report.path_change_reason, "local-address-changed");
    ASSERT_TRUE(report.old_pair.has_value());
    EXPECT_EQ(report.old_pair->remote.address, "203.0.113.9");
    ASSERT_TRUE(report.new_pair.has_value());
}

TEST(TransportManagerIce, OnTransportRecvDropsWhenClosed) {
    IceHarness h;
    ScriptedIce ice;
    SessionState state;
    std::shared_ptr<plugins::IVideoEncoder> video_encoder;
    const auto pkt = make_rtp_packet();
    int rtcp_calls = 0, rtp_calls = 0, ctl_calls = 0;

    h.transport.on_transport_recv(
        state, &ice, plugins::BufferView(pkt.data(), pkt.size()),
        [] { return false; }, [] { return false; }, video_encoder, false,
        [&](plugins::BufferView) { ++rtcp_calls; },
        [&](const rtp::PacketView&) { ++rtp_calls; },
        [](NimRTCEngine::CallFailure, std::string_view) {},
        [&](std::span<const std::uint8_t>) { ++ctl_calls; });

    EXPECT_EQ(rtcp_calls, 0);
    EXPECT_EQ(rtp_calls, 0);
    EXPECT_EQ(ctl_calls, 0);
}

TEST(TransportManagerIce, OnTransportRecvDemuxesRtcpAndRtp) {
    IceHarness h;
    ScriptedIce ice;
    SessionState state;
    std::shared_ptr<plugins::IVideoEncoder> video_encoder;
    int rtcp_calls = 0, rtp_calls = 0;

    auto recv = [&](const std::vector<std::uint8_t>& pkt) {
        h.transport.on_transport_recv(
            state, &ice, plugins::BufferView(pkt.data(), pkt.size()),
            [] { return true; }, [] { return true; }, video_encoder, true,
            [&](plugins::BufferView) { ++rtcp_calls; },
            [&](const rtp::PacketView&) { ++rtp_calls; },
            [](NimRTCEngine::CallFailure, std::string_view) {},
            [](std::span<const std::uint8_t>) {});
    };

    recv(make_rtcp_packet());
    EXPECT_EQ(rtcp_calls, 1);
    EXPECT_EQ(rtp_calls, 0);

    recv(make_rtp_packet());
    EXPECT_EQ(rtcp_calls, 1);
    EXPECT_EQ(rtp_calls, 1);
}

TEST(TransportManagerIce, OnTransportRecvDropsDtlsWhenSessionExpired) {
    IceHarness h;
    ScriptedIce ice;
    SessionState state;
    std::shared_ptr<plugins::IVideoEncoder> video_encoder;
    h.dtls_w.reset();  // engine closed — the weak_ptr is expired
    const std::vector<std::uint8_t> pkt = {22, 1, 2, 3, 4, 5};
    int rtp_calls = 0;

    h.transport.on_transport_recv(
        state, &ice, plugins::BufferView(pkt.data(), pkt.size()),
        [] { return true; }, [] { return true; }, video_encoder, true,
        [](plugins::BufferView) {},
        [&](const rtp::PacketView&) { ++rtp_calls; },
        [](NimRTCEngine::CallFailure, std::string_view) {},
        [](std::span<const std::uint8_t>) {});

    EXPECT_EQ(rtp_calls, 0);
    EXPECT_EQ(h.dtls->feed_inbound_calls, 0);
}

TEST(TransportManagerIce, OnTransportRecvFeedsDtlsAndDrainsWhenConnected) {
    IceHarness h;
    ScriptedIce ice;
    SessionState state;
    std::shared_ptr<plugins::IVideoEncoder> video_encoder;
    const std::vector<std::uint8_t> pkt = {22, 1, 2, 3, 4, 5};
    int ctl_calls = 0;

    h.transport.on_transport_recv(
        state, &ice, plugins::BufferView(pkt.data(), pkt.size()),
        [] { return true; }, [] { return true; }, video_encoder, true,
        [](plugins::BufferView) {},
        [](const rtp::PacketView&) {},
        [](NimRTCEngine::CallFailure, std::string_view) {},
        [&](std::span<const std::uint8_t>) { ++ctl_calls; });

    EXPECT_EQ(h.dtls->feed_inbound_calls, 1);
    // drain_dtls ran (ICE connected): the retransmit pump was driven and the
    // Connected transition was traced into the security state.
    EXPECT_EQ(h.dtls->tick_calls, 1);
    EXPECT_EQ(h.security.last_dtls_state, nimrtc::dtls::DtlsState::Connected);
    // No SRTP context injected: the install path short-circuits.
    EXPECT_FALSE(h.security.srtp_installed);
    EXPECT_EQ(ctl_calls, 0);
}

TEST(TransportManagerIce, OnTransportRecvProcessesChangeCipherSpec) {
    IceHarness h;
    ScriptedIce ice;
    SessionState state;
    std::shared_ptr<plugins::IVideoEncoder> video_encoder;
    const std::vector<std::uint8_t> pkt = {20, 1, 2, 3};

    h.transport.on_transport_recv(
        state, &ice, plugins::BufferView(pkt.data(), pkt.size()),
        [] { return true; }, [] { return false; }, video_encoder, true,
        [](plugins::BufferView) {},
        [](const rtp::PacketView&) {},
        [](NimRTCEngine::CallFailure, std::string_view) {},
        [](std::span<const std::uint8_t>) {});

    EXPECT_EQ(h.dtls->feed_inbound_calls, 1);
    // ICE not connected: the outbound pump stays gated.
    EXPECT_EQ(h.dtls->tick_calls, 0);
}

TEST(TransportManagerIce, DispatchMediaInboundRoutesRtcpRtpAndIgnoresGarbage) {
    IceHarness h;
    int rtcp_calls = 0, rtp_calls = 0;

    auto dispatch = [&](plugins::BufferView view) {
        h.transport.dispatch_media_inbound(
            view, false,
            [&](plugins::BufferView) { ++rtcp_calls; },
            [&](const rtp::PacketView&) { ++rtp_calls; });
    };

    dispatch(plugins::BufferView{});
    const auto rtcp = make_rtcp_packet();
    dispatch(plugins::BufferView(rtcp.data(), rtcp.size()));
    const auto rtp = make_rtp_packet();
    dispatch(plugins::BufferView(rtp.data(), rtp.size()));
    const std::vector<std::uint8_t> garbage = {0x00};
    dispatch(plugins::BufferView(garbage.data(), garbage.size()));

    EXPECT_EQ(rtcp_calls, 1);
    EXPECT_EQ(rtp_calls, 1);
}

TEST(TransportManagerIce, FeedMediaInboundRoutesAndGuards) {
    IceHarness h;
    int rtcp_calls = 0, rtp_calls = 0;

    auto feed = [&](const std::uint8_t* pkt, std::size_t len, bool is_open) {
        h.transport.feed_media_inbound(
            pkt, len, [is_open] { return is_open; },
            [&](plugins::BufferView) { ++rtcp_calls; },
            [&](const rtp::PacketView&) { ++rtp_calls; });
    };

    // Null packet / zero length: no hooks.
    feed(nullptr, 0, true);
    EXPECT_EQ(rtcp_calls, 0);
    EXPECT_EQ(rtp_calls, 0);

    // Closed: no hooks.
    const auto rtp = make_rtp_packet();
    feed(rtp.data(), rtp.size(), false);
    EXPECT_EQ(rtcp_calls, 0);
    EXPECT_EQ(rtp_calls, 0);

    // RTCP then RTP route to their handlers.
    const auto rtcp_pkt = make_rtcp_packet();
    feed(rtcp_pkt.data(), rtcp_pkt.size(), true);
    feed(rtp.data(), rtp.size(), true);
    EXPECT_EQ(rtcp_calls, 1);
    EXPECT_EQ(rtp_calls, 1);
}

TEST(TransportManagerDtlsSrtp, DrainDtlsReturnsZeroWithoutSession) {
    IceHarness h;
    ScriptedIce ice;
    SessionState state;
    std::shared_ptr<plugins::IVideoEncoder> video_encoder;
    int fail_calls = 0;

    h.dtls_w.reset();
    const int sent = h.transport.drain_dtls(
        state, &ice, video_encoder, true,
        [&](NimRTCEngine::CallFailure, std::string_view) { ++fail_calls; },
        [](std::span<const std::uint8_t>) {});

    EXPECT_EQ(sent, 0);
    EXPECT_EQ(fail_calls, 0);
    EXPECT_EQ(h.dtls->tick_calls, 0);
}

TEST(TransportManagerDtlsSrtp, DrainDtlsSendsOutboundRecordsAndAppData) {
    IceHarness h;
    ScriptedIce ice;
    SessionState state;
    std::shared_ptr<plugins::IVideoEncoder> video_encoder;

    nimrtc::dtls::DtlsRecord rec1;
    rec1.bytes = {1, 2, 3};
    nimrtc::dtls::DtlsRecord rec2;
    rec2.bytes = {4, 5};
    h.dtls->outbound = {rec1, rec2};
    h.dtls->app_data = {{9, 9, 9}};
    int ctl_calls = 0;
    // The control callback's span points into the DTLS session's app-data
    // buffer, which `drain_dtls()` owns for the duration of the call only.
    // Holding the span past the call reads freed memory -- the Linux legs
    // caught it as a garbage first byte (2026-11-30).  Copy the bytes.
    std::vector<std::uint8_t> ctl_bytes;

    const int sent = h.transport.drain_dtls(
        state, &ice, video_encoder, true,
        [](NimRTCEngine::CallFailure, std::string_view) {},
        [&](std::span<const std::uint8_t> bytes) {
            ++ctl_calls;
            ctl_bytes.assign(bytes.begin(), bytes.end());
        });

    EXPECT_EQ(sent, 2);
    EXPECT_EQ(ice.send_calls, 2);
    EXPECT_EQ(ctl_calls, 1);
    ASSERT_EQ(ctl_bytes.size(), 3u);
    EXPECT_EQ(ctl_bytes[0], 9);
    // The Connected transition is traced once; the SRTP install short-circuits
    // with no context injected.
    EXPECT_EQ(h.security.last_dtls_state, nimrtc::dtls::DtlsState::Connected);
    EXPECT_FALSE(h.security.srtp_installed);
}

TEST(TransportManagerDtlsSrtp, DrainDtlsReportsFailureWhenDtlsFails) {
    IceHarness h;
    ScriptedIce ice;
    SessionState state;
    std::shared_ptr<plugins::IVideoEncoder> video_encoder;
    h.dtls->state_val = nimrtc::dtls::DtlsState::Failed;
    NimRTCEngine::CallFailure last_failure = NimRTCEngine::CallFailure::kNone;
    std::string last_reason;

    const int sent = h.transport.drain_dtls(
        state, &ice, video_encoder, true,
        [&](NimRTCEngine::CallFailure failure, std::string_view reason) {
            last_failure = failure;
            last_reason = std::string(reason);
        },
        [](std::span<const std::uint8_t>) {});

    EXPECT_EQ(sent, 0);
    EXPECT_EQ(last_failure, NimRTCEngine::CallFailure::kDtlsFailed);
    EXPECT_EQ(last_reason, "dtls-handshake-failed");
}

TEST(TransportManagerDtlsSrtp, MaybeInstallSrtpKeysSkipsWithoutSessionOrKeys) {
    IceHarness h;
    SessionState state;
    std::shared_ptr<plugins::IVideoEncoder> video_codec;

    // No DTLS session at all.
    h.dtls_w.reset();
    h.transport.maybe_install_srtp_keys(state, video_codec, true);
    EXPECT_FALSE(h.security.srtp_installed);

    // DTLS present but not Connected.
    h.dtls_w = h.dtls;
    h.dtls->state_val = nimrtc::dtls::DtlsState::HelloSent;
    h.transport.maybe_install_srtp_keys(state, video_codec, true);
    EXPECT_FALSE(h.security.srtp_installed);

    // Connected but no SRTP context injected.
    h.dtls->state_val = nimrtc::dtls::DtlsState::Connected;
    h.dtls->keying_material = make_keying_material();
    h.transport.maybe_install_srtp_keys(state, video_codec, true);
    EXPECT_FALSE(h.security.srtp_installed);
}

TEST(TransportManagerDtlsSrtp, MaybeInstallSrtpKeysInstallsKeysWhenConnected) {
    nimrtc::srtp::register_default_plugins();
    IceHarness h;
    SessionState state;
    std::shared_ptr<plugins::IVideoEncoder> video_codec;
    h.srtp = std::make_unique<nimrtc::srtp::SrtpContext>();
    h.dtls->state_val = nimrtc::dtls::DtlsState::Connected;
    h.dtls->keying_material = make_keying_material();
    state.dtls_is_client = true;

    h.transport.maybe_install_srtp_keys(state, video_codec, true);

    EXPECT_TRUE(h.security.srtp_installed);
    // The RFC 5764 halves: the peer's keys make the inbound session, our own
    // the outbound one.
    EXPECT_NE(h.srtp->get_session(0, /*outgoing=*/false), nullptr);
    EXPECT_NE(h.srtp->get_session(0, /*outgoing=*/true), nullptr);
}

TEST(TransportManagerDtlsSrtp, FeedSrtpInboundRejectsInvalidArgs) {
    IceHarness h;
    const std::uint8_t byte = 0x80;

    EXPECT_EQ(h.transport.feed_srtp_inbound(nullptr, 0),
              core::kEngineInvalidParam);
    EXPECT_EQ(h.transport.feed_srtp_inbound(&byte, 0),
              core::kEngineInvalidParam);
    // No SRTP context injected.
    EXPECT_EQ(h.transport.feed_srtp_inbound(&byte, 1),
              core::kEngineInvalidParam);
}

TEST(TransportManagerDtlsSrtp, FeedSrtpInboundReturnsZeroWithoutInboundSession) {
    nimrtc::srtp::register_default_plugins();
    IceHarness h;
    h.srtp = std::make_unique<nimrtc::srtp::SrtpContext>();
    const auto pkt = make_rtp_packet();

    // No remote keys derived yet: get_session(0, inbound) has nothing to
    // create — the method reports "no session" as 0.
    EXPECT_EQ(h.transport.feed_srtp_inbound(pkt.data(), pkt.size()), 0u);
}

TEST(TransportManagerDtlsSrtp, FeedSrtpInboundReportsDecryptionFailure) {
    nimrtc::srtp::register_default_plugins();
    IceHarness h;
    h.srtp = std::make_unique<nimrtc::srtp::SrtpContext>();
    const std::uint8_t key[16] = {1,  2,  3,  4,  5,  6,  7,  8,
                                  9,  10, 11, 12, 13, 14, 15, 16};
    const std::uint8_t salt[14] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14};
    h.srtp->derive_keys_for_remote(key, salt,
                                   nimrtc::srtp::CryptoSuite::Aes128CmSha1_80);
    ASSERT_NE(h.srtp->get_session(0, /*outgoing=*/false), nullptr);

    // A plain RTP packet carries no SRTP auth tag: unprotect fails and the
    // moved method reports the 0xDEAD decryption sentinel.
    const auto pkt = make_rtp_packet();
    EXPECT_EQ(h.transport.feed_srtp_inbound(pkt.data(), pkt.size()), 0xDEADu);
}

// ---------------------------------------------------------------------------
// v1-gm-srtp-profile (A8b): the profile the handshake negotiated.
//
// The slice's hard requirement is that **the engine's choice and the
// handshake's choice are the same profile**.  Two independent assertions
// ("the engine thinks X" and "the DTLS thinks Y") would NOT prove that —
// they would happily both pass while X != Y.  These tests therefore
// assert the *relationship*: the engine installs the keys only when the
// negotiated profile equals the one it resolved.
// ---------------------------------------------------------------------------

TEST(TransportManagerSrtpProfile,
     TheNegotiatedProfileMustEqualTheEngineResolvedOne) {
    // The DTLS backend reports the profile it actually negotiated
    // (`SrtpKeyingMaterial::profile`).  When it disagrees with the
    // engine's own resolution, the two sides would protect the media
    // differently -- undecryptable traffic with no diagnosable cause.
    // The engine must refuse to install the keys.
    nimrtc::srtp::register_default_plugins();
    IceHarness h;
    SessionState state;
    std::shared_ptr<plugins::IVideoEncoder> video_codec;

    h.srtp = std::make_unique<nimrtc::srtp::SrtpContext>();
    h.dtls->state_val = nimrtc::dtls::DtlsState::Connected;

    // The engine resolved AES-128-CM (the default)...
    state.resolved_srtp_profile = nimrtc::dtls::SrtpProfile::Aes128CmSha1_80;
    state.resolved_srtp_suite   = nimrtc::srtp::CryptoSuite::Aes128CmSha1_80;
    // ...but the handshake came back with AES-GCM.
    auto km = make_keying_material();
    km.profile = nimrtc::dtls::SrtpProfile::Aes128Gcm;
    h.dtls->keying_material = km;

    h.transport.maybe_install_srtp_keys(state, video_codec, true);

    EXPECT_FALSE(h.security.srtp_installed)
        << "the keys must NOT be installed when the negotiated profile "
           "disagrees with the engine's resolution";
    EXPECT_EQ(h.srtp->get_session(0, /*outgoing=*/false), nullptr);
    EXPECT_EQ(h.srtp->get_session(0, /*outgoing=*/true), nullptr);
}

TEST(TransportManagerSrtpProfile,
     TheNegotiatedProfileMatchingTheResolvedOneInstallsTheKeys) {
    // The positive half of the same relation: when the two agree, the
    // keys ARE installed -- otherwise the check above would be satisfied
    // by a function that never installs anything.
    nimrtc::srtp::register_default_plugins();
    IceHarness h;
    SessionState state;
    std::shared_ptr<plugins::IVideoEncoder> video_codec;

    h.srtp = std::make_unique<nimrtc::srtp::SrtpContext>();
    h.dtls->state_val = nimrtc::dtls::DtlsState::Connected;

    state.resolved_srtp_profile = nimrtc::dtls::SrtpProfile::Aes128CmSha1_80;
    state.resolved_srtp_suite   = nimrtc::srtp::CryptoSuite::Aes128CmSha1_80;
    state.dtls_is_client = true;

    auto km = make_keying_material();
    km.profile = nimrtc::dtls::SrtpProfile::Aes128CmSha1_80;
    h.dtls->keying_material = km;

    h.transport.maybe_install_srtp_keys(state, video_codec, true);

    EXPECT_TRUE(h.security.srtp_installed);
    EXPECT_NE(h.srtp->get_session(0, /*outgoing=*/false), nullptr);
    EXPECT_NE(h.srtp->get_session(0, /*outgoing=*/true), nullptr);
}

TEST(TransportManagerSrtpProfile, TheAeadSaltIsCutToTwelveBytes) {
    // The `SrtpKeyingMaterial` salt arrays are sized for the LONGEST
    // master salt (14 bytes, the AES-CM profiles).  An AEAD profile's
    // salt is 12 bytes (RFC 7714 Table 2), so the engine must **cut**
    // the span -- handing all 14 bytes to an AEAD backend would derive
    // the wrong session salt, and the two peers would disagree.
    //
    // The observation point is the SRTP backend seam: a recording
    // backend captures the exact salt span the engine handed it, so the
    // test sees the engine's own arithmetic rather than a
    // re-derivation of it.
    nimrtc::srtp::register_default_plugins();
    ensure_recording_srtp_backend_registered();

    IceHarness h;
    SessionState state;
    std::shared_ptr<plugins::IVideoEncoder> video_codec;

    h.srtp = std::make_unique<nimrtc::srtp::SrtpContext>(
        "recording-srtp");
    h.dtls->state_val = nimrtc::dtls::DtlsState::Connected;
    state.dtls_is_client = true;

    // An AEAD profile: 12-byte salt.
    state.resolved_srtp_profile = nimrtc::dtls::SrtpProfile::Aes128Gcm;
    state.resolved_srtp_suite   = nimrtc::srtp::CryptoSuite::Aes128Gcm_128;

    auto km = make_keying_material();
    km.profile = nimrtc::dtls::SrtpProfile::Aes128Gcm;
    km.master_salt_len = 12;
    // The last two bytes of the array are the padding the engine must
    // NOT pass on -- they are distinguishable from the rest of the
    // pattern, so a leak would show up in the recorded salt.
    km.client_master_salt[12] = 0xEE;
    km.client_master_salt[13] = 0xFF;
    h.dtls->keying_material = km;

    reset_recording_srtp_backend();
    h.transport.maybe_install_srtp_keys(state, video_codec, true);

    EXPECT_TRUE(h.security.srtp_installed);

    // The engine is the DTLS client, so the OUTBOUND half is the
    // client's -- that is where our own salt goes.
    //
    // Creating the session is what makes the SRTP layer hand the
    // master key / salt to the crypto backend; until then the context
    // only holds them.
    ASSERT_NE(h.srtp->get_session(0, /*outgoing=*/true), nullptr);
    ASSERT_TRUE(recording_srtp_backend().outbound_salt.has_value());
    EXPECT_EQ(recording_srtp_backend().outbound_salt->size(), 12u)
        << "the engine must cut the salt to the profile's length "
           "(12 bytes for an AEAD profile), not pass all 14";
    // The padding bytes must not have reached the backend.
    for (std::size_t i = 0; i < 12; ++i) {
        EXPECT_NE(recording_srtp_backend().outbound_salt->at(i), 0xEE);
    }
}

TEST(TransportManagerSrtpProfile, TheAesCmSaltKeepsItsFourteenBytes) {
    // The complement of the AEAD case: the AES-CM profiles really do
    // use a 14-byte master salt, so the cut must not shorten them.
    nimrtc::srtp::register_default_plugins();
    ensure_recording_srtp_backend_registered();

    IceHarness h;
    SessionState state;
    std::shared_ptr<plugins::IVideoEncoder> video_codec;

    h.srtp = std::make_unique<nimrtc::srtp::SrtpContext>(
        "recording-srtp");
    h.dtls->state_val = nimrtc::dtls::DtlsState::Connected;
    state.dtls_is_client = true;

    state.resolved_srtp_profile = nimrtc::dtls::SrtpProfile::Aes128CmSha1_80;
    state.resolved_srtp_suite   = nimrtc::srtp::CryptoSuite::Aes128CmSha1_80;

    auto km = make_keying_material();
    km.profile = nimrtc::dtls::SrtpProfile::Aes128CmSha1_80;
    km.master_salt_len = 14;
    h.dtls->keying_material = km;

    reset_recording_srtp_backend();
    h.transport.maybe_install_srtp_keys(state, video_codec, true);

    EXPECT_TRUE(h.security.srtp_installed);
    ASSERT_NE(h.srtp->get_session(0, /*outgoing=*/true), nullptr);
    ASSERT_TRUE(recording_srtp_backend().outbound_salt.has_value());
    EXPECT_EQ(recording_srtp_backend().outbound_salt->size(), 14u)
        << "the AES-CM profiles keep their full 14-byte master salt";
}

TEST(TransportManagerSrtpProfile, AZeroLengthSaltRefusesToInstallTheKeys) {
    // A backend that reports a zero-length master salt is broken; the
    // engine must refuse rather than install keys derived from nothing.
    nimrtc::srtp::register_default_plugins();
    IceHarness h;
    SessionState state;
    std::shared_ptr<plugins::IVideoEncoder> video_codec;

    h.srtp = std::make_unique<nimrtc::srtp::SrtpContext>();
    h.dtls->state_val = nimrtc::dtls::DtlsState::Connected;
    state.dtls_is_client = true;

    auto km = make_keying_material();
    km.master_salt_len = 0;
    h.dtls->keying_material = km;

    h.transport.maybe_install_srtp_keys(state, video_codec, true);

    EXPECT_FALSE(h.security.srtp_installed);
}

}  // namespace
}  // namespace nimrtc::engine::detail
