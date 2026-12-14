/**
 * @file nimrtc/web_transport/web_transport_wasm_session.hpp
 * @brief IWebTransportSession over the browser's JavaScript
 *        `WebTransport` API (wasm32 / Emscripten).
 *
 * ## Why this exists
 *
 * In a browser (or wasm under Node) there is no raw UDP socket, so the
 * ICE / QUIC stack cannot open one: libjuice gathers no candidates and
 * every ICE handshake on wasm times out.  The browser's own
 * `WebTransport` object is the supported way to get QUIC datagrams and
 * streams there.  This backend adapts it to the same
 * `IWebTransportSession` seam the msquic backend implements, so the
 * engine above the seam does not change.
 *
 * ## Scope (datagrams and streams)
 *
 *  - connect to a URL, poll `state()` until `kConnected` / `kFailed`;
 *  - `send_datagram()` writes to the JS datagram writer;
 *  - `open_bidi_stream()` / `open_uni_stream()` start a JS stream and
 *    return a wrapper whose `send` queues into the stream writer and
 *    whose `recv` drains a queue filled by `pump()`;
 *  - inbound datagrams and stream chunks are drained from JS queues and
 *    delivered to the seam callbacks when `pump()` runs (the engine tick
 *    calls it).
 *
 * `close()` closes every stream and the transport.
 *
 * ## Threading
 *
 * The JS bridge runs on the calling thread.  With Emscripten pthreads
 * the browser main thread is the only thread allowed to touch JS, so
 * the engine calls `pump()` from its tick on the proxied main thread,
 * exactly like the DTLS `pump()`.  The class is not thread-safe.
 *
 * ## Non-wasm builds
 *
 * The header is always available (it is API), but on a host build the
 * factory is not compiled and the session reports `kFailed` with an
 * honest message: the browser `WebTransport` object does not exist
 * outside a browser.
 */

#ifndef NIMRTC_WEB_TRANSPORT_WASM_SESSION_HPP
#define NIMRTC_WEB_TRANSPORT_WASM_SESSION_HPP

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include <nimrtc/core/api_version.hpp>
#include <nimrtc/plugins/base.hpp>
#include <nimrtc/web_transport/web_transport_config.hpp>
#include <nimrtc/web_transport/web_transport_session_factory.hpp>
#include <nimrtc/web_transport/web_transport_session_iface.hpp>
#include <nimrtc/web_transport/web_transport_state.hpp>

namespace nimrtc::web_transport {

/**
 * @brief WebTransport session backed by the browser's JS
 *        `WebTransport` object.
 *
 * Created by `WebTransportBrowserSessionFactory::create()`.  Owns one
 * JS transport; destroyed with the C++ object.
 */
class NIMRTC_API_UNSTABLE WebTransportBrowserSession final
    : public IWebTransportSession {
public:
    explicit WebTransportBrowserSession(const WebTransportConfig& cfg);
    ~WebTransportBrowserSession() override;

    WebTransportBrowserSession(const WebTransportBrowserSession&) = delete;
    WebTransportBrowserSession& operator=(const WebTransportBrowserSession&) = delete;

    WebTransportState state() const noexcept override;

    IBidirectionalStream* open_bidi_stream() noexcept override;
    IUnidirectionalStream* open_uni_stream() noexcept override;

    plugins::Status send_datagram(
        std::span<const std::uint8_t> bytes) noexcept override;
    void set_on_datagram(OnDatagramCb cb) noexcept override;
    SubscriptionId subscribe_on_datagram(OnDatagramCb cb) noexcept override;
    void unsubscribe_on_datagram(SubscriptionId id) noexcept override;

    /**
     * @brief Deliver queued inbound datagrams to the registered callbacks.
     *
     * Reads the JS receive queue synchronously and calls each callback
     * with the datagram bytes.  The engine calls this from its tick;
     * calling it from any other thread would touch JS off-thread and is
     * not allowed under Emscripten pthreads.
     */
    void pump() noexcept;

    void close() noexcept override;

    /**
     * @brief The URL this session connects to.
     *
     * `WebTransportConfig::url` when set, otherwise
     * `https://<peer_hostname>:<peer_port>`.
     */
    static std::string url_for(const WebTransportConfig& cfg);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/**
 * @brief Factory for WebTransportBrowserSession (id = "browser").
 *
 * Registered by `register_default_plugins()` only in wasm32 builds of
 * this module; `create()` is available on every platform and returns a
 * session that reports `kFailed` off the web.
 */
class NIMRTC_API_UNSTABLE WebTransportBrowserSessionFactory final
    : public IWebTransportSessionFactory {
public:
    std::string_view id() const noexcept override { return "browser"; }
    std::string_view display_name() const noexcept override {
        return "Browser WebTransport (wasm32)";
    }
    std::unique_ptr<IWebTransportSession> create(
        const WebTransportConfig& cfg) const override;
};

/**
 * @brief Register the browser factory (id = "browser").
 *
 * Only called from the module's `register_default_plugins()` in wasm32
 * builds; exposed so a host can register it explicitly.
 */
NIMRTC_API_UNSTABLE void register_browser_web_transport() noexcept;

} // namespace nimrtc::web_transport

#endif // NIMRTC_WEB_TRANSPORT_WASM_SESSION_HPP
