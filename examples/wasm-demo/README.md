# Wasm browser demo (interactive: getUserMedia ↔ WebTransport)

> **Current state:** the engine **builds for wasm32** with Emscripten
> (`cmake --preset wasm`), and the wasm test targets run under Node and in
> headless Chrome (`ctest --test-dir build-wasm`): the registry, engine
> lifecycle, `std::thread`, a real wolfSSL DTLS handshake with SRTP key
> export, Opus/SRTP/SDP round trips, the pure-logic module suites, and the
> engine example all pass. The **interactive** demo is now live: the page
> captures microphone + camera with `getUserMedia`, pumps audio PCM and
> video frames over the browser WebTransport channel (RFC 9298) to the
> native `demo-wtserver` echo server, and renders the echoed media back —
> see "Interactive demo" below. ICE connectivity is skipped on wasm because
> wasm runtimes have no UDP datagram path (see "ICE on wasm" below).
>
> The static landing page is **live** at
> [`https://nimrtc.github.io/nimrtc/wasm/`](https://nimrtc.github.io/nimrtc/wasm/).
> It hosts the interactive demo panel, an embedded terminal recording of the
> in-process `examples/loopback-p2p` example, and the engine-build status.
> On the published page the interactive panel reports a *skipped* leg (no
> local `demo-wtserver`, no dev flags) — honestly, with counters at 0.
>
> This page exists so the v0.11.0 Show HN / v0.12.0 announcement link does
> not 404, and so visitors who do click through see a credible
> "this project exists and the engine runs" signal.

---

## What lives here today

```
examples/wasm-demo/
├── README.md              (this file)
├── engine-demo.cpp        the wasm engine's public-API example (wasm-only)
└── www/                   ← served by GitHub Pages at /wasm/
    ├── index.html         landing page (hero, interactive demo, quick start, status, arch)
    ├── media-bridge.js    getUserMedia → WebTransport bridge (slice v1-4-3)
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
- **Interactive demo** — the `getUserMedia` ↔ WebTransport panel: start the
  demo, grant camera/mic access, and `media-bridge.js` pumps audio PCM
  datagrams + video frames over the browser WebTransport session to the
  native `demo-wtserver` echo server and renders the echo back, with
  mechanical counters (sent/received frames, track state) in the DOM.
- **Quick start** — copy-paste build instructions matching the root
  `README.md`'s Quick Start.
- **Status** — what's shipped in v1.0.2, what's deferred to v1.x, and
  what's on the v1.1 track on `main`.
- **Architecture in 30 seconds** — the L0–L3 + PAL diagram in plain text.
- **Roadmap** — honest framing of where the interactive demo stands.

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

## Interactive demo (`getUserMedia` ↔ WebTransport)

The `www/index.html` interactive panel + `www/media-bridge.js` implement
the browser half of slice v1-4-3 (WP-1): the page captures the microphone
and camera with `getUserMedia`, pumps **audio PCM datagrams** and **video
frames (JPEG on a WebTransport bidirectional stream)** into the *existing*
browser WebTransport session interface (RFC 9298 — the same session the
wasm leg `wasm_wt_client_e2e` connects with, see
`tests/wasm/wt_client_shell.html`), and the native `demo-wtserver` echo
server returns them so the page can render the round trip back (audio via
WebAudio, video into a canvas) and count it. No new transport is built;
the bridge only consumes the browser's `WebTransport` API.

> The engine-facing seams named in the slice design ("帧回调喂引擎") are
> `config.onEngineAudioPcm` / `config.onEngineVideoFrame` on the bridge.
> In this slice they default to the WebTransport send path above. Feeding
> them from the wasm engine's own PCM/frame callbacks (engine-in-page) is
> the documented follow-on, not part of this slice.

### Run it locally (interactive)

1. Build the native echo server, then generate its one-time TLS
   certificate (demo-wtserver reads the credential files from the build
   directory):
   ```bash
   cmake --preset debug          # or debug.msvc on Windows
   cmake --build build --target demo-wtserver
   # Windows — installs the cert in Cert:\CurrentUser\My and writes
   # build/wtserver_hash.txt + build/wtserver_spki.b64:
   powershell -File ./scripts/generate_wtserver_cert.ps1 -BuildDir "$PWD/build"
   # Linux/macOS — writes build/wtserver_key.pem + build/wtserver_cert.pem
   # (plus the same .txt hash files):
   python scripts/generate_wtserver_cert.py
   ```
   Then start the echo server:
   ```bash
   ./build/examples/Debug/demo-wtserver --port 9443 --duration 120
   ```
2. Serve the page (localhost is a secure context, so `getUserMedia` +
   WebTransport work without TLS):
   ```bash
   python -m http.server -d examples/wasm-demo/www
   # open http://127.0.0.1:8000/#interactive
   ```
3. Allow camera/mic access. The `demo-wtserver` certificate is
   self-signed, so the WebTransport handshake also needs Chrome developer
   flags — see the headless command below for the exact set.

### Headless round-trip check (manual, with an honest skip)

There is a runnable headless check: drive the same page in headless Chrome
with a virtual camera/mic, then read the DOM counters (they are the
mechanical sent/received frame numbers) and require `> 0`:

```bash
# 1. native echo server (see above), running on UDP :9443
# 2. serve the page:
python -m http.server -d examples/wasm-demo/www &
# 3. headless Chrome, virtual devices, dev-mode WebTransport cert trust.
#    The self-signed server cert needs its SPKI allowlisted — the hash the
#    cert generator wrote to build/wtserver_spki.b64.  (PowerShell would
#    read it with $(Get-Content build/wtserver_spki.b64).)
#    ?wt_auto=1 starts the demo without a click so a script can read the
#    counters:
chrome --headless=new --no-sandbox --disable-gpu \
  --webtransport-developer-mode \
  --ignore-certificate-errors \
  --ignore-certificate-errors-spki-list="$(cat build/wtserver_spki.b64)" \
  --use-fake-device-for-media-stream \
  --use-fake-ui-for-media-stream \
  --autoplay-policy=no-user-gesture-required \
  "http://127.0.0.1:8000/?wt_auto=1#interactive"
# then assert (e.g. in a script) that #wt-sent-audio / #wt-recv-audio
# are > 0 after a few seconds.
```

Two legs are reported separately, both honestly:

- **With devices** (`--use-fake-device-for-media-stream` or a real
  camera/mic): counters go `> 0`, track states show `live`.
- **Without devices** (no flag, no hardware): `getUserMedia` rejects, the
  panel shows a *skipped* status naming the reason (`NotFoundError` etc.)
  and the counters stay 0.

Why this is a **documented manual check, not a CI job**: it needs a
locally-started native `demo-wtserver`, the self-signed-cert dev-mode
Chrome flags, a (virtual) capture device, and a stable machine interaction —
none of which the CI runners provide today. The neighboring
`wasm_wt_client_e2e` ctest case already proves the *same* WebTransport
session interface end-to-end in CI (wasm client ↔ native server), so the
demo's headless round trip adds page-level verification without duplicating
the transport leg. When CI grows a fake-device browser leg, this check
should be registered next to `wasm_wt_client_e2e`.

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
│   ├── index.html                ← landing page (interactive demo landed)
│   ├── media-bridge.js           ← getUserMedia → WebTransport bridge (landed)
│   ├── engine.js                 ← JS-side wrapper around the wasm engine (next)
│   ├── engine.wasm               ← NimRTCEngine compiled to wasm32 (next)
│   └── main.ts                   ← demo logic (next)
```

What landed in this slice (v1-4-3 WP-1): the page captures audio + video
with `getUserMedia` and carries it over the browser WebTransport channel
(RFC 9298) to the native `demo-wtserver` echo server, rendering the round
trip back with honest counters and an honest skipped leg when no devices or
no session exist. The transport is real, existing WebTransport — the same
session interface the `wasm_wt_client_e2e` CI leg proves.

What is still next: feeding those frames into the **wasm engine itself** —
loading the compiled engine in the page and wiring the bridge's
`onEngineAudioPcm` / `onEngineVideoFrame` seams to the engine's PCM/frame
callbacks, so the echo leg becomes an engine leg. That needs the wasm
`web_transport` platform layer (bridging the JS `WebTransport` API into the
engine, which is what the browser WebTransport client backend
`nimrtc::web_transport_browser` already does for the e2e client), plus
engine-callback bindings. The plugin seam (`IDtlsSession` for wolfSSL DTLS,
`IICETransport` for libjuice, `IVideoSource` / `IVideoSink` adapter shims
for `getUserMedia` / `MediaStream`) is the contract that adapter has to fit
through. See [`docs/plugin_author_guide.md`](../../docs/plugin_author_guide.md)
for the plugin contract.

Either way the transport is WebTransport: a `web_transport` platform layer
for wasm32 (the path that keeps the native-WebRTC-replacement positioning),
or bridging the browser's `RTCPeerConnection` data channel into the wasm
engine (which makes the browser, not NimRTC, the transport). There is no
"UDP over the page" shim to write, because the browser does not expose UDP.

---

## License

Apache-2.0, same as the rest of the project.
