# Enforce C++20 before project() so all targets inherit it.
# Rationale: std::span (core/bytes.hpp) is used pervasively for media buffer
# views and requires C++20.
#
# PLATFORM NOTE (0.9.0-rc1): this RC has ONLY been built + tested on
# Windows 10 / MSVC 19.30+. The compiler list below documents *intended*
# future support, NOT verified support for this release. See CHANGELOG.md
# "Platform support notice" before reporting build failures on other
# compilers — they are expected and out of scope for this RC.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
cmake_minimum_required(VERSION 3.20)

project(nimrtc
    VERSION 1.4.3
    DESCRIPTION "Native C++ WebRTC engine focused on AI Agent and embedded scenarios"
    LANGUAGES CXX C)

# ---------------------------------------------------------------------------
# Objective-C++ (macOS only)
#
# The macOS ScreenCaptureKit capture backend (remote-desktop plan A4) is
# written in Objective-C++: ScreenCaptureKit is an Objective-C framework
# and its `SCStream` delivers IOSurface-backed `CVPixelBuffer`s.  The
# language is enabled only on macOS — `enable_language(OBJCXX)` fails on
# a host with no Objective-C toolchain, and the rest of the tree is
# plain C++20.
#
# The backend's *portable* half lives in a plain `.cpp` translation unit
# on every other platform, so the module still builds everywhere.
# ---------------------------------------------------------------------------
if(APPLE)
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 20)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
endif()

# -----------------------------------------------------------------------------
# Build options
# -----------------------------------------------------------------------------
# Declared BEFORE any include() so cache vars exist when helpers test them.
option(NIMRTC_BUILD_TESTS      "Build unit tests"                  ON)
# wasm32 smoke: tests/wasm/ links the engine and runs under Node.  It needs
# Emscripten, so the `wasm` preset turns it on and a native build ignores it.
option(NIMRTC_BUILD_WASM_SMOKE "Build the wasm32 runtime smoke (Emscripten only)" OFF)
# wasm32 unit tests: the pure-logic module suites (sdp / rtp / jb / bwe) built
# against the wasm targets and run under Node.  Emscripten only; the `wasm`
# preset turns it on.
option(NIMRTC_BUILD_WASM_TESTS "Build and run the wasm32 unit tests (Emscripten only)" OFF)
# wasm32 coverage: instrument the wasm unit tests with LLVM source-based
# coverage.  The profile is written into the host build tree through a
# NodeFS mount (see tests/wasm/coverage_pre.js); tools/wasm_coverage.ps1/.sh
# merge it and render an lcov report with the emsdk's llvm tools.
option(NIMRTC_WASM_COVERAGE "Instrument the wasm32 unit tests for coverage (Emscripten only)" OFF)
option(NIMRTC_BUILD_EXAMPLES   "Build examples"                    OFF)
option(NIMRTC_BUILD_DOCS       "Build API documentation (Doxygen)" OFF)
option(NIMRTC_BUILD_BRIDGE_TESTS
       "Build Chrome↔NimRTC interop bridge (tests/wolfssl_dtls/bridge/)"
       OFF)
option(NIMRTC_VENDORED         "Use vendored third-party libraries" ON)
# Remote-desktop plan Track F (F5) — libsamplerate (BSD-2-Clause) provides
# the audio sample-rate conversion behind audio_device::Resampler.  Turning
# it OFF selects the pure-C++ linear-interpolation fallback; no system
# samplerate is ever linked (AGENTS.md L5).
option(NIMRTC_VENDORED_LIBSAMPLERATE
       "Use vendored libsamplerate for audio resampling" ON)
option(NIMRTC_ASAN             "Enable AddressSanitizer"           OFF)
option(NIMRTC_UBSAN            "Enable UndefinedBehaviorSanitizer" OFF)
option(NIMRTC_TSAN             "Enable ThreadSanitizer"            OFF)
option(NIMRTC_WARNINGS_AS_ERRORS "Treat warnings as errors"        ON)
option(NIMRTC_INSTALL          "Enable install() rules (Track D packaging)" OFF)
option(NIMRTC_FUZZING          "Build the libFuzzer harnesses (Clang only; the corpus replay driver always builds)" OFF)

# -----------------------------------------------------------------------------
# HW codec plugin switches (default OFF — opt-in per host platform)
# -----------------------------------------------------------------------------
# When a flag is ON, NimRTC builds the corresponding plugin object file and
# wires it into the `nimrtc_h264` library's HW backend table.  When OFF,
# the backend entry is still registered (so the selector compiles cleanly)
# but its `available()` always returns false and `create()` falls back to
# the stub codec.
#
# Per-platform availability (compile-time):
#   - NVENC        : Windows + Linux (NVIDIA drivers) — encoder only
#   - AMF          : Windows (AMD drivers)
#   - QSV/libvpl   : Windows + Linux (Intel GPU + driver)
#   - DXVA         : Windows only
#   - VA-API       : Linux only
#   - NVDEC        : Windows + Linux (NVIDIA drivers) — decoder, backed by
#                    the vendored MIT-licensed nv-codec-headers.  It talks
#                    to nvcuvid.dll / nvcuda.dll at runtime, so no NVIDIA
#                    binary is linked.  See
#                    src/modules/h264/src/nvdec_decoder.cpp.
#   - VideoToolbox : macOS only — NOT implemented (same shape as NVDEC was)
#   - MediaCodec   : Android only — NOT implemented (same shape as NVDEC was)
#
# Each switch is a *runtime* decision (you can flip it on/off without
# touching CMake) — see HW codec plugin docs.  The CMake flag controls
# whether the SDK is even *attempted* to be located on the build host.
# -----------------------------------------------------------------------------
option(NIMRTC_PLUGINS_NVENC  "Build NVIDIA NVENC H.264 encoder"                                    OFF)
option(NIMRTC_PLUGINS_AMF    "Build AMD AMF H.264 encoder"                                          OFF)
option(NIMRTC_PLUGINS_QSV    "Build Intel Quick Sync (libvpl/MediaSDK) H.264 encoder"               OFF)
option(NIMRTC_PLUGINS_DXVA   "Build Microsoft DXVA H.264 decoder"                                   OFF)
option(NIMRTC_PLUGINS_VAAPI  "Build VA-API H.264 encoder (Linux Intel/AMD)"                          OFF)
option(NIMRTC_PLUGINS_NVDEC  "Build NVIDIA NVDEC H.264 decoder"                                     OFF)
option(NIMRTC_PLUGINS_OPENH264 "Build OpenH264 software H.264 encoder + decoder"                     OFF)
option(NIMRTC_PLUGINS_DAV1D    "Build dav1d software AV1 decoder"                                    OFF)

# Helper that prints a one-liner summary at the end of CMake configure.
set(_nimrtc_hw_summary "")
foreach(_hw NVENC AMF QSV DXVA VAAPI NVDEC OPENH264 DAV1D)
    if(NIMRTC_PLUGINS_${_hw})
        set(_nimrtc_hw_summary "${_nimrtc_hw_summary} ${_hw}")
    endif()
endforeach()
if(_nimrtc_hw_summary STREQUAL "")
    set(_nimrtc_hw_summary "(none)")
endif()
message(STATUS "  HW plugins enabled:${_nimrtc_hw_summary}")

# -----------------------------------------------------------------------------
# Module switches
# -----------------------------------------------------------------------------
# One option per concrete module under src/modules/. Flip a flag to OFF to
# skip that module's subdirectory entirely. These are declared at the TOP
# LEVEL (rather than inside src/modules/CMakeLists.txt) because
# src/core/CMakeLists.txt runs first in dependency order and reads them to
# mirror NIMRTC_HAS_* defines into pal_default_registrars.cpp — declaring
# them here keeps the cache variables initialized before anyone reads them.
# Defaults are intentionally grouped (audio / video) so the suite each
# module belongs to is obvious at a glance.

# Audio / RTP / signalling
option(NIMRTC_MODULE_RTP  "Build RTP module"                         ON)
option(NIMRTC_MODULE_SDP  "Build SDP module"                         ON)
option(NIMRTC_MODULE_JB   "Build jitter buffer module"               ON)
option(NIMRTC_MODULE_JB_STRATEGY "Build shared adaptive jitter-buffer strategy module" ON)
option(NIMRTC_MODULE_BWE  "Build bandwidth estimator module"         ON)
option(NIMRTC_MODULE_AUDIO3A "Build audio 3A module"                  ON)
option(NIMRTC_MODULE_ICE  "Build ICE module"                         ON)
option(NIMRTC_MODULE_SRTP "Build SRTP module"                        ON)
option(NIMRTC_MODULE_DTLS "Build DTLS module"                        ON)
# v1.4.x Track C (C7, Android): the WebTransport / QUIC seam.  msquic has
# no wasm32 or Android platform layer in this tree, so a cross build can
# switch it off.  The default stays ON so no existing artifact changes.
option(NIMRTC_MODULE_WEB_TRANSPORT "Build WebTransport / QUIC seam (needs msquic)" ON)
# v1.1 X1 (ADR-013): the GmSSL-backed DTLS factory (id="gmssl").
# Declared HERE (not in src/modules/dtls/CMakeLists.txt) so the cache
# variable exists before src/third_party is added — the vendored GmSSL
# wrapper (src/third_party/gmssl/CMakeLists.txt) reads it to decide
# whether to build the upstream static library or an empty stub.
option(NIMRTC_ENABLE_DTLS_GMSSL
       "Build the GMSSL-backed DTLS factory (id=gmssl). Uses the vendored submodule at src/third_party/gmssl/src (pin v3.2.0); set NIMRTC_GMSSL_USE_SYSTEM=ON to use a system install ($ENV{GMSSL_ROOT}) instead. When OFF (default) only the wolfSSL backend is built."
       OFF)
option(NIMRTC_GMSSL_USE_SYSTEM
       "Link GMSSL from the system install ($ENV{GMSSL_ROOT}) instead of the vendored submodule. Requires NIMRTC_ENABLE_DTLS_GMSSL=ON to take effect."
       OFF)
# v1.4 (ADR-081, A6): the SM4-GCM SRTP backend (id "gmssl-sm4").
# Declared HERE (not in src/modules/srtp/CMakeLists.txt) for the same
# reason as NIMRTC_ENABLE_DTLS_GMSSL: the vendored GmSSL wrapper
# (src/third_party/gmssl/CMakeLists.txt) reads the cache variables
# before src/third_party is added, and it must build the upstream
# static library when *either* consumer needs it.
#
# The two options are independent: the SRTP backend needs GmSSL's
# SM4/SM4-GCM primitives, the DTLS backend needs GmSSL's TLCP stack.
# Either one alone is enough to pull in the vendored library.
option(NIMRTC_ENABLE_SRTP_SM4_GCM
       "Build the SM4-GCM SRTP backend (id gmssl-sm4, ADR-081). Requires the vendored GmSSL submodule at src/third_party/gmssl/src (pin v3.2.0); set NIMRTC_GMSSL_USE_SYSTEM=ON to use a system install instead. When OFF (default) the backend is not built and the default artifacts are unchanged."
       OFF)
# v1.4 (ADR-081 route A): apply the NimRTC-local GmSSL patches from
# src/third_party/gmssl/patches/ at configure time.  Turn OFF only
# when the submodule tree has already been patched by hand.
option(NIMRTC_GMSSL_APPLY_PATCHES
       "Apply the NimRTC-local GmSSL patches (src/third_party/gmssl/patches/) at configure time."
       ON)
option(NIMRTC_MODULE_OPUS "Build Opus codec module"                   ON)
option(NIMRTC_MODULE_AUDIO_RX "Build audio receive pipeline module"  ON)
option(NIMRTC_MODULE_SCHED "Build unified sending scheduler module"  ON)
option(NIMRTC_MODULE_PACING "Build token-bucket pacer module"        ON)
option(NIMRTC_MODULE_NET_FEEDBACK "Build network-feedback collector module" ON)
option(NIMRTC_MODULE_DATACHANNEL "Build DataChannel module"           ON)
option(NIMRTC_MODULE_SESSION "Build session module"                  ON)
option(NIMRTC_MODULE_DTMF    "Build RFC 4733 telephone-event codec module" ON)
option(NIMRTC_MODULE_ASSEMBLY "Build assembly module (Profile/Builder)" ON)

# Video (P1 minimal — standalone, not wired into the engine yet).
# See docs/zh/architecture.md §2.3 + §6 + §11.5/11.6.
option(NIMRTC_MODULE_VIDEO_FRAME   "Build video frame module (pixel formats, layouts, conversions)" ON)
option(NIMRTC_MODULE_VIDEO_PAYLOAD "Build video RTP payload module (H.264/VP8/VP9 packetizers)"  ON)
option(NIMRTC_MODULE_VIDEO_JB      "Build video-aware jitter buffer module (FU-A reassembly)"     ON)
option(NIMRTC_MODULE_H264          "Build H.264 module (bitstream + stub decoder + plugin adapter)" ON)
option(NIMRTC_MODULE_NVCODEC       "Build shared NVIDIA codec module (NVENC / NVDEC, H.264+H.265+AV1)" ON)
# The H.265 / AV1 codec modules (video plan C4 / C6 / C8).  They consume the
# shared `nvcodec` module, so the NVIDIA driver integration serves all three
# codec families from one copy of the driver code.
option(NIMRTC_MODULE_H265          "Build H.265 module (codec plugin + hardware backend table)" ON)
option(NIMRTC_MODULE_AV1           "Build AV1 module (codec plugin + hardware backend table)" ON)
# The VP9 codec module (remote-desktop plan B11).  It carries the
# *optional* software VP9 encoder (the vendored libvpx), which is
# option-gated and defaults OFF.  The module itself is always built —
# it ships the stub decoder and the backend table.
option(NIMRTC_MODULE_VP9           "Build VP9 module (stub decoder + optional libvpx encoder)" ON)
# Embedded SoC hardware codec backend (V4L2 Memory-to-Memory: Rockchip MPP,
# Jetson, Allwinner, i.MX).  Default OFF like every other hardware backend:
# a host opts into it.  It compiles on every platform; on a non-Linux host
# the factory registers and open() reports kErrUnsupported.
option(NIMRTC_MODULE_VIDEO_CODEC_V4L2M2M
       "Build V4L2 Memory-to-Memory hardware codec module (embedded SoC enc/dec)" OFF)
# Video R2:
option(NIMRTC_MODULE_VIDEO_SDP_ATTRIBUTES
       "Build video SDP attribute module (H.264/VP8/VP9 fmtp parsing)" ON)
option(NIMRTC_MODULE_VIDEO_SOURCE
       "Build video source module (memory frame source for testing/demo)" ON)
# Remote-desktop plan A1 / A2: the capture-device layer.
option(NIMRTC_MODULE_VIDEO_CAPTURE
       "Build video capture module (device capture layer: queue, dirty-rects, synthetic device)" ON)
option(NIMRTC_MODULE_VIDEO_STATS
       "Build video stats module (per-stream statistics)" ON)
option(NIMRTC_MODULE_VIDEO_RTCP_FEEDBACK
       "Build video RTCP feedback module (PLI/FIR/SLI generation & parsing)" ON)
# v1.3 Q3 (video plan T1): the RFC 4588 retransmission payload format.
# A small, self-contained module -- the OSN framing and the `apt=`
# SDP parameter -- that both ends of a retransmission use.
option(NIMRTC_MODULE_RTX
       "Build RTX module (RFC 4588 retransmission payload format)" ON)
option(NIMRTC_MODULE_VIDEO_PIPELINE
       "Build video pipeline module (VideoReceiver/VideoSender glue)" ON)
option(NIMRTC_MODULE_VIDEO_SINK
       "Build video sink module (headless / pinned render sinks)" ON)
# v1.3 Q6 (remote-desktop plan R3): the render-clock module — the video
# half of the A/V-sync correction.  The engine reaches it through the
# `plugins::IVideoSyncController` seam (Layout Invariant 4), so this
# module is a *policy* the engine wires, not an implementation it names.
option(NIMRTC_MODULE_VIDEO_SYNC
       "Build video sync module (render clock: present / drop / delay)" ON)
# Remote-desktop plan Track G (G3 / G4 / G7): the remote-desktop input
# module — the input event codec, the pointer coalescer / rate limiter and
# the input safety filter.  A module, not a seam: the control transport is
# a DataChannel and only the payload format is NimRTC's.
option(NIMRTC_MODULE_RD_INPUT
       "Build remote-desktop input module (event codec, coalescer, safety filter)" ON)
# Remote-desktop plan Track G (the device side of the control plane): the
# OS input-injection module — the platform-neutral key layout and the
# Windows / macOS / Linux injection backends.  A module, not a seam: it
# is driven by the example application, not by the engine.
option(NIMRTC_MODULE_RD_INPUT_INJECT
       "Build remote-desktop input-injection module (SendInput / CGEvent / XTest)" ON)
# The remote-desktop session-guard module — "is the interactive desktop
# session currently capturable?".  A module, not a seam: it is driven by
# the device example, not by the engine.  It exists because a *locked*
# Windows workstation breaks the capture in two different, both
# expensive ways (DXGI refuses outright, WGC freezes after one frame),
# and neither failure says why.
option(NIMRTC_MODULE_RD_SESSION
       "Build remote-desktop session-guard module (locked-workstation detection / recovery)" ON)
# Remote-desktop plan Track F (F2): the audio-device module — the
# PortAudio-backed capture + playback devices, the shared ring buffer
# and the synthetic device the module's tests run on.
option(NIMRTC_MODULE_AUDIO_DEVICE
       "Build audio device module (PortAudio capture/playback + synthetic device)" ON)
# Remote-desktop plan D1 / D2 / D3 / D4: the video rate controller — the
# resolution / frame-rate / bitrate ladder, the resolution floor and the
# keyframe-cost budget.  A module implementing the `IVideoBitrateController`
# seam; the engine drives it and pushes the resulting level into the
# encoder's parameter set.
option(NIMRTC_MODULE_VIDEO_BITRATE_CONTROL
       "Build video bitrate control module (the resolution / fps / bitrate ladder)" ON)
# Remote-desktop plan Track J (J3 / J6): the QoE metrics module — the
# freeze accounting, the sharpness proxy, the end-to-end latency
# percentiles and the input-to-photon measurement.  A module, not a seam:
# the collector is *fed* by the host and never pulls from the engine, so
# it stays decoupled and unit-testable.
option(NIMRTC_MODULE_RD_QOE
       "Build remote-desktop QoE module (freeze / sharpness / latency / input-to-photon metrics)" ON)

# v1.3 plan Q5 (the long soak across NAT + netem): the **network
# simulation** module — the simulated NAT (an address-translating UDP
# relay) and the deterministic impairment shaper (loss / delay / jitter /
# reorder / rate).  It is a *test* facility, not an engine seam: the
# soak harness and the relay's unit tests are its only consumers, so a
# production build can leave it off.
option(NIMRTC_MODULE_NET_SIM
       "Build network simulation module (simulated NAT relay + impairment shaper)" ON)

# Vendored libwebrtc-audio-processing-2.a (audio3a WebRTC APM wrapper) is
# pre-built with MinGW/gcc in Release /MD mode.  When MSVC links it into a
# Debug /MDd consumer it trips LNK2038 mismatch errors.  Override the
# MSVC runtime that all test targets use to /MD so the link succeeds
# regardless of the host build type.  Set to "DEFAULT" to use CMake's
# per-config default (/MDd in Debug, /MD in Release).
# MSVC_RUNTIME_LIBRARY values are logical names (MultiThreadedDLL), not
# compiler flags (like /MD). Translate the user-friendly alias here.
if(DEFINED NIMRTC_TEST_RUNTIME_LIB AND NOT "${NIMRTC_TEST_RUNTIME_LIB}" STREQUAL "DEFAULT")
    if("${NIMRTC_TEST_RUNTIME_LIB}" STREQUAL "/MD")
        set(NIMRTC_TEST_RUNTIME_LIB_NAME "MultiThreadedDLL")
    elseif("${NIMRTC_TEST_RUNTIME_LIB}" STREQUAL "/MDd")
        set(NIMRTC_TEST_RUNTIME_LIB_NAME "MultiThreadedDebugDLL")
    elseif("${NIMRTC_TEST_RUNTIME_LIB}" STREQUAL "/MT")
        set(NIMRTC_TEST_RUNTIME_LIB_NAME "MultiThreaded")
    elseif("${NIMRTC_TEST_RUNTIME_LIB}" STREQUAL "/MTd")
        set(NIMRTC_TEST_RUNTIME_LIB_NAME "MultiThreadedDebug")
    else()
        set(NIMRTC_TEST_RUNTIME_LIB_NAME "${NIMRTC_TEST_RUNTIME_LIB}")
    endif()
else()
    set(NIMRTC_TEST_RUNTIME_LIB_NAME "")
endif()

# -----------------------------------------------------------------------------
# Project-wide compile settings (compiler-independent base)
# -----------------------------------------------------------------------------
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

# Force the MSVC runtime library to MultiThreadedDLL (/MD) for every
# configuration. The vendored audio3a webrtc_apm archive is built with
# MinGW/gcc in /MD mode; consumers that link it must use the same
# runtime to avoid LNK2038 mismatch errors. /MD is used regardless of
# build type (Debug/Release). Set NIMRTC_TEST_RUNTIME_LIB=DEFAULT to
# revert to CMake's per-config default.
if(MSVC AND NOT (DEFINED NIMRTC_TEST_RUNTIME_LIB AND
                 "${NIMRTC_TEST_RUNTIME_LIB}" STREQUAL "DEFAULT"))
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
endif()

# Initialise the GTest fetch switch BEFORE NimRTCTest runs find_package, so
# the FetchContent branch is reachable on a clean configure.
if(NOT DEFINED NIMRTC_FETCH_GTEST)
    set(NIMRTC_FETCH_GTEST ON CACHE BOOL
        "Auto-fetch GoogleTest via FetchContent if not installed")
endif()

include(NimRTCOptions)        # sets C++ standard + warnings + visibility
include(NimRTCVendored)       # declares vendor library targets (no-op if unused)
include(NimRTCRuntime)        # declares the runtime staging helpers
include(NimRTCTest)            # declares nimrtc_add_test() (no-op if tests OFF)

# -----------------------------------------------------------------------------
# Sanitizers — applied GLOBALLY, before any target is created.
#
# Rationale (P0 hardening): a sanitizer runtime has to be linked into every
# final binary.  The vendored third-party static libraries (wolfSSL,
# libjuice, msquic, opus, …) are linked into the test executables
# and into the module libraries, so instrumenting only the nimrtc_* targets
# would leave the final link line without -fsanitize=address and produce
# undefined references to the runtime.
#
# This must run before the add_subdirectory() calls that create the
# vendored targets, hence its position here.
# -----------------------------------------------------------------------------
if(NIMRTC_ASAN)
    nimrtc_enable_sanitizer(address)
endif()
if(NIMRTC_UBSAN)
    nimrtc_enable_sanitizer(undefined)
endif()
if(NIMRTC_TSAN)
    nimrtc_enable_sanitizer(thread)
endif()

# wasm32 coverage -- applied GLOBALLY like the sanitizers above, and for the
# same reason: the profile runtime must be in every object and every final
# link line, so the module libraries the wasm suites exercise are
# instrumented too (instrumenting only tests/wasm would report the test
# drivers and the headers they instantiate, not the libraries).
# NIMRTC_BUILD_WASM_TESTS gates it so a plain wasm build pays nothing.
if(EMSCRIPTEN AND NIMRTC_WASM_COVERAGE)
    add_compile_options(-g -fprofile-instr-generate -fcoverage-mapping)
    add_link_options(-fprofile-instr-generate -fcoverage-mapping)
endif()

# -----------------------------------------------------------------------------
# CTest enablement.
#
# `include(CTest)` must run BEFORE the vendored third-party subdirectories
# are added: several upstream projects force `BUILD_TESTING` off in their
# own cache scope (SVT-AV1's wrapper does it with `set(... CACHE ... FORCE)`),
# and `include(CTest)` reads `BUILD_TESTING` to decide whether to call
# `enable_testing()`.  When it ran after them, the top-level
# CTestTestfile.cmake was never written and `ctest` reported
# "No tests were found" in that build tree — even though every test
# binary had been built.
#
# `include(CTest)` also defines the `BUILD_TESTING` option (default ON), so
# it is declared here explicitly with NimRTC's own switch as the default.
# -----------------------------------------------------------------------------
if(NIMRTC_BUILD_TESTS)
    option(BUILD_TESTING "Build the unit tests" ON)
    include(CTest)              # wires up enable_testing() + ctest discovery
endif()

# HW codec plugin SDK detection (NVENC/AMF/QSV/DXVA/VA-API/NVDEC).
# Silent when the relevant NIMRTC_PLUGINS_<NAME>=OFF; otherwise probes
# standard install paths and reports "not found" without failing the build.
include(NimRTHwPlugins)
nimrtc_locate_hw_plugins()

# Vendored third-party sources — only added when NIMRTC_VENDORED is ON.
# When OFF the targets are still declared by NimRTCVendored.cmake as stubs.
if(NIMRTC_VENDORED)
    add_subdirectory(src/third_party)
    # Wire the per-library acquire aliases (vendored default → system
    # fallback) now that the vendored targets exist.  When any
    # NIMRTC_VENDORED_<NAME>=OFF, this calls find_package() instead of
    # aliasing the (non-existent) vendored target.
    nimrtc_acquire_all_vendored()
endif()

# -----------------------------------------------------------------------------
# WebRTC APM guidance
# -----------------------------------------------------------------------------
# The webrtc_audio_processing source (meson.build) may already be cloned via
# git submodule, but its pre-built static library requires an extra build step
# (Meson → static .a).  We detect this state and emit actionable guidance.
set(_webrtc_apm_src "${CMAKE_SOURCE_DIR}/src/third_party/webrtc_audio_processing/src/meson.build")
set(_webrtc_apm_cmake "${CMAKE_SOURCE_DIR}/src/third_party/webrtc_audio_processing/CMakeLists.txt")
if(NIMRTC_VENDORED_WEBRTC_APM AND EXISTS "${_webrtc_apm_src}" AND NOT EXISTS "${_webrtc_apm_cmake}")
    message(WARNING
        "\n"
        "  WebRTC Audio Processing (3A: AEC/ANS/AGC) source is present\n"
        "  but the pre-built static library has not been compiled yet.\n"
        "\n"
        "  Without it, audio3a uses a stub implementation (no 3A processing).\n"
        "\n"
        "  To enable full 3A support, run:\n"
        "\n"
        "    Windows:  python tools\\fetch_webrtc_apm.py\n"
        "    Linux:    python3 tools/fetch_webrtc_apm.py\n"
        "    macOS:    python3 tools/fetch_webrtc_apm.py\n"
        "\n"
        "  To skip 3A entirely (no action needed):\n"
        "\n"
        "    cmake -DNIMRTC_VENDORED_WEBRTC_APM=OFF ...\n"
        "\n"
    )
endif()

# -----------------------------------------------------------------------------
# Targets (in dependency order)
# -----------------------------------------------------------------------------
add_subdirectory(src/log)      # Logger implementation (nimrtc_log) — before core
add_subdirectory(src/core)     # Header-only: bytes / error / time / log header
add_subdirectory(src/plugins)  # Interface definitions (header-only)
# The five transport-layer seam families (DTLS / SCTP / raw_udp /
# transport-stack / WebTransport) live under src/modules/ since the
# v1.2 directory unification (architecture remediation plan §4.1 / Q5).
# They are added from src/modules/CMakeLists.txt in dependency order —
# NOT from the top level — so that every module directory sits under
# one root (Layout Invariant 3).
add_subdirectory(src/modules)  # Concrete module implementations

# nlohmann_json 3.11.3 (used by the assembly module for JSON profile loading).
# Vendored as a single-header INTERFACE library under src/third_party/nlohmann_json/
# so that NIMRTC_MODULE_ASSEMBLY=ON builds work fully offline (no FetchContent,
# no network access). The subdirectory exposes the same target names
# (`nlohmann_json::nlohmann_json` and `nlohmann::nlohmann_json`) that
# upstream's nlohmann_jsonConfig.cmake provides, so consumer link lines
# in src/modules/assembly/CMakeLists.txt are unchanged.
if(NIMRTC_MODULE_ASSEMBLY)
    add_subdirectory(src/third_party/nlohmann_json)
endif()  # NIMRTC_MODULE_ASSEMBLY

add_subdirectory(src/engine)   # Composition layer (wires plugins together)

# wasm32 smoke + unit tests (Emscripten only): an engine-linked executable
# and the pure-logic module suites, both run under Node.  They live in their
# own directory because they need the Emscripten link options, and they are
# built outside NIMRTC_BUILD_TESTS so the cross build stays test-free while
# the smoke still exists as a target.  gtest_discover_tests cannot execute a
# wasm binary at build time, so the suites are registered with add_test()
# and an explicit Node command line (see tests/wasm/CMakeLists.txt).
if(EMSCRIPTEN AND (NIMRTC_BUILD_WASM_SMOKE OR NIMRTC_BUILD_WASM_TESTS))
    if(NIMRTC_BUILD_WASM_TESTS)
        enable_testing()
    endif()
    add_subdirectory(tests/wasm)
endif()

# Tests
if(NIMRTC_BUILD_TESTS)
    add_subdirectory(tests)

    # Post-configure hook: rewrite every CTestTestfile.cmake so plain
    # `ctest` (without `-C <config>`) can run non-GTest wrapper tests.
    # See cmake/NimRTCPostConfigure.cmake for rationale.
    include(NimRTCPostConfigure)
endif()

# CMake 4.0's multi-config CTestTestfile.cmake generation wraps every
# add_test() in `if(CTEST_CONFIGURATION_TYPE MATCHES "Debug")` — which
# means plain `ctest` (without -C Debug) marks every wrapper test as
# NOT_AVAILABLE.  We work around this three ways:
#   1. Force CTEST_CONFIGURATION_TYPE=Debug in the cache so ctest picks it
#      up via its implicit discovery path (no -C flag needed).
#   2. Generate a DartConfiguration.tcl that downstream tooling can also read.
#   3. Have gtest_discover_tests create per-case add_test() entries that
#      bypass the wrapper-level conditional (see module test CMakeLists).
if(NOT DEFINED CTEST_CONFIGURATION_TYPE)
    set(CTEST_CONFIGURATION_TYPE "Debug" CACHE STRING
        "Build configuration passed to ctest (Debug/Release/RelWithDebInfo)")
endif()
# Force the cache value to a regular variable so ctest's default discovery
# (which reads CTEST_CONFIGURATION_TYPE from environment / DartConfiguration
# / cache) resolves to Debug on a fresh build.
set(CTEST_CONFIGURATION_TYPE "${CTEST_CONFIGURATION_TYPE}" CACHE STRING
    "Default ctest build configuration (forces matching CTEST_CONFIGURATION_TYPE)"
    FORCE)
configure_file(
    "${CMAKE_SOURCE_DIR}/cmake/DartConfiguration.tcl.in"
    "${CMAKE_BINARY_DIR}/DartConfiguration.tcl"
    @ONLY)

# Examples / spike demos
if(NIMRTC_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()

# Docs
if(NIMRTC_BUILD_DOCS)
    find_package(Doxygen)
    if(DOXYGEN_FOUND)
        add_subdirectory(docs/api)
    else()
        message(WARNING "Doxygen not found; skipping API docs")
    endif()
endif()

# Track D packaging (v1.1.0): install rules + package config.
# Centralised in cmake/NimRTCInstall.cmake so per-module CMakeLists stay
# untouched; guarded by NIMRTC_INSTALL (release.yml passes -DNIMRTC_INSTALL=ON).
include(NimRTCInstall)

# -----------------------------------------------------------------------------
# Summary
# -----------------------------------------------------------------------------
message(STATUS "")
message(STATUS "============= NimRTC ${PROJECT_VERSION} =============")
message(STATUS "  C++ standard     : ${CMAKE_CXX_STANDARD}")
message(STATUS "  Build type       : ${CMAKE_BUILD_TYPE}")
message(STATUS "  Vendor libs      : ${NIMRTC_VENDORED}")
message(STATUS "  Tests            : ${NIMRTC_BUILD_TESTS}")
message(STATUS "  Examples         : ${NIMRTC_BUILD_EXAMPLES}")
message(STATUS "  API docs         : ${NIMRTC_BUILD_DOCS}")
message(STATUS "  Bridge tests     : ${NIMRTC_BUILD_BRIDGE_TESTS}")
message(STATUS "  ASan/TSan/UBSan  : ${NIMRTC_ASAN} / ${NIMRTC_TSAN} / ${NIMRTC_UBSAN}")
message(STATUS "  Fuzz harnesses   : ${NIMRTC_FUZZING}")
message(STATUS "  Warnings→errors  : ${NIMRTC_WARNINGS_AS_ERRORS}")
message(STATUS "  Conversion errs : ${NIMRTC_CONVERSION_WARNINGS_FATAL}")
message(STATUS "==================================================")