/**
 * @file test_web_transport_wasm_session.cpp
 * @brief Unit tests for the browser WebTransport adapter's portable half.
 *
 * The JS bridge itself only runs in a browser, so it is exercised by the
 * wasm smoke, not here.  What is tested on every host:
 *
 *  - url construction (explicit url wins; otherwise https://host:port),
 *  - factory id / display name,
 *  - a session created off the web reports kFailed with an honest message
 *    and every operation returns the documented "not ready" status,
 *  - datagram subscription bookkeeping (multicast add / remove).
 */

#include <gtest/gtest.h>

#include <nimrtc/web_transport/web_transport_wasm_session.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace nimrtc::web_transport {
namespace {

TEST(WebTransportWasmUrl, ExplicitUrlWins) {
    WebTransportConfig cfg;
    cfg.url = "https://example.com:4433/wt";
    cfg.peer_hostname = "ignored";
    cfg.peer_port = 1;
    EXPECT_EQ(WebTransportBrowserSession::url_for(cfg),
              "https://example.com:4433/wt");
}

TEST(WebTransportWasmUrl, DerivedFromHostAndPort) {
    WebTransportConfig cfg;
    cfg.peer_hostname = "127.0.0.1";
    cfg.peer_port = 4443;
    EXPECT_EQ(WebTransportBrowserSession::url_for(cfg), "https://127.0.0.1:4443");
}

TEST(WebTransportWasmUrl, EmptyHostMeansLocalhost) {
    WebTransportConfig cfg;
    cfg.peer_port = 443;
    EXPECT_EQ(WebTransportBrowserSession::url_for(cfg), "https://localhost:443");
}

TEST(WebTransportWasmFactory, IdAndDisplayName) {
    WebTransportBrowserSessionFactory f;
    EXPECT_EQ(f.id(), "browser");
    EXPECT_FALSE(f.display_name().empty());
}

#ifndef __EMSCRIPTEN__
TEST(WebTransportWasmSession, HonestFailureOffTheWeb) {
    WebTransportConfig cfg;
    cfg.url = "https://localhost:4433";
    auto s = WebTransportBrowserSessionFactory{}.create(cfg);
    ASSERT_NE(s, nullptr);
    EXPECT_EQ(s->state(), WebTransportState::kFailed);
    EXPECT_EQ(s->send_datagram(std::span<const std::uint8_t>()),
              plugins::kOk);  // empty span is a no-op even when failed
    const std::uint8_t one = 1;
    EXPECT_EQ(s->send_datagram(std::span<const std::uint8_t>(&one, 1)),
              plugins::kErrNotReady);
    // Streams cannot be opened before the session is connected, so the
    // failure mode is a null pointer, not a half-built wrapper.
    EXPECT_EQ(s->open_bidi_stream(), nullptr);
    EXPECT_EQ(s->open_uni_stream(), nullptr);
    s->close();  // idempotent
    s->close();
}
#endif

TEST(WebTransportWasmSession, SubscriptionBookkeeping) {
    WebTransportConfig cfg;
    auto s = WebTransportBrowserSessionFactory{}.create(cfg);
    ASSERT_NE(s, nullptr);

    std::vector<int> hits;
    const auto a = s->subscribe_on_datagram(
        [&hits](std::span<const std::uint8_t>) { hits.push_back(1); });
    const auto b = s->subscribe_on_datagram(
        [&hits](std::span<const std::uint8_t>) { hits.push_back(2); });
    EXPECT_NE(a, 0u);
    EXPECT_NE(b, 0u);
    EXPECT_NE(a, b);

    s->unsubscribe_on_datagram(a);
    s->unsubscribe_on_datagram(b);
    s->unsubscribe_on_datagram(b);  // removing twice is harmless
}

} // namespace
} // namespace nimrtc::web_transport
