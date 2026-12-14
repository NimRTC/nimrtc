/**
 * @file src/web_transport/web_transport_wasm_session.cpp
 * @brief WebTransportBrowserSession -- the browser `WebTransport`
 *        adapter (wasm32 / Emscripten).
 *
 * ## The JS bridge
 *
 * There is no C++ library for the browser's WebTransport object; it is a
 * JavaScript API.  The bridge below is written with `EM_JS` (Emscripten's
 * inline JavaScript), one small function per operation:
 *
 *   nimrtc_wt_open(url)        -- `new WebTransport(url)` + start the
 *                                datagram reader/writer tasks
 *   nimrtc_wt_state(h)         -- 0 connecting, 1 connected, 2 closing,
 *                                3 closed, 4 failed (mirrors the C enum)
 *   nimrtc_wt_send(h, p, n)    -- enqueue one datagram on the writer
 *   nimrtc_wt_recv(h, dst, cap) -- pop one queued inbound datagram
 *   nimrtc_wt_close(h)
 *
 * The reader task (`readable.getReader()`) pushes each inbound datagram
 * into a JS array; `recv` pops it synchronously in `pump()`, so no JS
 * callback ever re-enters C++ out of the engine's tick.  The writer task
 * drains a JS send queue, so `send_datagram` never awaits.
 *
 * The handle `h` is an index into a JS-side array of transports.
 *
 * ## Non-wasm builds
 *
 * `EM_JS` only exists in Emscripten builds.  Elsewhere the bridge is a
 * stub that reports "no transport", and the session honestly reports
 * `kFailed`.
 */

#include <nimrtc/web_transport/web_transport_wasm_session.hpp>

#include <algorithm>
#include <cstring>
#include <vector>

#include <nimrtc/core/log.hpp>
#include <nimrtc/core/registry.hpp>

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#define NIMRTC_WT_HAS_JS_BRIDGE 1
#else
#define NIMRTC_WT_HAS_JS_BRIDGE 0
#endif

namespace nimrtc::web_transport {

namespace {

using Bytes = std::vector<std::uint8_t>;

// ---------------------------------------------------------------------------
// JS bridge
// ---------------------------------------------------------------------------

#if NIMRTC_WT_HAS_JS_BRIDGE

EM_JS(int, js_wt_open, (const char* url), {
  url = UTF8ToString(url);
  const wt = Module.__nimrtc_wt || (Module.__nimrtc_wt = { list: [], sendq: [], recvq: [] });
  if (typeof WebTransport === 'undefined') return -1;
  const h = wt.list.length;
  const t = { transport: null, writer: null, sendq: [], recvq: [], closed: false, failed: false };
  wt.list.push(t);
  try {
    t.transport = new WebTransport(url);
    t.transport.closed.then(
      () => { t.closed = true; },
      () => { t.failed = true; t.closed = true; });
    // Datagram reader: push each inbound datagram into the queue.
    (async () => {
      try {
        const reader = t.transport.datagrams.readable.getReader();
        for (;;) {
          const r = await reader.read();
          if (r.done) break;
          t.recvq.push(r.value);
        }
      } catch (e) { t.failed = true; }
    })();
    // Datagram writer: drain the send queue in order.
    (async () => {
      try {
        t.writer = t.transport.datagrams.writable.getWriter();
        for (;;) {
          if (t.sendq.length === 0) { await new Promise(r => setTimeout(r, 1)); continue; }
          await t.writer.write(t.sendq.shift());
          if (t.closed) break;
        }
      } catch (e) { t.failed = true; }
    })();
    return h;
  } catch (e) {
    t.failed = true; t.closed = true;
    return h;
  }
});

EM_JS(int, js_wt_state, (int h), {
  const t = Module.__nimrtc_wt && Module.__nimrtc_wt.list[h];
  if (!t) return 4;
  if (t.failed) return 4;
  if (t.closed) return 3;
  const s = t.transport ? t.transport.ready : null;
  // WebTransport exposes its handshake through `ready` (a promise).
  if (!t.__ready) {
    t.__readyState = 0; // connecting
    t.transport.ready.then(
      () => { t.__readyState = 1; },   // connected
      () => { t.__readyState = 4; });  // failed
    t.__ready = true;
  }
  if (t.streamClosing) return 2;
  return t.__readyState;
});

EM_JS(int, js_wt_send, (int h, const uint8_t* p, int n), {
  const t = Module.__nimrtc_wt && Module.__nimrtc_wt.list[h];
  if (!t || t.closed || t.failed) return 0;
  const bytes = HEAPU8.slice(p, p + n);
  t.sendq.push(bytes);
  return n;
});

// Copies one queued inbound datagram into `dst` (capacity `cap`).
// Returns its length, 0 when the queue is empty, -1 when it does not
// fit (the datagram is dropped rather than truncated: a truncated
// WebRTC payload is corrupt, not short).
EM_JS(int, js_wt_recv, (int h, uint8_t* dst, int cap), {
  const t = Module.__nimrtc_wt && Module.__nimrtc_wt.list[h];
  if (!t || t.recvq.length === 0) return 0;
  const d = t.recvq.shift();
  if (d.length > cap) return -1;
  HEAPU8.set(d, dst);
  return d.length;
});

EM_JS(void, js_wt_close, (int h), {
  const t = Module.__nimrtc_wt && Module.__nimrtc_wt.list[h];
  if (!t || t.closed) return;
  t.streamClosing = true;
  try { if (t.transport) t.transport.close(); } catch (e) {}
  t.closed = true;
});

#else // !NIMRTC_WT_HAS_JS_BRIDGE

constexpr bool kNoJs = true;
int js_wt_open(const char*) { return -1; }
int js_wt_state(int) { return 4; /* kFailed */ }
int js_wt_send(int, const std::uint8_t*, int) { return 0; }
int js_wt_recv(int, std::uint8_t*, int) { return 0; }
void js_wt_close(int) {}

#endif // NIMRTC_WT_HAS_JS_BRIDGE

// Largest inbound datagram the pump accepts.  QUIC DATAGRAM payloads are
// bounded by the path MTU (RFC 9221); 64 KiB is far above any real one
// and only guards against a hostile queue.
constexpr std::size_t kMaxDatagram = 64 * 1024;

} // namespace

// ---------------------------------------------------------------------------
// Impl
// ---------------------------------------------------------------------------

struct WebTransportBrowserSession::Impl {
    int handle = -1;                    // JS transport index, -1 = none
    WebTransportState state = WebTransportState::kConnecting;
    OnDatagramCb on_datagram;
    std::vector<std::pair<SubscriptionId, OnDatagramCb>> subscriptions;
    SubscriptionId next_sub = 1;
    Bytes scratch = Bytes(kMaxDatagram);
    bool closed = false;

    void fail(const char* why) {
        if (state == WebTransportState::kFailed) return;
        state = WebTransportState::kFailed;
        nimrtc::core::log::Logger::instance().error(
            std::string("nimrtc::web_transport (browser): ") + why);
    }

    void deliver(std::span<const std::uint8_t> bytes) {
        if (on_datagram) on_datagram(bytes);
        // Copy the subscription list view: a callback may unsubscribe.
        for (auto& [id, cb] : subscriptions) {
            (void)id;
            if (cb) cb(bytes);
        }
    }
};

std::string WebTransportBrowserSession::url_for(const WebTransportConfig& cfg) {
    if (!cfg.url.empty()) return cfg.url;
    std::string url = "https://";
    url += cfg.peer_hostname.empty() ? "localhost" : cfg.peer_hostname;
    url += ':';
    url += std::to_string(cfg.peer_port);
    return url;
}

WebTransportBrowserSession::WebTransportBrowserSession(const WebTransportConfig& cfg)
    : impl_(std::make_unique<Impl>()) {
    const std::string url = url_for(cfg);
#if NIMRTC_WT_HAS_JS_BRIDGE
    impl_->handle = js_wt_open(url.c_str());
    if (impl_->handle < 0) {
        impl_->fail("the browser has no WebTransport (or the URL is invalid)");
        return;
    }
    nimrtc::core::log::Logger::instance().info(
        std::string("nimrtc::web_transport (browser): connecting to ") + url);
#else
    (void)url;
    impl_->fail("the browser WebTransport backend needs a wasm32/Emscripten build");
#endif
}

WebTransportBrowserSession::~WebTransportBrowserSession() { close(); }

WebTransportState WebTransportBrowserSession::state() const noexcept {
    if (impl_->closed) return WebTransportState::kClosed;
    if (impl_->state == WebTransportState::kFailed) return impl_->state;
    const int s = js_wt_state(impl_->handle);
    switch (s) {
        case 0: return WebTransportState::kConnecting;
        case 1: return WebTransportState::kConnected;
        case 2: return WebTransportState::kClosing;
        case 3: return WebTransportState::kClosed;
        default: return WebTransportState::kFailed;
    }
}

IBidirectionalStream* WebTransportBrowserSession::open_bidi_stream() noexcept {
    return nullptr;  // Phase 1: datagrams only
}

IUnidirectionalStream* WebTransportBrowserSession::open_uni_stream() noexcept {
    return nullptr;  // Phase 1: datagrams only
}

plugins::Status WebTransportBrowserSession::send_datagram(
    std::span<const std::uint8_t> bytes) noexcept {
    if (bytes.empty()) return plugins::kOk;
    if (state() != WebTransportState::kConnected) return plugins::kErrNotReady;
    const int sent = js_wt_send(impl_->handle, bytes.data(),
                                static_cast<int>(bytes.size()));
    if (sent <= 0) return plugins::kErrInternal;
    return static_cast<plugins::Status>(sent);
}

void WebTransportBrowserSession::set_on_datagram(OnDatagramCb cb) noexcept {
    impl_->on_datagram = std::move(cb);
}

SubscriptionId WebTransportBrowserSession::subscribe_on_datagram(
    OnDatagramCb cb) noexcept {
    const SubscriptionId id = impl_->next_sub++;
    impl_->subscriptions.emplace_back(id, std::move(cb));
    return id;
}

void WebTransportBrowserSession::unsubscribe_on_datagram(SubscriptionId id) noexcept {
    auto& subs = impl_->subscriptions;
    subs.erase(std::remove_if(subs.begin(), subs.end(),
                              [id](const auto& s) { return s.first == id; }),
               subs.end());
}

void WebTransportBrowserSession::pump() noexcept {
    if (impl_->closed || impl_->handle < 0) return;
    // Drain the JS receive queue.  Bounded per call so a flood cannot
    // starve the rest of the engine tick.
    for (int i = 0; i < 64; ++i) {
        const int n = js_wt_recv(impl_->handle, impl_->scratch.data(),
                                 static_cast<int>(impl_->scratch.size()));
        if (n == 0) break;
        if (n < 0) continue;  // oversize: dropped by the bridge
        impl_->deliver(std::span<const std::uint8_t>(
            impl_->scratch.data(), static_cast<std::size_t>(n)));
    }
}

void WebTransportBrowserSession::close() noexcept {
    if (impl_->closed) return;
    impl_->closed = true;
    if (impl_->handle >= 0) js_wt_close(impl_->handle);
}

// ---------------------------------------------------------------------------
// Factory
// ---------------------------------------------------------------------------

std::unique_ptr<IWebTransportSession> WebTransportBrowserSessionFactory::create(
    const WebTransportConfig& cfg) const {
    return std::make_unique<WebTransportBrowserSession>(cfg);
}

void register_browser_web_transport() noexcept {
    static const WebTransportBrowserSessionFactory factory{};
    nimrtc::core::PluginRegistry::instance().register_web_transport(
        std::string_view{factory.id()}, &factory);
}

} // namespace nimrtc::web_transport
