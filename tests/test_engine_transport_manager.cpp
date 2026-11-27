/**
 * @file tests/test_engine_transport_manager.cpp
 * @brief A4a (v1-transport-manager-scaffold) — the `detail::TransportManager`
 *        collaborator skeleton.
 *
 * This slice ships the *shell*: the class is declared, every method is an
 * empty implementation, and nothing is wired into the engine yet.  The
 * tests therefore verify the two things a skeleton can be tested for:
 *
 *   - the object constructs and every public method is callable without
 *     crashing (spec acceptance §二.8) — the surface A4b
 *     (v1-transport-manager-wireup) will fill in;
 *   - the header honours the discipline the spec pins (§一): it never
 *     names a concrete backend type in code, never includes
 *     `engine_impl.hpp`, and never reaches into the engine's `Impl`.
 *
 * The concrete behaviour (BWE / pacing, DTLS, SRTP, ICE recovery) is A4b's
 * write-set; there is intentionally nothing behavioural to assert here.
 */
#include <fstream>
#include <sstream>
#include <string>

#include <gtest/gtest.h>

#include "transport_manager.hpp"

namespace nimrtc::engine::detail {
namespace {

// The concrete backend names the header must never name *in code*.  A
// doc-comment mention (the header's own "Contains **no** `ice::IceTransport`
// ..." note) is not a naming, so the checks below run against a
// comment/string-stripped copy of the text.
constexpr const char* kForbiddenBackendTypes[] = {
    "ice::IceTransport", "DtlsSessionWolfSSL", "DtlsSession",
    "SrtpContext", "libsrtp",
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

TEST(TransportManagerScaffold, ConstructsAndEveryPublicMethodIsCallable) {
    TransportManager transport;
    SessionState state;

    transport.init_bwe_scheduler();
    transport.feed_bwe_from_net_feedback();
    transport.shutdown_bwe_scheduler();

    transport.init_transport_strategy(state);
    transport.init_transport_session(state);

    transport.init_dtls_handshake(state);

    transport.drain_dtls(state);
    transport.maybe_install_srtp_keys(state);

    transport.update_ice_send_gate(state);
    transport.poll_ice_recovery(state);

    transport.on_transport_recv(state);
}

TEST(TransportManagerScaffold, HeaderNamesNoConcreteBackendTypeInCode) {
    const std::string code = sanitize(read_transport_manager_hpp());
    for (const char* type : kForbiddenBackendTypes) {
        EXPECT_EQ(code.find(type), std::string::npos)
            << type << " must not appear in transport_manager.hpp code";
    }
}

TEST(TransportManagerScaffold, HeaderNeverIncludesEngineImplNorNamesItsImpl) {
    const std::string code = sanitize(read_transport_manager_hpp());
    EXPECT_EQ(code.find("#include \"engine_impl.hpp\""), std::string::npos)
        << "transport_manager.hpp must not include the engine impl header";
    EXPECT_EQ(code.find("NimRTCEngine::Impl"), std::string::npos)
        << "transport_manager.hpp must not name NimRTCEngine::Impl";
    EXPECT_EQ(code.find("impl_->"), std::string::npos)
        << "transport_manager.hpp must not reach into impl_";
}

}  // namespace
}  // namespace nimrtc::engine::detail
