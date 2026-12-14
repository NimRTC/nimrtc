# Wasm browser demo (engine builds; interactive demo pending)

> **Current state:** the engine **builds for wasm32** with Emscripten
> (`cmake --preset wasm`), and the wasm test targets run under Node and in
> headless Chrome (`ctest --test-dir build-wasm`): the registry, engine
> lifecycle, `std::thread`, a real wolfSSL DTLS handshake with SRTP key
> export, Opus/SRTP/SDP round trips, the pure-logic module suites, and the
> engine example all pass. ICE connectivity is skipped there because wasm
> runtimes have no UDP datagram path (see "ICE on wasm" below). The
> **interactive** demo (Chrome ↔ NimRTC audio + video with `getUserMedia`)
> is still to come.
>
> The static landing page is **live** at
> [`https://nimrtc.github.io/nimrtc/wasm/`](https://nimrtc.github.io/nimrtc/wasm/).
> It hosts an embedded terminal recording of the in-process
> `examples/loopback-p2p` example alongside the engine-build status above.
>
> This page exists so the v0.11.0 Show HN / v0.12.0 announcement link does
> not 404, and so visitors who do click through see a credible
> "this project exists and the engine runs" signal.

---

## What lives here today

```
examples/wasm-demo/
├── README.md              (this file)
└── www/                   ← served by GitHub Pages at /wasm/
    ├── index.html         landing page (hero, demo, quick start, status, arch)
    ├── style.css
    ├── player.js          minimal vanilla-JS asciicast v2 player
    ├── player.css
    ├── loopback-p2p.cast  synthesized asciicast (see "Recording a real one" below)
    └── favicon.svg
```

The page is a self-contained static site — no build step, no JS framework,
no third-party fetches at runtime. It is published by the
`.github/workflows/wasm-demo-pages.yml` workflow on every push to `main`
that touches `examples/wasm-demo/www/**`.

### What the page shows

- **Hero** — the headline numbers from `README.md` (12.55 MB static lib,
  4-platform CI, ~30 K LOC, 9 profiles).
- **Live demo** — an embedded terminal widget that plays back the
  `loopback-p2p` example's stderr. The recording is **synthesized** from
  the `fprintf` calls in `examples/loopback-p2p/loopback-p2p.cpp`, not a
  real terminal capture. The page says so explicitly.
- **Quick start** — copy-paste build instructions matching the root
  `README.md`'s Quick Start.
- **Status** — what's shipped in v1.0.2, what's deferred to v1.x, and
  what's on the v1.1 track on `main`.
- **Architecture in 30 seconds** — the L0–L3 + PAL diagram in plain text.
- **Roadmap** — honest framing of why this page is a placeholder.

---

## How to enable Pages (one-time)

The workflow writes the artifact; you still have to flip the switch:

1. Repo → **Settings** → **Pages**
2. **Source:** `GitHub Actions`
3. Save. The next push to `examples/wasm-demo/www/**` (or the workflow
   file itself) will deploy automatically.

If Pages is not yet enabled, the workflow fails the **Preflight** step
with a clear `::error::` pointing at the missing environment, instead of
silently timing out at the deploy step.

---

## Recording a real `loopback-p2p` session

The synthesized cast gets the structure right but is not a real terminal
recording. To replace it with a real one:

1. Build the example:
   ```bash
   cmake --preset debug          # or debug.msvc / debug.macos
   cmake --build build --target loopback-p2p
   ```
2. Install [asciinema](https://asciinema.org/) (`brew install asciinema`
   / `apt install asciinema` / `pipx install asciinema` / on Windows
   `pipx install asciinema` or `scoop install asciinema`).
3. Run the recorder:
   ```bash
   bash tools/record_loopback_demo.sh                     # Unix
   pwsh tools/record_loopback_demo.ps1                    # Windows
   ```
   The script locates the binary under `build/`, runs a 2 s smoke
   check, backs up the current cast, then records with
   `asciinema rec --cols 132 --rows 30 --idle-time-limit 2`.
4. Verify locally:
   ```bash
   python -m http.server -d examples/wasm-demo/www
   # open http://127.0.0.1:8000/
   ```
5. Commit + push:
   ```bash
   git add examples/wasm-demo/www/loopback-p2p.cast
   git commit -s -m "demo(wasm): record real loopback-p2p terminal session"
   git push
   ```

The Pages workflow re-deploys on the next push.

---

## Where the wasm build stands

The engine **builds for wasm32** today:

```bash
# With an activated emsdk (emcc/em++ on PATH):
cmake --preset wasm          # toolchain: cmake/toolchains/wasm32-emscripten.cmake
cmake --build build-wasm --target nimrtc_wasm_smoke -j 8

# Everything in one shot: the smoke (Node and headless Chrome), the
# pure-logic module suites, and the engine example.
ctest --test-dir build-wasm --output-on-failure
```

`NIMRTC_MODULE_WEB_TRANSPORT` is off for wasm (msquic/quictls have no
wasm32 platform layer), and the preset adds `-pthread` because the engine
uses `std::thread` and libjuice has a recv thread.

| target | what it proves |
|---|---|
| `nimrtc_wasm_smoke` (Node) | registry, DTLS backend ids, engine lifecycle, `std::thread`, socket-free wolfSSL DTLS handshake with SRTP key export, Opus encode/decode round trip, libsrtp protect/unprotect round trip, SDP munge/parse round trip |
| `nimrtc_wasm_smoke_browser` (headless Chrome) | the same smoke in the browser runtime, driven by `tests/wasm/browser_smoke.mjs` |
| `wasm_test_{sdp,rtp,jb,bwe}` | the module unit suites, run under Node by ctest |
| `wasm-engine-demo` | the engine's public API: two engines exchange SDP offer/answer, stats, threads (`examples/wasm-demo/engine-demo.cpp`) |

Coverage: the `wasm` preset sets `NIMRTC_WASM_COVERAGE`, so the suites are
instrumented with LLVM source-based coverage; `tools/wasm_coverage.sh`
(or `.ps1`) merges the profiles and writes `build-wasm/coverage/wasm-lcov.info`.

## ICE on wasm: expected to fail, and why

The ICE loopback check is **skipped by evidence**, not by timeout: on
wasm no UDP candidate on a real port can be gathered, so the smoke
reports SKIP, and the engine example reports `ice=failed (no UDP on wasm:
expected)`.

This is a platform fact, not a NimRTC defect:

- **Browser**: the page has no raw UDP socket API. It offers
  `RTCPeerConnection` (the browser's own WebRTC stack) and WebTransport
  (QUIC / HTTP3) only.
- **Node**: Emscripten's socket layer is WebSocket-backed TCP, so libjuice
  cannot bind a UDP socket for connectivity checks.

libjuice and ICE need UDP hole punching, which has no equivalent in wasm.
Connecting a NimRTC engine in a browser would therefore go through
**WebTransport** (a wasm32 platform layer for the `web_transport` module,
bridging the JS `WebTransport` API into the engine), and that is a
separate, larger slice, not a shim that can be dropped in.

## What the interactive demo still needs

```
examples/wasm-demo/
├── www/                          ← served at /wasm/
│   ├── index.html                ← landing page (updated with the build status)
│   ├── engine.js                 ← JS-side wrapper around the wasm engine
│   ├── engine.wasm               ← NimRTCEngine compiled to wasm32
│   └── main.ts                   ← demo logic (~150 LOC, getUserMedia + MediaStream)
```

The browser side will use a real `RTCPeerConnection` on Chrome and a
`NimRTC` instance on the other, with audio + video flowing both ways.
The plugin seam (`IDtlsSession` for wolfSSL DTLS, `IICETransport` for
libjuice, `IVideoSource` / `IVideoSink` adapter shims for
`getUserMedia` / `MediaStream`) is the contract the wasm adapter has to
fit through. See [`docs/plugin_author_guide.md`](../../docs/plugin_author_guide.md)
for the plugin contract.

The remaining work is not the engine build but the transport: either a
`web_transport` platform layer for wasm32 (WebTransport, the path that
keeps the native-WebRTC-replacement positioning), or bridging the
browser's `RTCPeerConnection` data channel into the wasm engine (which
makes the browser, not NimRTC, the transport). There is no "UDP over
the page" shim to write, because the browser does not expose UDP.

---

## License

Apache-2.0, same as the rest of the project.
