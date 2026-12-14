/**
 * @file src/web_transport/web_transport_wasm_session.cpp
 * @brief WebTransportBrowserSession -- the browser `WebTransport`
 *        adapter (wasm32 / Emscripten).
 *
 * ## The JS bridge
 *
 * There is no C++ library for the browser's WebTransport object; it is a
 * JavaScript API.  The bridge is one `EM_JS` library (`js_wt_lib`) that
 * installs a small API object on `Module.__nimrtc_wt`; every other
 * function below is a thin call into it.
 *
 *   open(url)                  -- `new WebTransport(url)`, start the
 *                                 datagram reader/writer tasks
 *   state(h)                   -- 0 connecting, 1 connected, 2 closing,
 *                                 3 closed, 4 failed (mirrors the C enum)
 *   send(h, p, n)              -- enqueue one datagram on the writer
 *   recv(h, dst, cap)          -- pop one queued inbound datagram
 *   openBidi(h) / openUni(h)   -- start a stream, return its index
 *   streamSend(h, s, p, n)     -- enqueue bytes on the stream's writer
 *   streamRecv(h, s, dst, cap) -- pop one queued inbound chunk
 *   streamState(h, s)          -- 0 pending, 1 open, 2 send-closed,
 *                                 3 peer FIN, 4 reset / failed
 *   streamClose(h, s)          -- send FIN
 *   streamReset(h, s)          -- abort (STOP_SENDING + RESET_STREAM)
 *   close(h)                   -- close the transport
 *
 * Every async operation pushes into a JS queue; `pump()` drains the queues
 * synchronously inside the engine tick, so no JS callback ever re-enters
 * C++ out of band -- the same discipline the DTLS `pump()` follows.
 *
 * ## Non-wasm builds
 *
 * `EM_JS` only exists in Emscripten builds.  Elsewhere the bridge is a
 * stub that reports "no transport", and the session honestly reports
 * `kFailed`.
 */

#include <nimrtc/web_transport/web_transport_wasm_session.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <span>
#include <vector>

#include <nimrtc/core/log.hpp>
#include <nimrtc/core/registry.hpp>
#include <nimrtc/web_transport/bidi_stream_iface.hpp>
#include <nimrtc/web_transport/uni_stream_iface.hpp>

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#define NIMRTC_WT_HAS_JS_BRIDGE 1
#else
#define NIMRTC_WT_HAS_JS_BRIDGE 0
#endif

namespace nimrtc::web_transport {

namespace {

using Bytes = std::vector<std::uint8_t>;

// Largest inbound datagram / stream chunk the pump accepts in one hop.
// QUIC DATAGRAM payloads are bounded by the path MTU (RFC 9221) and a
// stream chunk is bounded by the flow-control window; 64 KiB is above any
// real value and only guards against a hostile queue.
constexpr std::size_t kMaxChunk = 64 * 1024;

// JS stream-state values (see `streamState` above).  Only the ones C++
// compares against are named here; 0 (pending) and 1 (open) are handled in
// JS and read as "not yet closed" on this side.
constexpr int kJsStreamPeerFin = 3;
constexpr int kJsStreamFailed = 4;

// A JS `recv` / `streamRecv` result meaning "the chunk did not fit".
constexpr int kJsOversize = -1;

#if NIMRTC_WT_HAS_JS_BRIDGE

// One installation of the whole bridge.  Everything lives inside the
// closure so no helper leaks into the page's global scope; the installed
// object is what the thin wrappers below call.
EM_JS(void, js_wt_lib, (), {
  if (Module.__nimrtc_wt) return;
  const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

  // Drain a stream's send queue into its writer until it is closed.
  const pumpWriter = async (s) => {
    try {
      for (;;) {
        if (s.sendq.length === 0) {
          if (s.reset) { await s.writer.abort(); s.sendClosed = true; break; }
          if (s.fin) { await s.writer.close(); s.sendClosed = true; break; }
          await sleep(1);
          continue;
        }
        await s.writer.write(s.sendq.shift());
      }
    } catch (e) { s.failed = true; }
  };

  // Read a stream's readable side into its receive queue.
  const pumpReader = async (s, readable) => {
    try {
      const reader = readable.getReader();
      for (;;) {
        const r = await reader.read();
        if (r.done) break;
        s.recvq.push(r.value);
      }
      s.peerFin = true;
    } catch (e) { s.failed = true; }
  };

  const api = {
    list: [],

    open(url) {
      if (typeof WebTransport === 'undefined') return -1;
      const t = {
        transport: null, writer: null, streams: [],
        sendq: [], recvq: [],
        readyState: 0, closing: false, closed: false, failed: false,
      };
      const h = api.list.length;
      api.list.push(t);
      try {
        t.transport = new WebTransport(url);
        t.transport.ready.then(
          () => { t.readyState = 1; },
          () => { t.readyState = 4; t.failed = true; });
        t.transport.closed.then(
          () => { t.closed = true; },
          () => { t.failed = true; t.closed = true; });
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
        (async () => {
          try {
            t.writer = t.transport.datagrams.writable.getWriter();
            for (;;) {
              if (t.sendq.length === 0) {
                if (t.closed) break;
                await sleep(1);
                continue;
              }
              await t.writer.write(t.sendq.shift());
            }
          } catch (e) { t.failed = true; }
        })();
      } catch (e) { t.failed = true; t.closed = true; }
      return h;
    },

    state(h) {
      const t = api.list[h];
      if (!t || t.failed) return 4;
      if (t.closing) return 2;
      if (t.closed) return 3;
      return t.readyState;
    },

    send(h, p, n) {
      const t = api.list[h];
      if (!t || t.closed || t.failed) return 0;
      t.sendq.push(HEAPU8.slice(p, p + n));
      return n;
    },

    // Datagram length, 0 when the queue is empty, -1 when it does not fit
    // (dropped, never truncated: a truncated payload is corrupt, not short).
    recv(h, dst, cap) {
      const t = api.list[h];
      if (!t || t.recvq.length === 0) return 0;
      const d = t.recvq.shift();
      if (d.length > cap) return -1;
      HEAPU8.set(d, dst);
      return d.length;
    },

    makeStream(t) {
      const s = {
        sendq: [], recvq: [], writer: null,
        fin: false, reset: false, sendClosed: false,
        peerFin: false, failed: false,
      };
      t.streams.push(s);
      return s;
    },

    openBidi(h) {
      const t = api.list[h];
      if (!t || t.readyState !== 1) return -1;
      const sid = t.streams.length;
      const s = api.makeStream(t);
      Promise.resolve(t.transport.createBidirectionalStream()).then(
        (bs) => {
          s.writer = bs.writable.getWriter();
          pumpWriter(s);
          pumpReader(s, bs.readable);
        },
        () => { s.failed = true; });
      return sid;
    },

    openUni(h) {
      const t = api.list[h];
      if (!t || t.readyState !== 1) return -1;
      const sid = t.streams.length;
      const s = api.makeStream(t);
      Promise.resolve(t.transport.createUnidirectionalStream()).then(
        (w) => {
          // The spec returns a WritableStream; some builds wrap it.
          s.writer = (w && w.writable ? w.writable : w).getWriter();
          pumpWriter(s);
        },
        () => { s.failed = true; });
      return sid;
    },

    streamSend(h, sid, p, n) {
      const t = api.list[h];
      const s = t && t.streams[sid];
      if (!s) return -1;
      if (s.failed || s.sendClosed || s.fin || s.reset) return -1;
      s.sendq.push(HEAPU8.slice(p, p + n));
      return n;
    },

    streamRecv(h, sid, dst, cap) {
      const t = api.list[h];
      const s = t && t.streams[sid];
      if (!s || s.recvq.length === 0) return 0;
      const d = s.recvq.shift();
      if (d.length > cap) return -1;
      HEAPU8.set(d, dst);
      return d.length;
    },

    streamState(h, sid) {
      const t = api.list[h];
      const s = t && t.streams[sid];
      if (!s || s.failed) return 4;
      if (s.peerFin) return 3;
      if (s.sendClosed || s.fin || s.reset) return 2;
      if (s.writer) return 1;
      return 0;
    },

    streamClose(h, sid) {
      const t = api.list[h];
      const s = t && t.streams[sid];
      if (s) s.fin = true;
    },

    streamReset(h, sid) {
      const t = api.list[h];
      const s = t && t.streams[sid];
      if (s) { s.reset = true; s.fin = true; }
    },

    close(h) {
      const t = api.list[h];
      if (!t || t.closed) return;
      t.closing = true;
      for (const s of t.streams) { s.fin = true; }
      try { if (t.transport) t.transport.close(); } catch (e) {}
      t.closed = true;
    },
  };

  Module.__nimrtc_wt = api;
});

// ---- thin wrappers -------------------------------------------------------

int js_wt_open(const char* url) {
  js_wt_lib();
  return EM_ASM_INT({ return Module.__nimrtc_wt.open(UTF8ToString($0)); }, url);
}
int js_wt_state(int h) {
  js_wt_lib();
  return EM_ASM_INT({ return Module.__nimrtc_wt.state($0); }, h);
}
int js_wt_send(int h, const std::uint8_t* p, int n) {
  js_wt_lib();
  return EM_ASM_INT({ return Module.__nimrtc_wt.send($0, $1, $2); }, h, p, n);
}
int js_wt_recv(int h, std::uint8_t* dst, int cap) {
  js_wt_lib();
  return EM_ASM_INT({ return Module.__nimrtc_wt.recv($0, $1, $2); }, h, dst, cap);
}
int js_wt_open_bidi(int h) {
  js_wt_lib();
  return EM_ASM_INT({ return Module.__nimrtc_wt.openBidi($0); }, h);
}
int js_wt_open_uni(int h) {
  js_wt_lib();
  return EM_ASM_INT({ return Module.__nimrtc_wt.openUni($0); }, h);
}
int js_wt_stream_send(int h, int sid, const std::uint8_t* p, int n) {
  js_wt_lib();
  return EM_ASM_INT({ return Module.__nimrtc_wt.streamSend($0, $1, $2, $3); },
                    h, sid, p, n);
}
int js_wt_stream_recv(int h, int sid, std::uint8_t* dst, int cap) {
  js_wt_lib();
  return EM_ASM_INT({ return Module.__nimrtc_wt.streamRecv($0, $1, $2, $3); },
                    h, sid, dst, cap);
}
int js_wt_stream_state(int h, int sid) {
  js_wt_lib();
  return EM_ASM_INT({ return Module.__nimrtc_wt.streamState($0, $1); }, h, sid);
}
void js_wt_stream_close(int h, int sid) {
  js_wt_lib();
  EM_ASM({ Module.__nimrtc_wt.streamClose($0, $1); }, h, sid);
}
void js_wt_stream_reset(int h, int sid) {
  js_wt_lib();
  EM_ASM({ Module.__nimrtc_wt.streamReset($0, $1); }, h, sid);
}
void js_wt_close(int h) {
  js_wt_lib();
  EM_ASM({ Module.__nimrtc_wt.close($0); }, h);
}

#else // !NIMRTC_WT_HAS_JS_BRIDGE

int js_wt_open(const char*) { return -1; }
int js_wt_state(int) { return 4; /* failed */ }
int js_wt_send(int, const std::uint8_t*, int) { return 0; }
int js_wt_recv(int, std::uint8_t*, int) { return 0; }
int js_wt_open_bidi(int) { return -1; }
int js_wt_open_uni(int) { return -1; }
int js_wt_stream_send(int, int, const std::uint8_t*, int) { return -1; }
int js_wt_stream_recv(int, int, std::uint8_t*, int) { return 0; }
int js_wt_stream_state(int, int) { return 4; }
void js_wt_stream_close(int, int) {}
void js_wt_stream_reset(int, int) {}
void js_wt_close(int) {}

#endif // NIMRTC_WT_HAS_JS_BRIDGE

// ---------------------------------------------------------------------------
// Stream bookkeeping shared by the bidi and uni wrappers
// ---------------------------------------------------------------------------

/**
 * The part of a browser stream both wrappers share: an inbound queue
 * drained from JS, the outbound queue in JS, and the callback slots the
 * seam asks for.
 */
class StreamCore {
public:
    StreamCore(int session_handle, int stream_index, int kind) noexcept
        : handle_(session_handle), index_(stream_index), kind_(kind) {}

    StreamCore(const StreamCore&) = delete;
    StreamCore& operator=(const StreamCore&) = delete;

    /** 0 = bidi, 1 = uni (send-only). */
    [[nodiscard]] int kind() const noexcept { return kind_; }

    /** Queue bytes for the JS writer.  Returns bytes queued or a status. */
    plugins::Status write(std::span<const std::uint8_t> bytes) noexcept {
        if (bytes.empty()) return plugins::kOk;
        if (send_closed_) return plugins::kErrClosed;
        const int sent = js_wt_stream_send(
            handle_, index_, bytes.data(), static_cast<int>(bytes.size()));
        if (sent < 0) return plugins::kErrClosed;
        if (sent == 0) return plugins::kErrInternal;
        return static_cast<plugins::Status>(sent);
    }

    /** Pull the next queued inbound chunk (0 = none yet, kErrClosed = FIN). */
    plugins::Status read(std::span<std::uint8_t> out) noexcept {
        if (inbound_.empty()) {
            if (peer_fin_ || reset_) return plugins::kErrClosed;
            return plugins::kOk;  // nothing available yet
        }
        auto& front = inbound_.front();
        const std::size_t n = std::min(out.size(), front.size());
        std::memcpy(out.data(), front.data(), n);
        if (n < front.size()) {
            front.erase(front.begin(), front.begin() + static_cast<std::ptrdiff_t>(n));
        } else {
            inbound_.pop_front();
        }
        return static_cast<plugins::Status>(n);
    }

    /** Drain the JS receive queue into the local queue, firing callbacks. */
    void drain() noexcept {
        if (dead_) return;
        const int st = js_wt_stream_state(handle_, index_);
        if (st == kJsStreamFailed) dead_ = true;
        if (st == kJsStreamPeerFin) peer_fin_ = true;

        // Bounded per pump so one busy stream cannot starve the tick.
        for (int i = 0; i < 64; ++i) {
            const int n = js_wt_stream_recv(handle_, index_, scratch_.data(),
                                            static_cast<int>(scratch_.size()));
            if (n == 0) break;
            if (n == kJsOversize) continue;  // dropped, never truncated
            Bytes chunk(scratch_.begin(), scratch_.begin() + n);
            deliver(chunk);
            inbound_.push_back(std::move(chunk));
        }
    }

    void set_on_data(OnStreamDataCb cb) noexcept { on_data_ = std::move(cb); }

    StreamSubscriptionId subscribe_on_data(OnStreamDataCb cb) noexcept {
        if (!cb) return 0;
        const StreamSubscriptionId id = next_sub_++;
        subs_.emplace_back(id, std::move(cb));
        return id;
    }

    void unsubscribe_on_data(StreamSubscriptionId id) noexcept {
        if (id == 0) return;
        subs_.erase(std::remove_if(subs_.begin(), subs_.end(),
                                   [id](const auto& s) { return s.first == id; }),
                    subs_.end());
    }

    void close_send() noexcept {
        if (send_closed_) return;
        send_closed_ = true;
        js_wt_stream_close(handle_, index_);
    }

    void reset() noexcept {
        if (reset_) return;
        reset_ = true;
        send_closed_ = true;
        js_wt_stream_reset(handle_, index_);
    }

private:
    void deliver(const Bytes& chunk) noexcept {
        const std::span<const std::uint8_t> view(chunk.data(), chunk.size());
        if (on_data_) on_data_(view);
        // Snapshot: a subscriber may unsubscribe from inside its callback.
        const auto subs = subs_;
        for (const auto& [id, cb] : subs) {
            (void)id;
            if (cb) cb(view);
        }
    }

    int handle_;
    int index_;
    int kind_;
    std::deque<Bytes> inbound_;
    Bytes scratch_ = Bytes(kMaxChunk);
    OnStreamDataCb on_data_;
    std::vector<std::pair<StreamSubscriptionId, OnStreamDataCb>> subs_;
    StreamSubscriptionId next_sub_ = 1;
    bool peer_fin_ = false;
    bool send_closed_ = false;
    bool reset_ = false;
    bool dead_ = false;
};

/** A browser bidirectional stream.  Owned by the session (seam contract). */
class BrowserBidiStream final : public IBidirectionalStream, public StreamCore {
public:
    BrowserBidiStream(int session_handle, int stream_index) noexcept
        : StreamCore(session_handle, stream_index, 0) {}

    plugins::Status send(std::span<const std::uint8_t> bytes) noexcept override {
        return write(bytes);
    }
    plugins::Status recv(std::span<std::uint8_t> out) noexcept override {
        return read(out);
    }
    void set_on_data(OnStreamDataCb cb) noexcept override {
        StreamCore::set_on_data(std::move(cb));
    }
    StreamSubscriptionId subscribe_on_data(OnStreamDataCb cb) noexcept override {
        return StreamCore::subscribe_on_data(std::move(cb));
    }
    void unsubscribe_on_data(StreamSubscriptionId id) noexcept override {
        StreamCore::unsubscribe_on_data(id);
    }
    void close() noexcept override { close_send(); }
    void reset() noexcept override { StreamCore::reset(); }
};

/** A browser unidirectional stream (send-only; RFC 9000 §19.1). */
class BrowserUniStream final : public IUnidirectionalStream, public StreamCore {
public:
    BrowserUniStream(int session_handle, int stream_index) noexcept
        : StreamCore(session_handle, stream_index, 1) {}

    plugins::Status send(std::span<const std::uint8_t> bytes) noexcept override {
        return write(bytes);
    }
    void close() noexcept override { close_send(); }
    void reset() noexcept override { StreamCore::reset(); }
};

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
    Bytes scratch = Bytes(kMaxChunk);
    bool closed = false;

    // Streams are owned here; the seam hands out non-owning pointers.
    std::vector<std::unique_ptr<BrowserBidiStream>> bidi;
    std::vector<std::unique_ptr<BrowserUniStream>> uni;

    void fail(const char* why) {
        if (state == WebTransportState::kFailed) return;
        state = WebTransportState::kFailed;
        nimrtc::core::log::Logger::instance().error(
            std::string("nimrtc::web_transport (browser): ") + why);
    }

    void deliver(std::span<const std::uint8_t> bytes) {
        if (on_datagram) on_datagram(bytes);
        // Snapshot: a callback may unsubscribe.
        const auto subs = subscriptions;
        for (const auto& [id, cb] : subs) {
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
    switch (js_wt_state(impl_->handle)) {
        case 0: return WebTransportState::kConnecting;
        case 1: return WebTransportState::kConnected;
        case 2: return WebTransportState::kClosing;
        case 3: return WebTransportState::kClosed;
        default: return WebTransportState::kFailed;
    }
}

IBidirectionalStream* WebTransportBrowserSession::open_bidi_stream() noexcept {
    if (state() != WebTransportState::kConnected) return nullptr;
    const int sid = js_wt_open_bidi(impl_->handle);
    if (sid < 0) return nullptr;
    auto& slot = impl_->bidi.emplace_back(
        std::make_unique<BrowserBidiStream>(impl_->handle, sid));
    return slot.get();
}

IUnidirectionalStream* WebTransportBrowserSession::open_uni_stream() noexcept {
    if (state() != WebTransportState::kConnected) return nullptr;
    const int sid = js_wt_open_uni(impl_->handle);
    if (sid < 0) return nullptr;
    auto& slot = impl_->uni.emplace_back(
        std::make_unique<BrowserUniStream>(impl_->handle, sid));
    return slot.get();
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
    if (!cb) return 0;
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
    // Datagrams first: the control plane rides them.
    for (int i = 0; i < 64; ++i) {
        const int n = js_wt_recv(impl_->handle, impl_->scratch.data(),
                                 static_cast<int>(impl_->scratch.size()));
        if (n == 0) break;
        if (n == kJsOversize) continue;
        impl_->deliver(std::span<const std::uint8_t>(
            impl_->scratch.data(), static_cast<std::size_t>(n)));
    }
    // Then every open stream's inbound queue.
    for (auto& s : impl_->bidi) {
        if (s) s->drain();
    }
    for (auto& s : impl_->uni) {
        if (s) s->drain();
    }
}

void WebTransportBrowserSession::close() noexcept {
    if (impl_->closed) return;
    impl_->closed = true;
    for (auto& s : impl_->bidi) {
        if (s) s->close_send();
    }
    for (auto& s : impl_->uni) {
        if (s) s->close_send();
    }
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
