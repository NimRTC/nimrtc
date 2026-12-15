# NimRTC

[![License: Apache-2.0](https://img.shields.io/badge/License-Apache_2.0-blue.svg)](LICENSE)
[![Version](https://img.shields.io/badge/version-v1.4.2-green.svg)](CHANGELOG.md)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-blue.svg)](https://en.cppreference.com/w/cpp/20)
[![Platforms](https://img.shields.io/badge/platforms-Win%20%7C%20Linux%20%7C%20macOS%20%7C%20aarch64-lightgrey.svg)](#platform-support)
[![CI](https://img.shields.io/badge/CI-4--platform%20matrix-brightgreen.svg)](#build--ci)
[![DCO](https://img.shields.io/badge/contrib-DCO--required-blue.svg)](CONTRIBUTING.md)

> **Latest release:** v1.4.2 (Stable) — a PATCH release on the 1.4.x line
> that closes the mobile (Android AAudio + MediaCodec, iOS AVAudioSession +
> XCFramework), OpenHarmony (OHAudio), wasm32 (browser WebTransport) and
> hardware-HEVC (oneVPL / VA-API / AMF) work accumulated since `v1.4.1`
> (`NIMRTC_API_VERSION` = 10402,
> `NIMRTC_API_VERSION_PRE_RELEASE` = `""`). All sixteen planned items of the
> `v1.4` plan are
> signed and merged; Gates A, B and C are closed (Gate B item 3, the archived
> two-machine run, closed 2026-12-09 17:15 — see
> `docs/evidence/gate-b-item3-sdk-sample-two-machine-run-2026-12-09.md`).
> The annotated, SSH-signed `v1.4.0` tag was cut on 2026-12-09 at `9c4a6dff`;
> `v1.4.1` followed on 2026-12-11 and `v1.4.2` on 2026-12-15 (see
> `docs/plan/release-status-v1.4.md`). The `.sha256` sidecars the release
> publishes are `sha256sum -c` compatible **at the cut**, gated by
> `tools/check_sha256_sidecars.py`, and the release page carries a
> **SHA-256 / size table for every bundle**. Every bundle ships a detached
> `.asc` plus the `nimrtc-signing-key.asc` public key (fingerprint
> `114154CFEC3F5EE5A8D2D313BEACFBB55871CC06`), and the tag verifies with
> `tools/verify_tag_signature.py`. Public API frozen per
> [ADR-015](docs/adr/ADR-015-api-stability-policy.md).
> See [CHANGELOG.md](CHANGELOG.md) `## [1.4.2]`, `## [1.4.1]` and `## [1.4.0]`.
>
> **The `v1.3.0` release** — the one that closes the `v1.3` plan: **Track Q** (Q1, Q2, Q3, Q4, Q5, Q6, Q7) is complete. The release's headline is that the engine now **degrades gracefully under a hostile network** — the axis `v1.2.0` explicitly did not claim: a mid-stream parameter-set change is *proven* to decode on its own (Q1/Q1b, H.264 software and H.265 NVDEC), the audio jitter buffer's memory is **bounded** and the bound is **reported** (Q2), retransmissions travel on their own RFC 4588 stream (Q3), the receiver's RTCP feedback is **bounded** and its two doors are **countable** (Q4), the soak can now **impair the network** *and* drive the engine across a simulated NAT with the 24 h window archived and its netem parameters (Q5), the picture is aligned to the sound (Q6, the video half of R3 — the audio half shipped in `v1.2.0`), and the hardware codec path is exercised end-to-end by a re-runnable job on a self-hosted GPU runner (Q7). `NIMRTC_API_VERSION` = 10300, `NIMRTC_API_VERSION_PRE_RELEASE` = `""`. Chrome ↔ NimRTC data exchange (DC-1) via the Chrome WebTransport JS API (`new WebTransport(url)`, not `RTCPeerConnection.createDataChannel()`) over QUIC **PASS E1–E6** via `tests/chrome_interop_harness/run_webtransport_harness.py` + `interop/chrome/test_chrome_webtransport.html` against `examples/demo-wtserver` (datagram + bidi-stream echo). `EngineConfig::datachannel_backend` defaults to `"web_transport"`; the `"sctp"` backend was retired from the public selectors in v1.2.0 (it was an in-process loopback socket that could never reach a peer). See [CHANGELOG.md](CHANGELOG.md) `## [1.3.0]` and [docs/plan/v1.3-plan.md](docs/plan/v1.3-plan.md).
>
> **Current `main` (post-v1.4.1, unreleased):** the trunk is past the
> **`v1.4.1` release** and carries the **`v1.4.x`** follow-on track
> (`NIMRTC_API_VERSION` = 10401, `NIMRTC_API_VERSION_PRE_RELEASE` = `"dev"`)
> — see [`docs/plan/v1.4-plan.md`](docs/plan/v1.4-plan.md).
>
> **There is no `v1.3.2`.**  The work that landed after `v1.3.1` changed the public
> surface: `plugins::VideoReceiverConfig` lost `h264_annex_b` (deprecated, now a no-op —
> the receiver re-frames single-NAL packets in Annex-B unconditionally) and gained
> `h264_bare_nalus`, and `EngineConfig::VideoReceiverTuning` gained the same key.  That is
> breaking under [RELEASING.md](RELEASING.md) §1.1, so it belongs on the `1.4.0` line.
> The next release is **`v1.4.0`**, and it ships when the plan's M3 is reached
> (Track N + Track D).
>
> The **v1.3.x bundles** do contain NimRTC's own headers, static library and
> `NimRTCConfig.cmake`, so `find_package(NimRTC)` works from a downloaded bundle. See
> [Current progress](#current-progress-v131-published--main-ahead) and
> [Roadmap](#roadmap) for the full picture.
>
> 🌐 **Other languages**: [Simplified Chinese](README.zh.md) · **Try the live demo**: [nimrtc.github.io/nimrtc/wasm](https://nimrtc.github.io/nimrtc/wasm/)

---

**A native C++ WebRTC alternative — embeddable, scene-assembled, swappable backends.**

One source tree ships a **P2P client**, a **`relay` gateway**, and runs on **embedded Linux aarch64**.
DTLS / RTP / 3A codecs are all pluggable; the DTLS crypto path can swap to **GMSSL** for GM/T-regulated
deployments without forking the trunk.

> **Note on terminology:** the gateway shipped by this source tree is the
> `relay` profile — single-strategy forwarding with compile-time L2 codec
> skip, per `docs/zh/architecture.md` §7.1. A from-scratch SFU module is
> *not* a deliverable: the §7 pre-1.0 decision window for SFU-1 / DC-3 /
> BENCH-1 closed as NO (BDFL, 2026-10-19 — SFU is not a project core goal;
> see `docs/plan/v1.0-plan.md` §7 + §12.5). The `profiles/sfu.json` and
> `profiles/sfu-agent.json` files remain in the tree as unregistered JSON —
> they carry the `sfu_enabled` marker and the `sfu-relay` transport
> strategy, but there is no `kProfileSfu` constant and they are not part of
> the shipped Profile set.

[Why NimRTC?](#why-nimrtc) · [Who is it for](#who-is-it-for) · [Quick Start](#quick-start) · [Hello, World](#hello-world) · [Architecture](#architecture-at-a-glance) · [Benchmarks](#benchmarks) · [Roadmap](#roadmap) · [FAQ](#faq)

---

## Why now?

WebRTC moved on, but the dominant implementation didn't.

- **libwebrtc** is the de-facto engine, but its build is multi-GB, its crypto and codecs are black-box, and the codebase is monolithic. Embedding it on aarch64 or auditing it against GM/T regulations is an exercise in pain.
- **AI Agents / teleop / embodied-AI robotics** need things libwebrtc doesn't expose cleanly — a pre/post-3A PCM tap, intra-scheduler strict-priority ordering (DC-2, see `sched.hpp` Scope note; not a wire-level cross-connection guarantee under the default `web_transport` backend), and a capture-to-decision frame-time API.
- **Xinchuang / regulated** environments need a swap-in path to GM/T cryptography, not a fork.

NimRTC is a from-scratch C++20 implementation that keeps the **wire-level interop** you need (verified against Chrome: Case D media over DTLS-SRTP, Case E data over the Chrome WebTransport JS API) and replaces the opaque monolith with a **compile-time layered, plugin-adapted engine** you can read, swap, and ship on aarch64.

---

## TL;DR

- **What:** An embeddable C++20 media engine for real-time communication — a from-scratch WebRTC alternative, **not a fork of libwebrtc**.
- **Why it exists:** libwebrtc is large, hard to embed, and its crypto/codecs are opaque. NimRTC keeps the wire-level interop and replaces the monolith with a layered, plugin-adapted engine you can read, swap, and ship on aarch64.
- **Current state:** **v1.3.1 is the latest published release** (Stable). It is a **patch
  release** over `v1.3.0` and changes no public API (`NIMRTC_API_VERSION` = 10301) and no
  engine behaviour — it fixes the `.sha256` sidecar *line format* so the README's own
  `sha256sum -c` command works at the cut rather than only after a hand-patched
  replacement, adds a SHA-256 / size table for every bundle to the release page, and
  brings `SECURITY.md`'s supported-version table up to date.
  The release before it, **v1.3.0**, closes the `v1.3`
  plan — **Track Q** (Q1–Q7) is complete, and the engine now claims the axis `v1.2.0`
  explicitly did not: it **degrades gracefully under a hostile network**. A mid-stream
  parameter-set change decodes on its own (Q1 / Q1b, H.264 software and H.265 NVDEC), the
  audio jitter buffer's memory is **bounded** and the bound is **reported** (Q2),
  retransmissions travel on their own RFC 4588 stream (Q3), the receiver's RTCP feedback is
  **bounded** and its two doors are **countable** (Q4), the soak can **impair the network**
  *and* drive the engine across a simulated NAT with the 24 h window archived (Q5), the
  picture is **aligned to the sound** (Q6), and the hardware codec path is exercised
  end-to-end by a re-runnable job (Q7). The `main` trunk is post-v1.3.1 and unreleased,
  carrying the **v1.4** track — the real TURN / TLS transport, the macOS downstream proof and
  the native `coturn` CI leg. See [`docs/plan/v1.4-plan.md`](docs/plan/v1.4-plan.md).
  Public API is frozen per ADR-015 (`NIMRTC_API_VERSION` = 10301); breaking changes require a
  MINOR/MAJOR bump.
  **In-process SFU relay (`nimrtc_sfu`), DC forwarding policy (DC-3), and `sfu-relay`
  benchmark (BENCH-1) were closed as NO on 2026-10-19 and remain off the critical path** per
  `docs/plan/v1.0-plan.md` §7 (SFU is not a project core goal).

---

## What's in the box

| | | |
|---|---|---|
| 🎯 **Compile-time layered (L0–L3)** | 🔌 **Public plugin interfaces** | 🪶 **12.55 MB static lib** (vs libwebrtc 150–250 MB) |
| 🧩 **Profiles for scenes, not forks** — `call` / `transport` / `relay` / `agent` / `agent-gateway` / `agent-low-latency` / `relay-agent` / `teleop` / `live` (+ `remote-desktop`) | 🔁 **Swappable DTLS backend** — wolfSSL (default) ↔ GMSSL (opt-in), public API unchanged | 🛡️ **GM/T crypto path** — DTLS/TLCP via GMSSL (SRTP still uses the international suites) |
| 📡 **Wire-level interop** — Chrome (Case D media + Case E via WebTransport JS API) | 🏗️ **4-platform CI** — Win / Linux x86_64 / macOS arm64 / Linux aarch64 | 🎛️ **Differentiated for AI Agent** — pre/post-3A PCM tap, ref_frame timeline |

> **What the media layer actually ships** (no row above implies a bundled codec
> that is not in the tree): Opus; H.264 through the vendored **OpenH264** software
> codec and the opt-in **NVENC** hardware path; AV1 *decode* through the vendored
> **dav1d** (`NIMRTC_PLUGINS_DAV1D`, **default OFF**) and the opt-in **NVDEC**; AV1 *encode* through the vendored
> **SVT-AV1** software encoder (`NIMRTC_VENDORED_SVT_AV1`, **default OFF**) and the opt-in **NVENC**; H.265 *encode* through
> the opt-in **NVENC** only. **G.711 is routed, not encoded here**, and **VP8 / VP9 are RTP
> packetizers only** — there is no bundled G.711, VP8 or VP9 codec. The capture
> devices are **synthetic** (everywhere) plus **DXGI** / **Windows Graphics
> Capture** (Windows), **ScreenCaptureKit** (macOS) and **PipeWire** / **X11**
> (Linux); the renderers are **headless**, **pinned**, **D3D11** (Windows),
> **Metal** (macOS) and **EGL** (Linux); the audio devices are **PortAudio**
> plus a synthetic device. Every hardware path is behind a `NIMRTC_PLUGINS_*`
> switch that defaults **OFF**.

---

## Why NimRTC?

No single feature here is brand new — but the **combination** is rare in the open-source WebRTC ecosystem in 2026:

| # | Differentiator | Why it matters |
|---|---|---|
| 1 | **Layered design + Profile composition (L0–L3)** | Compile-time layer selection. The same source tree ships a full P2P client *and* a `relay` gateway (`relay` profile skips L2 codecs; per `docs/zh/architecture.md` §7.1). **Note**: a from-scratch SFU module is *not* a deliverable (the §7 pre-1.0 decision window for SFU-1 / DC-3 / BENCH-1 closed as NO, 2026-10-19 — SFU is not a project core goal; see `docs/plan/v1.0-plan.md` §7 + §12.5). LiveKit/mediasoup are server-only; libwebrtc is monolithic. |
| 2 | **Multi-platform CI green** | Windows, Linux x86_64, macOS arm64, Linux aarch64 — all four pass build + unit tests. See [Platform support](#platform-support). |
| 3 | **PAL (Plugin Adaptation Layer)** | All capability swapping flows through `pal::*` with **zero runtime overhead** and an unchanged public API. See [ADR-009](docs/adr/ADR-009-pal-slice-1.md). |
| 4 | **Swappable DTLS backends** | The DTLS backend is a plugin: wolfSSL (default) or GMSSL, selected by `EngineConfig::dtls_name` without touching the public API. Most OSS WebRTC stacks hard-wire their crypto. (mbedTLS was the original backend and is kept as archival source only — it is no longer linked.) |
| 5 | **P2P client and relay from the same codebase** | One set of plugin interfaces serves both. In 2026's OSS WebRTC ecosystem, this is rare. (A from-scratch SFU module is *not* a project core goal — see `docs/plan/v1.0-plan.md` §7, BDFL 2026-10-19.) |

> **The plugin interfaces are the architectural seam.** They make the five points above work together. See [§ Plugin Architecture](#plugin-architecture) below.

---

## Who is it for?

| If you are… | NimRTC helps you… |
|---|---|
| Building a **P2P voice/video app** in C++ | Replace libwebrtc with something you can actually inspect, link statically, and ship at a few MB instead of hundreds. |
| Operating in a **Xinchuang / regulated** environment that mandates GM/T cryptography | Swap DTLS crypto to GMSSL (TLCP / SM2 / SM3 / SM4) without forking the engine. **Scope note:** the GM/T path covers the DTLS handshake — SRTP still uses the international AES suites (SM4-GCM SRTP is a later release). |
| Running on **embedded Linux aarch64** (Raspberry Pi, industrial SBCs, robotics) | Get real RTC on a constrained board with the same codebase that powers your desktop client. |
| Building **AI Agents / teleop / embodied-AI robotics** | Use the dual PCM tap (pre/post-3A), intra-scheduler strict-priority ordering (DC-2 scope note applies), and ref_frame timeline APIs. |
| Standing up an **relay** without rewriting protocol code | Compile the `relay` profile (L0+L1+L3) — same engine, no L2 codec. |

> **Not a fit if:** you need a turnkey browser-grade SDK today, or you only target mobile (iOS/Android are roadmap, not a current-track item).

## Download a prebuilt bundle

The newest published bundle is **`v1.3.1`**; the notes below describe the
`v1.3.x` bundle shape, and `v1.3.0` is the line they were first written for.

Each platform bundle ships **NimRTC itself** — the public headers, the static libraries and
the CMake package config — alongside the **vendored third-party dependency stack** for that
platform (the wolfSSL / libsrtp3 / libjuice / msquic headers and libraries), so you can
inspect and link the same crypto, SRTP, ICE and QUIC primitives the engine uses without
building them yourself.

> **The v1.3.0 bundle does contain NimRTC's own headers, static library and
> `NimRTCConfig.cmake`.** `find_package(NimRTC)` therefore works from a downloaded bundle:
> the install rules (`NIMRTC_INSTALL=ON`) produce `include/` + `lib/` + `lib/cmake/NimRTC/`,
> verified downstream on Windows and on Linux via the `ci.yml` install + downstream-proof leg.
> (This was *not* true of the v1.0.2 bundles, which carried only the vendored third-party
> stack — see `CHANGELOG.md` `[1.0.2]`.)

> **The v1.3.0 bundles do carry the WebRTC APM archives** — there is a `lib/webrtc_apm/`
> directory in every one of the four tarballs, plus `apm_link_order.txt` — so a downloaded
> bundle provides the real AEC/ANS/AGC, not the built-in stub 3A path. The release body
> states the per-platform 3A status as "WebRTC APM (real 3A) bundled".

- Release page: [v1.3.0](https://github.com/NimRTC/nimrtc/releases/tag/v1.3.0)
- Assets: `nimrtc-1.3.0-<platform>.tar.xz` + `.sha256` + `.asc` (`sbom.json` and
  `nimrtc-signing-key.asc` included)

```bash
tar -xJf nimrtc-1.3.0-linux-x86_64-gcc.tar.xz
sha256sum -c nimrtc-1.3.0-linux-x86_64-gcc.tar.xz.sha256
gpg --verify nimrtc-1.3.0-linux-x86_64-gcc.tar.xz.asc
```

Signing key fingerprint: `114154CFEC3F5EE5A8D2D313BEACFBB55871CC06`.

> **⚠️ `v1.2.0` only: the `.sha256` sidecars are not `sha256sum -c` compatible.**
> Three of the four `v1.2.0` sidecars cannot be checked with the command above:
> the two Linux ones name `build/nimrtc-…tar.xz` (a directory prefix that does
> not exist once the bundle has been downloaded next to its sidecar), and the
> Windows one is a bare hex digest with no file name at all, which `sha256sum`
> rejects with *"no properly formatted SHA256 checksum lines found"*. The macOS
> one is fine.
>
> **The digests themselves are correct** — all four match the bundles GitHub
> published — so this is a *line format* defect, not a corruption, and it is
> safe to verify a `v1.2.0` bundle by hand:
>
> ```bash
> sha256sum nimrtc-1.2.0-linux-x86_64-gcc.tar.xz
> # compare against the digest in the .sha256 file, ignoring the "build/" prefix
> ```
>
> `v1.3.0` shipped the same broken format and had its sidecars replaced in
> place afterwards; `v1.3.1` fixes the build jobs that produced them, so the
> sidecars are right at the cut. `tools/check_sha256_sidecars.py` now gates
> the cut on this format. Prefer `v1.3.1` or newer.

---

## Quick Start

### Prerequisites

- **CMake ≥ 3.25**
- **MSVC 19.43+** (Windows 10/11) · **GCC 11+ / Clang 12+** (Linux) · **Apple Clang 15+** (macOS 14+)
- **Ninja** (recommended)
- **Python 3.8+** (for the e2e harness)

Verify your toolchain:

```bash
python tools/check_prerequisites.py
```

### Clone

```bash
git clone --recurse-submodules https://github.com/NimRTC/nimrtc.git
cd nimrtc
```

### Build (Option A — interactive scripts)

```bat
:: Windows
.\scripts\build.bat
.\scripts\build.bat --release     :: Release config
```

```bash
# Linux / macOS
bash scripts/build.sh
bash scripts/build.sh --preset=release
```

### Build (Option B — manual CMake)

```bash
cmake --preset debug            # or: debug.msvc, debug, release, release.aarch64
cmake --build build --config Debug -j
```

> **Preset reference:** see [`CMakePresets.json`](CMakePresets.json). The `dev.*` presets are hidden and inherited by visible ones; use `debug.msvc` / `release.msvc` / `debug.aarch64` / `release.aarch64` etc.

> **Real video:** the codec plugins are **OFF by default** (binary size is the selling point). For a build with actual media, use the `full` preset (Linux) or `full.msvc` (Windows) — it turns on OpenH264 + dav1d + the examples:
>
> ```bash
> cmake --preset full            # or: full.msvc
> cmake --build build --config Release -j
> ```
>
> The defaults stay OFF; `full` is a variant, not a new default.

### Run tests

```bash
ctest --preset tests --output-on-failure
```

### Run the loopback-p2p smoke test

Two in-process agents handshake over real UDP — no signaling server needed.

```bash
cmake -B build -DNIMRTC_BUILD_EXAMPLES=ON -DCMAKE_BUILD_TYPE=Debug
cmake --build build --target loopback-p2p
./build/examples/Debug/loopback-p2p        # or .exe on Windows
```

### Run the Chrome interop acceptance suite

```bash
python tools/run_e2e_acceptance.py
ls build/e2e/        # artifacts land here
```

> **First-build note:** all third-party deps are managed via git submodules + SHA-pinned `src/third_party/vendor.json`. The `--recurse-submodules` flag on clone handles this.

---

## Hello, World

Two engines complete an SDP exchange, run ICE connectivity checks on the loopback interface,
and reach the `connected` state — in **~30 lines of C++**. This is the same code path that
ships in `examples/loopback-p2p/`:

```cpp
#include <nimrtc/engine/engine.hpp>
#include <thread>
#include <chrono>

using namespace nimrtc::engine;
using namespace std::chrono_literals;

int main() {
    EngineConfig cfg;
    cfg.local_bind_address    = "127.0.0.1";
    // Leave local_port_range_begin / _end at 0: the OS assigns each engine
    // its own ephemeral UDP port, so the two never share a socket.
    cfg.pcm_sample_rate_hz     = 48000;
    cfg.pcm_channels           = 1;

    // Offerer (CONTROLLING)
    NimRTCEngine A(cfg);
    A.pre_open();
    A.open();
    auto offer = A.create_offer();

    // Answerer (CONTROLLED) — pre-set remote ICE so libjuice picks the right role
    NimRTCEngine B(cfg);
    B.pre_open();
    B.set_remote_ice(extract_ice_block(offer));   // helper, see examples/
    B.open();
    auto answer = B.process_remote_sdp(offer);

    A.process_remote_sdp(*answer);

    // Drive both engines until ICE is up on both sides
    while (A.ice_state_string() != "connected" || B.ice_state_string() != "connected") {
        A.tick();
        B.tick();
        std::this_thread::sleep_for(10ms);
    }
    return 0;
}
```

Three things worth noticing:

1. **No mock objects, no test harness** — the engine talks to itself over real UDP on
   `127.0.0.1`. The same `NimRTCEngine` ships in your app; there is no separate "test API".
2. **DTLS, SRTP, RTP, jitter buffer, ICE** are all wired inside `tick()` — the user code is
   intentionally free of any protocol state.
3. **The plugin interfaces don't leak into the application.** If you later swap wolfSSL for
   GMSSL, or in-tree 3A for a hardware backend, this code does not change.

Full source: [`examples/loopback-p2p/loopback-p2p.cpp`](examples/loopback-p2p/loopback-p2p.cpp).
For Chrome-baseline interop (offer from Chrome, answer from NimRTC, SDP↔ICE manually bridged),
see [`interop/`](interop/) and [`tools/run_e2e_acceptance.py`](tools/run_e2e_acceptance.py).

---

## Architecture at a glance

NimRTC is **four compile-time layers (L0–L3) sitting on top of a Plugin Adaptation Layer (PAL)**.
A **profile** (also chosen at build time) decides which layers are even linked into the binary —
this is how the same source tree ships both a P2P client *and* a `relay` gateway
(`relay` profile skips L2 codecs; per `docs/zh/architecture.md` §7.1).
**An from-scratch SFU module is not a deliverable** — the §7 pre-1.0 decision
window closed as NO (BDFL, 2026-10-19; see `docs/plan/v1.0-plan.md` §7 + §12.5).

### Layer overview

```
            ┌──────────────────────────────────────────────────────┐
            │  PROFILE  —  compile-time selection                  │
            │  call (P2P) │ transport │ relay │ agent │            │
            │  agent-gateway │ agent-low-latency │ teleop │ live   │
            └──────────────────────────────────────────────────────┘
                                    │
                                    ▼
            ┌──────────────────────────────────────────────────┐
            │  L3  Engine façade                                │
            │  NimRTCEngine wires the chosen profile + plugins  │
            └──────────────────────────────────────────────────┘
                                    │
                                    ▼
            ┌─────────────────────────────────────────────────────────────────────────┐
            │  L2  Codecs + 3A          (skipped by `relay`)                          │
            │  Opus · H.264(OpenH264/NVENC) · H.265(NVENC) · AV1(SVT-AV1/NVENC) · 3A  │
            └─────────────────────────────────────────────────────────────────────────┘
                                    │
                                    ▼
            ┌──────────────────────────────────────────────────┐
            │  L1  Wire / state                                 │
            │  RTP · RTCP · SDP · ICE · DTLS · SRTP · JB · BWE  │
            └──────────────────────────────────────────────────┘
                                    │
                                    ▼
            ┌──────────────────────────────────────────────────┐
            │  L0  Primitives                                   │
            │  bytes · log · time · status codes                │
            └──────────────────────────────────────────────────┘

       ┌──────────────────────────────────────────────────────┐
       │  PAL  —  Plugin Adaptation Layer                       │
       │  Every capability is resolved at build time.           │
       │  Zero runtime indirection, public API unchanged.       │
       └──────────────────────────────────────────────────────┘
                                    │
                                    ▼
       ┌──────────────────────────────────────────────────────┐
       │  PLUGIN INTERFACES  (header-only, in `src/plugins/`)   │
       │                                                       │
       │  ITransport · IICETransport · IRTP · ISDP · IJB       │
       │  IAudio3A · ICodec · IAudioDecoder · IAudioReceiver   │
       │  IVideoCapture · IVideoSource · IVideoEncoder/Decoder │
       │  IVideoSink · IVideoBitrateController · IDataChannel  │
       │  IAudioSource · IAudioSink · ISession · IDtmfCodec    │
       └──────────────────────────────────────────────────────┘
```

The same diagram, rendered natively by GitHub:

```mermaid
flowchart TB
    subgraph PROF["Profile - compile-time selection"]
        P1["transport: P2P client"]
        P2["relay: forwarding only"]
        P3["agent-gateway: PCM dual-tap"]
        P4["teleop: intra-scheduler priority (DC-2)"]
    end

    PROF --> L3
    L3["L3 - Engine facade / NimRTCEngine"] --> L2["L2 - Codecs + 3A (skipped by relay profile)"]
    L2 --> L1["L1 - RTP / RTCP / SDP / ICE / DTLS / SRTP / JB / BWE"]
    L1 --> L0["L0 - Bytes / log / time / status codes"]

    L3 -. resolved at build time .-> PAL["PAL - Plugin Adaptation Layer / zero-overhead resolver"]
    PAL --> PLG["Plugin interfaces: ITransport, IICETransport, IRTP, ISDP, IJB, IAudio3A, ICodec, IAudioDecoder, IAudioReceiver, IVideoCapture, IVideoSource, IVideoEncoder/Decoder, IVideoSink, IVideoBitrateController, IAudioSource, IAudioSink, IDataChannel, ISession, IDtmfCodec"]

    classDef profile fill:#fef3c7,stroke:#92400e,color:#1f2937
    classDef layer   fill:#dbeafe,stroke:#1e40af,color:#1f2937
    classDef pal     fill:#dcfce7,stroke:#166534,color:#1f2937
    classDef plugin  fill:#f3e8ff,stroke:#6b21a8,color:#1f2937
    class P1,P2,P3,P4 profile
    class L0,L1,L2,L3 layer
    class PAL pal
    class PLG plugin
```

### What each piece does

| Layer | Lives in | Responsibility |
|---|---|---|
| **Profile** | `cmake/profiles/*.cmake` | A pure build-time selection: which of L0–L3 are linked, which plugin backends are picked. No runtime dispatch — selecting `relay` literally omits L2 from the binary. |
| **L3 Engine** | `src/engine/` | The single public façade (`NimRTCEngine`). Wires plugins together; contains **no concrete module headers** in its API — see Layout Invariant 4 in [`ARCHITECTURE.md`](ARCHITECTURE.md). |
| **L2 Codecs + 3A** | `src/modules/opus/`, `…/audio3a/`, `…/video_payload/` | Encode/decode and the audio 3A pipeline. The `relay` profile compiles without L2, halving the codec surface in the resulting binary. **What actually ships:** Opus (vendored `libopus`); H.264 via the vendored **OpenH264** software codec and the **NVENC** hardware path; H.265 via the **NVENC/NVDEC** hardware path plus a *stub* software fallback; AV1 *encode* via the vendored **SVT-AV1** software encoder (`NIMRTC_VENDORED_SVT_AV1`, **default OFF**) and the **NVENC** hardware path, AV1 *decode* via the vendored **dav1d** and **NVDEC**. There is **no bundled G.711 codec** (the payload is routed, not encoded here) and **no bundled VP8/VP9 codec** (those are RTP packetizers only). |
| **L1 Wire / state** | `src/modules/{rtp,sdp,ice,dtls,srtp,jb,bwe}/` | The protocols and state machines that talk to the network. In-house (not vendored) per the §11 vendoring rule. |
| **L0 Primitives** | `src/core/`, `src/log/` | Status codes, byte buffers, monotonic time, logging. Header-only where possible. |
| **PAL** | `src/plugins/pal/` | Resolves every plugin capability at build time via a small registry. After resolution, plugin calls are direct (zero indirection), so the public API surface is unchanged from the engine’s point of view. See [ADR-009](docs/adr/ADR-009-pal-slice-1.md). |
| **Plugin interfaces** | `src/plugins/` | Header-only abstract bases — the *seam*. Each swap (wolfSSL ↔ GMSSL; in-tree ↔ HW 3A; libjuice ↔ custom ICE) plugs in through one of these. |

### Data flow, in one paragraph

A frame enters via `IVideoSource` (or microphone capture for audio), gets RTP-packeted in L1,
sent down `ITransport`, protected by `IDTLS`/`ISRTP` on the wire. On the receive side, the
peer runs the inverse: `ITransport` → jitter buffer (`IJB`) → decoder in L2 → audio 3A
(`IAudio3A`) → `IVideoSink` / audio render. BWE feedback loops close on RTCP. Everything
above L0 is replaceable through a plugin interface — that’s why a fork-free swap to GMSSL or
a HW 3A backend is a one-CMake-option change.

Detailed design: [`docs/zh/architecture.md`](docs/zh/architecture.md) (canonical, Chinese) ·
see [ADR-012](docs/adr/ADR-012-zh-docs-layout.md) for the docs-layout decision.
English technical deep-dives are on the roadmap; the first one is
[`docs/en/architecture.md`](docs/en/architecture.md) (layers, plugin seam, data path).

---

## Benchmarks

The headline reason to choose NimRTC over libwebrtc is **size** — both binary footprint and source-tree complexity.

### Binary size (Windows x86_64, MSVC, Release)

| Artifact | NimRTC | libwebrtc (reference) |
|---|---|---|
| Static lib `nimrtc_engine` | **12.55 MB** | 150–250 MB |
| Example `loopback-p2p` (full client) | **2.42 MB** | 50–80 MB (typical WebRTC sample) |
| Example `demo-p2p` | **2.46 MB** | — |
| **Estimated static-link footprint** | **~22.4 MB** | **~100 MB minimum** |

> Measured on: Windows 10 x86_64, MSVC, Release (local `build/`, `nimrtc_engine.lib` 13,164,084 bytes = 12.55 MB; example binaries from `build/examples/Release/`). Run `python tools/benchmark_size.py build --markdown` to re-measure after any build or option change.
>
> **Note:** the static archive alone is 12.55 MB; the "~5.6 MB" figure quoted on the GitHub About page and in older docs predated the current module set and referred to an older build. The About page now quotes ~12.6 MB, matching the measured value above.

### Source-tree complexity

| Project | Source LoC | Languages |
|---|---|---|
| **NimRTC** | ~30 K (incl. vendored) | C++20 only |
| libwebrtc | ~5.5 M | C++ (mixed C++03/11/14/17) + internal bindings |

> Source-LoC numbers are rough, measured via `cloc` excluding vendored dependencies. libwebrtc's number is widely cited and varies by platform/branch.

### What this means in practice

- **Embeddable** — NimRTC links into your host app at a few MB instead of pulling in a 100+ MB blob.
- **Inspectable** — You can `grep` the entire engine source tree. Auditing a security fix or a regulatory review against libwebrtc is impractical.
- **Buildable on a laptop** — NimRTC builds end-to-end in minutes on commodity hardware. libwebrtc's source fetch alone is GB-scale.
- **Embedded-friendly** — On aarch64 with `-Os`, NimRTC's link footprint drops further; libwebrtc's is rarely deployed outside x86_64 / arm64 servers.

### Caveats

- libwebrtc numbers are **public reference values** that vary by platform, branch, and codec set. Re-validate before publishing marketing claims.
- NimRTC numbers depend on which plugins / codecs you build (`-DNIMRTC_PLUGINS_NVENC=ON` etc.). Run `benchmark_size.py` after any option change.

### Transport-floor baselines (localhost UDP loopback, v1.1)

Track A baselines are transport-floor numbers, not engine glass-to-glass claims. Typical ranges on Windows 10 x86_64 (local `build/`; loopback numbers vary run to run):

| Bench | Payload | Typical range |
|---|---|---|
| `bench_latency.json` (1000 × 172 B echo) | 172 B (~20 ms Opus mono + RTP header) | p50 **~10 µs**, p99 **~20–35 µs**, mean jitter **<1 µs** |
| `bench_dc.json` datagram plane (2000 msgs) | 256 B | **~60–80k pps / ~120–165 Mbps** |
| `bench_dc.json` datagram plane (2000 msgs) | 1200 B | **~60–80k pps / ~570–800 Mbps** |
| `bench_dc.json` bidi-stream-chunk plane (2000 msgs) | 16384 B | **~60–70k pps / ~8–9 Gbps** |
| `bench_weaknet.json` loss-5pct tier (200 × 1200 B) | 1200 B, 5% loss + 5 ms base | delivery **~0.95**, p50 **~5–7 ms**, p99 **~5–8 ms** |
| `bench_weaknet.json` jitter-100ms tier (200 × 1200 B) | 1200 B, 20 ms base + 0–100 ms jitter | delivery **1.0**, p50 **~74–76 ms**, p99 **~118–121 ms** |
| `bench_weaknet.json` cap-1mbps tier (200 × 1200 B) | 1200 B, 1 Mbps pace + 5 ms base | delivery **1.0**, p50 **~15–17 ms**, p99 **~19–31 ms** |
| `bench_weaknet_netem.json` loss-5pct tier (200 × 1200 B, Linux) | 1200 B, 5% loss + 5 ms base | delivery **~0.94–0.95**, p50 **~5.1 ms**, p99 **~5.2 ms** |
| `bench_weaknet_netem.json` jitter-100ms tier (200 × 1200 B, Linux) | 1200 B, 20 ms base + 0–100 ms jitter | delivery **1.0**, p50 **~68 ms**, p99 **~118 ms** |
| `bench_weaknet_netem.json` cap-1mbps tier (200 × 1200 B, Linux) | 1200 B, 1 Mbps pace + 5 ms base | delivery **1.0**, p50 **~15.1 ms**, p99 **~15.2 ms** |

> Reproduce with `python tools/benchmark_latency.py --count 1000`, `python tools/benchmark_dc.py`, and `python tools/benchmark_weaknet.py --count 200 --size 1200`; artifacts land in `build/e2e/bench_latency.json` + `build/e2e/bench_dc.json` + `build/e2e/bench_weaknet.json`. Exact numbers are machine- and load-dependent — the checked-in JSON is one local sample, not a pass/fail threshold. The weak-network tiers run through an in-process userspace shaper over localhost UDP (deterministic seeded impairments), so they are reproducible without root; the Linux `tc qdisc netem` counterpart is [`tools/benchmark_weaknet_netem.sh`](tools/benchmark_weaknet_netem.sh) (needs root + iproute2) and lands in `build/e2e/bench_weaknet_netem.json`. A rate-limited tier is paced at 90% of the cap and its reading includes the link's serialization time, so the numbers above are the link's delay rather than a queue the sender built up itself. Engine glass-to-glass latency/jitter/MOS still depend on platform, codec, network, and target use case — profile-specific benchmarks land once P2 (PCM tap) and P3 (BWE + ref_frame) land.

See [`tools/benchmark_size.py`](tools/benchmark_size.py), [`tools/benchmark_latency.py`](tools/benchmark_latency.py), [`tools/benchmark_dc.py`](tools/benchmark_dc.py), [`tools/benchmark_weaknet.py`](tools/benchmark_weaknet.py), and [`tools/benchmark_weaknet_netem.sh`](tools/benchmark_weaknet_netem.sh) for the measurement tools.

### Capture / encode budget (remote-desktop plan J5)

The remote-desktop plan's §B.6 makes the per-frame CPU budget an acceptance criterion, so the numbers are measured rather than asserted. [`tools/benchmark_capture_encode.py`](tools/benchmark_capture_encode.py) drives the real engine (the portable synthetic capture device → colour conversion → H.264 encode → RTP packetize) and reads the engine's own per-stage instrumentation. The committed artifact is [`docs/benchmarks/capture_encode_windows_x86_64.json`](docs/benchmarks/capture_encode_windows_x86_64.json).

Measured on the reference machine (Windows 10 x86_64, 12th Gen Intel Core i5-12400F, 6C/12T, NVIDIA GeForce RTX 3060), 1080p30:

| Path | Backend | capture | convert | encode | packetize | **total** | §B.6 total budget |
|---|---|---|---|---|---|---|---|
| Hardware | `nvenc` | 0.32 ms | 3.95 ms | **3.06 ms** | 0.01 ms | **7.34 ms** | ≤ 8 ms |
| Software | `openh264` | 0.34 ms | 4.63 ms | **22.08 ms** | 0.01 ms | **27.05 ms** | ≤ 55 ms |

The hardware encoder is **~7.2× cheaper per frame** than the software fallback on the same machine — the evidence for the plan's hardware-first default. Capture rate on the portable device at 1080p: **~257 fps (124 fps/megapixel)**.

> Reproduce with `cmake --build <build-dir> --target bench_capture_encode` then `python tools/benchmark_capture_encode.py --build-dir <build-dir> --out <path>`. The hardware row needs a build with `-DNIMRTC_PLUGINS_NVENC=ON` (and `-DNIMRTC_PLUGINS_NVDEC=ON`); without it the harness records that no hardware encoder was available rather than a fabricated number. The checked-in JSON is one local sample, not a pass/fail threshold — the software path's `convert` stage exceeds the §B.6 line on this machine because the synthetic device delivers packed BGRA on the CPU path (no zero-copy capture device), and that is reported, not hidden.

### Remote-desktop response curve (remote-desktop plan J4 / J6)

A remote-desktop session is judged on *feel*, not on throughput, so the weak-network benchmark reports the **response curve** rather than a throughput number: the ladder level vs. time, the delivered fps vs. time, the cumulative freeze count vs. time, and the latency percentiles vs. time. [`tools/benchmark_remote_desktop.py`](tools/benchmark_remote_desktop.py) runs a deterministic (seeded) synthetic remote-desktop scenario — a 30 fps source, the plan's monotone bitrate ladder, a rate-limited link with loss and jitter, a bounded transmit queue, a decoder and a display — and writes the committed artifact [`docs/benchmarks/remote_desktop_weaknet_windows_x86_64.json`](docs/benchmarks/remote_desktop_weaknet_windows_x86_64.json).

The scenario walks the link through four phases (20 Mbps → 3 Mbps → 1 Mbps → 20 Mbps) and the curve shows the ladder's reaction:

| Phase | Capacity | Delivered fps | Ladder level | Latency p50 | Freezes (cumulative) |
|---|---|---|---|---|---|
| clean | 20 Mbps | ~28.5 | 2 → 4 | ~22 ms | 0 |
| congested | 3 Mbps | ~23.5 | 4 → 1 | ~179 ms | 8 |
| collapse | 1 Mbps | ~10.8 | 1 → 0 | ~231 ms | 40 |
| recovery | 20 Mbps | ~26.2 | 0 → 4 | ~29 ms | 41 |

The ladder steps down under congestion and climbs back when the link frees up, the freezes accumulate while the link is collapsing, and the input-to-photon latency (J6 — the operator's input event to the frame that reflects it) is reported alongside: p50 ~56 ms, p95 ~452 ms over the whole run.

> Reproduce with `python tools/benchmark_remote_desktop.py` (add `--dry-run` to print the summary without writing the artifact). The run is **deterministic** — the RNG is seeded, so re-running produces the same numbers and the committed artifact doubles as a regression baseline. These are the numbers of a *model*, not of a real session; the artifact's `notes` say so. The QoE metrics themselves live in the self-contained `src/modules/rd_qoe/` module (the freeze accounting, the sharpness proxy, the bounded end-to-end latency percentiles, the viewer's frame rate, and the input-to-photon pairing).

---

## Plugin Architecture

NimRTC exposes nearly every "swappable" capability through plugin interfaces defined in [`src/plugins/include/nimrtc/plugins/*.hpp`](src/plugins/include/nimrtc/plugins/) ([ADR-001](docs/adr/ADR-001-plugin-system.md)). The engine resolves them through PAL ([ADR-009](docs/adr/ADR-009-pal-slice-1.md)).

| Aspect | Value of explicit plugin interfaces | Cost of *not* having them |
|---|---|---|
| **Backend swapping** | ICE ↔ QUIC transport, RTP debugger, 3A bypass — same engine code | Each backend forks the engine → OCP violations |
| **Test isolation** | `MockTransport` / `NullAudio3A` / `CountingJitterBuffer` injected, no mock framework needed | gmock/virtual mocks leak into production code |
| **Enterprise customisation** | GMSSL DTLS, 3A bypass, SLA instrumentation — compile-time plugin swap, single trunk | Forks drift, `#ifdef` becomes unmaintainable |
| **Third-party ecosystem** | Write `MyAudio3A : plugins::IAudio3A`, link with `-DNIMRTC_MODULE_AUDIO3A=MyAudio3A` | Users must `#include <nimrtc/audio3a/...>` — encapsulation breaks |
| **Failure-domain isolation** | Plugin interface status codes are the contract | Errors propagate inconsistently across modules |

**Comparison baseline:** GStreamer / FFmpeg / OBS / PipeWire all use plugin architectures — but in the **WebRTC** ecosystem (libwebrtc / Pion / LiveKit / mediasoup / janus), only Pion and libwebrtc internally have similar abstractions. **NimRTC exposes them publicly and runs both P2P and `relay` on the same set of interfaces** (the `relay` profile skips L2 codecs; a from-scratch SFU module is *not* a deliverable — see `docs/plan/v1.0-plan.md` §7).

Plugins are the evolution mechanism: P0–P1 use built-in implementations; P2–P3 differentiating features (dual 3A tap, intra-scheduler strict-priority ordering, ref_frame timeline) also ship as plugins (`IJB::set_render_delivered`, `IRTP::set_ref_frame`).

> **Writing a plug-in?** Start with
> [`docs/guides/plugin-author-guide.md`](docs/guides/plugin-author-guide.md) — the
> hands-on guide to the capture, codec, sink, rate-controller and audio-device
> seams (the five-step recipe, the exact registration macros, the CMake target to
> link, the zero-copy contract and the house rules). The general catalogue is
> [`docs/plugin_author_guide.md`](docs/plugin_author_guide.md); the hardware
> backend seam is [`docs/hw_plugin_seam.md`](docs/hw_plugin_seam.md).

---

## How NimRTC compares

A pragmatic matrix for evaluators — read across the rows that matter to you:

| | **NimRTC** | **libwebrtc** | **Pion** | **mediasoup** | **LiveKit** |
|---|---|---|---|---|---|
| **Language** | C++20 | C++ (mixed C++03/17) | Go | C++ | Go |
| **P2P client + relay from one codebase** | ✅ | ⚠️ libwebrtc + separate server | ❌ | ❌ SFU only | ❌ SFU only |
| **Public plugin seam** | ✅ every layer | ❌ internal | ⚠️ partial | ⚠️ server-side | ⚠️ server-side |
| **Static-link footprint** | **12.55 MB** | 150–250 MB | n/a (Go) | server-side | server-side |
| **Embedded Linux aarch64** | ✅ CI green | ⚠️ unmaintained ports | ❌ | ❌ | ❌ |
| **GM/T (GMSSL) crypto swap** | ✅ plugin swap, no fork (DTLS layer) | ❌ patch and rebuild | ❌ | ❌ | ❌ |
| **AI Agent / 3A-bypass hooks** | ✅ `pre/post-3a` PCM tap (P2) | ❌ APM is opaque | ❌ | ❌ | ❌ |
| **ref_frame / frame-aligned timeline** | 🚧 P3 | ❌ | ❌ | ❌ | ❌ |
| **Wire-level Chrome interop** | ✅ Case D green (media over DTLS-SRTP) + Case E green (data over Chrome WebTransport JS API) | ✅ | ✅ (Go-only) | ✅ via browser SDK | ✅ via browser SDK |
| **Production maturity (2026)** | Stable (v1.3.1 published) | Production-grade | Production-grade | Production-grade | Production-grade |

**Where NimRTC wins outright:** aarch64 embedded, GM/T crypto path (DTLS layer), AI Agent hooks, single-trunk
P2P+relay (where `relay` is the single-strategy gateway profile that compiles out L2 codecs; a from-scratch SFU module is not a deliverable — see `docs/plan/v1.0-plan.md` §7, BDFL 2026-10-19).
**Where NimRTC loses:** ecosystem breadth, codec coverage, browser-engine parity, and
years of hardening. Pick accordingly.

---

## Profiles

Profiles are **compile-time configurations**, not runtime dispatch. Format: see [ADR-010](docs/adr/ADR-010-profile-json-format.md) (JSON is the first-party format).

| Profile | Layers | Use case |
|---|---|---|
| `call` | L0+L1+L2+L3 | 1:1 bidirectional voice/video call — the default P2P client (Chrome interop) |
| `transport` | L0+L1+L3 (**skips L2**)| Embedded ICE/DTLS-SRTP gateway — pure passthrough, no media processing |
| `relay` | L0+L1+L3 (**skips L2**)| Server-side forwarding without re-encoding |
| `agent` | L0+L1+L2+L3 | AI Agent SDK (voice/text, 1:1) — timeline + DC |
| `agent-gateway` | L0+L1+L2 (tap enabled) | AI Agent ingress — dual PCM tap + 3A bypass |
| `agent-low-latency` | L0+L1+L2+L3 | Agent pipeline where latency dominates (20 ms JB, AGC off) |
| `relay-agent` | L0+L1+L3 | Relay + AI Agent hybrid (N:1), timeline re-calibration |
| `teleop` | L0+L1+L2+L3 | Robot / embodied-AI teleoperation — intra-scheduler strict-priority ordering (DC-2 scope note applies) |
| `live` | L0+L1+L2+L3 | One-way broadcast / live streaming |
| `remote-desktop` | L0+L1+L2+L3 | Remote-desktop scene — screen content (`video_content_type="screen"`), 720p resolution floor, smoothness-first ladder, control plane on a separate `raw-udp-arq` stack. Shipped in v1.2.0. |

> Full matrix (10 profiles — all 10 shipped through v1.2.0 — with per-field JB / 3A / BWE /
> DC settings) lives in [`docs/profiles.md`](docs/profiles.md). `cloudgame` (cloud rendering /
> streaming) is a **long-term candidate and is not in the shipped Profile set** — see
> [`docs/plan/v1.3-plan.md`](docs/plan/v1.3-plan.md).
>
> The `profiles/` directory also carries two **unregistered** JSON files, `sfu.json` and
> `sfu-agent.json`. They carry the `sfu_enabled` marker and the `sfu-relay` transport
> strategy, but there is no `kProfileSfu` constant and they are not part of the shipped
> Profile set — the from-scratch SFU module was closed as NO on 2026-10-19
> (see `docs/plan/v1.0-plan.md` §7).

---

## Differentiated capabilities (for AI Agent / teleop / embedded)

These are **P2 / P3 targets**, not P0 features — listed here so you can plan ahead.

| Need | NimRTC differentiation | Status in current OSS WebRTC |
|---|---|---|
| **3A bypass** — Agent feeds PCM to ASR | `pre-3a / post-3a` dual PCM tap | WebRTC APM is opaque; no PCM mid-pipeline hook |
| **Ordered control vs media inside one Scheduler** — same-queue ordering, not cross-connection pre-emption | DC-2 strict-priority ordering applies only to packets enqueued into the same `Scheduler` instance. Under the default `web_transport` backend, media (Case D, DTLS-SRTP over ICE/UDP) and data (Case E, WebTransport over QUIC) are **two independent connections with independent congestion control**, so a video-heavy media path cannot starve — and cannot be pre-empted by — the data path at the wire level. The legacy `"sctp"` backend does not put the two planes on one connection either — it is an in-process loopback socket that never reaches a peer — so today no NimRTC backend gives the data plane wire-level priority against the media plane. See `src/modules/sched/include/nimrtc/sched/sched.hpp` § Scope note | DTLS-SCTP / DataChannel is best-effort only |
| **Capture-to-decision alignment** — Agent decisions tied to video frames | `ref_frame` timeline API | libwebrtc has no such abstraction; apps must build their own |

---

## Roadmap

The project now plans in **versioned tracks** rather than the old P1–P4 ladder. The
authoritative plan documents are `docs/plan/v1.*-plan.md`.

| Version | Label | Scope | Status |
|---|---|---|---|
| **v1.0.x** | Stable | WebTransport / msquic data plane (DC-1), intra-scheduler ordering (DC-2, see `sched.hpp` § Scope note), Chrome e2e Case D + E | ✅ **v1.0.2 published** 2026-11-03 |
| **v1.1** | Quality + Packaging + Hardening | Reproducible transport-floor benchmarks with CI artifacts; install rules + `NimRTCConfig.cmake` so `find_package(NimRTC)` works from an installed tree; APM prebuilt shipped with it; release hardening (signed tags, four-platform release legs); transport-stack residuals (`ISctpSocket` lifecycle, ICE `last_recv_packet()` demux, unified `make_transport_instance()`, ARQ tech-preview labelling); media/RTP (SDP `a=rtpmap` video clock rate, p99 strategy validator); DTLS P2 (IPv6 `set_peer()`, NAT-rebinding `rehandshake()`, pump re-entrancy guard); weak-network quality chain (simplified Goog-CC-style BWE, unified adaptive JB, RTCP feedback loop, netem weak-network baselines); `ref_frame` and command-to-frame APIs promoted to the engine's public surface; engine-level video stats; GMSSL vendoring as a submodule + SRTP backend seam; engine source split | ✅ **shipped in v1.2.0** 2026-11-18 |
| **v1.2** | Convergence + Observability | The eight convergence gates (Track E): frozen public-header baseline, every adapter leaf compiled on macOS + Linux, the vendored AEC measured at 30.35 dB ERLE, both Chrome Case E planes asserted in CI, the DXGI zero-copy hand-off, the ABR behaviour measured on a saturated link, the vendored `usrsctp` tree removed, and the release notes themselves; plus the `getStats()` observability surface (Track S): the snapshot lifecycle, per-SSRC inbound RTP stats, the RTCP feedback broken down by type, the transport / data-channel / remote-desktop planes, and a **145-field stable field set** that CI derives from the header | ✅ **v1.2.0 published** 2026-11-18 |
| **v1.3** | Resilience + Quality (Track Q) | Graceful degradation under a hostile network: a mid-stream parameter-set change decodes on its own (Q1 / Q1b), the audio jitter buffer's memory is bounded and the bound is reported (Q2), retransmissions travel on their own RFC 4588 stream (Q3), the receiver's RTCP feedback is bounded and its two doors are countable (Q4), the soak can impair the network *and* drive the engine across a simulated NAT with the 24 h window archived (Q5), the picture is aligned to the sound (Q6), the hardware codec path is exercised end-to-end by a re-runnable job (Q7) | ✅ **v1.3.1 published** 2026-11-24 (patch) · v1.3.0 published 2026-11-20 |
| **v1.4** | Transport + Reach | The real TURN / TLS transport (N1), the macOS downstream proof (N9), the native `coturn` CI leg (N5-2), the engine decomposition's remaining four behaviours | 🟡 started — see [`docs/plan/v1.4-plan.md`](docs/plan/v1.4-plan.md) |
| **v1.2+** | — | SM4-GCM SRTP implementation, `cloudgame` (long-term candidate), `takeover` (remote-vehicle takeover, P4) | ⏸️ planned |
| — | Closed | In-process SFU module (`nimrtc_sfu`), DC forwarding policy (DC-3), `sfu-relay` benchmark (BENCH-1) | ❌ **NO** — closed 2026-10-19, BDFL: SFU is not a project core goal (`docs/plan/v1.0-plan.md` §7) |

Full roadmap: [`docs/zh/architecture.md`](docs/zh/architecture.md) §13 ·
[`docs/plan/v1.4-plan.md`](docs/plan/v1.4-plan.md).

**How far is this from production?** The cross-release answer lives in one
document: [`docs/plan/production-readiness.md`](docs/plan/production-readiness.md) —
a "done for production" definition that aggregates every release's DoD and
names what is **not reachable in-tree** (the external security audit, the AMF
AV1 hardware leg, an SM4-GCM peer for the national-crypto end-to-end proof, a
second physical host for the archived two-machine run, and the OHOS SDK on the
host).

---

## Current progress (v1.3.1 published — main ahead)

What you can do today. The table below covers what shipped **up to and including v1.3.1**
(the published release); the block after it lists the work that is **landed on `main` but not
yet published**.

| Capability | Status | Shipped in |
|---|---|---|
| v0.10 design + ADR decisions landed (ADR-009 / 010 / 011 / 012) | ✅ | v0.10 |
| Scaffolding — CMake, 4-platform CI, vendored deps | ✅ | v0.9.2 |
| Vendored libs (wolfSSL / libsrtp / libopus / libjuice / WebRTC APM) | ✅ | v0.9.2 |
| Chrome ↔ NimRTC P2P audio + video interop (Case D, Windows) | ✅ | v0.9.2 |
| 4-platform CI green — Win / Linux x86_64 / macOS arm64 / Linux aarch64 | ✅ | v0.9.2 |
| RFC 7587 Opus packetise / depacketise complete | ✅ | v0.9.2 |
| PAL Slice 1 — plugin-capability resolution, zero runtime overhead | ✅ | v0.10 |
| PAL Slice 2 — explicit `kDefaultRegistrars[]` self-registration table | ✅ | v0.10.1 (retroactively attributed in v0.10.3) |
| PAL Slice 3 — `NIMRTC_PLUGIN_ID()` compile-time-unique plugin id wrapper | ✅ | v0.10.1 (retroactively attributed in v0.10.3) |
| PAL Slice 4 — DTLS session factory via registry hook (`get_dtls_session("wolfssl")`) | ✅ | v0.10.2 |
| PAL Slice 5 — SCTP seam (`SctpStubFactory` id=`"stub"`) and interface wiring | ✅ | v0.10.2 |
| PAL Slice 6 — Raw UDP bypass (`ArqRawUdp` id=`"arq"`) + 4/4 real-loopback test | ✅ | v0.10.2 |
| PAL Slice 7.5 — `WebRtcClassicStackFactory` (id=`"webrtc-classic"`) | ✅ | v0.10.3 |
| PAL Slice 8 — 4 typed transport-layer registry hooks | ✅ | v0.10.2 |
| TAP-1 — PCM tap on WebRTC APM (`set_pre_process_tap` / `set_post_process_tap` + int16 ASR variant) | ✅ | v0.11.0 |
| TPAL-4 cleanup — `EngineConfig::dtls_name` field for DTLS backend selection | ✅ | v0.11.0 |
| PROFILE-1 — 5-variant Profile library (`relay` / `transport` / `agent` / `agent-gateway` / `relay-agent`), JSON schema v1.0 canonical | ✅ | v0.11.0 |
| Profile regression — `JsonFileMatchesBuiltinConstant` field-equality test across 32 subtests | ✅ | v0.11.0 |
| DEMO-1 — `demo-agent-gateway` (PCM tap → ASR/LLM mock using `agent-gateway` Profile) | ✅ | v0.11.0 |
| DISC-1 — GitHub Discussions enabled | ✅ | v0.11.0 |
| RFC-1 — RFC 001 (PCM Tap) Final | ✅ | v0.11.0 |
| Chrome ↔ NimRTC media interop e2e (Case D, all four platforms) | ✅ | v0.11.0 |
| TPAL-5 — SCTP usrsctp production backend (`UsrsctpSocketFactory` id=`"usrsctp"`) | ❌ **Closed — removed** | The `usrsctp` backend and its vendored tree were **deleted** in v1.2.0 (plan E7); the class no longer exists. `"stub"` is now the only registered SCTP id, and the production data plane is WebTransport over QUIC. See `docs/plan/v1.2-next-plan.md` §3 Track E (E7). |
| ADR-014 — WebTransport / QUIC vendor decision (msquic chosen) | ✅ | v0.14.0 |
| DC-1 (WebTransport / msquic data plane) — msquic integration, `WebTransportMsQuicSession`, `WebTransportDataChannel`, `test_web_transport_msquic` 12/12, `test_web_transport_data_channel` 17/17, `test_datachannel_engine` 5/5 | ✅ | v0.14.0-beta.1 |
| DC-1 — Chrome e2e Case E (data exchange via the WebTransport JS API, not `createDataChannel()`) | ✅ **PASS E1–E6** | Chrome ↔ NimRTC datagram + bidi-stream echo (via `new WebTransport(url)`) PASS via `tests/chrome_interop_harness/run_webtransport_harness.py` + `interop/chrome/test_chrome_webtransport.html` against `examples/demo-wtserver`. Landed in v0.15.0, frozen in v1.0.0. |
| DC-2 — transport-layer (L1) strict-priority send scheduling within the `Scheduler` (RTP × DC ordering) | ✅ (intra-scheduler ordering only — see `sched.hpp` § Scope note; not a wire-level cross-connection guarantee under the default `web_transport` backend) | `src/modules/sched/tests/test_sched_priority_dc.cpp` 17/17; landed in v1.0.0. |
| SFU-1 — In-process SFU relay (`nimrtc_sfu` module, BUNDLE/rtcp-mux) | ❌ **Closed — NO** | Closed 2026-10-19 (BDFL: SFU is not a project core goal); off the critical path. See `docs/plan/v1.0-plan.md` §7 + §12.5. |
| DC-3 — DC forwarding policy in SFU relay context | ❌ **Closed — NO** | Inherits from SFU-1 (closed 2026-10-19). |
| BENCH-1 — `sfu-relay` benchmark pps/Mbps | ❌ **Closed — NO** | Inherits from SFU-1 (closed 2026-10-19). |
| H.264 hardware backends — NVENC encoder (Win/Linux), AMF encoder (Win), QSV encoder (Win/Linux), VA-API encoder (Linux), DXVA decoder (Win), OpenH264 software fallback | ⚠️ **opt-in, not in the default build** — every `NIMRTC_PLUGINS_*` switch is **OFF** by default and the AMD / Intel / VA-API / DXVA paths additionally need the vendor SDK the CMake probe looks for. The **real** software codec (the vendored OpenH264) is behind `NIMRTC_PLUGINS_OPENH264=ON`. See the [H.264 backend matrix](docs/hw_plugin_seam.md#111-backend-matrix). | v0.9.2 (the seam ids); the OpenH264 path is later |
| H.264 hardware **decoding** — NVDEC (Win/Linux), VideoToolbox (macOS) | ✅ **implemented** — `src/modules/nvcodec/` ships a real CUVID decoder (parser + decoder + NV12 surface → host copy), driven by runtime dynamic loading of `nvcuvid.dll` / `libnvcuvid.so`, **and** the Apple VideoToolbox backend (`src/modules/nvcodec/src/videotoolbox_decoder.cpp`, against `VTDecompressionSession` + `CVPixelBuffer`). `MediaCodec` (Android) remains **not implemented** — the backend entry exists so the seam stays stable, but `create()` returns `nullptr` and `available()` returns `false`; use the software H.264 path there. See the [H.264 backend matrix](docs/hw_plugin_seam.md#111-backend-matrix). | v1.1 (NVDEC) / v1.4 (VideoToolbox) |
| H.265 (HEVC) video codec — end to end | ⚠️ **implemented, but hardware- or stub-only** — `src/modules/h265/` registers a video-codec plugin under the id `"h265"` (the spelling `EngineConfig::video_codec_name` uses). The RTP payload format is **RFC 7798** (single NAL unit, AP type 48, FU type 49 with a 6-bit `FuType`), and the SDP parameters are RFC 7798 too (`profile-id`, `level-id`, `tier-flag`, `tx-mode="SRST"`, `sprop-vps` / `sprop-sps` / `sprop-pps`). The **only real H.265 codec in the tree is the NVENC / NVDEC hardware path** (`NIMRTC_PLUGINS_NVENC=ON` / `NIMRTC_PLUGINS_NVDEC=ON`); there is **no bundled H.265 software codec** — without a hardware backend the module falls back to a *stub* that emits a synthetic bitstream, so "H.265 works" is only true on a machine with an NVIDIA GPU. | v1.2 |
| AV1 video codec — end to end | ⚠️ **implemented — hardware, real software codecs, or stub** — `src/modules/av1/` registers a video-codec plugin under the id `"av1"`. The RTP payload format is **draft-ietf-payload-av1** (aggregation header, LEB128 lengths, Annex-B framing, OBU reassembly). The SDP side is the AV1 Unified Plan `a=fmtp:` body. The **real** AV1 paths are the **NVENC / NVDEC hardware** encode/decode, the vendored **dav1d software decoder** (`NIMRTC_PLUGINS_DAV1D=ON`), and the vendored **SVT-AV1 software encoder** (`NIMRTC_VENDORED_SVT_AV1=ON`, **default OFF**); with both software options off, the AV1 software encode path is the synthetic stub. | v1.2 |

### Shipped in v1.3.0 (landed on the trunk, then cut)

These shipped in the **`v1.3.0`** release: `CHANGELOG.md` carries the
`## [1.3.0] - 2026-11-20` section, the tag is cut and signed, and the four platform bundles
are published. This is the **Track Q** line — the engine now degrades gracefully under a
hostile network.

| Capability | Status | Track |
|---|---|---|
| A mid-stream parameter-set change decodes on its own — **no key-frame round trip, no PLI on the wire** — proven on H.264 (software) and on H.265 (NVDEC) | ✅ landed | v1.3 Q1 / Q1b |
| The audio jitter buffer's memory is **bounded**, and the bound is **reported** | ✅ landed | v1.3 Q2 |
| Retransmissions travel on their own **RFC 4588** stream | ✅ landed | v1.3 Q3 |
| The receiver's RTCP feedback is **bounded**, and its two reasons for a key-frame request are **distinguishable** | ✅ landed | v1.3 Q4 |
| The soak can now **impair the network** *and* drive the engine, across a simulated NAT; the 24 h window is archived with its netem parameters | ✅ landed | v1.3 Q5 |
| The picture is **aligned to the sound** (the video half of R3 — the audio half shipped in `v1.2.0`) | ✅ landed | v1.3 Q6 |
| The hardware codec path is exercised end-to-end by something that **re-runs**, on a self-hosted GPU runner, with a filed `PASS` record | ✅ landed | v1.3 Q7 |

### Shipped in v1.2.0 (landed on the trunk, then cut)

These shipped in the **`v1.2.0`** release: `CHANGELOG.md` carries the
`## [1.2.0] - 2026-11-18` section, the tag is cut and signed, and the four platform bundles
are published.

| Capability | Status | Track |
|---|---|---|
| Packaging — `NIMRTC_INSTALL=ON` install rules (`cmake/NimRTCInstall.cmake`) producing `include/` + `lib/` + `lib/cmake/NimRTC/`; `find_package(NimRTC 1.0 REQUIRED)` consumer verified downstream on Windows and on Linux via the `ci.yml` install + downstream-proof leg | ✅ landed | v1.1 Track D |
| The installed bundle now carries the WebRTC APM prebuilt + its link-order manifest, so a downstream consumer links the real AEC/ANS/AGC | ✅ landed | v1.1 Track D |
| Transport-floor benchmark artifacts in CI (`bench_latency.json`, `bench_dc.json` as 14-day artifacts) | ✅ landed | v1.1 Track A |
| `ISctpSocket::open()/close()` lifecycle; `IICETransport::last_recv_packet()` + in-stack demux; unified `make_transport_instance()`; ARQ stack labelled tech-preview | ✅ landed | v1.1 Track Ts |
| Non-standard video clock rate negotiated from SDP `a=rtpmap`; `max_p99_ms` strategy validator (opt-in enforcement) | ✅ landed | v1.1 Track M |
| DTLS IPv6 `set_peer()` via `getaddrinfo`; NAT-rebinding `rehandshake()`; pump re-entrancy guard test | ✅ landed | v1.1 Track Dtls |
| Shared adaptive jitter strategy (`src/modules/jb_strategy`): RFC 3550 jitter estimator + "base + 4·J" target delay, shared by the audio and video jitter buffers; video adaptive playout is opt-in | ✅ landed | v1.1 Track Q2 |
| 3A stage brought in line with its own contract (input-domain level meters, honoured VAD / level flags, real APM reference signal, engine no longer mutates the caller's PCM) | ✅ landed | v1.2.0 (fix landed after v1.0.2) |
| libsrtp converted to a real git submodule; the vendor manifest now distinguishes verified submodules from checked-in trees | ✅ landed | v1.2.0 (chore landed after v1.0.2) |
| Simplified Goog-CC-style BWE (opt-in, AIMD stays the default; delay + loss hybrid estimation, not a full trendline port), RTCP feedback loop, netem weak-network baselines, engine-level `ref_frame` / video stats, GMSSL vendoring + SRTP seam, engine source split | ✅ landed | v1.1 Tracks Q1 / Q3 / Q4 / T / V / X / R |
| **Remote-desktop track** — the capture-device seam (`IVideoCapture`) with the **synthetic** device plus the **Windows DXGI Desktop Duplication** and **Windows Graphics Capture** backends, the **macOS ScreenCaptureKit** and **Linux PipeWire / X11** adapters, and the `windows-dxgi` / `windows-wgc` / `macos-screencapturekit` / `linux-pipewire` / `linux-x11` / `synthetic` capture ids | ✅ landed | remote-desktop plan A1–A8 |
| **Video sink seam + renderers** — `IVideoSink` gains the **GPU-surface delivery path** (`GpuBuffer`); the shipped renderers are `headless`, `pinned`, **`d3d11`** (Windows), **`metal`** (macOS) and **`egl`** (Linux). The `d3d11` / `metal` / `egl` factories exist on every platform so a configuration naming them resolves, but on a non-matching platform `open()` reports `kErrUnsupported` | ✅ landed | remote-desktop plan E1–E8 |
| **Codec seam split + backend selector** — `IVideoEncoder` / `IVideoDecoder` (the combined `IVideoCodec` is now a deprecated compatibility shim), plus `EngineConfig::video_codec_backend` = `auto` / `hardware` / `software`. The real software codecs are the vendored **OpenH264** (H.264), **dav1d** (AV1 decode) and **SVT-AV1** (AV1 encode, behind `NIMRTC_VENDORED_SVT_AV1`); H.265 *encode* is **NVENC-only**, and the synthetic stubs remain the always-available fallback | ✅ landed | remote-desktop plan B1–B4 |
| **Video rate controller** — the `IVideoBitrateController` seam and the `video-bitrate-control` module: the resolution / fps / bitrate ladder, the resolution floor and the keyframe-cost budget. The encoder stays **passive** — the engine turns the controller's level into a `VideoEncoderParams` and pushes it | ✅ landed | remote-desktop plan D1–D4 |
| **Audio device layer** — the `IAudioSource` / `IAudioSink` seams and the `audio_device` module with the **PortAudio** backend plus the synthetic device the tests run on | ✅ landed | remote-desktop plan F1–F2 |
| **`remote-desktop` Profile + profile schema v1.2** — `profiles/remote-desktop.json` (screen content, 720p floor, smoothness ladder, control on a separate stack) and the additive [`profiles/schema/profile-v1.2.json`](profiles/schema/profile-v1.2.json) | ✅ landed | remote-desktop plan K3–K4 |
| **Signalling guide + reference signalling service** — [`docs/guides/remote-desktop.md`](docs/guides/remote-desktop.md) and the Python reference service under [`examples/remote-desktop/`](examples/remote-desktop/) | ✅ landed | remote-desktop plan I1–I2 |
| **Capture / encode budget benchmark** — [`tools/benchmark_capture_encode.py`](tools/benchmark_capture_encode.py) and the committed artifact [`docs/benchmarks/capture_encode_windows_x86_64.json`](docs/benchmarks/capture_encode_windows_x86_64.json) | ✅ landed | remote-desktop plan J5 |
| OHOS Stage 1 toolchain proof (`debug.ohos-arm64` zero errors, no unresolved symbols) | ⏸️ blocked — no OHOS SDK on this host | v1.1 Track O1 |

### Landed on `main`, not yet published

These are in the trunk and are **not** in the published v1.3.0 bundle — the `v1.4` line.
See [`docs/plan/v1.4-plan.md`](docs/plan/v1.4-plan.md).

| Capability | Status | Track |
|---|---|---|
| The **real TURN / TLS** transport (deferred out of v1.3) | 🟡 in progress | v1.4 N1 |
| The **macOS downstream proof** and the **native `coturn`** CI leg | 🟡 in progress | v1.4 N5-2 / N9 |
| The **H.265 parameter-set assertion's software half** (the Q1 half v1.3 deferred) | **closed 2026-11-23** — the hardware half (Q1b) ran and passed on an RTX 3060 / driver 616.92; the software half stays deferred, because there is still no software H.265 decoder to assert on | v1.3 §9 |

> v1.3.0 is the **published Stable** release — public API frozen per ADR-015
> (`NIMRTC_API_VERSION` = 10300, `NIMRTC_API_VERSION_PRE_RELEASE` = `""`);
> WebTransport / msquic data plane (DC-1) + intra-scheduler ordering (DC-2, see `sched.hpp` § Scope note);
> Chrome e2e Case E (DataChannel over the WebTransport JS API — `new WebTransport(url)`, **not** `RTCPeerConnection.createDataChannel()`; standard WebRTC DataChannel interop is **not** claimed; Firefox/Safari WebTransport support is incomplete) **PASS E1–E6** —
> datagram + bidi-stream echo against `examples/demo-wtserver` via
> `tests/chrome_interop_harness/run_webtransport_harness.py`.
> `EngineConfig::datachannel_backend` defaults to `"web_transport"`; the `"sctp"`
> backend was retired from the public selectors in v1.2.0 (it was an in-process
> loopback socket that could never reach a peer).
> `WebTransportDataChannel` (id `"web_transport"`) is the production backend per ADR-014.
> **In-process SFU relay (`nimrtc_sfu`), DC forwarding policy (DC-3), and `sfu-relay`
> benchmark (BENCH-1) were closed as NO on 2026-10-19** per `docs/plan/v1.0-plan.md` §7
> (BDFL: SFU is not a project core goal); they stay off the critical path.

---

## Platform support

| Platform | Arch | Status |
|---|---|---|
| Windows | x86_64 | ✅ Supported |
| Linux | x86_64 | ✅ Supported |
| macOS | arm64 | ✅ Supported |
| Linux | aarch64 | ✅ Supported (compile-green; deployment validate on target hardware) |

Details in [CHANGELOG](CHANGELOG.md) "Platform support matrix".

**Device backends are platform-specific** (the *engine* is cross-platform; the
*devices* are not):

| Device layer | Windows | Linux | macOS |
|---|---|---|---|
| **Video capture** | `windows-dxgi` (DXGI Desktop Duplication), `windows-wgc` (Windows Graphics Capture), `synthetic` | `linux-pipewire` (XDG Desktop Portal / Wayland), `linux-x11`, `synthetic` | `macos-screencapturekit`, `synthetic` |
| **Video renderer** | `d3d11`, `headless`, `pinned` | `egl`, `headless`, `pinned` | `metal`, `headless`, `pinned` |
| **Audio device** | `portaudio` (WASAPI / MME / DSound / ASIO), `synthetic` | `portaudio` (ALSA / JACK / PulseAudio), `synthetic` | `portaudio` (Core Audio), `synthetic` |

The `d3d11` / `metal` / `egl` factories are registered on **every** platform so a
configuration naming one resolves, but on a non-matching platform `open()` reports
`kErrUnsupported` — the renderer is a Windows / macOS / Linux capability, not a
cross-platform one. The **synthetic** capture and audio devices are the ones the
test suite runs on, on every leg.

---

## Build & CI

### CMake options

| Option | Default | Effect |
|---|---|---|
| `NIMRTC_BUILD_TESTS` | **ON** | Build gtest unit tests |
| `NIMRTC_BUILD_EXAMPLES` | OFF | Build the `loopback-p2p` smoke example |
| `NIMRTC_BUILD_DOCS` | OFF | Build Doxygen API docs |
| `NIMRTC_VENDORED` | **ON** | Use vendored `src/third_party/*` libraries |
| `NIMRTC_ASAN` | OFF | AddressSanitizer (Debug + GCC/Clang/MSVC ≥ 2019) |
| `NIMRTC_UBSAN` | OFF | UndefinedBehaviorSanitizer |
| `NIMRTC_WARNINGS_AS_ERRORS` | **ON** | Treat warnings as errors |
| `NIMRTC_VENDORED_WEBRTC_APM` | **ON** | Use vendored WebRTC APM library |
| `NIMRTC_INSTALL` | OFF | Enable `install()` rules — `include/` + `lib/` + `lib/cmake/NimRTC/` (Track D packaging) |
| `NIMRTC_ENABLE_DTLS_GMSSL` | OFF | Build the GMSSL-backed DTLS factory (id=`gmssl`); uses the vendored submodule at `src/third_party/gmssl/src` (pin v3.2.0), default OFF so non-GM builds pay zero cost |
| `NIMRTC_PLUGINS_NVENC` | OFF | NVIDIA NVENC H.264 **encoder** (Win/Linux) |
| `NIMRTC_PLUGINS_NVDEC` | OFF | NVIDIA NVDEC H.264 **decoder** (Win/Linux) — CUVID parser + decoder via runtime dynamic loading of `nvcuvid.dll` / `libnvcuvid.so`; the decoder is a separate one-way backend and is paired with the encoder through the `HwCompositeCodec` adapter so a single `IVideoCodec` covers both directions. |
| `NIMRTC_PLUGINS_AMF` | OFF | AMD AMF (Windows) |
| `NIMRTC_PLUGINS_QSV` | OFF | Intel QSV via libvpl/oneVPL |
| `NIMRTC_PLUGINS_DXVA` | OFF | Microsoft DXVA/MF (Windows) |
| `NIMRTC_PLUGINS_VAAPI` | OFF | Linux VA-API |
| `NIMRTC_PLUGINS_OPENH264` | OFF | OpenH264 **software** H.264 encoder + decoder — the real software codec (vendored `src/third_party/openh264/`); without it the H.264 path falls back to the synthetic stub |
| `NIMRTC_PLUGINS_DAV1D` | **OFF** (default) | dav1d **software** AV1 **decoder** (vendored `src/third_party/dav1d/`) — the default is **OFF** by decision (plan §6 V3-1: binary size is a published selling point + CI already proves the software path), so `dav1d` ships as a **documented opt-in variant**; `=ON` enables the real software AV1 *decode* path. The software AV1 *encode* half is the vendored **SVT-AV1** — see `NIMRTC_VENDORED_SVT_AV1` |
| `NIMRTC_VENDORED_SVT_AV1` | **OFF** (default) | Vendored **SVT-AV1** software AV1 **encoder** (`src/third_party/svt-av1/`) — the software AV1 *encode* half of the AV1 round-trip; **default OFF** (the build is heavy — upstream's x86 fast paths need NASM on Windows — and GPU hosts use the NVENC AV1 path instead). With it OFF the `svt_av1` row is **absent** from the AV1 backend registry (plan B11: "the build still configures and the plug-in is absent"); with it ON the software AV1 path encodes real AV1 that dav1d decodes |
| `NIMRTC_VENDORED_LIBYUV` | **ON** | The vendored libyuv SIMD scaler; with it off the module still compiles and the scaler reports "unavailable" |

> Per-module `NIMRTC_MODULE_*` switches (RTP, SDP, JB, JB_STRATEGY, BWE, AUDIO3A, ICE, SRTP,
> DTLS, OPUS, SCHED, DATACHANNEL, SESSION, ASSEMBLY, VIDEO_*) are also available and all
> default to **ON**; see the root `CMakeLists.txt`. The remote-desktop modules
> (`NIMRTC_MODULE_VIDEO_CAPTURE`, `NIMRTC_MODULE_VIDEO_SINK`,
> `NIMRTC_MODULE_VIDEO_BITRATE_CONTROL`, `NIMRTC_MODULE_AUDIO_DEVICE`,
> `NIMRTC_MODULE_RD_INPUT`, `NIMRTC_MODULE_RD_QOE`) follow the same rule.

### Repository layout

```
nimrtc/
├── CMakeLists.txt             # Root CMake (C++20, options above)
├── CMakePresets.json          # Presets: dev, debug, release, asan, ci.{linux,windows,macos}
├── docs/                      # Technical doc (zh/en), ADRs, plans, security notes
├── examples/
│   ├── loopback-p2p/          # Two-agent ICE handshake smoke test
│   ├── demo-p2p/              # Full P2P client demo
│   ├── demo-wtserver/         # WebTransport / QUIC server (Case E peer)
│   ├── demo-agent-gateway/    # PCM tap → ASR/LLM mock on the `agent-gateway` profile
│   ├── remote-desktop/        # Reference signalling service + client for the remote-desktop scene
│   └── wasm-demo/             # /wasm/ landing page
├── profiles/                  # Profile library — one JSON per shipped Profile (10)
├── src/
│   ├── core/                  # bytes.hpp, log, time, status codes (L0)
│   ├── log/                   # Logger implementation
│   ├── engine/                # NimRTCEngine façade (top-level entry)
│   ├── dtls/                  # DTLS seam — wolfSSL + GMSSL backends
│   ├── sctp/                  # SCTP seam — stub only (usrsctp removed in v1.2.0)
│   ├── transport/             # Transport stacks + strategies (webrtc-classic, raw-udp-arq, sfu-relay)
│   ├── raw_udp/              # Raw UDP transport
│   ├── web_transport/         # WebTransport / QUIC session (msquic)
│   ├── modules/               # 40 self-contained modules (see below)
│   ├── plugins/               # Public plugin interfaces (ADR-001)
│   └── third_party/           # Vendored deps (see table below)
├── tests/                     # Cross-module gtest integration tests
├── interop/                   # Chrome interop harness (media + WebTransport DataChannel)
├── cmake/                     # Shared CMake helpers
├── tools/                     # Vendor scripts, benchmarks, fuzzers, profiling helpers
└── .github/workflows/         # ci.yml · interop.yml · release.yml · wasm-demo-pages.yml
```

The `src/modules/` tree holds 40 self-contained modules — each with its own
`CMakeLists.txt` + `include/` + `src/` + `tests/`:

`assembly` · `audio3a` · `audio_device` · `audio_rx` · `av1` · `bwe` ·
`datachannel` · `dtls` · `dtmf` · `h264` · `h265` · `ice` · `jb` ·
`jb_strategy` · `net_feedback` · `nvcodec` · `opus` · `pacing` · `raw_udp` ·
`rd_input` · `rd_qoe` · `rtp` · `sched` · `sctp` · `sdp` · `session` · `srtp` ·
`transport` · `video_bitrate_control` · `video_capture` · `video_frame` ·
`video_jb` · `video_payload` · `video_pipeline` · `video_rtcp_feedback` ·
`video_sdp_attributes` · `video_sink` · `video_source` · `video_stats` ·
`web_transport`

### Vendored third-party versions

Pinned in [`src/third_party/vendor.json`](src/third_party/vendor.json) (SHA-verified by
`tools/check_vendor.py` in CI). The **Submodule** column distinguishes a real git submodule
(gitlink in the index) from a tree that is still checked into this repository.

| Library | Version | Path | Submodule |
|---|---|---|---|
| `wolfssl` | v5.9.2-stable | `src/third_party/wolfssl/src` | ✅ yes |
| `libopus` | v1.6.1 | `src/third_party/libopus/src` | ✅ yes |
| `libsrtp` | main | `src/third_party/libsrtp/src` | ✅ yes (converted 2026-11-03) |
| `nlohmann_json` | v3.11.3 | `src/third_party/nlohmann_json` | ✅ yes (header-only) |
| `googletest` | v1.12.0 | `src/third_party/googletest` | ✅ yes |
| `msquic` | master (NimRTC fork) | `src/third_party/msquic` | ✅ yes |
| `libjuice` | master | `src/third_party/libjuice/src` | ❌ checked-in tree (has a local SO_REUSEADDR patch) |
| `mbedtls` | 4.2.0 | `src/third_party/mbedtls/src` | ❌ archival only — no longer linked |
| `webrtc_audio_processing` | master | `src/third_party/webrtc_audio_processing` | ❌ fetched at build time (Meson), patched in-tree |
| `nv_codec_headers` | n13.1.15.0 | `src/third_party/nv_codec_headers` | ❌ checked-in header-only tree (pins the NVENC / NVDEC struct ABI) |
| `openh264` | v2.6.0 | `src/third_party/openh264/src` | ✅ yes (BSD-2-Clause; the real software H.264 codec) |
| `dav1d` | v1.5.1 | `src/third_party/dav1d/src` | ✅ yes (BSD-2-Clause; the real software AV1 **decoder**) |
| `svt-av1` | v4.3.0 | `src/third_party/svt-av1/src` | ✅ yes (BSD-2-Clause-Clear + AOM Patent License; the real software AV1 **encoder**) |
| `libyuv` | master (LIBYUV_VERSION 1982) | `src/third_party/libyuv/src` | ✅ yes (BSD-3-Clause; the SIMD scaler) |
| `portaudio` | master | `src/third_party/portaudio/src` | ✅ yes (MIT; the audio-device backend) |
| `libsamplerate` | master (0.2.2-20) | `src/third_party/libsamplerate/src` | ✅ yes (BSD-2-Clause; the sample-rate converter) |

> `usrsctp` was vendored under `src/third_party/usrsctp` until v1.2.0, when the
> backend and its tree were deleted (plan E7). The SCTP seam now ships the
> `"stub"` factory only.
>
> `openh264`, `dav1d` and `svt-av1` are **opt-in** (`NIMRTC_PLUGINS_OPENH264` / `NIMRTC_PLUGINS_DAV1D` /
> `NIMRTC_VENDORED_SVT_AV1`, all default **OFF**); `libyuv`, `portaudio` and `libsamplerate` default **ON**.
> There is **no system fallback** for any of them (AGENTS.md L5).

---

## FAQ

### "Could not find Ninja"

```bash
# Ubuntu / Debian
sudo apt install ninja-build
# Fedora / RHEL
sudo dnf install ninja-build
# macOS
brew install ninja
# Windows (Chocolatey)
choco install ninja
```

### MSVC errors "MSB8020" / "v143 not found"

You're in a non-VS-2022 Developer Prompt. Open **"x64 Native Tools Command Prompt for VS 2022"** and reconfigure.

### "WebRTC APM pre-built library not found"

Skip 3A entirely:

```bash
cmake --preset dev -DNIMRTC_VENDORED_WEBRTC_APM=OFF
```

Or fetch the prebuilt:

```bash
python tools/fetch_webrtc_apm.py
cmake --build build
```

### GCC too old for `-std=c++20`

| Distro | Default GCC | Upgrade |
|---|---|---|
| Ubuntu 20.04 / Debian 11 | GCC 9–10 | `sudo apt install gcc-11 g++-11 && export CC=gcc-11 CXX=g++-11` |
| Ubuntu 22.04 / Debian 12 | GCC 11–12 | ✅ Use as-is |
| Fedora 36+ | GCC 12+ | ✅ Use as-is |
| RHEL / Rocky 8 | GCC 8 | `sudo dnf install gcc-toolset-11 && source /opt/rh/gcc-toolset-11/enable` |
| CentOS 7 | GCC 4.8 | ❌ Not supported — upgrade OS or use a container |
| Arch Linux | GCC 13+ | ✅ Use as-is |
| macOS | Apple Clang | Xcode ≥ 15 required (`clang++ --version` to check) |

### Linker errors / "undefined reference"

1. Submodules not initialised — `git submodule update --init --recursive`
2. Compiler < GCC 11 — see table above
3. Stale build cache — `rm -rf build && cmake --preset dev && cmake --build build -j`

### How do I verify my toolchain without running CMake?

```bash
python tools/check_prerequisites.py             # full check
python tools/check_prerequisites.py --compiler  # compiler only
```

---

## Documentation & language notes

- **Canonical technical doc:** [`docs/zh/architecture.md`](docs/zh/architecture.md) (Chinese — see [ADR-012](docs/adr/ADR-012-zh-docs-layout.md)).
- **Architecture decisions:** [`docs/adr/`](docs/adr/) (Chinese summaries, code/identifiers in English).
- **RFCs:** [`docs/rfcs/`](docs/rfcs/) — formal design records.
  - [RFC 001: PCM tap](docs/rfcs/rfc-001-pcm-tap.md) — Final
- **Guides:** [`docs/guides/`](docs/guides/) — hands-on, task-shaped documents:
  - [Plugin author guide](docs/guides/plugin-author-guide.md) — write a capture / codec / sink / audio-device / rate-controller plug-in
  - [Remote-desktop signalling](docs/guides/remote-desktop.md) — the session and signalling seam
- **Standalone docs site:** docs-zh.nimrtc.dev — planned, **not live yet**. The live demo at
  [nimrtc.github.io/nimrtc/wasm](https://nimrtc.github.io/nimrtc/wasm/) is the currently
  reachable public artifact.

---

## Contributing & governance

- **Issues:** bugs, feature requests, interop compatibility feedback — preferred channel.
- **Pull Requests:** read [`CONTRIBUTING.md`](CONTRIBUTING.md); commits must be DCO-signed (`git commit -s`). No CLA.
- **Interop CI:** the `interop/` directory runs in CI on Windows (media Case D + DataChannel Case E). Chrome (pinned stable) is the current baseline browser; Firefox is **not** part of the automated matrix yet.
- **Security:** private channel — see [`SECURITY.md`](SECURITY.md).
- **Vendoring policy:** crypto / codecs / SCTP / 3A are vendored; RTP / RTCP / SDP / JB / BWE / ICE state machines / timeline scheduling are written in-house. See [`docs/zh/architecture.md`](docs/zh/architecture.md) §11.
- **End-to-end acceptance standards:** [ADR-011](docs/adr/ADR-011-teleop-metrics-caliber.md) clarifies that the engine carries only single-hop budget; DB31/T 1505-2024 / T/SSITS 2003-2023 are the integrator's responsibility.

---

## License

- **Project:** [Apache-2.0](LICENSE)
- **Third-party:** see [`NOTICE`](NOTICE) and [`docs/zh/architecture.md`](docs/zh/architecture.md) §11.

---

## Community

💬 **[GitHub Discussions](https://github.com/NimRTC/NimRTC/discussions)** — structured community channel.

| Category | Purpose | Who posts | Guidelines | Example topics |
|---|---|---|---|---|
| **Announcements** | Release notes, security advisories | Maintainers only | Admin-only posting; replies allowed | v0.11.0 Beta released · Security: CVE-YYYY-XXXX |
| **General** | Open Q&A, introductions, icebreakers | Anyone | One thread per topic; no feature proposals | "How does ICE candidate gathering work?" · "First time evaluating NimRTC" |
| **Ideas** | RFC-light feature proposals | Anyone | Describe the problem and a rough solution; formal RFC if it gains traction | "Add a built-in TURN fallback" · "Profile for IoT low-power mode" |
| **Show and tell** | Community-built apps, profiles, integrations | Anyone | Brief description + link to repo or demo; works in progress welcome | "NimRTC-based IoT intercom" · "Custom agent-gateway profile for healthcare" |
| **Q&A** | Usage and API questions | Anyone | One question per thread; search first | "How do I configure the PCM tap for Whisper?" · "DTLS handshake timeout on Windows" |

For templates when starting a new thread, see `.github/DISCUSSION_TEMPLATE/`.

---

## Get involved

- ⭐ **Star this repo** — it tells the next evaluator that someone else is paying attention.
- 🐛 **File an issue** — bugs, interop mismatches against Chrome, missing plugin backends, all welcome.
- 🔌 **Write a plugin** — pick any interface in `src/plugins/`, implement it, ship it as a separate CMake target. See [`CONTRIBUTING.md`](CONTRIBUTING.md).
- 🗣️ **Discuss the design** — start a thread on an ADR or open a `docs/plan/*.md` PR.
- 🔐 **Security disclosures** — private channel, see [`SECURITY.md`](SECURITY.md).

> *"The plugin interfaces are the architectural seam. Make them easy, and the project scales."*
