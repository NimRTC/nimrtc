# Remote Desktop on NimRTC — Development Plan

> **This document is the single plan for turning NimRTC into the media engine
> of a production remote-desktop product.** It covers the device layer
> (screen / camera capture, audio devices, rendering), the codec layer
> (hardware-first encoding, screen-content coding), the adaptive path, the
> control plane, multi-stream, and the signalling / session story.
>
> Scope: **work-item inventory** (Part A — every item that has to be done,
> numbered so nothing is lost) plus **milestone plan** (Part B — M1..M4, the
> four milestones that carry the product from "pipes work" to "shippable").
> Part A is deliberately exhaustive; Part B says in which release each item
> ships and what the milestone's *exit criterion* is.

| | |
|---|---|
| Plan opened | 2026-11-11 |
| Decisions closed | 2026-11-11 — the ten owner decisions (RD-1 .. RD-10) are recorded in **§0** and are binding for every work item below. RD-10 (cross-platform open source preferred) is the second selection filter, applied alongside RD-2 (licence). |
| Baseline | `main` @ post-v1.1 consolidation, plus the in-flight v1.2.0 work (`docs/plan/video-pipeline-v2-plan.md`, `docs/plan/audio-pipeline-dev-plan.md`) |
| Scope class | 设备层 + 编解码层 + 控制面 — new public plugin seams, new modules, new vendored codecs; **no transport rewrite** |
| First release | **v1.3.0** — M1 lands together with the video plan's v1.3.0 (hardware-first + capture seam) |
| Last release in this plan | **v1.6.0** (M4) |
| Owner | BDFL |
| Related | `docs/zh/architecture.md` §6, ADR-001 (plugin system), ADR-010 (profile JSON), ADR-015 (API stability), ADR-017 (cross-end timeline), ADR-018 (bandwidth signal), ADR-020 (codec plug-in architecture — **amended by ADR-021**), `docs/plan/video-pipeline-v2-plan.md`, `docs/plan/audio-pipeline-dev-plan.md`, `docs/plan/transport-strategies.md`, `docs/hw_plugin_seam.md`, `docs/plugin_author_guide.md` |

---

## 0. Decisions this plan is built on

These ten answers came from the design discussion (2026-11-11) and are
binding for every work item below. They are written here rather than
scattered through the tracks so that a reader who disagrees with one of them
knows exactly which items change.

| # | Decision | Consequence for the work items |
|---|---|---|
| **RD-1** | **Hardware-first encoding is the default, not an option.** The engine selects a hardware encoder whenever one exists and supports the requested configuration; software is the *fallback*, not the default. A configuration override (`codec_backend: auto \| hardware \| software`) forces a path, and the selected backend is reported in telemetry. | Track B — reuses the existing `plugins::HwVideoBackendRegistry` priority mechanism; adds HEVC / AV1 backends, adds the `codec_backend` override, adds capability queries so an unsupported configuration is rejected **up front** instead of at the first frame. This **extends** video-plan OD-2; it does not replace it. |
| **RD-2** | **Permissive-licensed open-source codecs may be vendored.** The video plan's OD-1 ("no bundled software video encoder/decoder") is **amended** (ADR-021): NimRTC may vendor codecs whose licence is permissive *and* whose patent grant is distributable (BSD / BSD-3-Clause / Apache-2.0 + AOM Patent License 1.0). Copyleft (GPL / LGPL) codecs stay out of the tree. | Track B — `src/third_party/` gains `libyuv`, `dav1d`, `openh264` (source-built), optionally `libvpx` and `svt-av1` behind `NIMRTC_VENDORED_*` options. Each is pinned in `src/third_party/vendor.json` and enforced by `tools/check_vendor.py`. |
| **RD-3** | **Screen content is a first-class content type, not "a webcam pointed at a monitor".** The engine must know the difference: it enables screen-content coding (intra block copy / palette / text mode), region-of-interest, dirty-rectangle incremental update, and cursor compositing. | Track A (dirty-rect + cursor), Track B (screen-content codec tuning + `content-hint` negotiation), Track C (ROI). A screen capture is *not* modelled as "a camera with a huge resolution". |
| **RD-4** | **Zero-copy is the default path; CPU staging is the fallback.** A hardware capture that yields a GPU surface must reach a hardware encoder without a CPU round-trip. The `video_frame::GpuBuffer` / `GpuHandle` / `GpuBackend` surface that already exists in the tree is the currency. | Track A + Track B — the capture plugins produce a `GpuBuffer`; the encoder plugins consume one; the CPU path exists for machines without a compatible HW pair and is *reported* as such. |
| **RD-5** | **The control plane gets its own congestion-control domain.** Key/mouse events must not sit in the same queue as a 15 Mbps video stream. The target design is a *separate transport stack* (the existing `raw-udp-arq` control stack, with its own ICE selected pair) — **not** the media connection's DataChannel. The interim path (G1) rides the DTLS record layer, which is the media connection, and is therefore explicitly a *stepping stone*, not the end state. | Track G — reuses `transport-strategies.md` and the existing `TransportSession.media_stack` / `control_stack` split rather than inventing a new transport. The control path has its own budget, so a video-heavy media path cannot starve it. |
| **RD-6** | **The engine stays a single-threaded orchestrator; device plugins own their own capture threads.** A capture plugin may own a thread that produces frames into a bounded queue; the *encoder* is still driven only from the engine's tick thread, so the codec's non-thread-safety contract is preserved. The engine today creates no `std::thread` of its own, and this plan does not change that — nor does it need to, because `docs/zh/architecture.md` §D4 already fixes the model as an **injectable Executor** with "network and media on separate threads by default, single-threaded event-driven supported". A capture plug-in owning its own thread is a *plug-in* concern, not an engine one. | Track A — the `IVideoCapture` seam is asynchronous with a bounded queue and an explicit drop policy. The engine gains an internal video pump that pops and encodes on the tick thread. No new thread is created under `src/engine/`, and the Executor seam stays the single place where thread policy lives. |
| **RD-7** | **The engine ships a signalling *seam*, not a signalling server.** Device registration, pairing, room management and TURN credential issuance are product concerns; NimRTC exposes the SDP/candidate exchange surface it already has (`create_offer` / `process_remote_sdp` / `add_turn_server` / candidate forwarding) and the reference implementation lives in `examples/`, not in `src/`. | Track I — the example carries a minimal WebSocket signalling service and the pairing flow; `docs/guides/remote-desktop.md` documents how to swap it. |
| **RD-8** | **Performance budgets are acceptance criteria, not aspirations.** Every capture / convert / scale / encode / packetize / render step gets a per-frame CPU-time budget at 1080p30, and the pipeline test measures it. A milestone that hits its feature list but blows its budget does not exit. | §B.6 — the budget table is the contract; Track J carries the benchmark harness. |
| **RD-9** | **One ladder, one timeline, one log surface.** The remote-desktop work reuses the video plan's `video_bitrate_control` ladder, the audio plan's playout / 3A model, the ADR-017 timeline and the single `core::log::Logger`. It does not grow a second rate controller, a second skew model, or a second logger. | Every track — the "reuse, do not re-invent" rule is a per-item acceptance criterion, not a general principle. |
| **RD-10** | **Cross-platform open source is preferred, and platform-specific code is the exception that must be justified.** Whenever a cross-platform open-source library can cover a platform × codec × capability cell, it is used **in preference to** writing platform code — even when the platform code would be marginally faster. "Prefer the open-source library" is a *default*, and a platform-specific implementation must justify itself in the item's acceptance criterion. The licence filter is RD-2; the platform filter is this decision. | Track B (codecs), Track C (scale / colour), Track F (audio I/O + resampling), Track A (capture, partially). Each such item names the cross-platform library it vendors; the per-platform backends in `cmake/NimRTHwPlugins.cmake` (NVENC / AMF / QSV / DXVA / VA-API) remain, because **hardware codecs have no cross-platform abstraction** — that is the documented limit of this rule. |

### RD-2 + RD-10 in detail — the open-source selection table

OD-1 exists because x265 is GPL-2.0 and incompatible with NimRTC's
Apache-2.0 distribution model. That reasoning is correct and is **not**
being reversed. RD-2 narrows OD-1 from "no bundled codec" to "no bundled
copyleft codec", because a remote-desktop product that cannot ship an
encoder is not a product. RD-10 adds the second filter: **prefer the
cross-platform library over platform code.**

#### The two filters

Every candidate must clear **both**:

| Filter | Rule | Source |
|---|---|---|
| **Licence** | Permissive (BSD / Apache-2.0 / MIT) **and** a distributable patent grant. Copyleft (GPL / LGPL) is out. | RD-2 |
| **Platform** | One library covering Windows + macOS + Linux beats three platform implementations. A platform implementation must justify itself in its item's acceptance criterion. | RD-10 |

#### The selection table

| Library | Does what | Licence | Platforms | Verdict |
|---|---|---|---|---|
| **`libyuv`** | YUV/RGB scale + convert + rotate | BSD-3-Clause | **Win / macOS / Linux / Android / iOS** | **Vendor — default** (Track C). Actively maintained by Google/Chromium (commits on 2026-11-11), consumed by WebRTC and WebKit (WebKit resynced 2026-08). One library covers every platform we ship. |
| **`dav1d`** | AV1 decode | BSD-2-Clause + AOM Patent License 1.0 | **Win / macOS / Linux** | **Vendor — default** (Track B). The patent licence must be reproduced in the distribution materials. |
| **`openh264`** (source-built) | H.264 encode | BSD-2-Clause + AVC patent portfolio | **Win / macOS / Linux** | **Vendor — default** (Track B). Source-build avoids Cisco's *prebuilt binary* conditions (end-user download + "OpenH264 Video Codec provided by Cisco Systems, Inc." display); the patent attribution duty remains. |
| **`libvpx`** | VP8 / VP9 encode | BSD-3-Clause | **Win / macOS / Linux** | **Optional vendor** behind `NIMRTC_VENDORED_LIBVPX` (Track B) — the only cross-platform way to offer Chrome-compatible VP9. |
| **`svt-av1`** | AV1 encode + **screen-content tools** | BSD-3-Clause Clear + AOM Patent License 1.0 | **Win (MSVC + NASM) / macOS / Linux** — official CI covers all three | **Optional vendor** behind `NIMRTC_VENDORED_SVT_AV1` (Track B). Heavy build, opt-in. Its screen mode (`--scm`, intra block copy) is exactly the feature remote control needs, and it is the *only* cross-platform software AV1 encoder that has it. |
| **`libsamplerate`** (Secret Rabbit Code) | Sample-rate conversion | BSD-2-Clause (since 2016) | **Win / macOS / Linux** | **Vendor — default** (Track F, F5). CMake build system, actively built on GitHub Actions. Chosen over SpeexDSP: SpeexDSP's resampler is BSD-3 but its last release is **2022-06** (unmaintained since), while libsamplerate is maintained. |
| **`portaudio`** | Cross-platform audio I/O (capture + playback) | MIT | **Win (WASAPI / MME / DSound / ASIO) / macOS (Core Audio) / Linux (ALSA / JACK / PulseAudio)** | **Vendor — default** (Track F, F1/F2). One library replaces the WASAPI + CoreAudio + ALSA/PulseAudio triple. *Caveat:* PortAudio's own sample-rate conversion is naive, so NimRTC's resampling goes through libsamplerate (F5) rather than PortAudio's. |
| **`x265`** | HEVC encode | GPL-2.0 | all | **Excluded** — copyleft (RD-2). |
| **`libaom`** | AV1 encode | BSD-2-Clause | all | **Excluded for now** — build cost and encode latency; SVT-AV1 covers the same need with screen tools. |
| **FFmpeg / GStreamer** | everything | LGPL-2.1 | all | **Not vendored** — LGPL is a distribution obligation the project has not signed up for, and the binary weight is unacceptable for an embedded-oriented engine. **Precise scope of the blocker:** the LGPL problem is *not* the hardware codecs — `nvenc`, `qsv`, `vaapi`, `videotoolbox` and `ffnvcodec` are **not** on FFmpeg's GPL or nonfree lists, so an LGPL build can carry every hardware encoder. The blocker is the **software** codec set (`libx264` is GPL) plus the binary weight. **But bundling FFmpeg still loses on this project:** NimRTC already implements the hardware backends directly against the vendor SDKs (§0 inventory), so FFmpeg would replace working zero-copy paths with a `AVFrame`/`AVBufferRef` model that does not interoperate with `video_frame::GpuBuffer` — D3D11→CUDA has no `hwmap` route in FFmpeg and needs a full CPU round-trip, which is exactly what B10 forbids. A *host* may still register an FFmpeg- or GStreamer-backed codec / capture plug-in through `plugins::IVideoCodecFactory` and `IVideoCaptureFactory`; the seams exist for exactly that. |
| **`usrsctp`** (already vendored) | SCTP | BSD-3-Clause | all | **Re-activated, but not as a "flip a switch"** — the vendored `UsrsctpSocket` delivers in-process over loopback (`src/sctp/src/usrsctp_socket.cpp:15-39`) and its output path is a no-op stub. Carrying a real association over DTLS (RFC 8841) is **G1b**, a transport-layer project of its own. |

#### What RD-10 could *not* cover, and why

RD-10 is a default, not an absolute. Two cells have **no** cross-platform
open-source answer, and the plan says so rather than pretending otherwise:

| Cell | Why there is no cross-platform library | What the plan does |
|---|---|---|
| **Hardware video encode/decode** | Every hardware encoder is vendor SDK territory: NVENC (NVIDIA), AMF (AMD), QSV (Intel), VA-API (VA-API is Linux-only), VideoToolbox (Apple), MediaCodec (Android). There is no portable abstraction *and* no portable licence. | Keep the per-platform backends in `cmake/NimRTHwPlugins.cmake` — they are already there and already the tree's established pattern. The cross-platform part is the **selection policy** (`HwVideoBackendRegistry`), which is portable. See the inventory below for exactly which backends exist today. |
| **Screen / display capture** | The closest cross-project options are `xcap` (Rust, Apache-2.0, Win/macOS/Linux, **Wayland capture marked incomplete**) and `scap` (Rust, MIT, Win/macOS/Linux via WGC / ScreenCaptureKit / PipeWire). Both are **Rust**, and NimRTC is C++20 — introducing a Rust dependency to a C++ engine for a partial feature (xcap's Wayland path is "⛔ feature available, but not fully supported") is not a trade the project should make. GStreamer could cover it but is LGPL (excluded). | Write the three platform backends (A3/A4/A5). The **shared** layer — queue, format negotiation, dirty-rect, cursor compositing, the `IVideoCapture` seam — is cross-platform and is where the effort goes; only the leaf API call differs per platform. |

#### The hardware-codec inventory — what actually exists today

This is the precise state of the tree, verified against the source (not the
README, which the project corrected once already — see `CHANGELOG.md` §
"The README no longer overstates the hardware codec support"). It matters
because B5 / B6 are **not** new capability: the backend table, the priority
mechanism, the `available()` probe contract and the CMake
`NIMRTC_PLUGINS_*` pattern all exist and are proven.

| Backend | File | Size | State | Encode | Decode |
|---|---|---|---|---|---|
| **NVENC** (NVIDIA) | `src/modules/nvcodec/src/nvenc_encoder.cpp` | 47.3 KB | ✅ real — H.264 / H.265 / AV1 | ✅ | — |
| **VA-API** (Linux Intel/AMD) | `src/modules/h264/src/vaapi_encoder.cpp` | 46.5 KB | ✅ real | ✅ | ✅ |
| **AMF** (AMD) | `src/modules/h264/src/amf_encoder.cpp` | 26.1 KB | ✅ real | ✅ | ✅ |
| **QSV** (Intel) | `src/modules/h264/src/qsv_encoder.cpp` | 24.6 KB | ✅ real | ✅ | — |
| **DXVA / Media Foundation** (Windows) | `src/modules/h264/src/dxva_decoder.cpp` | 26.3 KB | ✅ real | — | ✅ |
| **NVDEC** (NVIDIA) | `src/modules/nvcodec/src/nvdec_decoder.cpp` | 38.2 KB | ✅ **real** (was an empty seam) — CUVID parser + decoder, NV12 output, runtime-loaded driver | — | ✅ |
| **H.265 module** | `src/modules/h265/` | 4 files | ✅ partial — real NVENC/NVDEC HEVC backends wired to `src/modules/nvcodec/`; the in-module software decoder is a **stub** | ✅ (NVIDIA) | ✅ (NVIDIA) |
| **AV1 module** | `src/modules/av1/` | 4 files | ✅ partial — same shape as H.265: real NVENC/NVDEC AV1 backends, stub software decoder | ✅ (NVIDIA) | ✅ (NVIDIA) |
| **VideoToolbox** (macOS) | — | — | ⚠️ **empty seam** — `src/modules/h264/src/hw_backends.cpp:230` reads "NOT IMPLEMENTED — create() returns nullptr" | ❌ | ❌ |
| **MediaCodec** (Android) | — | — | ⚠️ **empty seam** — same shape (`hw_backends.cpp:289`) | ❌ | ❌ |
| **OpenH264** (software) | `src/modules/h264/src/openh264_encoder.cpp` | 4.1 KB | ⚠️ **stub** — delegates to the synthetic `CodecPluginAdapter` | ❌ | ❌ |

Three properties of this inventory are load-bearing for the plan:

1. **The send-side is the strong side, and that is the side remote
   desktop needs.** Encoding latency dominates the feel of a remote
   session, and the four H.264 *encoders* cover Windows and Linux across
   every mainstream vendor (NVIDIA, AMD, Intel) plus VA-API.
2. **The empty seams are honest, not broken.** The seam id stays stable
   for API compatibility, but `available()` returns `false` and `create()`
   returns `nullptr`, so `HwVideoBackendRegistry` can never hand a caller
   a backend that cannot produce a codec. B2's `available()` contract is
   therefore **already the right shape** — the work is filling in the
   entries, not inventing a mechanism.
3. **macOS has no hardware codec path at all.** This is the sharpest gap
   for a cross-platform product: a Mac sender falls back to software
   encoding, which at 1080p30 does not fit the §B.6 CPU budget. B5's
   VideoToolbox HEVC entry and a VideoToolbox H.264 entry are therefore
   not "nice to have" — they are the price of macOS support.

This is the honest shape of the rule: **cross-platform for the shared
mechanism, platform-specific only for the leaf OS call.** A platform
backend that is more than a leaf call must justify itself in its item's
acceptance criterion.

ADR-021 records this table, the amendment to OD-1, and RD-10. The video
plan's O-3 entry is updated to point at ADR-021 instead of saying
"closed by OD-1".

### Constraint compliance (per AGENTS.md)

| Constraint | How this plan respects it |
|---|---|
| **L1** `src/core/` is the only INTERFACE library, header-only | No new core types. Value structs that both the plugins layer and the modules layer need (e.g. `VideoEncoderParams`) live in `src/plugins/` and are re-exported; `src/core/` only gains registry slots (a typed `register_<category>` / `get_<category>` pair, same shape as the existing ones). |
| **L2** `src/plugins/` holds interfaces and factory interfaces only | Every new seam (`IVideoCapture`, `IAudioSource`, `IAudioSink`) is declared there with **no implementation**. The one documented exception pattern (`hw_video_backend.cpp`) is not extended. |
| **L3** each module self-contained under `src/modules/<name>/` with its own CMakeLists + include/ + src/ + tests/ | All new modules follow the existing layout: `video_capture`, `audio_device`, `rd_input`, `video_bitrate_control` (from the video plan), `rtx` (from the video plan), `h265` / `av1` (from the video plan). |
| **L4** `src/engine/` orchestrates only, never includes concrete module headers | The engine reaches every new component through `core::PluginRegistry` + the PAL resolver (`pal::resolve_*`), the same path as `bwe` / `audio3a` / `video_source` today. The engine's public header keeps including **no** concrete module header. |
| **L5** `src/third_party/` is the only vendor location; `NIMRTC_VENDORED` stays ON | Every new dependency is a pinned submodule under `src/third_party/`, recorded in `src/third_party/vendor.json`, enforced by `tools/check_vendor.py`, with a `NIMRTC_VENDORED_<NAME>` option (default ON for `libyuv` / `dav1d` / `openh264` / `portaudio` / `libsamplerate`, default OFF for the optional heavy ones `libvpx` / `svt-av1`). Each one's platform matrix is recorded and CI-verified (K8b). No system-installed codec is ever linked. |
| **L6** no global mutable state outside `nimrtc::core::` | Every new component is a per-session instance owned by the engine. The `HwVideoBackendRegistry` singleton stays where it is (`plugins::`, mutex-guarded, registration-only) — it is the *existing* documented seam, not a new global. |
| **L7** protected domains (`policy/`, `.zelto/`, `AGENTS.md`) are not overridable | No work item touches those paths. |

---

# Part A — Complete work-item inventory

Every item has an ID, a landing site and an acceptance criterion. Part B maps
the IDs onto the four milestones. **An item is not done until its acceptance
criterion passes on the CI legs that apply to it** (Windows MSVC, Linux
x86_64, Linux aarch64, macOS arm64 — aarch64 per `docs/zh/architecture.md`
§13.1 "compiles ≠ interoperates"; hardware paths per the dedicated hardware
leg, RD-8).

Legend for landing sites: `P` = `src/plugins/`, `M` = `src/modules/<name>/`,
`E` = `src/engine/`, `T` = `tests/`, `X` = `tools/` + `examples/`,
`D` = `docs/`, `V` = `src/third_party/`.

---

## Track A — Device layer: capture

> **Why first:** nothing in the video path can show a real picture until
> something real is captured. The existing `IVideoSource` ships exactly one
> implementation — an in-memory **test pattern** generator
> (`src/modules/video_source/src/video_source_plugin.cpp:254`), and
> `IVideoSink` ships two sinks that **never present a picture**: the headless
> one says so outright ("Headless sink (drops pixels; counts frames)",
> `src/modules/video_sink/src/video_sink.cpp:156`) and the "pinned" one only
> validates `capture_ts` ordering (`video_sink.cpp:79-90`). There is no
> capture device and no display.

| ID | Item | Landing | Acceptance |
|---|---|---|---|
| **A1** | **Capture seam `IVideoCapture`** (`src/plugins/include/nimrtc/plugins/video_capture.hpp`): device enumeration, format negotiation, region selection, start/stop, asynchronous frame delivery through a bounded queue with an explicit drop policy, and a capability query (max resolution / fps / zero-copy support / dirty-rect support / cursor compositing support). This is the video plan's C1 seam, landed with the remote-desktop fields it needs. **Status: landed** (`src/plugins/include/nimrtc/plugins/video_capture.hpp`, plus the registry's own `kVideoCapture` category in `src/core/include/nimrtc/core/registry.hpp`); the seam carries no implementation code, so `src/plugins/` stays interface-only. | `P` | A third-party capture plug-in registers and is driven by the engine without touching `src/engine/` or `src/modules/`; `src/plugins/` contains no implementation code. |
| **A2** | **Capture module** `src/modules/video_capture/` — the shared implementation surface: device enumeration abstraction, format negotiation, the bounded queue, the frame-pool integration, and the shared "capture → `GpuBuffer` / CPU `VideoSourceFrame`" adapter. Platform code lives in `src/modules/video_capture/src/platform/`. **Status: landed — the whole module, portable half *and* the platform backends.**  The portable half is the bounded queue (`capture_queue.hpp`), the synthetic device (`synthetic_capture.hpp`), the cursor layer (`cursor_compositor.hpp` / `cursor_source.hpp`) and the dirty-rect detector (`dirty_rect_diff.hpp`).  The platform backends are `src/modules/video_capture/src/platform/`: Windows (`windows/windows_capture.cpp` — DXGI Desktop Duplication and Windows Graphics Capture), macOS (`macos/screencapturekit_capture.mm` — ScreenCaptureKit) and Linux (`linux/x11_capture.cpp` — X11, and `linux/pipewire_capture.cpp` — the XDG portal / PipeWire path).  **There is no capture → frame-stream adapter module**: the engine's capture pump (`src/engine/src/engine_video_pump.cpp`) polls `IVideoCapture::pop_frame()` directly and translates the capture frame into a `VideoSourceFrame` inline, so there is no intermediary object between the device and the encoder.  The `GpuBuffer` half landed with the platform backends — they are the only things that own a GPU surface. | `M` | Module unit tests with a synthetic capture device: queue overflow drops the **oldest** frame and increments a counter; the drop policy is configurable. |
| **A2b** | **Cross-platform capture layer first** (RD-10) — before any platform backend is written, establish what the *portable* part of capture actually is: the target enumeration model, the format-negotiation state machine, the dirty-rect model, the cursor-compositing contract, and the queue. Only the leaf OS call differs per platform. This item exists so that the three platform backends in A3/A4/A5 are thin adapters over one mechanism rather than three parallel implementations. **Status: the portable layer is landed** — the enumeration model, the negotiation contract, the dirty-rect model and the queue are in `src/modules/video_capture/`, and the **synthetic device** exercises all of them on every CI leg; the cursor-compositing contract is declared in the seam (`CaptureCapabilities::cursor_composited`) but its implementation is A6. | `M` | The portable layer is exercised by a **synthetic capture device** on all CI legs; a platform backend is a < 200-line adapter over it. A test asserts that the same synthetic device drives the pipeline identically on every leg. |
| **A3** | **Windows capture** — DXGI Desktop Duplication (display, change-driven, `GetFrameDirtyRects` / `GetFrameMoveRects`, `B8G8R8A8_UNORM` surface, no cursor) **and** Windows Graphics Capture (window / display, cursor composited by the OS, requires user consent). Both produce a `GpuBuffer` with `GpuBackend::kWindowsD3D11Texture`. Selection: WGC for windows and for cursor fidelity, DXGI for displays when the caller does not need the cursor. **Status: landed — both halves, behind one device class** (`src/modules/video_capture/include/nimrtc/video_capture/windows_capture.hpp`, implemented in `src/modules/video_capture/src/platform/windows/windows_capture.cpp`, with the DXGI and WGC adapters in `dxgi_desktop_duplication.cpp` and `wgc_capture.cpp`): the device enumerates the outputs, opens an `IDXGIOutputDuplication`, runs a **capture thread** that blocks in `AcquireNextFrame` and feeds the shared bounded queue, reads the frame back through a staging texture (BGRA), and reports DXGI's own dirty / move rectangles clipped against the selected region. It registers under the id `"dxgi_desktop"`. **The WGC half is now landed too** (`src/modules/video_capture/src/platform/wgc_capture.cpp`, `include/nimrtc/video_capture/wgc_capture.hpp`): the device enumerates the displays *and* the top-level windows, resolves the id to an `HMONITOR` or an `HWND`, creates the capture item through `IGraphicsCaptureItemInterop` (`CreateForMonitor` / `CreateForWindow`), and runs a **capture thread** that owns a **free-threaded** `Direct3D11CaptureFramePool` — free-threaded so that the library needs no `DispatcherQueue` and imposes no message loop on its host. The frame arrives on a WinRT thread-pool thread, which does the GPU→CPU readback through a staging texture and feeds the shared bounded queue. The pointer is composited by the OS (`IsCursorCaptureEnabled`), so the backend reports `cursor_composited = true` and the cursor layer is skipped on this path; the Windows 11 24H2 border is turned off through `IGraphicsCaptureSession3`. It registers under the id `"windows-wgc"`. **The zero-copy `GpuBuffer` hand-off has landed** (B10): when `CaptureConfig::want_zero_copy` is set and no sub-region is requested, the backend keeps a pool of D3D11 default textures, does a GPU-side `CopyResource` into a pooled texture on each presentation, releases the duplication frame immediately and pushes the pooled texture as a `GpuHandle` — so the picture never touches system memory.  A sub-region selection still forces the CPU path, because the crop is a CPU-side operation. | `M` | A test on a Windows host captures a known window and asserts the frame is non-black and that the frame's `GpuHandle` carries a D3D11 texture; the dirty-rect metadata is non-empty for a window that changed. |
| **A4** | **macOS capture** — ScreenCaptureKit (display / window, BGRA, cursor, system audio as a bonus). Produces `GpuBuffer` with `GpuBackend::kAppleCFPixelBuffer`. Screen-recording permission is requested; denial is a clean error, not a crash. **Status: landed** (`src/modules/video_capture/include/nimrtc/video_capture/unix_capture.hpp` — the `ScreenCaptureKitFactory` — and `src/modules/video_capture/src/platform/macos/screencapturekit_capture.mm`). The backend enumerates the **displays** (`sck:display:<n>`) and the **windows** (`sck:window:<window-id>` — the `CGWindowID`, because two windows can share a title but not an id), opens a `SCContentFilter` + `SCStreamConfiguration` (BGRA, `showsCursor` honoured), and receives `CMSampleBuffer`s through an `SCStreamOutput` on a private dispatch queue; the samples' `CVPixelBuffer`s are read back row-by-row into the shared bounded queue, with the requested region cropped out of the readback (the pixels are the display's own, never a resampling of them). It registers under the id `"macos-screencapturekit"`. **The geometry is negotiated in *pixels*, not in points**: `SCDisplay::width` is a *point* count, so the display's *mode* (`CGDisplayCopyDisplayMode`) is asked for the true pixel size — otherwise every Retina display would be captured at half resolution. **The permission is a first-class outcome**: `CGPreflightScreenCaptureAccess()` reports without prompting (so the *enumeration* never shows a dialog — a library that popped a modal during an enumeration would be unusable in a server process), and `open()` is the only place that asks (`CGRequestScreenCaptureAccess()`). A refusal returns the **distinct** status `plugins::kErrPermissionDenied` (`0x1008`), which the engine maps onto the distinct error code `core::kVideoCapturePermissionDenied` (`0x1A2A`) — so the host can tell "the user said no" from "the device is broken" and say "grant screen recording access" rather than "device error". The cursor is composited by the OS (`cursor_composited = true`), so the A6 cursor layer is not needed on this path. The `.mm` translation unit is the only Objective-C++ in the tree (`enable_language(OBJCXX)` is conditional on `APPLE`); the portable half lives in `src/modules/video_capture/src/platform/portable/portable_capture_stubs.cpp` and is compiled everywhere, so a host that names `"sck"` on Windows or Linux gets a clean `kErrUnsupported` rather than "plugin missing". | `M` | macOS leg: capture produces non-black frames; a permission denial is reported through the engine error callback with a distinct code. |
| **A5** | **Linux capture** — XDG Desktop Portal + PipeWire (Wayland) and X11 (`XGetImage`) fallback. Wayland's security model means the portal owns source selection: the seam exposes "the platform asks the user" rather than "the engine enumerates monitors". **Status: landed** (`src/modules/video_capture/include/nimrtc/video_capture/unix_capture.hpp` — the `X11CaptureFactory` (id `"linux-x11"`) and the `PipeWireCaptureFactory` (id `"linux-pipewire"`); the implementations are in `src/modules/video_capture/src/platform/linux/x11_capture.cpp` and `pipewire_capture.cpp`; the cursor source is `src/modules/video_capture/src/platform/linux/x11_cursor.cpp`). The **X11 backend** grabs the root window with `XGetImage` and swizzles the server's native pixel layout into the portable layer's BGRA: it needs no portal, no D-Bus and no user consent, which is exactly why it is the path that works on a headless X server, over `ssh -X`, and on a kiosk. The **portal backend** asks the portal (over D-Bus) for a screen-cast source, waits for the user's answer, and connects a PipeWire stream to the node id the portal granted — the consent is a *value*, not a crash: a dismissed picker or a missing portal is a clean error. The **X11 cursor source** is the Linux half of the A6 cursor layer: `XGetImage` does not include the pointer, so the pointer is read through the Xfixes extension's `XFixesGetCursorImage` — the same 32-bit BGRA shape the Windows cursor source produces, so the portable alpha compositor needs no conversion. Both backends are optional (their libraries are detected with `pkg-config`); where they are missing the classes compile to their portable stub. | `M` | Linux leg: the portal path negotiates a format and delivers frames; the X11 path delivers frames; the module documents that global source enumeration is a portal limitation, not an engine bug. |
| **A6** | **Cursor compositing** — a pluggable cursor layer that composites the pointer into the captured frame when the platform does not (DXGI does not). Sources: Windows `GetCursorInfo` + `GetIconInfo`, X11 `XFixesGetCursorImage`, macOS (handled by ScreenCaptureKit). A `PinnedSink`-style "cursor is always drawn at the last position" fallback exists when the platform cursor is unavailable. **Status: landed — the layer, both platform sources, and the wiring that makes them run** (`src/modules/video_capture/include/nimrtc/video_capture/cursor_compositor.hpp`): `ICursorSource` reports *where* the pointer is (`cursor_source.hpp`), and `CursorCompositor` (`cursor_compositor.hpp`) does the integer fixed-point alpha blend of a BGRA cursor bitmap over BGRA frame pixels, clipped and rebased onto the region origin — pixels outside the pointer's bounding box stay byte-exact. `PinnedCursorFallback` is the "last known position" fallback, and `CursorCompositingCapture` is the decorator that installs the layer over any device. The **Windows source** reads `GetCursorInfo` for the hotspot and `GetIconInfo` for the bitmaps; the **X11 source** reads `XFixesGetCursorImage`. The bitmap is cached per `HCURSOR` handle, so a pointer that does not change is not re-extracted every frame. **The layer is installed by the device itself**: each platform backend asks `make_platform_cursor_source()` for *this* platform's pointer and blends it exactly when the device does **not** composite the pointer itself (DXGI, X11) and the caller asked for a pointer; a device that composites it (WGC, ScreenCaptureKit) gets no layer, so the pointer is never double-drawn. A host that already tracks the pointer hands its own source to `set_cursor_source()`, which wins over the automatic one. A host that already tracks the pointer keeps its own source through `set_cursor()`, which wins over the automatic one. **The pointer is drawn into the *device's* BGRA pixels, before the format conversion** — the engine's capture pump asks for I420, and a planar frame has no alpha channel to blend into, so a layer that composited after the conversion would never draw on the path that matters; compositing first also means the pointer is converted along with the rest of the picture. The device's own pixels are never written into: the blend runs on the frame the device has already copied into its own staging buffer, and the `CursorCompositingCapture` decorator copies again before blending, because the `CaptureFrame` contract hands out a *borrowed* pointer the device may recycle the moment the call returns. **The surface origin** closes the multi-monitor gap: a pointer is reported in the platform's *global* space (the virtual desktop on Windows, the root window on X11) while a captured frame is one surface inside it, so the device reports where its surface sits (`CaptureConfig::surface_origin_x/y` — the DXGI backend reads `DXGI_OUTPUT_DESC::DesktopCoordinates`) and the device hands it to the source. | `M` | On a Windows host the composited frame differs from the raw frame in the cursor's bounding box and is identical elsewhere (pixel-exact comparison outside the box). |
| **A7** | **Dirty-rect / incremental metadata** — the capture seam reports, per frame, the changed region(s) and a "full frame" flag. Windows DXGI supplies them natively; macOS / Linux supply a conservative bounding box from a pixel-diff, or full-frame when unavailable. **Status: landed** (`src/modules/video_capture/include/nimrtc/video_capture/dirty_rect_diff.hpp`, `src/modules/video_capture/src/dirty_rect_diff.cpp`): `DirtyRectDetector` keeps the previous frame and produces, per frame, the **bounding box of the changed region** plus a `full_frame` flag and an `identical` flag. The three outcomes are the ones a caller can act on — *nothing changed* (skip the encode entirely), *something changed* (encode the bounding box), *no previous frame yet* (the first frame is always a full frame, and `identical` is false because there is nothing to compare against). The diff works on the **device's own pixels, before the format conversion**, so it sees the same bitmap the encoder will eventually see. The unit test covers all three outcomes plus the stride handling of a padded frame. **The four backends that have no native damage information (X11, WGC, the XDG portal and ScreenCaptureKit) all run the detector**, so an unchanged frame is *dropped before it is queued* — a static desktop costs almost nothing. Their capability flags report `dirty_rects = true`, because that is what they deliver: the metadata is *derived* rather than *read*, but it is the same metadata. | `M` | A static desktop produces frames whose dirty rect is empty (DXGI) or a no-op rect (diff-based); the encoder is told to skip the unchanged region (Track B, B9). |
| **A8** | **Region / multi-monitor selection** — select one display, a window, or a sub-region; multi-monitor is either "one display per capture instance" (M4 multi-stream) or an explicit "virtual desktop" stitch (out of scope, see Track X). **Status: landed for the portable layer and for the DXGI backend** — the synthetic device honours the requested region exactly, and the DXGI backend crops the captured frame to the requested source rectangle (and rebases DXGI's dirty rectangles onto the region's origin) before the frame is queued. | `M` | A capture configured for a 800×600 region produces frames of exactly that size; the module test uses a synthetic device. |
| **A9** | **Camera capture** — the same seam, a different device class: Windows Media Foundation / D3D11 camera, macOS AVFoundation, Linux V4L2. Delivers to the same `GpuBuffer` / `VideoSourceFrame` contract so the encoder path is identical. | `M` | The camera path registers under its own plug-in id and drives the same encoder path; the camera's own `HwBackend` (`DirectShow` / `AvFoundation` / `V4l2` / `AndroidCamera2`) is reported by `hardware_backend()`. |
| **A10** | **Capture → engine pump** — the engine gains an internal pump (RD-6) that pops from the capture queue and drives the encoder **on the tick thread**, replacing the current "the host must pull frames and call `send_video()`" contract for the automatic path. `send_video()` stays as the explicit manual path. **Status: landed** (`src/engine/src/engine_video_pump.cpp`, wired into `NimRTCEngine::tick()` in `src/engine/src/engine_transport.cpp`). `EngineConfig::video_capture_name` names the capture plug-in, `EngineConfig::video_capture_config` carries the device request, and `EngineConfig::video_capture_pump` (default `true`) selects the automatic path; with it off, the host keeps driving `send_video()` by hand. The pump pops at most one frame per tick (an empty queue is a no-op, never a stall) and runs *before* the scheduler drain, so the packets the frame produces leave in the same tick. | `E` | A capture plug-in + a real encoder produce an outbound RTP stream **without the host calling `send_video()`**; the codec is only ever touched from the tick thread (asserted by a test that records the thread id at `encode()` time). |
| **A11** | **Capture statistics** — frames captured / dropped (queue overflow) / zero-copy vs CPU-staged / device lost / format changes, surfaced through the engine stats snapshot. **Status: landed** (`Engine::Stats`: `video_capture_frames`, `video_capture_frames_pumped`, `video_capture_dropped`, `video_capture_device_errors`, `video_capture_restarts`, `video_capture_format_changes`, `video_capture_bytes_copied`). The counters are read against a *baseline* the pump remembers, not as a delta around the pop: the device drops frames on its **own** thread, so a delta taken around the pop would miss every drop that happened between two ticks. A device that reports an error is reopened once and the recovery is counted. | `E` + `M` | The stats snapshot reports the counters and they move during a live session. |

---

## Track B — Codec layer: hardware-first, screen content

> **Why:** the in-tree "H.264 codec" is a **fake** — `src/modules/h264/src/codec_plugin.cpp:109-113`
> fills the payload with a **Numerical Recipes LCG** pattern, and the matching
> decoder produces **no pixels at all** (`src/modules/h264/src/decoder.cpp:51`,
> "Stub produces no pixels — buffer remains empty"). The pipeline is provably
> wired; the *picture* is not real.
>
> **But the hardware layer is largely real** — see the §0 hardware-codec
> inventory for the exact per-backend state. Four H.264 *encoders* (NVENC,
> VA-API, AMF, QSV) and three *decoders* (DXVA, VA-API, NVDEC) are
> implemented against the vendor SDKs, ~154 KB of real code, registered in the
> `hw_backends.cpp` priority table. The NVIDIA encoder / decoder now lives in
> the shared, codec-generic `src/modules/nvcodec/` module, which serves H.264,
> H.265 and AV1 from one implementation. Two entries remain **empty seams**
> whose `available()` honestly returns `false` (VideoToolbox, MediaCodec),
> and the OpenH264 binding is a stub that delegates back to the fake encoder
> (`src/modules/h264/src/openh264_encoder.cpp:12-14` — "Real implementation
> would link against libopenh264 … we delegate to CodecPluginAdapter").
>
> So Track B's work is **not** "build hardware encoding" — it is: fill the
> empty seams (B5a — **NVDEC is done**), extend the existing table to
> HEVC / AV1 (B5, B6 — **done for NVIDIA**; the non-NVIDIA HEVC/AV1
> backends and the software decoders are still stubs), make the software path
> real (B3), and add the missing **round-trip proof** (B10a — **done**, see
> `src/modules/nvcodec/tests/test_nvcodec_roundtrip.cpp`) that turns the existing
> backend code into a *verified* claim.

| ID | Item | Landing | Acceptance |
|---|---|---|---|
| **B1** | **Codec split seam** — `IVideoEncoder` / `IVideoDecoder` split out of the combined `IVideoCodec`, with a **capability query** (supported profiles, resolutions, pixel formats, fps, max bitrate, zero-copy). `IVideoCodec` stays as a deprecated compatibility shim for one MINOR cycle (ADR-015 Decision 3). This is the video plan's C2 / C3. | `P` | Old code using `IVideoCodec` still compiles (deprecated marker present); the engine rejects an unsupported resolution at `open()` with a clear error instead of failing at the first frame. |
| **B2** | **Hardware-first selection, made real** — extend the existing `HwVideoBackendRegistry` priority mechanism: register a real backend for every platform × codec pair the project claims, each with an honest `available()` probe, a priority, and a `zero_copy_supported` flag. Add the `codec_backend` config (`auto` / `hardware` / `software`). **Status: landed** — the policy is `plugins::CodecBackend` (`kAuto` / `kHardware` / `kSoftware`) in `src/plugins/include/nimrtc/plugins/video_codec.hpp`, carried on `VideoCodecConfig` and exposed on the engine as `EngineConfig::video_codec_backend`. The **selection rule is explicit**: `kAuto` takes a hardware encoder when one is available and falls back to software; `kHardware` **fails at `open()`** when no hardware encoder exists for the requested codec, rather than silently producing a software stream that the host's CPU budget cannot carry; `kSoftware` never selects a hardware encoder (which is what makes the software path *reproducible* in a test). The selected backend is **reported in the stats** (`Stats::video_codec_backend_id`, `Stats::video_codec_hardware`), so "it fell back to software" is visible rather than inferred from a CPU spike. The `zero_copy_supported` flag is on the backend registry entries and is republished per frame in the stats. | `P` + `E` + `M` | On a machine with no hardware encoder the pipeline still runs (software path) and *says so* in the stats; on a machine with one, the hardware path is selected and reported; an explicit `software` override really does use software. |
| **B3** | **Real H.264 software codec** — `openh264`, built from source under `src/third_party/openh264` (BSD-2-Clause, cross-platform Win/macOS/Linux), registered as the `software` H.264 encoder and decoder. | `V` + `M` | An H.264 frame encoded by the software path is decoded by the software path and the pixels match the source within the codec's tolerance; the round trip is asserted in `tests/` on all three platforms. |
| **B4** | **Real AV1 decode** — `dav1d` under `src/third_party/dav1d` (BSD-2-Clause + AOM patent licence, cross-platform Win/macOS/Linux), registered as the AV1 decoder. | `V` + `M` | An AV1 frame decoded through the pipeline yields the expected frame size and non-trivial pixel content on all three platforms. |
| **B5** | **HEVC hardware encode** — NVENC HEVC (Windows / Linux), VA-API HEVC (Linux), QSV HEVC (Windows / Linux), VideoToolbox HEVC (macOS), MediaCodec HEVC (Android). The `hw_backends.cpp` table gains the HEVC entries; `VideoCodecKind` gains `kH265`. **This extends the existing H.264 backend table, it does not create a new mechanism** — each new entry reuses the proven `available()` probe + priority + `zero_copy_supported` contract and the `NIMRTC_PLUGINS_<NAME>` CMake pattern. Note that VideoToolbox is an **empty seam** today (§0 inventory), so macOS HEVC needs the VideoToolbox backend itself (B5a) to exist first. **Status: landed** (`src/modules/h265/src/hw_backends.cpp`) — all eight rows (nvenc 450, nvdec 430, mediacodec 420, videotoolbox 400, amf 380, vaapi 360, quicksync 340, stub 0) are registered on *every* platform, each with an honest `available()` probe and a non-empty `unavailable_reason()`; the VA-API / QSV / AMF *encoder bodies* are still seams that report "not implemented" as their reason, and the module's own software decoder is still a stub. The MediaCodec HEVC row is backed by a real NDK `AMediaCodec` encoder+decoder (`src/modules/h265/src/mediacodec_encoder.cpp`, MIME `video/hevc`) on Android.
| **B5a** | **VideoToolbox backend (macOS) — the empty seam filled** — implement `videotoolbox_encoder.cpp` / `videotoolbox_decoder.cpp` against `VTCompressionSession` / `VTDecompressionSession` and `CVPixelBuffer`, modelled directly on `nvenc_encoder.cpp` (the same probe-then-create shape, the same `available()` honesty, the same `CVPixelBuffer`-in / `CVPixelBuffer`-out zero-copy contract that B10 needs). Without this, macOS has **no** hardware codec and falls back to software encoding, which at 1080p30 does not fit the §B.6 CPU budget. **Status: landed** (`src/modules/nvcodec/src/videotoolbox_encoder.cpp` / `videotoolbox_decoder.cpp`, codec-parameterised over H.264 / HEVC / AV1 and exposed through `nimrtc/nvcodec/vt_backends.hpp`); the H.264 / H.265 / AV1 tables each register a `videotoolbox_*` row at priority 400 with `zero_copy_supported == true`, and the probe creates and tears down a real `VTCompressionSession` (so it answers for the *silicon*, not for the OS version) behind an explicit OS-version floor (macOS 10.9+ for H.264, macOS 10.13+ for HEVC, macOS 14+ for AV1). The macOS-only code could not be executed on the Windows CI host — only the platform-independent bitstream plumbing is unit-tested there (`src/modules/nvcodec/tests/test_vt_common.cpp`). | `M` | On a macOS machine the backend probes `VTCompressionSessionCreate` successfully and encodes one H.264 frame; on a non-macOS build the entry still exists as a seam with `available() == false`; `available()` is false when the OS is too old for the required `VTCompressionOutputSettings`. |
| **B6** | **AV1 hardware encode** — NVENC AV1, AMF AV1, VA-API AV1, MediaCodec AV1 — where the silicon supports it. Same extension-of-existing-table shape as B5. **Status: landed** (`src/modules/av1/src/hw_backends.cpp`) — all eight rows (nvenc 450, nvdec 430, mediacodec 420, videotoolbox 400, amf 380, vaapi 360, dav1d 50, stub 0) are registered on *every* platform, each with an honest `available()` probe and a non-empty `unavailable_reason()`; the AMF / VA-API AV1 *encoder bodies* are still seams that report "not implemented" as their reason, and the module's own software decoder is still a stub. | `M` | Same acceptance shape as B5; a backend that exists in the table but not in the silicon reports `available() == false` with a reason. |
| **B7** | **Screen-content coding** — the encoder-side knobs that make screen content cheap: intra block copy, palette / text mode, higher QP on flat regions, and `content-hint` (`detail` vs `motion` / `text`) signalled in SDP (`a=content-hint`). H.264's `x-google-content-hint` / `x-google-start-bitrate` `fmtp` parameters and the AV1 / HEVC equivalents. | `M` + `E` | The negotiated `fmtp` carries the content hint; the encoder receives it and switches its tuning; a screen-content frame set encodes materially smaller (bytes-per-frame) than the same frames encoded as camera content, asserted in a test. |
| **B8** | **Screen-content codec preference** — when the peer supports it, prefer AV1 (screen tools) > HEVC > H.264 for screen content; the preference table is configuration, not a hard-coded branch. | `E` + `profiles/` | Two profiles with different codec preferences negotiate different codecs; the negotiated result is reported in the stats. |
| **B9** | **Dirty-rect incremental encode** — the encoder encodes only the changed region and signals the region to the peer (a region-invalidation / loss-region refresh mechanism), or — where the codec cannot express it — the sender emits a keyframe with the changed region only where the codec supports it. This is a **screen-content-specific optimisation** and is explicitly *not* part of the generic video path. | `M` | With a static desktop the outbound byte rate drops to near zero between changes; the mechanism is disabled when the codec does not support it and the fallback is reported. |
| **B10** | **Zero-copy capture → encode** — the `GpuBuffer` from Track A reaches the hardware encoder's input surface without a CPU round-trip (D3D11 → NVENC, `CVPixelBuffer` → VideoToolbox, `VASurface` → VA-API). The CPU staging path remains for machines without a compatible pair. **Status: landed** (`src/engine/src/engine_gpu_mailbox.hpp` + `NimRTCEngine::wire_capture_gpu_callback()`), with the caveat the seam's *own* rule states: the capture device's GPU callback is attached **only when the codec can consume a surface** (`IVideoCodec::supports_zero_copy_encode()`).  With the callback attached the device delivers the surface *inside* the callback and does **not** push the frame through the CPU copy queue, so attaching it to a codec that cannot take a surface would leave the session with no picture at all.  Leaving it unattached keeps the ordinary CPU path — the device stages to the host, the pump takes the CPU route, and the picture still arrives (RD-4's "CPU staging is the fallback").  The engine reports the decision in `Stats::video_capture_gpu_wired`. | `M` | A test asserts that on the hardware path no CPU readback of the captured surface occurs (the encoder receives the native handle); the CPU path is exercised by the software backend test.  Both are asserted: `tests/test_engine_capture_zero_copy.cpp` proves the hardware path (`video_capture_bytes_copied == 0`) and, with a stand-in software codec, proves the fallback (the seam is **not** wired and the picture still arrives). |

| **B5** | **HEVC hardware encode** — NVENC HEVC (Windows / Linux), VA-API HEVC (Linux), QSV HEVC (Windows / Linux), VideoToolbox HEVC (macOS), MediaCodec HEVC (Android). The `hw_backends.cpp` table gains the HEVC entries; `VideoCodecKind` gains `kH265`. **This extends the existing H.264 backend table, it does not create a new mechanism** — each new entry reuses the proven `available()` probe + priority + `zero_copy_supported` contract and the `NIMRTC_PLUGINS_<NAME>` CMake pattern. Note that VideoToolbox is an **empty seam** today (§0 inventory), so macOS HEVC needs the VideoToolbox backend itself (B5a) to exist first. **Status: NVENC HEVC is landed** (`src/modules/h265/src/hw_backends.cpp`, priority 450, probing `nvcodec::nvenc_codec_available(kH265)`); the VA-API / QSV / VideoToolbox / MediaCodec HEVC entries are not wired yet. | `M` | Each backend encodes one HEVC frame end-to-end on its platform; unsupported combinations are **explicitly reported**, not silently ignored. |
| **B5a** | **VideoToolbox backend (macOS) — the empty seam filled** — implement `videotoolbox_encoder.cpp` / `videotoolbox_decoder.cpp` against `VTCompressionSession` / `VTDecompressionSession` and `CVPixelBuffer`, modelled directly on `nvenc_encoder.cpp` (the same probe-then-create shape, the same `available()` honesty, the same `CVPixelBuffer`-in / `CVPixelBuffer`-out zero-copy contract that B10 needs). Without this, macOS has **no** hardware codec and falls back to software encoding, which at 1080p30 does not fit the §B.6 CPU budget. | `M` | On a macOS machine the backend probes `VTCompressionSessionCreate` successfully and encodes one H.264 frame; on a non-macOS build the entry still exists as a seam with `available() == false`; `available()` is false when the OS is too old for the required `VTCompressionOutputSettings`. |
| **B6** | **AV1 hardware encode** — NVENC AV1, AMF AV1, VA-API AV1, MediaCodec AV1 — where the silicon supports it. Same extension-of-existing-table shape as B5. **Status: NVENC AV1 is landed** (`src/modules/av1/src/hw_backends.cpp`, priority 450, probing `nvcodec::nvenc_codec_available(kAv1)`); the AMF / VA-API / MediaCodec AV1 entries are not wired yet, and the module's own software decoder is still a stub. | `M` | Same acceptance shape as B5; a backend that exists in the table but not in the silicon reports `available() == false` with a reason. |
| **B7** | **Screen-content coding** — the encoder-side knobs that make screen content cheap: intra block copy, palette / text mode, higher QP on flat regions, and `content-hint` (`detail` vs `motion` / `text`) signalled in SDP (`a=content-hint`). H.264's `x-google-content-hint` / `x-google-start-bitrate` `fmtp` parameters and the AV1 / HEVC equivalents. **Status: the content-type model is landed; the encoder-side tuning knobs are not.** The *vocabulary* is now first-class: `plugins::ContentHint` (`kUnspecified` / `kMotion` / `kDetail` / `kText`) in `src/plugins/include/nimrtc/plugins/video_codec.hpp`, mirrored by `assembly::VideoContentType` in the scenario-assembly layer, with the mapping **screen content → `ContentHint::kDetail`** (ADR-022) — a screen has fine detail and needs to be sharp, but it has no camera-style motion, so it is *not* `kMotion`. The hint travels from the profile (`profiles/remote-desktop.json`) through `EngineConfig::video_content_hint` into the codec configuration, and `content_hint_sdp_value()` gives the SDP attribute value (`""` for `kUnspecified`, so the attribute is omitted rather than sent empty). **Still open**: the encoder-side tuning itself (intra block copy, palette mode, the flat-region QP), and the `x-google-content-hint` `fmtp` parameter. | `M` + `E` | The negotiated `fmtp` carries the content hint; the encoder receives it and switches its tuning; a screen-content frame set encodes materially smaller (bytes-per-frame) than the same frames encoded as camera content, asserted in a test. |
| **B8** | **Screen-content codec preference** — when the peer supports it, prefer AV1 (screen tools) > HEVC > H.264 for screen content; the preference table is configuration, not a hard-coded branch. | `E` + `profiles/` | Two profiles with different codec preferences negotiate different codecs; the negotiated result is reported in the stats. |
| **B9** | **Dirty-rect incremental encode** — the encoder encodes only the changed region and signals the region to the peer (a region-invalidation / loss-region refresh mechanism), or — where the codec cannot express it — the sender emits a keyframe with the changed region only where the codec supports it. This is a **screen-content-specific optimisation** and is explicitly *not* part of the generic video path. | `M` | With a static desktop the outbound byte rate drops to near zero between changes; the mechanism is disabled when the codec does not support it and the fallback is reported. |
| **B10** | **Zero-copy capture → encode** — the `GpuBuffer` from Track A reaches the hardware encoder's input surface without a CPU round-trip (D3D11 → NVENC, `CVPixelBuffer` → VideoToolbox, `VASurface` → VA-API). The CPU staging path remains for machines without a compatible pair. **Status: landed and proved on hardware (RTX 3060).** The *seam* exists end to end: `CaptureFrame` and `VideoSourceFrame` carry a `video_frame::GpuBuffer` alongside the CPU pixels, the engine's capture pump preserves the GPU handle across the conversion, and the encoder-side composite (`src/modules/nvcodec/src/hw_composite_codec.cpp`) accepts the buffer and reports whether the frame it is encoding took the zero-copy path (`Stats::video_codec_zero_copy_frames` / `video_codec_staged_frames`). The **statistics are the honest part**: a frame that was staged through the CPU is counted separately from a frame that was not, so "zero-copy" is a measured fact rather than a claim. **Both are now landed**: the DXGI backend publishes its own `GpuBuffer` (a GPU-side `CopyResource` into a pooled D3D11 texture, the duplication frame released immediately, `bytes_copied` still zero — see A3), and `nvenc_encoder.cpp`'s `encode_zero_copy()` registers that texture with NVENC through `nvEncRegisterResource` and encodes straight from it.  The zero-copy count is therefore **non-zero on Windows**, and the hardware test `src/modules/nvcodec/tests/test_nvcodec_zero_copy.cpp` proves the negative — it paints the texture on the GPU and checks the *decoded* picture, so a silent CPU fallback would fail the comparison. | `M` | A test asserts that on the hardware path no CPU readback of the captured surface occurs (the encoder receives the native handle); the CPU path is exercised by the software backend test. |
| **B10a** | **Hardware round-trip test (B10's prerequisite)** — the existing `src/modules/h264/tests/test_hw_backends.cpp` exercises only the **selection** logic (registry population, priority ordering, preferred-name resolution, bitstream helper functions) — **no test actually encodes a frame through a hardware backend and checks the output.** Add a hardware-leg test that, for each available backend, encodes one known frame, asserts the output is a non-empty Annex-B / parameter-set-carrying bitstream, and (for the platforms with a decoder) decodes it back and compares the pixels. Without this, B10's zero-copy claim cannot be verified — the only way to prove a frame never hit the CPU is to prove the encoded output is correct while the frame was never readable by the CPU. **Status: landed** as `src/modules/nvcodec/tests/test_nvcodec_roundtrip.cpp` (NVENC → NVDEC round trip, plus a CUVID test vector in `nvdec_test_vector.hpp`); the round trip is asserted for **every codec the driver offers** (H.264, H.265, AV1) — `NvencNvdecRoundTripH265` / `NvencNvdecRoundTripAv1` cover the codec-generic leg, and a host whose silicon lacks an encoder for a codec skips honestly with that reason; the non-NVIDIA backends still have no round-trip coverage. | `M` + `X` | On a machine with an available backend the round-trip test passes and is reported in the hardware leg; on a machine without one it **skips cleanly** (not a failure) and the skip reason names the missing backend. The test is registered with ctest but tagged so the standard CI matrix does not require the hardware. |
| **B11** | **Optional software AV1 / VP9 encode** — `svt-av1` (screen-content mode + intra block copy; official CI covers Windows/MSVC, macOS and Linux) and `libvpx`, both behind `NIMRTC_VENDORED_*` options that default OFF. | `V` + `M` | With the option ON, the software encoder registers, encodes a frame, and the peer decodes it; with the option OFF the build still configures and the plug-in is absent. |
| **B12** | **Encoder parameter set, computed in one place** — one `VideoEncoderParams` struct (width, height, fps, bitrate, keyframe interval, QP / quality, content hint, ROI) computed by the engine and pushed to the encoder. The encoder is **passive**: it has no access to `IBwe`, to the rate controller, or to the feedback stream. This is the video plan's B5. **Status: landed** — `VideoEncoderParams` lives in `src/plugins/include/nimrtc/plugins/video_codec.hpp` and carries the width, height, framerate, the bitrate, the keyframe interval, the content hint, the colour description and the codec backend policy. The engine computes it **once**, in one place (`src/engine/src/engine_media.cpp`), and pushes it through a single `set_params()`-style entry point; the encoder never queries the bandwidth estimator, and there is no path by which the feedback stream reaches the encoder. The colour description (`B7` / `C5`) and the content hint are *parts of the parameter set* rather than separate side-channels, which is what keeps the encoder passive. | `P` + `M` | The encoder plug-in interface exposes a single `set_params()`-style entry point; a test asserts the encoder never queries the bandwidth estimator. |
| **B13** | **Encoder restart on resolution change** — a parameter-set change (SPS/PPS, VPS, AV1 sequence header) is emitted with the new frame so the peer decodes without a PLI round-trip. This is the video plan's B8 and it is a **prerequisite** for any ladder that changes resolution. | `M` | After a resolution change the receiver decodes cleanly without a keyframe request; asserted in a pipeline test. |
| **B14** | **Keyframe storm limiter** — a peer that requests a keyframe every 100 ms produces at most the rate-limited number of IDRs. The existing `FirCoalescer` is finally wired into the engine. This is the video plan's B7. | `E` | A sustained keyframe-request storm produces a bounded IDR rate; the count is in the stats. |
| **B15** | **Codec telemetry** — per stream: selected backend id, hardware / software, zero-copy or staged, configured vs actual bitrate, encode / decode errors, keyframe rate, average encode latency, queue depth. **Status: landed** (`Engine::Stats`) — the snapshot carries `video_codec_backend_id`, `video_codec_hardware`, `video_codec_zero_copy`, `video_codec_bitrate_bps` (configured) vs `video_codec_actual_bps` (produced), `video_codec_encode_latency_us` (average), `video_codec_frames_encoded`, `video_codec_bytes_encoded`, `video_codec_encode_errors`, and the two counters that make the zero-copy claim *measurable* — `video_codec_zero_copy_frames` and `video_codec_staged_frames`. The numbers are **republished from the codec's own snapshot** rather than re-counted by the engine, so there is no second copy of the bookkeeping that could drift out of step with what the encoder really did. | `E` + `M` | One stats call returns a coherent snapshot; the numbers change during a live session. |

---

## Track C — Scaler, colour, and pixel-format conversion

> **Why:** `src/modules/video_frame/` has colour conversion
> (`convert_i420_to_bgra`, `convert_i420_to_nv12` —
> `src/modules/video_frame/include/nimrtc/video_frame/frame.hpp:770,788`) but
> **no scaler at all** (a search for "scale" in that header finds nothing).
> The engine hard-codes 640×480 in two places — the video source config
> (`src/engine/src/engine_media.cpp:407-408`) and the video codec config
> (`engine_media.cpp:472-473`) — so a 1080p or 4K screen cannot be encoded
> today.

| ID | Item | Landing | Acceptance |
|---|---|---|---|
| **C1** | **Vendor `libyuv`** under `src/third_party/libyuv` (BSD-3-Clause, pinned submodule). It provides SIMD-optimised `I420Scale` (point / bilinear / box), `ARGBToI420`, `ARGBToI420` / `NV12` / `BGRA` conversions, and rotation — the exact set a capture → encode path needs, already used by Chrome. Cross-platform by construction: **Windows / macOS / Linux / Android / iOS**, with SSSE3/AVX2 on x86-64 and NEON/SVE2/SME on arm64. Actively maintained by Google/Chromium. **Landed 2026-11-14** as `76bf6d7` — pinned at `209763ad` (`lemenkov/libyuv`, BSD-3-Clause), behind `NIMRTC_VENDORED_LIBYUV` (default ON, no system fallback per L5), registered in `vendor.json` / `SOURCE_VERSIONS` / `.gitmodules` / `NOTICE` (K8b platform matrix). | `V` | The build links it on all CI legs (x86-64 SSSE3/AVX2, arm64 NEON); `tools/check_vendor.py` verifies the pin. |
| **C2** | **Scaler in `video_frame`** — a `VideoFrameScaler` class wrapping libyuv, with filter-mode selection per use case: `kFilterBox` for the *display* path (quality), `kFilterBilinear` for the *encode* path (speed/quality balance). Backed by a small `IVideoScaler` seam **only if** a host genuinely needs to swap it; the default implementation is in-tree. **Landed 2026-11-14** as `76bf6d7` — `src/modules/video_frame/include/nimrtc/video_frame/scaler.hpp` (`NIMRTC_API_STABLE`), exposing `ScaleFilter` (kPoint / kLinear / kBilinear / kBox) and `VideoFrameScaler::scale_i420()` / `scale_to_buffer()` / `bgra_to_i420()` / `i420_to_bgra()`. With libyuv absent the module still compiles and every call returns `NotImplemented`. | `M` | A scale test asserts the output dimensions and that a solid-colour source survives scaling without banding; a benchmark records ns/pixel at 1080p. |
| **C3** | **Format normalisation** — the capture path may deliver BGRA / NV12 / I420; the encoder path needs one canonical format. The conversion happens once, on the platform side, and the *format actually used* is reported. | `M` | The encoder receives a single documented format; the conversion count is in the stats and is zero on the zero-copy path. |

| **C1** | **Vendor `libyuv`** under `src/third_party/libyuv` (BSD-3-Clause, pinned submodule). It provides SIMD-optimised `I420Scale` (point / bilinear / box), `ARGBToI420`, `ARGBToI420` / `NV12` / `BGRA` conversions, and rotation — the exact set a capture → encode path needs, already used by Chrome. Cross-platform by construction: **Windows / macOS / Linux / Android / iOS**, with SSSE3/AVX2 on x86-64 and NEON/SVE2/SME on arm64. Actively maintained by Google/Chromium. | `V` | The build links it on all CI legs (x86-64 SSSE3/AVX2, arm64 NEON); `tools/check_vendor.py` verifies the pin. |
| **C2** | **Scaler in `video_frame`** — a `VideoFrameScaler` class wrapping libyuv, with filter-mode selection per use case: `kFilterBox` for the *display* path (quality), `kFilterBilinear` for the *encode* path (speed/quality balance). Backed by a small `IVideoScaler` seam **only if** a host genuinely needs to swap it; the default implementation is in-tree. | `M` | A scale test asserts the output dimensions and that a solid-colour source survives scaling without banding; a benchmark records ns/pixel at 1080p. |
| **C3** | **Format normalisation** — the capture path may deliver BGRA / NV12 / I420; the encoder path needs one canonical format. The conversion happens once, on the platform side, and the *format actually used* is reported. **Status: landed** — the conversion happens **once**, in the engine's capture pump (`src/engine/src/engine_video_pump.cpp`, the `stage_source_frame()` helper), which converts the device's native BGRA into the single canonical format the encoder asked for (`i420` by default, `nv12` also supported) and reports the format it actually produced. The conversion is **colour-aware**: it takes the source's `ColorDescription` and converts into the destination's, so the conversion is not merely a pixel shuffle but a full colour transform (see C5). The adapter keeps the source and destination colour descriptions as separate fields, so a device that delivers full-range BT.709 and an encoder that wants limited-range BT.601 are reconciled in one place instead of at three call sites. The zero-copy path does not convert at all, and the stats distinguish the two. | `M` | The encoder receives a single documented format; the conversion count is in the stats and is zero on the zero-copy path. |
| **C4** | **ROI / region-of-interest** — the encoder may be given a sub-rectangle to code at higher fidelity (the cursor, the region the operator is looking at). The ROI is a rectangle in capture coordinates, scaled with the frame. | `M` | A test asserts the encoder receives the expected ROI rectangle and that the ROI survives a ladder resolution change. |
| **C5** | **Colour range / matrix correctness** — screen content is typically full-range BT.709 while camera content is often limited-range BT.601. Getting this wrong produces washed-out or crushed pictures that look like "the codec is broken". The seam carries the colour description; the encoder and the renderer both honour it. **Status: landed** — the canonical definitions are `video_frame::ColorRange`, `video_frame::ColorMatrix` and `video_frame::ColorDescription` (`src/modules/video_frame/include/nimrtc/video_frame/frame.hpp`), re-exported as `plugins::ColorRange` / `plugins::ColorMatrix` / `plugins::ColorDescription` so the plugin layer keeps its vocabulary without pulling the frame module in. The description is carried end to end: `CaptureFrame` → `VideoSourceFrame` → `VideoFrameInfo` → the encoder's parameter set, and `resolve_color_description()` fills in the unstated fields with the **desktop default** (full range, BT.709). The *conversion* is real, not a label: `convert_bgra_to_i420_color()`, `convert_bgra_to_nv12_color()` and `convert_i420_to_bgra_color()` implement the ITU-R BT.601 / BT.709 / BT.2020 matrices with the limited- and full-range scalings in fixed point, and the forward path averages the 2×2 chroma block rather than point-sampling it. **Two real bugs were found and fixed by the round-trip test**: the inverse green-channel coefficient carried a spurious factor of two (every saturated colour came back hue-shifted), and the limited-range chroma gain was above one (which pushed saturated colours past 0/255, where they were clamped and lost their hue entirely). The unit test (`src/modules/video_frame/tests/test_video_frame_color.cpp`) pins the round trip for every range / matrix pair and asserts the limited range *compresses* the chroma. | `P` + `M` | The colour description round-trips through the seam; a test asserts the renderer and the encoder agree on it. |

---

## Track D — Adaptive rate control (the remote-desktop half)

> **Why:** the video plan's Track B (`video_bitrate_control`, two ladder
> modes) is scheduled for **v1.2.0** and is **not yet implemented**. The
> remote-desktop product cannot ship without it, but it also needs
> screen-specific behaviour the generic ladder does not have.

| ID | Item | Landing | Acceptance |
|---|---|---|---|
| **D1** | **Reuse the video plan's ladder** — the remote-desktop product consumes `video_bitrate_control`; it does **not** grow a second rate controller (RD-9). This item exists to state the dependency, not to re-implement it. | `M` (from the video plan) | The engine resolves the controller through the registry; a remote-desktop profile selects `smoothness` or `quality` mode through configuration. |
| **D2** | **Screen-specific ladder entries** — the ladder's resolution steps are chosen for *text legibility* (a remote-desktop user reads text at 1080p; dropping to 480p destroys the product). The screen profile therefore uses a **resolution floor** and spends the remaining budget on quality, or on frame rate when the operator is moving a window. The floor is **configurable per machine class**: 1080p on a hardware-encoding machine, **720p** on a software-only one (§B.6's software-path rule) — a floor the machine cannot sustain would be a floor the ladder breaks anyway, so it must not be hard-coded. | `M` + `profiles/` | A remote-desktop profile has a resolution floor that the ladder never crosses, even under a synthetic bandwidth collapse; the floor is visible in the stats; a software-only machine resolves a 720p floor, not a 1080p one. |
| **D3** | **Keyframe-cost awareness** — a ladder step that changes resolution forces an IDR, which costs a burst of bandwidth at the exact moment the link is congested. The controller budgets for it (step down on a *quiet* interval, or accept the burst knowingly). | `M` | A sawtooth bandwidth trace does not produce a staircase that flips level every interval; the level-change rate is bounded (the video plan's B9). |
| **D4** | **Video bitrate reaches the encoder** — the controller's target is pushed into the encoder's `VideoEncoderParams` (B12). Today the video encoder bitrate is written once at `open()` (1 Mbps, `src/engine/src/engine_media.cpp:474`) and never updated — the audio path already has `maybe_update_audio_bitrate()`; the video path must get its equivalent. | `E` | Under a synthetic bandwidth change the *encoder's* configured bitrate moves, not only the pacer rate; asserted in an engine test. |
| **D5** | **Per-stream bandwidth shares** — with multiple streams (M4), the session estimate is divided between them by a rule that is stated once and shared with the audio path. The video plan's F8 / `bandwidth_allocation.hpp` is the home of that rule; the remote-desktop profile declares the shares. | `E` | With two video streams and one audio stream the allocation is the documented split; the rule is unit-tested in the same place as the audio split. **Status: landed** — `src/engine/src/engine_transport.cpp`'s `compute_video_stream_shares()` owns the split (one function, called once per tick), the per-stream weights are configuration (`NimRTCEngine::set_video_stream_weight()`), and the per-stream share is observable (`NimRTCEngine::video_stream_share_bps()` and `VideoStreamStats::bandwidth_share_bps`). `tests/test_engine_video_stream_shares.cpp` pins the split, the weight semantics and the write-back. The shares are **declarable**: `EngineConfig::video_stream_weights` (carried from the Profile by `assembly::to_engine_config()` and declared in the v1.2 schema as `video_stream_weights`) states the split before the session exists; the engine applies the declaration to the default stream at `open()` and to an extra stream when that stream is created, and `NimRTCEngine::set_video_stream_weight()` overrides it afterwards. |

---

## Track E — Rendering and the receive experience

> **Why:** the shipped sinks **discard the pixels** (`video_sink.cpp:156,165`
> — "Headless sink (drops pixels; counts frames)"). There is no path from a
> decoded frame to a screen, and the video plan's R3 (video render clock) is
> scheduled as Q6 of v1.3.0 (Track Q).

| ID | Item | Landing | Acceptance |
|---|---|---|---|
| **E1** | **Renderer seam** — extend `IVideoSink` with a GPU-surface delivery path (`render(const GpuBuffer&)`) alongside the existing CPU path, so a decoded frame reaches the display without a CPU round-trip on the HW decode path. The CPU path stays and is the fallback. | `P` | A plug-in can implement either path; the engine picks based on the decoder's `zero_copy_supported`. |
| **E2** | **Windows renderer** — D3D11 / DXGI swap-chain presentation of the decoded surface, with the frame paced to the display refresh (no busy-wait, `Present(0)` + a presentation clock). | `M` | A Windows test presents N frames and asserts the frame rate matches the source cadence within tolerance and that CPU usage is not pegged (no spin-wait). |
| **E3** | **macOS renderer** — Metal / AVSampleBufferDisplayLayer presentation. | `M` | macOS leg: frames are presented; the render thread does not block the engine tick thread. |
| **E4** | **Linux renderer** — Wayland (`wl_shm` or `zwp_linux_dmabuf` for zero-copy) with an X11 fallback (`XCB` / `X11 present`). | `M` | Linux leg: frames are presented under both compositors; the DMABUF path is used when the compositor advertises it. |
| **E5** | **Render clock and A/V sync (video half)** — the video plan's R3: turn the observed skew (ADR-017 mapping) into an explicit align / drop / delay decision. The engine already corrects the **audio** playout against the same capture timeline; the video half must consume the same skew and must not grow a second skew model (RD-9). | `M` + `E` | A synthetic skew beyond the configured tolerance produces a documented drop or delay correction, asserted in a test. |
| **E6** | **Input echo / cursor feedback** — the operator's own cursor movement is echoed back to the viewer with a bounded latency, or not at all (configurable). This is a remote-desktop product decision, not a codec feature. | `E` | The echo path is switchable; when on, the echoed cursor reaches the viewer within the configured budget; when off, nothing is sent. |
| **E7** | **Full-screen / scale-to-fit presentation** — the viewer scales the decoded picture to its window, honouring the aspect ratio, with letterbox or crop as configured. Uses the Track C scaler. | `M` | A non-matching aspect ratio renders without stretching. |
| **E8** | **Receiver-side back-pressure** — when the renderer cannot keep up, frames are dropped (latest-wins), not queued without bound. The video plan's R4. | `M` | Memory stays bounded under a sustained decode overrun; the drop count is reported. |
| **E9** | **Frame-accurate "what the operator saw"** — the receive side records, per displayed frame, the `ref_frame` id and the capture timestamp, so a host can answer "the user clicked on what they were looking at". This is the product payoff of NimRTC's existing timeline work and it must be *exposed*, not re-implemented. | `E` | The engine exposes the displayed frame's capture timestamp and frame id at the moment of presentation; a test asserts they match the sender's `record_video_ref_frame` mapping. |

---

## Track F — Audio device layer

> **Why:** `src/plugins/` contains **no** `audio_source.hpp` / `audio_sink.hpp`
> — the gap is already logged as F-24 in `docs/plan/audio-pipeline-spec.md:131`.
> Today the host feeds PCM into `send_audio()` and receives PCM from
> `set_on_audio_frame()`. A remote-desktop product needs the device layer
> on both ends, and the AEC reference path needs the **playback** position
> to be reported to the 3A.

| ID | Item | Landing | Acceptance |
|---|---|---|---|
| **F1** | **Audio device seams** — `IAudioSource` (capture) and `IAudioSink` (playback) in `src/plugins/`, matching the shape `docs/plan/ohos-audio-hal.md` §3.1 already designed. The seams carry the device format negotiation; the engine's existing PCM contract (`send_audio` / `on_audio_frame`) stays. | `P` | A host can plug in a device without touching the engine; the seams are in `src/plugins/` with no implementation. |
| **F2** | **Audio device module** `src/modules/audio_device/` — a **PortAudio**-backed implementation (MIT, cross-platform: WASAPI / MME / DSound / ASIO on Windows, Core Audio on macOS, ALSA / JACK / PulseAudio on Linux) rather than three hand-written platform backends (RD-10). On top of PortAudio: a shared ring buffer, a device-change / hot-unplug path, and a device-enumeration surface. | `M` | Module tests with a synthetic device; a device-loss event is surfaced as a clean error, not a crash. PortAudio is the **only** platform dependency in this item — the rest of the module is portable. |
| **F3** | **Playback progress reporting** — the audio sink reports the number of samples actually played out so the 3A can align the AEC reference. The engine already has the `set_render_delivered()` path (the APM reference bug was fixed in v1.1); this item wires the *device* to it. | `M` + `E` | With a real device the AEC reference tracks the loudspeaker signal; a test asserts the reported playback counter advances monotonically and matches the device's consumed-sample count. |
| **F4** | **AEC delay measurement** — the loudspeaker→microphone loop delay is measured (or configured) and fed to the 3A as `aec_delay_headroom_ms`. A remote desktop that plays audio on the same machine as the microphone **will** have echo otherwise. | `M` + `E` | The measured delay is reported in the stats and is within a sane range of the configured headroom; an echo test shows materially less residual echo than with 3A disabled. |
| **F5** | **Resampler** — the engine deliberately does not resample (audio plan DEC-3) and hard-errors when the PCM rate ≠ the negotiated codec rate. A device whose native rate is 44.1 kHz cannot feed Opus without a conversion. The implementation is **`libsamplerate`** (BSD-2-Clause since 2016, cross-platform, CMake build, actively maintained) — chosen over SpeexDSP, whose resampler is BSD-3 but whose last release was **2022-06**. | `M` + `P` | A 44.1 kHz capture device feeds the engine and the peer receives a 48 kHz Opus stream with the expected duration and no audible pitch error; the resampling is **explicit** and visible in the stats (the engine keeps DEC-3: no silent rate change). |
| **F6** | **System-audio capture (optional)** — "share the tab's audio" / "share the system's output" is a remote-desktop feature. It is a *second* audio source, not a variant of the microphone. | `M` | A system-loopback source can be selected alongside the microphone; the two are mixed or kept separate by configuration. |

---

## Track G — Control plane: keyboard, mouse, and the input↔frame binding

> **Why:** the data plane exists and works, but (a) the default backend is
> WebTransport/msquic, which is **not** interoperable with a browser's
> `RTCDataChannel`; the `"sctp"` backend was retired from the public
> selectors in v1.2.0 and was in any case an **in-process loopback socket
> that could never reach a peer** (`README.md:10`) — its
> `UsrsctpSocket::s_packet_output` is a no-op stub
> (`src/sctp/src/usrsctp_socket.cpp:454`); (b) the media and data planes are
> two independent connections with independent congestion control, so
> "control cannot be starved by video" is **not** currently true at the
> wire level (`README.md:550`); (c) there is no input-event codec, and the
> `ref_frame` binding is internal.
>
> **The honest position on browser interop (G1b):** a browser's
> `RTCDataChannel` requires a real **DTLS-SCTP association** (RFC 8841) —
> SCTP framed over the DTLS record layer on the ICE-selected pair. That is a
> transport-layer project, not a plug-in flip: `usrsctp` is vendored and the
> DTLS session already has an `send_app_data()` / `take_app_data()` seam, but
> the SCTP association has never been carried over the DTLS connection.
> G1b is therefore written as a **separate, explicitly-scoped item** with its
> own cost, and the plan does **not** depend on it: a NimRTC↔NimRTC product
> ships without it.

| ID | Item | Landing | Acceptance |
|---|---|---|---|
| **G1** | **NimRTC-native control channel over the DTLS app-data seam** — the DTLS session already exposes `send_app_data()` / `take_app_data()` (`src/modules/dtls/include/nimrtc/dtls/dtls.hpp:204-210`), and the DTLS record layer keeps record boundaries intact. A NimRTC↔NimRTC control channel rides those records, framed by the input codec (G3). This is the **interim** control path and it costs no transport work. | `M` + `E` | Two engines exchange input events over the DTLS app-data path with no DataChannel backend configured; the path is measurably lower-latency than the DataChannel path. |
| **G1b** | **Browser-interoperable DataChannel (RFC 8841 DTLS-SCTP association)** — carry a real SCTP association over the DTLS connection on the ICE-selected pair, so a browser's `RTCDataChannel` interoperates. `usrsctp` is vendored; the DTLS record layer must now deliver the SCTP packets instead of opaque application data. **This is the single most expensive item in Track G** and it is *optional* for the product. | `M` + `E` | The Chrome interop harness exchanges a DataChannel message with NimRTC over `RTCDataChannel` (not the WebTransport JS API) and records the case as a pass. **If G1b is descoped, the plan's other items are unaffected** and the product is NimRTC-only. |
| **G2** | **Control plane on its own transport** (RD-5) — the `teleop-ultra-low-latency` strategy shape (media on one stack, control on a separate `raw-udp-arq` stack with its own `max_p99_ms` / `freq_hz` / reliability) applied to the remote-desktop profile. The transport layer already models this: `TransportSession` owns a `media_stack` **and** a `control_stack`, and `ITransportStack::raw_control()` returns the raw-UDP datagram path (`src/transport/include/nimrtc/transport/transport_stack.hpp:134`) — but the engine never uses `raw_control()` (no reference in `src/engine/`), so the control stack is built and idle. The item is to **wire the control path onto it**, giving the control plane its own ICE selected pair and therefore its own congestion-control domain. | `E` + `profiles/` | Under a saturated video path the control path's p99 stays within its declared budget; the two stacks carry independent traffic and the control stack's packets are observed on a different 5-tuple. **Measured** by `tests/bench/bench_control_saturation.cpp` (two real engines, two real sockets, the media plane through a saturating token-bucket bottleneck and the control plane on the G2 shape) with the invariants asserted by `tools/benchmark_control_saturation.py`; the committed sample is `docs/benchmarks/control_saturation_windows_x86_64.json` — the saturated run holds **197.2 Hz** against the profile's 200 Hz with a **p99 of 4.23 ms** against the profile's 50 ms budget while the media link drops **6,472** datagrams. See `docs/plan/v1.2-next-plan.md` section E6. |
| **G3** | **Input event codec** — a compact, versioned binary encoding for mouse move / button / wheel / key down-up / text, in a new module `src/modules/rd_input/`. It is a **module, not a seam**: the transport is DataChannel, and only the payload format is NimRTC's. | `M` | A round-trip test encodes and decodes every event type; the encoding is compact (a mouse-move delta is a handful of bytes). |
| **G4** | **Input batching / coalescing / rate limiting** — pointer moves are coalesced to the display rate, not the input-device rate; key events are never dropped; the input path has its own rate limit so a stuck device cannot flood the link. | `M` | A synthetic 1000 Hz pointer stream produces at most one event per display frame; key events are lossless (asserted). |
| **G5** | **Input ↔ frame binding** — the product promise: "the click happened on the frame the operator was looking at". The engine's existing `record_video_ref_frame` / `ref_frame_to_capture_ts` machinery is exposed as a public API, and the input module attaches the current `ref_frame` id to each outgoing input event. | `E` + `P` | The operator's input event carries the frame id it was generated against; the viewer resolves it to the frame it displayed. A test asserts the two match. |
| **G6** | **Dead-man / heartbeat** — an optional liveness heartbeat and a dead-man switch (the operator releases a key or a button to stop the remote side from moving). This is the `takeover` profile's feature in the architecture doc, and a remote-desktop product needs it. | `E` + `M` | When the heartbeat stops, the remote side enters the configured safe state within the declared timeout; the state transition is reported. |
| **G7** | **Input safety filter** — a configurable allow / deny list per key and per axis range, so a viewer cannot send a dangerous combination. | `M` | A denied key never reaches the remote side; the denial is logged. |

---

## Track H — Multi-stream (screen + camera, and more)

> **Why:** the engine holds exactly **one** of each video plugin —
> `video_source_ / video_sink_ / video_receiver_ / video_sender_`
> (`src/engine/include/nimrtc/engine/engine.hpp:2080-2084`) plus a single
> `video_codec_` (`engine.hpp:2125`) — and one `video_sender_tuning.ssrc`.
> A remote-desktop product typically needs a
> screen stream plus a camera (or voice-camera) stream, and often a
> low-resolution "thumbnail" of the screen alongside the full one.

| ID | Item | Landing | Acceptance |
|---|---|---|---|
| **H1** | **Multi-stream media model** — the engine's single-video-slot model becomes a **stream set** keyed by a stable stream id (SSRC + mid). The public API changes are additive: `send_video(stream_id, frame)`, `set_video_source(stream_id, …)`, and the stats surface becomes per-stream. The single-stream call sites keep working. | `E` + `P` | Two video streams flow concurrently through one engine with independent SSRCs, independent codecs and independent stats; the existing single-stream tests still pass unchanged. |
| **H2** | **Per-stream codec / sink / receiver instances** — each stream owns its own encoder, sender, receiver, decoder and sink, resolved through the registry by id. The engine holds the set, not the slots. | `E` | Two streams use different codecs (e.g. H.264 screen + VP8 camera) in the same session. |
| **H3** | **Simulcast / spatial layers** — negotiate `a=simulcast` and send multiple encodings of one source at different resolutions; the receiver picks a layer. This is the video plan's T4, deferred there to v1.5.0+; the remote-desktop product needs at least the **thumbnail** case, which can be satisfied by an independent low-resolution capture of the same source instead of true simulcast. | `M` + `E` | The thumbnail case works without simulcast (independent capture). True simulcast, if pursued, negotiates and selects a layer. |
| **H4** | **Per-stream statistics** — the stats snapshot returns a list of per-stream entries, each with its own bitrate / ladder level / keyframe rate / backend id. | `E` + `M` | One stats call returns one entry per active stream. |

---

## Track I — Signalling, session and pairing

> **Why:** the repository contains **no signalling server and no session
> manager** — only `examples/demo-p2p`, which bridges a proxy over
> stdin/stdout. RD-7 keeps the server out of `src/`, but the product
> still needs one somewhere, and the example is the honest place for it.

| ID | Item | Landing | Acceptance |
|---|---|---|---|
| **I1** | **Signalling seam documentation** — a precise description of the exchange the engine requires: offer / answer, ICE candidate trickle (both directions), ICE restart, TURN credential refresh, and the `reconnect` path. `docs/guides/remote-desktop.md` is the canonical description; the example implements it. | `D` | A reader can write a signalling service from the guide alone. |
| **I2** | **Reference signalling service** — a minimal WebSocket service in `examples/remote-desktop/` (device registration, pairing code, room join, candidate relay, TURN credential issuance with short TTL). Not in `src/` (RD-7). | `X` | Two example clients connect through it and establish a media session. |
| **I3** | **Pairing / device identity** — a device registers with a short-lived pairing code; the operator's client exchanges it for a session credential. The credential, not the address, is the identity. | `X` | A session cannot be joined without the credential; an expired credential is refused. |
| **I4** | **TURN credential issuance** — short-TTL TURN credentials (RFC 7635 style `username:timestamp` + HMAC) rather than a static account, so the credential can be scoped to the session. | `X` + `E` | The engine's `add_turn_server()` consumes the issued credential; the credential expires and the session re-issues. |
| **I5** | **Reconnect / ICE restart** — the product must survive a network change (the operator's laptop moves between Wi-Fi and Ethernet). The engine already has the ICE-restart seam; the product wires it to the signalling service and to a network-change notification. | `E` + `X` | A simulated transport change recovers the session without the operator re-pairing. |
| **I6** | **Session limits and policy** — maximum concurrent sessions, session timeouts, idle disconnect, and an administrative kill switch. **Landed 2026-11-15** in `examples/remote-desktop/signalling_core.py` (`SessionLimits` / `SessionPolicy`) and `signalling.py` (`--max-sessions` / `--max-rooms` / `--session-lifetime` / `--idle-timeout`): the concurrency cap and the room budget gate the *join*, the session TTL and the idle timeout end a session, and the kill switch pauses new joins without tearing down the live ones. A background reaper enforces the timeouts. | `X` | Each limit is enforced and observable. **Landed** — `examples/remote-desktop/test_signalling.py` covers the cap, the slot release on disconnect, the re-join without a new budget, the kill switch, the idle timeout through the media relay, the hard TTL, the room budget and the parameter validation. |

---

## Track J — Observability, benchmarks, quality

> **Why:** the remote-desktop product is judged on *feel* — latency,
> sharpness, responsiveness. Those numbers must be measured by the
> project, not by anecdote.

| ID | Item | Landing | Acceptance |
|---|---|---|---|
| **J1** | **Per-frame CPU-time budget instrumentation** — the pipeline records the wall time of each stage (capture → convert → scale → encode → packetize → decode → render). | `E` + `M` | A stats call returns per-stage averages and p95. |
| **J2** | **Latency breakdown** — one-way latency decomposed into capture → encode → network → jitter-buffer → decode → render, with the ADR-017 timeline as the common clock. | `E` | The breakdown is reported and sums to the measured end-to-end latency within a stated tolerance. |
| **J3** | **QoE metrics** — freeze count / freeze duration, sharpness proxy, end-to-end latency percentiles, frame-rate at the viewer, input-to-photon latency (input event → frame displayed). **Status: engine wiring landed.** The `plugins::IQoeCollector` seam (`src/plugins/include/nimrtc/plugins/qoe_collector.hpp`) is the contract; the `rd_qoe` module implements it behind `NIMRTC_REGISTER_QOE_COLLECTOR` and registers under `"rd-qoe"`; the engine resolves it through the registry (`EngineConfig::qoe_collector_name`), pushes the presented frames / the drops / the input events into it, and publishes the snapshot through `Stats::qoe`. Pinned by `tests/test_engine_qoe.cpp` (8 cases) and `src/modules/rd_qoe/tests/test_qoe_plugin.cpp`. | `E` + `M` | The metrics move under a synthetic network impairment and are plotted by the benchmark tool. **Engine half: met** — the collector's numbers move when the engine drives it, and stay zero when it does not (the negative control). |
| **J4** | **Weak-network benchmark** — extend `tools/benchmark_weaknet.py` with a remote-desktop scenario (netem loss / jitter / rate limit) that reports the *response curve*: ladder level vs. time, delivered fps vs. time, freeze count vs. time, latency vs. time — not a throughput number. | `X` | The tool emits a JSON artifact; the README benchmark table cites it. |
| **J5** | **Capture / encode benchmark** — a repeatable micro-benchmark for the capture path (frames/s per megapixel) and the encode path (ms per frame, per backend, per resolution). This is the evidence for RD-1's "hardware-first" claim. | `X` | A committed artifact shows the hardware backend's per-frame cost against the software fallback on the same machine. |
| **J6** | **Input-to-photon measurement** — the latency that actually matters for remote control: from the operator's input event to the frame that reflects it being displayed. **Status: engine wiring landed.** `NimRTCEngine::send_input_event(payload, event_id)` stamps the monotonic instant the control channel accepted the event and notifies the collector; the QoE seam pairs the event with the next presented frame whose ref-frame id is strictly greater (an unbound event, id 0, pairs with the next frame outright) and reports the latency. The measurement therefore covers the control transport, as the acceptance criterion requires. | `X` + `E` | The measured value is reported end-to-end, including the control transport. **Engine half: met** — `tests/test_engine_qoe.cpp` measures it over the DTLS app-data seam and proves that a *refused* event is not measured. |

---

## Track K — Architecture governance, documentation, API

| ID | Item | Landing | Acceptance |
|---|---|---|---|
| **K1** | **ADR-021 — codec bundling posture** (amends the video plan's OD-1): the two-filter selection table of §0 ("RD-2 + RD-10 in detail"), the licence allowlist, the platform-coverage requirement, and the `NIMRTC_VENDORED_*` option policy. **Status: landed** as `docs/adr/ADR-021-codec-bundling-posture.md`; the video plan's O-3 row and its §B.7.1 (OD-1) now point at it. | `docs/adr/` | ADR accepted; the video plan's O-3 row points at it. |
| **K2** | **ADR-022 — screen content as a content type** (RD-3): what the engine knows about screen content, where the dirty-rect / ROI / content-hint information flows, and why a screen capture is not a camera. **Status: landed** as `docs/adr/ADR-022-screen-content-as-content-type.md`; referenced from the `IVideoCapture` header's file-level doc comment. | `docs/adr/` | ADR accepted; referenced from the `IVideoCapture` header. |
| **K3** | **Profile: `remote-desktop`** — a new profile (`profiles/remote-desktop.json` + `assembly::kProfileRemoteDesktop` + a schema update) describing: screen-content codec preference, the resolution floor, the ladder mode, the transport strategy (media + a separate control stack), the timeline on, the DataChannel on, and the 3A choice. | `M` + `profiles/` | The profile round-trips through the assembly serialiser exactly like the existing profiles (the byte-for-byte JSON test covers it). |
| **K4** | **Profile schema v1.2** — a `profile-v1.2.json` schema adding the remote-desktop keys (codec preference, resolution floor, ladder mode, content type). Strictly additive on v1.1. | `profiles/schema/` | Every v1.1 profile loads unchanged under the v1.2 schema. |

| **K1** | **ADR-021 — codec bundling posture** (amends the video plan's OD-1): the two-filter selection table of §0 ("RD-2 + RD-10 in detail"), the licence allowlist, the platform-coverage requirement, and the `NIMRTC_VENDORED_*` option policy. **Status: accepted** (`docs/adr/ADR-021-codec-bundling-posture.md`). The posture is a **permissive licence** (BSD / Apache / MIT) **plus a distributable patent grant**, which admits AOM (AV1) and the AVC patent pool; FFmpeg is **excluded**, both because its LGPL/GPL components do not fit the posture and because the direct `GpuBuffer` zero-copy hand-off it cannot offer is exactly what the remote-desktop path needs. | `docs/adr/` | ADR accepted; the video plan's O-3 row points at it. |
| **K2** | **ADR-022 — screen content as a content type** (RD-3): what the engine knows about screen content, where the dirty-rect / ROI / content-hint information flows, and why a screen capture is not a camera. **Status: accepted** (`docs/adr/ADR-022-screen-content-as-content-type.md`). A screen capture is a **distinct content type** (`assembly::VideoContentType::kScreen`), not a camera pointed at a monitor: it needs edge sharpness, it tolerates a low frame rate, it carries dirty rects, and it is full-range BT.709. The type maps onto the codec layer's `ContentHint::kDetail`. | `docs/adr/` | ADR accepted; referenced from the `IVideoCapture` header. |
| **K3** | **Profile: `remote-desktop`** — a new profile (`profiles/remote-desktop.json` + `assembly::kProfileRemoteDesktop` + a schema update) describing: screen-content codec preference, the resolution floor, the ladder mode, the transport strategy (media + a separate control stack), the timeline on, the DataChannel on, and the 3A choice. **Status: landed** (`profiles/remote-desktop.json`, `assembly::kProfileRemoteDesktop` in `src/modules/assembly/include/nimrtc/assembly/profiles.hpp`). The `video` block of the profile declares the codec (`auto` backend policy), the codec **preference** (`av1` > `h265` > `h264` — configuration, not a hard-coded branch), the screen **content type**, the ladder mode (`quality`), the **resolution floor** (1280×720), and the full-range BT.709 colour description. The profile round-trips through the assembly serialiser byte-for-byte like the existing ones. | `M` + `profiles/` | The profile round-trips through the assembly serialiser exactly like the existing profiles (the byte-for-byte JSON test covers it). |
| **K4** | **Profile schema v1.2** — a `profile-v1.2.json` schema adding the remote-desktop keys (codec preference, resolution floor, ladder mode, content type). Strictly additive on v1.1. **Status: landed** (`profiles/schema/profile-v1.2.json`, a JSON Schema draft 2020-12). The `video` block is **additive**: a profile that does not carry one behaves exactly as before, and every v1.1 profile loads unchanged under the v1.2 schema. | `profiles/schema/` | Every v1.1 profile loads unchanged under the v1.2 schema. |
| **K5** | **Plugin author guide** — sections for `IVideoCapture`, `IAudioSource` / `IAudioSink`, the encoder / decoder split, the hardware-selection contract, and how to supply a screen-content codec under the RD-2 allowlist. | `D` | A reader can write a capture plug-in and a hardware encoder plug-in from the guide alone. |
| **K6** | **API bookkeeping** — every new public symbol carries `NIMRTC_API_STABLE` / `NIMRTC_API_UNSTABLE` / `NIMRTC_API_DEPRECATED`; `tests/test_api_classification.cpp`'s header-count baseline and `scripts/api_freeze_scan.js` are updated in the same commit as the new headers. | `T` + `P` | The freeze scan passes with the new headers; the header count test is updated **in the same commit** (not later). |
| **K7** | **CMake option hygiene** — every new module gets `NIMRTC_MODULE_<NAME>` (default ON); every new vendored dependency gets `NIMRTC_VENDORED_<NAME>`; every HW backend gets its existing `NIMRTC_PLUGINS_<NAME>` option and a `nimrtc_link_<backend>()` helper in `cmake/NimRTHwPlugins.cmake`. | `CMakeLists.txt` + `cmake/` | `cmake -LA` lists the new options; a build with each module OFF still configures. |
| **K8** | **Vendor pinning** — every new dependency is a pinned submodule with an entry in `src/third_party/vendor.json`, enforced by `tools/check_vendor.py` in CI, and listed in `NOTICE`. | `V` + `X` | `tools/check_vendor.py` passes; `NOTICE` mentions every vendored library and its licence. |
| **K8b** | **Cross-platform vendoring policy** (RD-10) — a vendored dependency must build on **all** CI legs that its capability applies to (Windows MSVC, Linux x86_64, Linux aarch64, macOS arm64), or it is behind an option that defaults OFF on the platforms it does not build. The `NOTICE` entry states the licence **and** the platform coverage. A dependency that only builds on one platform needs a documented reason. | `V` + `X` | `tools/check_vendor.py` records each dependency's platform matrix; CI verifies each default-ON dependency is actually built on every leg it claims; the `NOTICE` block for each library names its platforms. |
| **K9** | **Documentation honesty** — `README.md` / `README.zh.md` feature tables and `docs/zh/architecture.md` §6 are updated to describe what actually exists. A row must never imply a bundled codec or a device backend that is not shipped (the video plan's G5 rule, applied to the remote-desktop rows). | `D` | The feature tables match the shipped state; no row over-claims. |
| **K10** | **CHANGELOG discipline** — every new public API and every behaviour change has a `CHANGELOG.md` entry under `[Unreleased]`, and every `NIMRTC_API_DEPRECATED` symbol has one (ADR-015 Decision 3, step 1). | `D` | Code review confirms the pairing. |

---

## Track X — Explicitly deferred (recorded, not in scope here)

| ID | Item | Why deferred | Target |
|---|---|---|---|
| **X-1** | Virtual-desktop stitching (multiple monitors into one canvas) | Multi-monitor is served by "one capture instance per display" (M4 multi-stream). Stitching is a separate product feature with its own scaling / edge-seam problems. | v1.7.0+ |
| **X-2** | True simulcast / SVC | The thumbnail case is served by an independent low-resolution capture (H3). True simulcast multiplies the encoder / layer / feedback variables. | v1.7.0+ |
| **X-3** | `x265` / any copyleft codec | Excluded by RD-2's licence rule. A host may register one as an out-of-tree plug-in. | n/a |
| **X-4** | FFmpeg / GStreamer integration as a *bundled* dependency | LGPL distribution obligation + binary weight. A host may still register an FFmpeg-backed codec plug-in through the existing seam. This is the single biggest loss RD-10 would have bought: GStreamer covers the screen-capture cells (`ximagesrc`, `d3d11screencapturesrc`, `pipewiresrc`, `avfdsrc`) that this plan otherwise writes by hand (A3/A4/A5). **But the hardware-codec cells are NOT a loss** — FFmpeg's `nvenc` / `qsv` / `vaapi` / `videotoolbox` encoders are LGPL-buildable, and NimRTC's own backends already cover them directly. The FFmpeg trade would be: give up `GpuBuffer` zero-copy (D3D11→CUDA has no `hwmap` route in FFmpeg), give up Apache-2.0-only vendoring, and add a large binary — in exchange for a genericity this product does not want. | n/a |
| **X-4b** | A Rust-based cross-platform capture library (`xcap` Apache-2.0 / `scap` MIT) | Both are Rust; NimRTC is C++20. `xcap`'s Wayland path is documented as "not fully supported", so it would not even close the hardest cell. Introducing a Rust toolchain into a C++ engine is a larger architectural commitment than the problem warrants. Revisit if the project ever takes a Rust component. | n/a |
| **X-5** | ULPFEC / FlexFEC / RED | The video plan's T3 — deferred there to v1.5.0+; the RTX path (T1) covers the common loss case. | v1.5.0+ |
| **X-6** | Server-side recording / session archiving | A product concern (and a privacy one). The engine exposes decoded frames and the timeline, which is what an archiver needs. | v1.7.0+ |
| **X-7** | Client-side session recording | Same reason; a file-sink plug-in on `IVideoSink` is the natural extension point. | v1.7.0+ |
| **X-8** | Hardware encode coverage on every CI leg | The CI legs do not all have a hardware encoder. The **software** path is what CI enforces; the hardware paths are validated on a dedicated hardware leg (§B.7). | ongoing |

---

# Part B — Milestone plan (M1 .. M4)

## B.1 The milestone map

| Milestone | Theme                                       | Release    | Items                                                                                                                                            | Exit criterion (the sentence that says "done")                                                                                                                                                                                                                          | Status (2026-11-14)                                                                                                                                                                                                                             |
| --------- | ------------------------------------------- | ---------- | ------------------------------------------------------------------------------------------------------------------------------------------------ | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| **M1**    | **See the real screen**                     | **v1.3.0** | A1–A8, A2b, A10, A11, B2–B4, B7, B10, B10a, B12, B13, B15, C1–C3, C5, K1, K2, K6–K8, K8b (B1 codec-split explicitly out — separate item per Q-9) | Two native clients see each other's **real** desktop, in real pixels, at 1080p, over the network, with the picture actually encoded by a real codec — and the per-frame CPU budget of §B.6 is met.                                                                      | ✅ **Engineering + measurement done.** The 1080p picture is proven end to end, the capture rate and the per-frame CPU budget are measured and within §B.6, the **zero-copy capture path is measured on the real DXGI / WGC backends** (`bytes_copied == 0`), and **the capture → encoder seam is landed and proven** (`tests/test_engine_capture_zero_copy.cpp`): the capture's device is shared with the encoder, the surface reaches it with no host copy, and the codec is touched only from the tick thread. **Open:** the product-level platform sign-off (the two running together on one display). |
| **M2**    | **Talk and control**                        | **v1.4.0** | A9, E1–E9, F1–F6, G1, G1b (optional), G2–G7, I1–I6, C4, D5, K3, K4, K9, K10                                                                      | The session has **sound in both directions** (with working AEC), and the operator can **drive** the remote machine — mouse and keyboard — with the input bound to the frame the operator was looking at.                                                                | ✅ **Engineering landed.** The device layer, the control plane, the input→frame binding and the signalling example are all in the tree and unit-tested — including **I6** (the session limits: concurrency cap, room budget, session TTL, idle timeout and the administrative kill switch). **Open:** the AEC's activation on a build with the vendored WebRTC APM. |
| **M3**    | **Survive the network**                     | **v1.5.0** | D1–D4, B9, B14, E8, J1–J4, plus the video plan's T1 (RTX) / T2                                                                                   | Under a synthetic lossy, jittery, rate-limited link the session **degrades predictably** (ladder steps down, then recovers) instead of stalling or collapsing, and the measured quality is better than a fixed-bitrate baseline.                                        | ✅ **Engineering + measurement done.** The ladder steps down and recovers as designed in the committed response curve. **Open:** the fixed-bitrate *baseline* comparison run on real hardware.                                                     |
| **M4**    | **Multi-stream and screen-content quality** | **v1.6.0** | B5, B6, B8, B11, H1–H4, J5, J6                                                                                                                   | The product ships the features a remote-desktop user actually pays for: **screen + camera concurrently**, **screen-content coding** (AV1/HEVC screen tools where available), a **low-bitrate fallback that stays legible**, and a measured **input-to-photon** latency. | ⚠️ **Partially landed.** The multi-stream engine, the VP9 module, the screen-content preference and both measurement artefacts are in the tree. **Open:** there is no HEVC *software* decoder (x265 is GPL-2.0 — RD-2 excludes it), so the HEVC screen-content path is hardware-only. |


### Where the plan stands — 2026-11-15

The *engineering* of M1–M4 is largely in the tree, and the *evidence*
for M1 and M3 is now committed as measured artefacts.  What remains
open is not a pile of missing features but a set of **honest caveats**:
the platform legs that only run on their own hardware, the measurement
artefacts that need a real link, and the non-NVIDIA hardware encoder
bodies that are registered seams.

The whole test suite is green: **1989 / 1989 ctest cases pass** (the CI
configuration, `build/ci-msvc`), and the signalling example's own suite
reports **94 / 94 checks** (the ctest skips are environment-gated — no
WebRTC APM, no NVIDIA device, no usrsctp).


| Track                 | State | Landed                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                  |
| --------------------- | ----- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| **A — capture**       | ~90%  | The `IVideoCapture` seam (A1), the portable layer + synthetic device (A2 / A2b), the Windows DXGI + WGC backends (A3 — including the native `GetFrameDirtyRects` and the WGC cursor compositing), the region selection (A8), the engine pump (A10), the capture stats (A11), the **cursor compositing layer** (A6 — a portable alpha-blend compositor over a pluggable `ICursorSource`, with the DXGI path blending the pointer into the staged copy and a `PinnedCursorFallback` that keeps the pointer at its last position when the platform reports it unavailable), the **measured platform backends** (the J5 benchmark now opens the real DXGI Desktop Duplication and WGC devices and reports their delivery rate and their zero-copy counters — DXGI 64.2 fps / 31.0 fps per megapixel at 1080p, and `bytes_copied == 0` on the GPU path of both), the **camera class** (A9 — Media Foundation / AVFoundation / V4L2 backends plus a CI-testable synthetic camera, registered under its own plug-in ids), and the macOS / Linux capture adapters (A4 / A5 — `UnixCaptureCore` + `UnixCaptureDevice`, with the platform leaves guarded and uncompiled on this host), and the **shared-device seam** (B10 — the capture device publishes its D3D11 device through `gpu_context()`, the engine hands it to the codec before the codec is opened, and the surfaces travel through a single-slot drop-oldest mailbox so the codec is touched only from the tick thread). **Open:** A7's *native* dirty rects on the non-Windows paths (the portable pixel-diff fallback supplies them). |
| **B — codecs**        | ~85%  | The real software codecs (B3 / B4), the encoder parameter authority (B12), the resolution-change restart (B13), the content hint (B7 / C5), the zero-copy NVENC path (B10 — the encoder **adopts** the capture's device instead of creating its own, so the surfaces are registrable, and it accepts the BGRA (`NV_ENC_BUFFER_FORMAT_ARGB`) input the desktop compositor produces natively), the hardware round-trip proof (B10a), the codec telemetry (B15), the VideoToolbox backend (B5a), the non-NVIDIA HEVC / AV1 table rows (B5 / B6), the `codec_backend` override (B2 — `auto` / `hardware` / `software`), the **keyframe-storm limiter** (B14 — a `KeyframeLimiter` wrapped around the existing `FirCoalescer`, with a keyframe-cost budget and a hard cap, and a bypass for parameter-set-bearing requests), and the **dirty-rect incremental encode** seam (B9 — an additive opt-in codec seam plus a new RTCP APP "NRGN" region-refresh message). **Open:** the HEVC / AV1 *software decoders* (still stubs) and the non-NVIDIA HEVC / AV1 *encoder bodies* (registered rows whose bodies still report "not implemented"); B9's region-level encode is not implemented by any shipped codec, so the mechanism exercises its fallback path. |
| **C — pixels**        | ~90%  | libyuv vendored (C1), the SIMD scaler (C2), the colour-range work (C5), the format normalisation and the conversion count (C3 — the staging step is shared by every send path, so the canonical format and the count are reported once). **Open:** nothing structural. |
| **D — rate control**  | ~85%  | `src/modules/video_bitrate_control/` exists (the ladder, the screen floor, the keyframe-cost budget), the bitrate reaches the encoder (D1–D4), and the **per-stream shares** (D5) live in one place — `compute_video_stream_shares()` splits the estimate between the reserved audio, the default stream and each extra stream, writes each stream's share back to its own `IVideoBitrateController`, and reports it through `VideoStreamStats`. The split is **declarable**: `EngineConfig::video_stream_weights` (carried from the Profile's `video_stream_weights`, declared in the v1.2 schema) states the split before the session exists. **Open:** nothing structural. |
| **E — rendering**     | ~95%  | The `render(const GpuBuffer&)` path (E1), the Windows D3D11 renderer (E2), the macOS Metal renderer (E3), the Linux EGL / Wayland / X11 renderer (E4 — with a portable `PresenterCore` and `compute_scale_to_fit` that are compiled and tested on every leg), the render clock and the A/V-sync decision (E5 — the `VideoSyncController` consumes the ADR-017 skew, it does not grow a second one), the input echo (E6), the scale-to-fit presentation (E7 — with the `IVideoSink::set_config()` reconfigure seam, so a live sink follows a resize without a pipeline teardown), the receiver-side back-pressure (E8), and the frame-accurate "what the operator saw" record (E9 — the `DisplayedFrame` tracker resolves a `ref_frame` id back to its capture timestamp). **Open:** nothing structural; the Apple / Linux adapter leaves have never been through a compiler (no macOS / Linux SDK on this host). |
| **F — audio devices** | ~90%  | The `IAudioSource` / `IAudioSink` seams (F1), the PortAudio-backed device module with the synthetic backend (F2), the **playback progress** tracker (F3 — the sink's `played_samples()` seam feeds the engine's `set_render_delivered()`), the **AEC delay estimator** (F4 — a cross-correlation estimator over the played and captured signals, with a configured-delay override and a headroom), the **libsamplerate resampler** with a pure-C++ linear fallback (F5), and the **system-audio capture + mixer** (F6 — WASAPI loopback on Windows, honest `kErrUnsupported` seams elsewhere, plus a deterministic two-source `AudioMixer` in `kMix` / `kSeparate` modes). **Open:** the AEC's activation on a build with the vendored WebRTC APM. |
| **G — control plane** | ~90%  | The `IControlChannel` seam and the `rd_input` module: the versioned compact binary event codec (G3), the pointer coalescer + rate limiter (G4), the input↔frame binding (G5 — `RefFrameBinder`), the dead-man watchdog and heartbeat (G6), and the allow/deny safety filter (G7). The **control channel** (G1) frames its own messages over the DTLS record layer (a magic byte, a version byte and a LEB128 length, with reassembly and a bounded allocation) and the **control plane on its own transport** (G2) rides a separate `raw-udp-arq` stack with its own congestion-control domain — asking for it on a session that has none is a hard error, not a silent downgrade. The saturated-link measurement for G2's "the control path is not starved" claim **has landed**: `tests/bench/bench_control_saturation.cpp` measures the control path's p99 under a saturating media path, and `tools/benchmark_control_saturation.py` asserts the invariants (`docs/benchmarks/control_saturation_windows_x86_64.json`). **Open:** G1b (the browser-interoperable DataChannel family). |
| **H — multi-stream**  | ~75%  | The additive, stream-id-keyed video stream set (H1), the per-stream codec / sender / receiver / sink instances with independent SSRC and payload type (H2), and the **per-stream bandwidth share** (H4). The legacy single-stream path *is* the stream named "default", so the two paths are byte-for-byte identical. **Open:** H3 (true simulcast — a stream's source state is already separate from its encoding list, so several encodings can later join one stream, but today a stream carries exactly one encoding and the thumbnail case is served by an independent low-resolution capture). |
| **I — signalling**    | ~95%  | The canonical signalling guide (`docs/guides/remote-desktop.md` — the offer / answer exchange, bidirectional ICE trickle, ICE restart, RFC 7635 TURN credentials, the reconnect path, pairing and the control plane), and the reference service under `examples/remote-desktop/` (an asyncio WebSocket server, a client CLI, and a self-running test with 64 checks). **I6 — the session limits are in:** the concurrency cap, the room budget, the session TTL, the idle timeout and the administrative kill switch are implemented in `examples/remote-desktop/signalling_core.py` (`SessionLimits` / `SessionPolicy`), exposed as the `--max-sessions` / `--max-rooms` / `--session-lifetime` / `--idle-timeout` arguments on the signalling server, and covered by unit tests. **Open:** the service issues a TURN credential but no TURN server runs by default. |
| **J — observability** | ~90%  | The per-stage CPU-time instrumentation and the format-normalisation counters (J1 / C3), the **QoE module** (J3 — `rd_qoe`, with freeze count / duration, latency percentiles, a sharpness proxy and a bounded percentile estimator), the **weak-network response-curve benchmark** (J4 — a deterministic 20 → 3 → 1 → 20 Mbps profile with a committed artifact), and the **engine-level QoE wiring** (J3 / J6 — the `plugins::IQoeCollector` seam, the `rd_qoe` adapter behind it, and the engine that pushes the presented frames / the drops / the input events into the collector and publishes `Stats::qoe`; `tests/test_engine_qoe.cpp` pins it end to end, including the input-to-photon measurement over the DTLS app-data seam), and the **capture / encode benchmark** (J5 — a harness that drives a C++ benchmark and evaluates the §B.6 per-stage budget; the committed artifact records NVENC at 3.06 ms/frame vs OpenH264 at 22.08 ms/frame at 1080p, a 7.2× speedup). **Open:** nothing structural; the J4 artifact reports a *model's* numbers rather than a measurement of a real session, and says so. |
| **K — governance**    | ~95%  | ADR-021 / ADR-022 (K1 / K2), the API bookkeeping (K6), the CMake option hygiene (K7), the vendor pinning (K8 / K8b), the CHANGELOG discipline (K10), the `remote-desktop` profile and the v1.2 schema (K3 / K4), the plugin author guide (K5 — `docs/guides/plugin-author-guide.md`), and the README honesty pass (K9 — the codec / device / platform rows now say what actually ships). **Open:** nothing structural. |

| **K — governance**    | ~95%  | ADR-021 / ADR-022 (K1 / K2), the `remote-desktop` profile and the v1.2 schema (K3 / K4), the plugin author guide (K5 — `docs/guides/plugin-author-guide.md`), the API bookkeeping (K6 — the public-header baseline is 186), the CMake option hygiene (K7), the vendor pinning (K8 / K8b), the README feature tables (K9) and the CHANGELOG discipline (K10). **Open:** nothing structural.                                                                                                                                                                                                                                                                                                                                                          |


**The one-line summary:** the *engineering* is done and the *evidence*
is in the tree — the whole suite is green, the per-frame CPU budget is
instrumented and measured, the **capture rate and the zero-copy path are
measured on the real DXGI / WGC backends**, the **capture → encoder seam
is landed and proven end to end through the engine**, and the capture /
encode and weak-network curves are committed artefacts.  What the plan
does **not** yet claim is the product-level sign-off: the platform legs
are validated on their own hardware; the measured curves come from one
machine; and the HEVC software decoder is deliberately absent
(licensing).

### Why this order

- **M1 before everything.** Nothing else can be evaluated on a fake picture.
  The codec layer is the blocker: the pipeline is already wired, but the
  encoder produces synthetic bytes and the decoder produces no pixels.- **M2 before M3.** Audio and control are what make it a *call* rather than
  a one-way stream, and they are independent of the rate controller. They
  also carry the hard engineering (device layers, AEC alignment) that has
  the longest tail.
- **M3 after M2.** The ladder is a *quality* feature; it needs a real
  stream to act on, and its acceptance is a measured curve, not a
  feature list.
- **M4 last.** Multi-stream and screen-content coding multiply the number
  of interacting variables. Landing them on top of a stable M1–M3 is the
  difference between a feature and a rewrite.

### Relationship to the existing plans (no duplicated work)

| This plan | Existing plan | How they compose |
|---|---|---|
| B1 (encoder / decoder split) | video plan C2 / C3 | **Same item, separate landing.** Per Q-9 the split is no longer in M1: the bring-up proves the loop on the combined `IVideoCodec` first, then B1 lands as its own seam refactor. |
| B2 (hardware-first selection) | video plan C12 / C13 / C14 | **Same item.** The registry and the selection policy already exist (`src/plugins/include/nimrtc/plugins/hw_video_backend.hpp`); this plan adds the real backends and the screen-content preference. |
| B12 / B13 / B14 | video plan B5 / B8 / B7 | **Same items.** Landed in v1.2.0 (video plan Track B) — M1 depends on them, M3 hardens B14. |
| D1 (the ladder) | video plan B2 / B3 / B4 | **Same item.** v1.2.0. M3 consumes it and adds the screen-specific entries. |
| E5 (render clock) | video plan R3 | **Same item.** `v1.3-plan.md` Q6 — but see the release-map conflict below. |
| E8 (receiver back-pressure) | video plan R4 | **Same item.** `v1.3-plan.md` Q2 — but see the release-map conflict below. |
| H3 (simulcast) | video plan T4 | Deferred in both; the thumbnail case is the cheap substitute. |

### Release-map conflict: E5 / E8

**Found 2026-11-18.**  Three documents now disagree about when the render clock
and the receiver back-pressure land, and they disagree by two major versions:

| Source | E5 (render clock / R3) | E8 (back-pressure / R4) |
|---|---|---|
| This plan's M-table (below) | **M2 = v1.4.0** | **M3 = v1.5.0** |
| `v1.2-next-plan.md` Track Q | v1.3.0 (Q6) | v1.3.0 (Q2) |
| `v1.3-plan.md` | v1.3.0 (Q6) | v1.3.0 (Q2) |

The v1.3 plan is the one that governs the *next* release, and it treats both
as resilience work: an unbounded receive buffer (R4) makes the 24 h soak
meaningless, and an unreconciled video clock (R3) turns the audio correction
shipped in v1.2.0 into a new skew source.  **This plan's M-table has not been
rewritten**, because moving E5 out of M2 also moves it out of the milestone
whose acceptance test names it (`M2-d — A/V sync`), and that is a decision
about this plan's own scope, not a bookkeeping edit.

**Status: open owner decision.**  Default if unanswered: `v1.3-plan.md` wins
for the *implementation schedule* (E5/E8 are built in v1.3.0 as Q6/Q2), and
this plan's M2/M3 continue to *claim* their acceptance — a milestone may close
on work that shipped earlier.
| — | audio plan WP-1..WP-15 | The audio pipeline lands in v1.2.0. **M2 depends on it** and adds only the device layer (Track F). |
| G2 (control transport) | `transport-strategies.md` | Reuses the existing strategy shape; no new transport. |
| G5 (input ↔ frame binding) | ADR-017 timeline | Exposes existing machinery; no new timeline model. |

## B.2 M1 — "See the real screen" (v1.3.0)

**Status as of this commit (M1-c / M1-d / M1-e / M1-f / M1-g in flight):**

| Step | Items | Status |
|---|---|---|
| **M1-a — Real codec** | B1, B3, B4, B12, B13 | **B12 landed** (the `VideoEncoderParams` parameter set is computed in one place and the encoder is passive). B1 / B3 / B4 are in flight elsewhere (the encoder / decoder split and the `openh264` / `dav1d` software codecs). |
| **M1-b — Capture seam** | A1, A2, A2b, A10, A11 | **Landed** (the seam, the portable layer, the synthetic device, the tick-thread pump and the capture statistics). |
| **M1-c — Platform capture** | A3, A4, A5, A8, A6 | **Landed** for DXGI + WGC (Windows), ScreenCaptureKit (macOS) and the portal + X11 backends (Linux), with the cursor layer installed automatically. **Still open**: the DXGI backend's `GpuBuffer` publication (it still reads back through a staging texture). |
| **M1-d — Hardware encoders** | B2, B5 (encode half), B10, B10a, B15 | **B2, B10, B15 landed** (the backend policy, the zero-copy hand-off, and the codec telemetry).  The DXGI → D3D11 → NVENC path is live on Windows and **proved on an RTX 3060**: the zero-copy test paints a texture on the GPU, encodes it through the public seam and checks the decoded picture, so a silent CPU fallback would fail it. B5's NVENC HEVC and B6's NVENC AV1 are landed; the other backends are not. |
| **M1-e — Scaling / format** | C1, C2, C3, C5 | **C3, C5 landed** (one canonical format, converted once on the platform side, colour-aware end to end). C1 / C2 (the `libyuv` vendor and the scaler) are **not landed** — the engine still has no scaler, which is why a 4K capture cannot yet be scaled to the ladder's resolution. |
| **M1-f — Screen content** | B7, A7 | **A7 landed** (the dirty-rect detector for the backends that do not supply their own). **B7's content-type model landed** (the vocabulary, the profile plumbing and the SDP value); the *encoder-side tuning* (intra block copy, palette mode, the flat-region QP) is **not landed**. |
| **M1-g — Governance** | K1, K2, K6, K7, K8, K8b | **K1, K2 landed** (ADR-021 and ADR-022 accepted). K3 / K4 (the `remote-desktop` profile and schema v1.2) are landed early — they are scheduled for M2 but the remote-desktop scenario needed them to exist. |

**Milestone order inside M1** (dependency-driven):

| Step | Items | Ends when |
|---|---|---|
| **M1-a — Real codec (software in scope)** | B3, B4, B12, B13 (B1 split explicitly out — see Q-9) | A frame encoded by `openh264` survives the full pipeline and comes back as real pixels. The fake stub encoder is no longer the default path. **Decided 2026-11-13:** true software encode/decode (`openh264` / `dav1d`) is in scope for the bring-up — without it the CPU path on hardware-less CI machines can never produce pixels and the loop is unprovable. **Landed 2026-11-14:** `tests/test_engine_video_e2e_loopback.cpp` proves the loop at 1080p — two engines, a real OpenH264 encode, real STAP-A / FU-A packetization, a real RTP round trip, a real decode; the decoded luma matches the source (MAE 1.02, Pearson r 0.998). |
| **M1-b — Capture seam** | A1, A2, A2b, A10, A11 | A third-party capture plug-in can be registered and driven by the engine; the engine pumps frames on the tick thread; the **portable** capture layer is complete and exercised by a synthetic device on every CI leg. |
| **M1-c — Platform capture (Windows first)** | A3, A4, A5, A8, A6 | **Windows first (decided 2026-11-13):** DXGI Desktop Duplication + WGC land first and prove the zero-copy loop; macOS (ScreenCaptureKit) / Linux (Portal + PipeWire / X11) follow as thin adapters over the same portable layer. On each landed platform the engine captures a real screen into a `GpuBuffer`, with the cursor composited where the platform does not do it. |

| **M1-a — Real codec** | B1, B3, B4, B12, B13 | A frame encoded by `openh264` survives the full pipeline and comes back as real pixels. The fake stub encoder is no longer the default path. |
| **M1-b — Capture seam** | A1, A2, A2b, A10, A11 | A third-party capture plug-in can be registered and driven by the engine; the engine pumps frames on the tick thread; the **portable** capture layer is complete and exercised by a synthetic device on every CI leg. || **M1-c — Platform capture** | A3, A4, A5, A8, A6 | On each platform the engine captures a real screen into a `GpuBuffer`, with the cursor composited where the platform does not do it. |
| **M1-d — Hardware encoders** | B2, B5 (encode half), B10, B10a, B15 | On a machine with a GPU the capture surface reaches the encoder without a CPU round-trip; the backend id is in the stats; and the **round-trip test proves the hardware path really encodes a decodable frame** (B10a) rather than only proving the backend was *selected*. |
| **M1-e — Scaling / format** | C1, C2, C3, C5 | A 4K capture is scaled to the ladder's resolution in SIMD time; the format and colour range are consistent end to end. |
| **M1-f — Screen content** | B7, A7 | The negotiated `fmtp` carries the content hint and the encoder changes its tuning accordingly. |
| **M1-g — Governance** | K1, K2, K6, K7, K8, K8b | ADR-021 / ADR-022 accepted; the freeze scan and vendor check are green; each vendored dependency's platform matrix is recorded. |

**M1 exit measurement** (not a feature list — a measurement):

| Metric | Target |
|---|---|
| Capture rate at 1080p | ≥ 30 fps sustained on the CI hardware reference, no frame drops under a static desktop |
| CPU time per frame (capture → encode → packetize) | within §B.6's budget on the hardware path; within 2× of it on the software path |
| End-to-end picture correctness | the displayed picture matches the captured screen within the codec's tolerance (a pixel-diff test on a synthetic pattern) |
| Zero-copy | on the hardware path, the encoder receives the native handle; **zero** CPU readbacks of the captured surface. **Proved on an RTX 3060** by `src/modules/nvcodec/tests/test_nvcodec_zero_copy.cpp`: the texture is painted on the GPU and the *decoded* picture is checked, so a silent CPU fallback would fail the comparison |

### M1 status — measured 2026-11-15

| Metric                         | Status                 | Evidence                                                                                                                                                                                                                                                                                                                                                                                                                             |
| ------------------------------ | ---------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| End-to-end picture correctness | ✅ **met**              | `tests/test_engine_video_e2e_loopback.cpp` — 1080p, two engines, real OpenH264 encode → real STAP-A / FU-A → real RTP round trip → real decode; **MAE 1.02**, **Pearson r 0.998**. The negative control (a flat grey frame must fail both thresholds; the decoded frame must not be byte-identical to the source) is part of the test.                                                                     |
| Capture rate at 1080p          | ✅ **met**              | `docs/benchmarks/capture_encode_windows_x86_64.json` (J5), now with the **real platform backends** measured, not only the portable synthetic device. At 1920×1080 on the CI reference machine: **DXGI Desktop Duplication 64.2 fps** (**31.0 fps / megapixel**) and **WGC 49.8 fps** (**24.0 fps / megapixel**). The portable synthetic device produces **257 fps** (123.9 fps / megapixel), and the full pipeline at 1080p on NVENC runs at **115.9 fps** end to end. The plan's target is ≥ 30 fps sustained — met by DXGI with a 2.1× margin. **How the platform rate is measured:** both backends deliver a frame *only when the desktop changes*, so the benchmark jiggles the mouse pointer during a two-second window and reads the device's own `frames_captured` counter across it; a static desktop yields no frames, which the artifact records as an observation rather than as a zero-fps backend. |
| CPU time per frame             | ✅ **met**              | The J1 instrumentation measures the real chain. At 1080p on NVENC: capture **320 µs**, convert **3 745 µs**, encode **2 998 µs**, packetize **6 µs** — total **7 069 µs** against §B.6's 8 000 µs budget (`"status": "within_budget"`). p95 total is 8 527 µs. On the software path (OpenH264) the total is **27 051 µs** against the 55 000 µs budget. The one stage over budget is `convert` on the software path (4 625 µs vs 2 000 µs) — expected, because the hardware path folds the conversion into the capture path and this machine has no zero-copy capture device. |
| Zero-copy                      | ✅ **met**              | Now measured *on the capture device itself*, which is what the criterion asks for ("the encoder receives the native handle; **zero** CPU readbacks of the captured surface"). The benchmark attaches a GPU consumer exactly as a hardware encoder would and reads the device's own counters: **DXGI 60 GPU frames / 60 zero-copy / 0 bytes copied**, **WGC 61 GPU frames / 61 zero-copy / 0 bytes copied** — `bytes_copied == 0` in both, so the pixels never entered host memory. The NVENC encoder's own zero-copy is proven separately (`src/modules/nvcodec/src/nvenc_encoder.cpp`, `src/modules/nvcodec/tests/test_nvcodec_roundtrip.cpp`). |
| **The seam (capture → encoder)** | ✅ **met**              | **Landed 2026-11-15.** The seam is not "hand the texture across" — it is "**share the device** and hand the texture across".  NVENC registers the DirectX input surface per encode session and the driver accepts the registration **only if the texture was created on the same `ID3D11Device` the session was opened with**; a texture from another device is refused with `NV_ENC_ERR_RESOURCE_REGISTER_FAILED` (status 9).  So the seam is built on a **shared device**: `video_frame::GpuContext` (a portable, refcounted device handle), `plugins::IVideoCapture::gpu_context()` (the producer publishes its device), `VideoCodecConfig::gpu_context` (the consumer adopts it), and `plugins::IVideoCapture::set_gpu_frame_callback()` (the additive delivery seam).  The engine hands the capture's device to the codec **before** the codec is opened, so the encode session lives on the capture's device.  The frames travel through a single-slot **mailbox** (`detail::GpuFrameMailbox`, drop-oldest) so the codec is touched only from the tick thread (RD-6) even though the capture device delivers on its own thread.  `tests/test_engine_capture_zero_copy.cpp` drives the **engine** (not the two modules) and proves the four facts together: the engine wires the callback, the codec receives the *capture's* device, the surface reaches the encoder with `video_capture_bytes_copied == 0` and `video_capture_frames_cpu_staged == 0`, and the codec is called **only** from the tick thread.  The Windows backend's own device publication is asserted against the real DXGI device (and skipped where there is no display).  The **driver-level** half is measured separately by `tests/bench/bench_zc_seam.cpp`: on the reference host NVENC accepts an NV12 surface and a BGRA surface created on the session's own device, and **refuses** one created on a different device (status 9) — which is precisely the constraint the shared-device design exists to satisfy. |

**What M1 still needs** — the gap is now *evidence*, not a pile of work:

1. **The product-level sign-off** — the seam is proven, but a *human*
   run on a real desktop (two native clients, the DXGI surface reaching
   NVENC, the decoded frame landing in the D3D11 renderer, the
   per-frame budget checked on that machine) is still the last mile.
   The seam's *wiring* is proven by `tests/test_engine_capture_zero_copy.cpp`
   and the *driver-level* facts by the NVENC round-trip test and the
   seam probe; what the sign-off adds is the two running together on
   one display.

   > **The sign-off program exists** — `examples/remote-desktop/rd_verify.cpp`
   > drives the *whole* media chain in **one process** on **one real
   > desktop** (the DXGI / WGC capture → the GPU mailbox → the encoder →
   > the RTP packetization → the depacketizer → the decoder → the sink)
   > and prints a table whose most important line is `cpu bytes copied`.
   > The bytes that cross its in-memory wire are the *same* RTP the
   > engine produced, and they enter the receiving engine through the
   > same `feed_media_inbound()` seam a real connection uses, so the
   > demux → parse → depacketize → jitter buffer → decode → render chain
   > is the production one.  `--no-zero-copy` measures the CPU fallback
   > on the same machine, which is the comparison the criterion is about.

   > **What the fallback run proves (measured 2026-11-15, software
   > encoder):** with the codec unable to consume a surface the seam is
   > correctly **not** wired (`seam wired = NO`), the capture device
   > stages to the host instead, and the picture still arrives end to
   > end — `frames pumped = 81`, `frames decoded = 60`,
   > `frames rendered = 60`.  Before the RD-4 fix (2026-11-15) the
   > callback was attached whenever the *device* could deliver surfaces,
   > without asking the codec; because the plug-in contract says the
   > device does **not** keep a CPU copy when the callback is attached,
   > every frame was dropped and the session had **no picture at all**.
   >
   > **The report tells the two apart.**  The measurement window opens
   > when the seam goes live (the first GPU frame is encoded), so the
   > *steady state* is measured on its own and the *startup transient* --
   > the frames the device staged to the host before the codec existed --
   > is reported on its own lines.  A run in which the seam **never**
   > goes live (a software encoder, or a capture device with no GPU
   > support) says so in the heading rather than labelling the whole
   > run "steady state": there was never a steady state to measure.

**Landed 2026-11-15 (the seam's own hardening).**  Four defects the
seam's first cut had, all found by running it on real hardware:

- **The composite codec forwarded the *capability* but not the *call*.**
  `HwCompositeCodec::supports_zero_copy_encode()` answered `true` (it
  forwards that to the encoder), but the composite did **not** override
  `encode_zero_copy()`, so it inherited the interface's default
  `kErrUnsupported`.  That is the worst of both worlds: the engine
  believed the seam was live, wired the capture callback, and was told
  "unsupported" for every frame -- and because the capture device keeps
  no CPU mirror once the callback is attached, every frame was lost.
  The composite now forwards `encode_zero_copy()` to the encoder and
  `decode_zero_copy()` to the decoder, exactly the way it already
  forwards `encode()` and `decode()`.
- **The device-local copy was *recorded*, not *executed*.**  The
  `CopySubresourceRegion` sits in the context's command buffer until
  the GPU runs it, and two consumers need the copy to have **happened**:
  DXGI, which is not allowed to recycle a texture whose copy is still
  in flight, and the hardware encoder, which registers the destination
  as its input surface and waits for the writes to it.  Neither can see
  the other's work on its own.  `wcap::copy_texture_on_device()` now
  **flushes** the immediate context after recording the copy, so the
  command is submitted to the GPU queue before the destination texture is
  handed to the encoder.  A flush is a GPU-side submit -- the pixels never
  enter host memory, so `bytes_copied` stays at zero.
- **The shared D3D11 device was used from two threads without protection.**
  The capture device copies the desktop into the device on **its own
  thread**, and a hardware encoder that registers the copied surface as
  its input uses the **same** device on the encoder's thread (the driver
  inserts its own GPU work on the device's immediate context to read the
  registered surface).  A D3D11 *immediate* context is not thread-safe:
  two threads using it concurrently is undefined behaviour, and on the
  reference host it showed up as a hard deadlock inside
  `nvEncEncodePicture` -- the driver waited for its own work while the
  capture thread was in the middle of the device copy.
  `D3D11State::create_on()` now queries `ID3D11Multithread` and enables
  `SetMultithreadProtected(TRUE)`, which is the documented answer for
  exactly this situation (a device used from more than one thread).
  With that in place the capture thread no longer needs an artificial
  wait before handing the surface over -- the device's own command queue
  orders the copy before the encoder's work.
- **The frames that predate the seam are discarded.**  The capture
  device is opened before the codec exists (the codec has to adopt the
  capture's device), so the frames produced in that window went through
  the CPU staging path.  They are stale -- the mailbox delivers the
  current picture within one capture interval -- so
  `NimRTCEngine::drain_stale_cpu_frames()` drops them once the seam is
  wired, keeping them out of the encoder.  It does not rewrite the
  device's own `bytes_copied` accounting (those bytes really were
  copied), which is why the verification program reports the startup
  transient separately from the steady state.
2. **The platform legs** — macOS (ScreenCaptureKit) and Linux
   (PipeWire / X11) are implemented but only validated on their own CI
   legs, on their own hardware.
3. **The HEVC software decoder** — deliberately absent, because x265
   is GPL-2.0 and RD-2 excludes it. The HEVC decode path is the
   hardware one; AV1 and H.264 both have real software decoders
   (`dav1d`, `openh264`).


**The software decoders, precisely.** Two of the three screen-content
codecs have a *real* software decoder; one does not, on purpose.

| Codec | Software decoder | State |
| ----- | ---------------- | ----- |
| **H.264** | `openh264` (vendored, BSD-2-Clause) | ✅ real encode + decode; `src/modules/h264/tests/test_openh264_software.cpp` and the 1080p loopback |
| **AV1** | `dav1d` (vendored, BSD-2-Clause + AOM patent) | ✅ real decode; `src/modules/av1/tests/test_dav1d_software.cpp`. The *encoder* is SVT-AV1 (screen-content mode + intra block copy), default OFF (`NIMRTC_VENDORED_SVT_AV1=OFF`) |
| **HEVC** | none | ❌ **by policy, not by omission.** x265 is GPL-2.0 and the project's RD-2 licensing filter excludes it, so NimRTC ships the HEVC *bitstream parser* and the hardware backends (NVENC / NVDEC / VideoToolbox / VA-API / QSV / AMF) but no CPU decoder. The `h265::StubDecoder` is a shape-reporting seam, not a decoder |

So the screen-content claim of M4 rests on the **hardware** HEVC path
(and on the real AV1 decode path), not on a software HEVC fallback.

**Landed since the last revision of this section:** **B1** (the
`IVideoEncoder` / `IVideoDecoder` split, with their factories), **B2**
(the `auto` / `hardware` / `software` backend preference, reported in
`Stats::video_codec_backend_preference`), **C3** (the format
normalisation — `format_conversions` and `format_copies` are now in the
benchmark output), **D1–D4** (the `video_bitrate_control` module: the
ladder, the screen rungs, the keyframe-cost budget, and the controller's
target reaching the encoder's `VideoEncoderParams`), **B9** (the
dirty-rect incremental encoder) and **B14** (the keyframe-storm limiter).

**Landed 2026-11-15** — **B9** and **B14** are now wired *into the engine*
rather than only existing as module seams: the engine feeds the dirty
rectangles to the incremental encoder and sends the RTCP region-refresh
message, and the keyframe limiter's counters are exposed in `Stats` with the
latency-triggered request retried. **M1's capture measurement** moved from
the portable synthetic device to the **real platform backends** — the
benchmark now opens DXGI and WGC and reports their rate and their
zero-copy counters. **I6** (the session limits) landed in the signalling
example. The **`WindowsCursor` crash** was fixed — `GetDIBits` was called
with a null `BITMAPINFO` and then with a standard `BITMAPINFO` whose
one-entry palette the 1-bpp mask overran; it now passes a struct with the
two-entry palette GDI expects and reads the mask in one top-down call.

## B.3 M2 — "Talk and control" (v1.4.0)

| Step | Items | Ends when |
|---|---|---|
| **M2-a — Audio devices** | F1, F2, F3 | A real microphone feeds the engine and a real speaker plays the peer's voice; the playback position reaches the 3A. The device layer is **PortAudio**-backed, so one implementation covers Windows / macOS / Linux (RD-10). |
| **M2-b — AEC reality** | F4, F5 | The loop delay is measured and configured; the residual echo is materially lower with 3A on than off; the 44.1 kHz device question is answered by the `libsamplerate` resampler (cross-platform, maintained). |
| **M2-c — Rendering (native per platform)** | E1, E2, E3, E4, E7 | A decoded frame reaches the screen at the source cadence on every platform, via the GPU path where available. **Decided 2026-11-13:** ship native renderers (D3D11 swap-chain / Metal / Wayland-DMABUF + X11 fallback) paired with capture; no SDL-umbrella step; `render(const GpuBuffer&)` (E1) lands with them so the HW decode path never round-trips through the CPU. |
| **M2-d — A/V sync** | E5 | A synthetic skew produces a documented, tested correction. |
| **M2-e — Control transport** | G1, G2 (and G1b if browser interop is in scope) | The control path is on its own stack with its own budget; a NimRTC↔NimRTC control channel works over the DTLS app-data seam. |
| **M2-f — Input codec** | G3, G4, G5, G7 | Every input event round-trips; pointer moves are coalesced; keys are lossless; the input carries the `ref_frame` id. |
| **M2-g — Session** | I1, I2, I3, I4, I5, I6 | The example service pairs two devices and issues short-TTL TURN credentials; a network change recovers the session. |
| **M2-h — Camera & ROI** | A9, C4, E6 | The camera stream reaches the peer; the ROI follows the region of interest; the cursor echo is switchable. |

**M2 exit measurement:**

| Metric | Target |
|---|---|
| Audio round-trip latency (mouth → ear) | ≤ 150 ms on the loopback reference, ≤ 300 ms over the simulated WAN |
| Residual echo with 3A on | materially below the 3A-off baseline in the echo test (the artifact is committed) |
| Input → displayed-frame latency (local) | ≤ 50 ms p50 |
| Control path p99 under a saturated video path | within the profile's declared `max_p99_ms` |
| Input-event loss | zero for key events; pointer moves are coalesced by design |

## B.4 M3 — "Survive the network" (v1.5.0)

| Step | Items | Ends when |
|---|---|---|
| **M3-a — Encoder follows the network** | D4 | The *encoder's* bitrate (not just the pacer rate) tracks the estimate. This is the item that is missing today and that makes every other adaptation claim false. |
| **M3-b — Screen-aware ladder** | D1, D2, D3 | The ladder respects the resolution floor and budgets for the IDR cost of a resolution change. |
| **M3-c — Recovery** | B9, B14, E8, video plan T1 / T2 | A lost packet is recovered through RTX; a keyframe-request storm is rate-limited; the receiver's memory stays bounded. |
| **M3-d — Measurement** | J1, J2, J3, J4 | The response-curve artifact exists and shows the closed loop beating a fixed-bitrate baseline (the video plan's O5 requirement). |

**M3 exit measurement:**

| Metric | Target |
|---|---|
| Delivered fps under a 500 kbps / 3 % loss link | the ladder settles at a stable level; no oscillation (level-change rate bounded) |
| Freeze count vs. the fixed-bitrate baseline | lower, with the comparison artifact committed |
| End-to-end latency under the same impairment | does not grow without bound; the jitter buffer's contribution is reported |
| Resolution floor | the screen profile's floor is never crossed |

## B.5 M4 — "Multi-stream and screen-content quality" (v1.6.0)

| Step | Items | Ends when |
|---|---|---|
| **M4-a — Multi-stream** | H1, H2, H4 | Two streams flow concurrently with independent codecs, SSRCs and stats; the single-stream API still works. |
| **M4-b — Screen-content codecs** | B5, B5a, B6, B8, B11 | Where the silicon supports it, the session negotiates HEVC / AV1 for the screen; the preference is configuration; the software AV1 path is available behind an option. |
| **M4-c — Incremental** | B9 (dirty-rect) | A static desktop produces near-zero outbound bytes between changes. |
| **M4-d — Proof** | J5, J6 | The hardware-vs-software encode cost artifact and the input-to-photon number are committed. |

**M4 exit measurement:**

| Metric | Target |
|---|---|
| Concurrent screen + camera | both streams at their configured quality, each with its own ladder level |
| Screen bitrate at the same perceived sharpness | materially lower than the camera-tuned encode of the same content (the screen-content claim, measured) |
| Static-desktop outbound bitrate | ≈ 0 between changes |
| Input-to-photon latency | measured and reported, with the decomposition |

---

## B.6 Performance budgets (RD-8)

These are **budgets**, not claims — the measurement is a milestone exit
criterion. Reference machine for the CI legs: 4-core x86-64 @ 3 GHz,
1080p30, 8 GB RAM. "HW path" = the platform's own capture + encode pair.

| Stage | HW path budget | Software path budget | Notes |
|---|---|---|---|
| Screen capture (per frame, 1080p) | ≤ 1.5 ms | ≤ 4 ms | HW = DXGI / ScreenCaptureKit / PipeWire; software = X11 `XGetImage` + a CPU copy |
| Format conversion (BGRA/NV12 → I420) | 0 (folded into the capture path) | ≤ 2 ms | libyuv `ARGBToI420` is SIMD; the cost is the copy, not the maths |
| Scale (1080p → ladder level) | ≤ 1.5 ms | ≤ 1.5 ms | libyuv `I420Scale`; bilinear in the encode path, box in the display path |
| Encode (1080p, 4 Mbps, H.264) | ≤ 4 ms | ≤ 45 ms | HW = NVENC / VA-API / QSV / VideoToolbox; software = OpenH264 at a realtime preset |
| Packetize (FU-A, ~1300 B MTU) | ≤ 0.5 ms | ≤ 0.5 ms | The existing `video_pipeline` path; this is the budget that keeps the encoder thread short |
| Total send-side CPU per frame | **≤ 8 ms** | **≤ 55 ms at 1080p** | See the software-path rule below |
| Decode (1080p) | ≤ 4 ms | ≤ 12 ms | HW = DXVA / NVDEC / VideoToolbox / MediaCodec; software = `openh264` / `dav1d` |
| Render / present | ≤ 1 ms (GPU) | ≤ 2 ms | The present call must not block the tick thread |
| Audio capture + 3A (10 ms frame) | ≤ 1.5 ms | ≤ 1.5 ms | The APM's cost is fixed; the device layer's cost is the copy |
| Audio playback | ≤ 0.5 ms | ≤ 0.5 ms | Ring-buffer write |
| Resample (44.1 k → 48 k, 10 ms stereo) | ≤ 0.3 ms | ≤ 0.3 ms | `libsamplerate`; the cost is negligible next to the 3A, which is why F5 is a *quality* item, not a performance one |


**Measured against the table above (2026-11-14).** The J5 benchmark
(`tools/benchmark_capture_encode.py` → `docs/benchmarks/capture_encode_windows_x86_64.json`)
reports the 1080p hardware path at **capture 320 µs / convert 3 745 µs /
encode 2 998 µs / packetize 6 µs — total 7 069 µs**, against the
**≤ 8 ms** HW-path total budget; the tool's own verdict is
`"status": "within_budget"`. The software path measures **27 051 µs**
total against the ≤ 55 ms budget, with the encode itself at 22 078 µs —
comfortably under the 45 ms the rule above assumes. The one stage over
budget is `convert` on the software path (4 625 µs vs 2 000 µs): the HW
budget for `convert` is zero because the conversion is folded into the
capture path, and this machine has no zero-copy capture device, so the
cost is real and is **reported** rather than judged (the budget rules
below).
**The software-path rule (important — do not skip this).** At 30 fps a
single core offers **33 ms** per frame. The software encode alone costs
~45 ms at 1080p, so **a machine with no hardware encoder cannot run
1080p30 on one core** — and the plan does not pretend otherwise. The
consequences are baked into the design rather than discovered later:

1. The software path's *sustainable* operating point is **720p30** (≈ 12 ms
   encode, ≈ 20 ms total — comfortably inside one core). The budget column
   above is therefore split: the **≤ 55 ms** figure is the 1080p *single
   frame* cost, which is affordable only with frame-skipping across a
   2-core budget.
2. The **ladder's lowest rung for a hardware-less machine is 720p**, and the
   profile states it. A hardware-less client is told up front, not after
   the picture stutters.
3. The **frame-skip** mechanism (the video plan's P3) is what absorbs the
   overrun: the encoder drops frames rather than the network, and the
   dropped-frame count is reported.
4. This is the strongest argument for RD-1's hardware-first default: the
   software path is a **fallback that changes the resolution**, not an
   equal-quality alternative.

**Budget rules:**

1. The **encode + packetize** pair must fit in the codec's frame budget with
   headroom for the pacer; if it does not, the encoder is asked to skip
   frames (the video plan's P3), not the network to drop them.
2. A stage that exceeds its budget is **reported** in the stats; the
   pipeline does not silently get slower.
3. The tick thread must never block on a device call — device I/O happens
   on the capture thread, and the engine's tick thread only ever *pops* a
   ready frame (RD-6).

---

## B.7 Verification matrix

| Level | What it covers | Where |
|---|---|---|
| Module unit tests | every new module's own logic (queue overflow, ladder transitions, codec round-trip, event codec, device abstraction) | `src/modules/<name>/tests/` |
| Pipeline integration tests | capture → encode → RTP → JB → decode → render, in-process, with synthetic sources | `tests/` |
| Engine loopback tests | two engines, one session, real media, asserted on the stats | `tests/` |
| Weak-network / quality | the response curve under netem | `tools/benchmark_weaknet.py` |
| Interop | a browser peer for the media path; the standard DataChannel path (G1b) only if that item is in scope | `interop/` + `tests/chrome_interop_harness/` |
| CI legs | Windows MSVC, Linux x86_64, Linux aarch64, macOS arm64 — build + unit tests green | `.github/workflows/ci.yml` |
| **Cross-platform matrix check** (RD-10 / K8b) | every vendored dependency's **platform matrix** is recorded and each default-ON dependency is actually built on every leg it claims; a dependency that only builds on one platform is option-gated and its `NOTICE` entry says so | `tools/check_vendor.py` (extended) + CI |
| **Same-result check** (RD-10) | the portable layer produces **the same result** on every leg: the same synthetic capture device, the same scale/colour output, the same codec round trip. A platform backend may differ only in *how* it acquires the pixels, never in what the pipeline does with them. | `src/modules/video_capture/tests/` + `src/modules/video_frame/tests/` — one test body, run on every leg |
| Hardware leg                                  | NVENC / QSV / AMF / VA-API / VideoToolbox / MediaCodec encode and decode, on a machine that has them. This leg runs the **B10a round-trip test** (encode one frame → assert a non-empty parameter-set-carrying bitstream → decode back → compare pixels): `src/modules/nvcodec/tests/test_nvcodec_roundtrip.cpp`. **Not** in the standard CI matrix (the legs do not all have the hardware); reported honestly per the video plan's O-6.                                                          | a dedicated job or a documented manual run                                                              |
| Budget check                                  | the §B.6 table measured, as a committed artifact                                                                                                                                                                                                                                                                                                                                                                                                                                      | `tools/benchmark_capture_encode.py` → `docs/benchmarks/capture_encode_windows_x86_64.json` (J5)           |

| Hardware leg | NVENC / QSV / AMF / VA-API / VideoToolbox / MediaCodec encode and decode, on a machine that has them. This leg runs the **B10a round-trip test** (encode one frame → assert a non-empty parameter-set-carrying bitstream → decode back → compare pixels), which has landed as `src/modules/nvcodec/tests/test_nvcodec_roundtrip.cpp` and `src/modules/nvcodec/tests/test_nvcodec_zero_copy.cpp` (the existing `test_hw_backends.cpp` only exercises selection logic). **Not** in the standard CI matrix (the legs do not all have the hardware); reported honestly per the video plan's O-6. | a dedicated job or a documented manual run |
| Budget check | the §B.6 table measured, as a committed artifact | `tools/benchmark_capture_encode.py` (new, Track J5) |
| Freeze / vendor checks | `scripts/api_freeze_scan.js`, `tools/check_vendor.py`, `tools/check_prerequisites.py` | CI |

---

## B.8 Risks and the pre-agreed response

| Risk | Impact | Response |
|---|---|---|
| **R-1** The real codecs (OpenH264 / dav1d) are slower or heavier than expected, and the software path misses its budget. | High | The hardware path is the default (RD-1), so the software path is the *fallback* for machines without a GPU. The budget table measures both; if the software path misses, the ladder's lowest level drops (M3) rather than the frame rate. |
| **R-2** A capture API is unavailable or restricted on a platform (Wayland's portal, macOS permissions, Windows secure desktop). | High | The capture seam reports the restriction as a distinct error code, the profile names the fallback backend, and the README states the platform limitation (RD-9 / K9 honesty rule). It is not silently degraded to "black frames". |
| **R-3** Multi-stream (H1) turns out to be an engine-wide refactor with a large blast radius. | High | H1 is confined to M4 — after M1–M3 are stable. The additive public API (`send_video(stream_id, …)`) keeps the single-stream call sites working, so the refactor is incremental and revertible. |
| **R-3b** G1b (RFC 8841 DTLS-SCTP association) turns out to be larger than estimated and blocks M2. | High | G1b is explicitly optional and isolated: the interim control channel (G1) needs no transport work, and the control plane (G2) rides the existing control stack. Descoping G1b changes the product's *browser* interop, not its function. The plan's exit criteria do not mention it. |
| **R-4** The screen-content coding claims do not hold against the camera-tuned baseline. | Medium | B7's acceptance is a **measured** bytes-per-frame comparison, not a claim. If the measurement does not show a material difference, the feature is reported honestly as "not a win on this hardware" rather than shipped as a headline. |
| **R-5** The AEC reference path regresses when a real speaker is used (the v1.1 fix was validated against synthetic signals). | Medium | F3 / F4 are explicitly part of M2's exit measurement (an echo test with a real output device), not a unit test. |
| **R-6** Bundling codecs breaks the distribution model (L5, the NOTICE file, the release bundle). | Medium | K1 / K8 handle it: pinned submodules, `vendor.json`, `NOTICE` updated, `check_vendor.py` in CI, and the release bundle's licence manifest lists every vendored codec. The `NIMRTC_VENDORED_*` options let a distributor strip the optional ones. |
| **R-7** The signalling example is mistaken for a production server. | Medium | RD-7 and the example's README state plainly that it is a reference implementation, and `docs/guides/remote-desktop.md` documents how to replace it. |
| **R-8** The public API surface grows past the freeze scan's tolerance in one release. | Medium | K6 makes the header-count update part of the same commit as the new headers, so the scan never sees an unclassified symbol. |
| **R-9** The plan duplicates work already scheduled in the video / audio plans and the two drift. | Medium | §B.1's "relationship to the existing plans" table names every shared item and states which plan owns it. Any new overlap is an ADR amendment, not an implicit divergence. |
| **R-10** The remote-desktop product's needs pull the engine towards a product-specific shape (a "remote desktop mode" flag inside the engine). | High | The product shape lives in `profiles/`, `examples/` and the plug-in seams. The engine gains **configuration**, not modes. A profile that needs a capability the engine lacks is answered with a new plug-in, not a branch in `src/engine/`. |
| **R-11** A vendored dependency turns out not to build on one of the CI legs (a common failure with `svt-av1`, which needs NASM on Windows). | Medium | K8b makes the platform matrix an explicit, checked property: a dependency that cannot build everywhere is behind an option that defaults OFF where it does not build. The build never breaks because of an optional dependency. |
| **R-12** RD-10 is read as "never write platform code" and the plan under-delivers on the cells where no cross-platform library exists. | Medium | The rule is stated with its **two documented exceptions** (§0 "What RD-10 could not cover") — hardware codecs and screen capture — so the boundary is explicit rather than argued case by case. A new platform-specific implementation outside those two cells needs an ADR amendment. |

---

## B.9 Definition of done (per milestone)

A milestone is done when **all** of the following hold:

1. Every item's acceptance criterion is backed by a named automated test, and that test is green on the CI legs that apply.
2. The milestone's **exit measurement** table is filled in with real numbers and the artifact is committed.
3. The public API additions carry stability markers; the freeze scan and the header-count test are green.
4. `CHANGELOG.md` has an entry for every new public symbol and every behaviour change.
5. `README.md` / `README.zh.md` / `docs/zh/architecture.md` describe what actually shipped — no row over-claims.
6. `NOTICE` lists every new vendored dependency, and `tools/check_vendor.py` is green.
7. No new global mutable state outside `nimrtc::core::`; no concrete module header in the engine's public API.

---

## B.10 Open items — status

| # | Question | Status |
|---|---|---|
| **Q-1** | Is a resampler in scope, or does the host convert? (F5) | **Decided: a resampler is in scope.** A 44.1 kHz capture device is the common case, and "the host must convert" pushes the problem to every consumer. The implementation is `libsamplerate` (BSD-2-Clause, cross-platform, maintained); the engine keeps the DEC-3 contract (no implicit rate change — the resampler is explicit and visible in the stats). |
| **Q-1b** | What is the software path's sustainable resolution? | **Decided: 720p30** (§B.6's software-path rule). The 1080p software encode costs ~45 ms/frame against a 33 ms budget at 30 fps, so a hardware-less machine runs 720p and is told so. The ladder's lowest rung for such a machine is 720p, and the frame-skip mechanism absorbs the residual overrun. |
| **Q-2** | Is the browser-interoperable DataChannel (RFC 8841) in scope, or is the product NimRTC-only? | **Default: the product is NimRTC-only for v1.4.0.** The interim control channel (G1, DTLS app-data) covers the product. G1b is written as a separate, explicitly-costed item so it can be descoped without disturbing the rest of the plan — it is the only item in the plan that would require transport-layer work of that size. |
| **Q-3** | Does the screen profile use `smoothness` or `quality` ladder mode? | **Default: `smoothness` for the screen stream** (a late-but-fresh frame is worth more than a sharp-but-stale one when the operator is dragging a window), configurable per stream. The floor in D2 is what protects legibility. |
| **Q-4** | Which screen-content codec is the default when the peer supports several? | **AV1 > HEVC > H.264**, configurable (B8). The default prefers AV1 because its screen tools (intra block copy, palette) are the strongest, and because Chrome supports AV1 — the interop case matters for a browser peer. |
| **Q-5** | Is the reference signalling service in `examples/` acceptable to ship in the release bundle? | **Decided: yes, as a clearly-labelled reference implementation** (RD-7). It is small and it is the thing that makes the product reproducible for a reader. |
| **Q-6** | Does M4's multi-stream require a public API change that breaks v1.x consumers? | **No.** The API change is additive: `send_video(stream_id, frame)` is a new overload; the existing single-stream entry point keeps its exact signature and semantics (ADR-015 Decision 2 — additive changes are a MINOR bump). |
| **Q-7** | Should the platform-specific capture backends be replaced by GStreamer or a Rust capture library? | **Decided: no.** GStreamer is LGPL (RD-2 excludes it) and a Rust library would add a Rust toolchain to a C++20 engine while still not closing the Wayland cell. The plan writes the three platform backends (A3/A4/A5) but keeps them **thin adapters** over a portable capture layer (A2b) — the portable part is where the engineering goes. |
| **Q-8** | What is the cross-platform rule for a vendored dependency that does not build everywhere? | **Decided (K8b):** a default-ON dependency must build on every CI leg it claims; otherwise it is behind a `NIMRTC_VENDORED_*` option that defaults OFF where it does not build, and its `NOTICE` entry states the platform matrix. No exception is granted by default — an exception needs an ADR amendment. |
| **Q-9** | Is the `IVideoEncoder` / `IVideoDecoder` split (B1) part of the video bring-up (capture → codec → display), or a separate seam refactor? | **Decided 2026-11-13: separate item.** The bring-up keeps the combined `IVideoCodec` and proves the working loop first; the B1 split lands afterwards as its own seam refactor (same item, moved out of M1 — see M1-a). |
| **Q-10** | Are dirty-rect incremental encode (B9) and the render clock (E5) part of the video bring-up, or follow-ups? | **Decided 2026-11-13: follow-ups.** They stay at their milestone homes (B9 → M3, E5 → M2 / M3 hardening); the first demonstrable loop is synthetic capture → HW encode → HW decode → native present, and B9 / E5 land after the Windows zero-copy loop is proven. |

---

## Appendix — Item index

| Track | Items | Milestone |
|---|---|---|
| A — Capture | A1, A2, A2b, A3, A4, A5, A6, A7, A8, A9, A10, A11 | M1 (A1–A8, A10, A11), M2 (A9) |
| B — Codec | B1, B2, B3, B4, B5, B5a, B6, B7, B8, B9, B10, B10a, B11, B12, B13, B14, B15 | M1 (B2–B4, B7, B10, B10a, B12, B13, B15), M3 (B9, B14), M4 (B5, B5a, B6, B8, B11); B1 separate per Q-9 |
| C — Pixel | C1, C2, C3, C4, C5 | M1 (C1–C3, C5), M2 (C4) |
| D — Rate control | D1, D2, D3, D4, D5 | M3 (D1–D4), M2 (D5) |
| E — Rendering | E1, E2, E3, E4, E5, E6, E7, E8, E9 | M2 (E1–E7, E9), M3 (E8) |
| F — Audio devices | F1, F2, F3, F4, F5, F6 | M2 |
| G — Control | G1, G1b, G2, G3, G4, G5, G6, G7 | M2 |
| H — Multi-stream | H1, H2, H3, H4 | M4 (H3 is the thumbnail case, satisfied by H1/H2) |
| I — Session | I1, I2, I3, I4, I5, I6 | M2 |
| J — Observability | J1, J2, J3, J4, J5, J6 | M3 (J1–J4), M4 (J5, J6) |
| K — Governance | K1, K2, K3, K4, K5, K6, K7, K8, K8b, K9, K10 | M1 (K1, K2, K6, K7, K8, K8b), M2 (K3, K4, K9, K10), M5 (K5) |
| X — Deferred | X-1 .. X-8 + X-4b | — |

**Count:** 89 in-scope items (A 12 + B 17 + C 5 + D 5 + E 9 + F 6 + G 8 + H 4 + I 6 + J 6 + K 11) + 9 deferred.
