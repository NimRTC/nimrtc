# Wasm runtime — feasibility note (C5)

> **Status:** feasibility record for the `1.4.x` Track C item C5
> (`docs/plan/v1.4x-base-capabilities-plan.md` §1).  It decides the wasm32
> backends, records what was checked, and states what is blocking.  It is
> **not** a promise that the wasm build lands in this line.

## Goal (this cut)

The first demo target is **two engines in one page** (owner decision
C5-1's default): an `Emscripten`/wasm32 module that runs the `transport`
profile twice, looped through the page's own memory, so the demo needs
**no server** and no browser DTLS contract.  Chrome ↔ wasm is a later
question, not this one.

## The two seam decisions

| Concern | Candidate | Why | Verdict |
|---|---|---|---|
| Crypto (DTLS + SRTP) | wolfSSL DTLS + libsrtp | They are the shipped backends; the seam already swaps them (the GM backend plugs in the same way) | **Keep wolfSSL** if it cross-compiles; fall back to a DTLS-less `transport`-lite demo only if it does not |
| ICE | libjuice | The shipped ICE backend; ICE-lite/host candidates need no OS sockets beyond UDP | **Keep libjuice**; the demo binds loopback inside the page |

## What was checked in this tree

Checked on the Windows host, 2026-12-12, with Emscripten **7.0.5**
(`emsdk install latest`, SDK commit `0c579737`) and Ninja 1.12.1:

- **`transport` builds for wasm32.**  `emcmake cmake -G Ninja` configures
  the tree, and `nimrtc_transport` compiles and links as static libraries,
  including the vendored wolfSSL DTLS stack and the raw-UDP module.
- **`ice` builds for wasm32** after four flag-level workarounds (below):
  libjuice and `tcp_ice.cpp` both compile.
- **`engine` does not build yet.**  Two vendored dependencies fail first:
  - **msquic** (`web_transport`) has no wasm32 platform layer
    (`msquic_posix.h: Unsupported Platform`),
  - **quictls** (msquic's OpenSSL fork) fails its Makefile configure.
  Both are WebTransport-only.  A wasm build must drop
  `web_transport`/msquic (a configuration switch), not port it.

### Flags the spike needed

| Flag | Why |
|---|---|
| `-Wno-unsequenced-volatile` (C and C++) | wolfSSL's `misc.c` trips Clang 20's new `-Wunsequenced-volatile`; the tree builds with `-Werror` |
| `-Wno-incompatible-pointer-types` (C) | libjuice's `agent.c` / `turn_tcp.c` pass `sockaddr_storage*` where `sockaddr*` is expected; wasm32's headers make this an error |
| `-include stdlib.h -include locale.h -D_GNU_SOURCE` (C++) | Emscripten's libc++ locale fallback needs `uselocale` / `strtof_l` / `strtod_l` visible before `<chrono>` is parsed |

The engine surface itself is wasm-compatible: threads (`std::thread`),
monotonic clocks, UDP sockets (emulated over WebSockets) are all
supported by Emscripten (`-pthread -sPROXY_TO_PTHREAD` for pthreads).

## What a spike must answer next

1. Does wolfSSL's DTLS handshake **run** (not just compile) under
   Emscripten with `-pthread` and `ALLOW_MEMORY_GROWTH`?
2. Does libjuice's host-candidate path work when both peers are in the
   same wasm instance (loopback emulation)?
3. What is the module's size, and does it fit a page's budget?

## Decision

- **Backends:** wolfSSL DTLS + libsrtp, libjuice ICE (the shipped pair).
- **First demo:** two engines in one page.
- **Build switch needed:** a wasm configuration that omits
  `web_transport` (msquic has no wasm32 port).
- **Open:** the handshake/loopback runtime questions above; compilation
  alone does not answer them.

The `wasm` CMake preset and the toolchain file
(`cmake/toolchains/wasm32-emscripten.cmake`) landed **after** the spike:
with emsdk 7.0.5 on the host, `emcmake cmake --preset wasm` configures the
tree cleanly (verified 2026-12-14), and the wasm CI leg builds the smoke,
the unit suites and the engine example from it.  The preset keeps
`NIMRTC_MODULE_WEB_TRANSPORT=OFF` (msquic has no wasm32 platform layer).

## WebTransport on wasm32 (datagrams and streams)

ICE cannot connect in a browser because there is no raw UDP socket, but the
browser ships a QUIC stack behind the JavaScript `WebTransport` object.  The
`nimrtc::web_transport_browser` target adapts it to the same
`IWebTransportSession` seam the msquic backend implements, so the engine above
the seam does not change:

- `WebTransportBrowserSession` (`web_transport_wasm_session.hpp`) connects to a
  URL (`WebTransportConfig::url`, or `https://<host>:<port>`), polls
  `state()` until `kConnected`, sends connection-level datagrams, and delivers
  inbound ones to the `set_on_datagram` / `subscribe_on_datagram` callbacks
  when the engine calls `pump()` from its tick.
- `open_bidi_stream()` / `open_uni_stream()` start a real JS stream.  The
  returned wrapper queues `send` bytes into the stream's JS writer, and its
  `recv` drains a queue that `pump()` fills from the JS reader; `close()` sends
  FIN and `reset()` aborts (STOP_SENDING + RESET_STREAM).  The multicast
  `subscribe_on_data` surface is implemented the same way the msquic wrapper
  implements it.
- The JS bridge is one `EM_JS` library (`Module.__nimrtc_wt`): the datagram
  reader/writer tasks, plus a per-stream writer task (drains a send queue and
  honours FIN/abort) and reader task (queues inbound chunks and records FIN).
  Every async operation pushes into a JS queue and `pump()` drains those queues
  synchronously, so no JS callback ever re-enters C++ outside the tick.
- `WebTransportBrowserSessionFactory` (id `"browser"`) is the seam's entry
  point; the target links core + plugins only (**not** msquic), so it builds
  in the wasm configuration where the msquic module is off.  Off the web the
  session reports `kFailed` with an honest message rather than pretending.
- The unit test (`test_web_transport_wasm_session`) covers the portable half on
  every host; the JS bridge itself runs in the browser smoke.

### Chrome ↔ NimRTC end-to-end (wasm client, native server)

`tests/wasm/wt_browser_client.cpp` is the wasm side of Case E: it runs the
browser backend *inside Chrome* against the native `demo-wtserver` (msquic).
`tests/wasm/wt_client_smoke.mjs` starts the server on a free UDP port, serves
the client page with COOP/COEP headers, launches headless Chrome with the
server certificate pinned via `--ignore-certificate-errors-spki-list`, and
turns the page's posted output into an exit code.  It is registered as the
`wasm_wt_client_e2e` ctest entry only when `NIMRTC_WT_E2E_SERVER` names the
server binary.

Two things the client needs that the plain browser smoke does not:

- **`-sASYNCIFY` + `emscripten_sleep`.**  Under `PROXY_TO_PTHREAD` the C++
  main loop runs in a worker; a blocking `sleep_for` would starve the browser
  event loop, and the JS bridge's promise callbacks (`transport.ready`, the
  reader/writer tasks) would never run.  `tick()` therefore calls
  `emscripten_sleep(10)` on wasm so the promises get their turn.
- **The stream framing is stripped in the test.**  Chrome's readable side of
  a WebTransport-initiated bidi stream hands back the stream framing
  (`0x40` bidi, `0x41` WebTransport, session-id varint) before the payload;
  the server echoes it verbatim, so the client compares the payload after
  that prefix.

Observed on the Windows host (2026-12-14): connect, datagram echo and bidi
stream echo all PASS against `demo-wtserver`.
