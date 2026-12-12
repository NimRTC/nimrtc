# third_party/CMakeLists.txt
# =============================================================================
# Vendored third-party source libraries.
#
# Layout convention: one subdirectory per upstream library.
# Each subdirectory must contain a CMakeLists.txt that creates a target named
#   nimrtc_vendor_<name>          (e.g. nimrtc_vendor_libsrtp)
#
# All vendor targets must:
#   - be INTERFACE or STATIC (never SHARED)
#   - propagate include dirs via INTERFACE_INCLUDE_DIRECTORIES
#   - propagate compile definitions via INTERFACE_COMPILE_DEFINITIONS
#
# If a vendor's src/ directory is not yet populated, this file skips that
# subdirectory and relies on the empty stub target declared by
# NimRTCVendored.cmake. The stub will fail the build with a clear message
# when a module tries to link it.
# =============================================================================

# Helper: add a vendor only if its source tree exists.
# Sets up the target + include dirs + compile definitions when present.
function(_nimrtc_vendor_add_if_populated name)
    set(_src_dir "${CMAKE_CURRENT_SOURCE_DIR}/${name}/src")
    if(EXISTS "${_src_dir}/CMakeLists.txt")
        add_subdirectory(${name})
    elseif(NOT TARGET "nimrtc_vendor_${name}")
        # No source yet: create a bare INTERFACE target so downstream
        # target_link_libraries() does not fail at CMake generation time.
        add_library(nimrtc_vendor_${name} INTERFACE)
        add_library(nimrtc::vendor::${name} ALIAS nimrtc_vendor_${name})
    endif()
endfunction()

# The Windows XDP SDK (xdp-for-windows) is not available in the NimRTC CI
# build environment (windows-2022 image), so msquic's real XDP datapath
# fails to compile with a missing xdp/wincommon.h header.  This is
# handled inside the vendored msquic fork (NimRTC/msquic, branch
# nimrtc-patches), which carries the "force dummy raw datapath" change
# as a committed patch on top of upstream 42376ae.  Nothing is rewritten
# at configure time, so the submodule working tree stays vendor-clean and
# the recorded pin is reachable from a fresh clone.

_nimrtc_vendor_add_if_populated(libsrtp)
_nimrtc_vendor_add_if_populated(libopus)
_nimrtc_vendor_add_if_populated(mbedtls)
_nimrtc_vendor_add_if_populated(libjuice)
_nimrtc_vendor_add_if_populated(wolfssl)
# NVIDIA Video Codec SDK headers (MIT, header-only).  Not a submodule —
# the headers are checked in, because they are the pinned ABI the NVENC /
# NVDEC backends build against.  The vendor name has no "src/" suffix, so
# it is added explicitly rather than through the helper above.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/nv_codec_headers/CMakeLists.txt")
    add_subdirectory(nv_codec_headers)
endif()
# v1.1 X1 (ADR-013修正): GmSSL v3.x 国密 DTLS 后端,submodule 于
# src/third_party/gmssl/src.外层 wrapper 见 gmssl/CMakeLists.txt:
# 仅当 NIMRTC_ENABLE_DTLS_GMSSL=ON 时才构建上游静态库,OFF 时为空 stub.
_nimrtc_vendor_add_if_populated(gmssl)
_nimrtc_vendor_add_if_populated(webrtc_audio_processing)
# v1.2.0 (plan E7): the usrsctp SCTP userland stack is GONE.  It was
# vendored for the `UsrsctpSocket` backend, which was never published into
# `core::PluginRegistry` (v0.11.0) and whose public selector entry was
# retired in v1.2.0 (WP-A / DEC-4 = A1).  The `src/third_party/usrsctp/`
# tree and the `nimrtc_vendor_usrsctp` target were removed with it.
#
# The production data plane is WebTransport over QUIC (msquic).

# -----------------------------------------------------------------------------
# Remote-desktop plan Track C — libyuv (YUV / RGB scale + convert).
#
# libyuv ships its OWN CMakeLists.txt, so the wrapper next to `src/` is
# added EXPLICITLY rather than through the helper above (the helper looks
# for `src/CMakeLists.txt`, which libyuv does not have — its root is the
# submodule root).  The wrapper creates the target unconditionally — as an
# empty INTERFACE stub when the submodule is absent or the vendored switch
# is off — so the option can be flipped without a CMake error; the scaler
# then reports "not available" and the capture → encode path falls back to
# the module's hand-written scalar converters.
#
# libyuv is DEFAULT ON: it is the cross-platform scale / colour library the
# remote-desktop plan names as the default (RD-10), and it builds on every
# platform NimRTC ships (Windows / macOS / Linux / Android / iOS).
# -----------------------------------------------------------------------------
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/libyuv/CMakeLists.txt")
    add_subdirectory(libyuv)
endif()

# -----------------------------------------------------------------------------
# Remote-desktop plan Track F (F2) — PortAudio (cross-platform audio I/O).
#
# PortAudio ships its OWN CMakeLists.txt at the submodule root, so the
# wrapper next to `src/` is added EXPLICITLY rather than through the
# helper above (the helper looks for `src/CMakeLists.txt`, which
# PortAudio does not have — its root is the submodule root).
#
# The wrapper creates the target unconditionally — as an empty INTERFACE
# stub when the submodule is absent or the vendored switch is off — so
# the option can be flipped without a CMake error; the audio-device
# module then reports the PortAudio backend as unavailable and the
# synthetic backend stays in charge.
# -----------------------------------------------------------------------------
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/portaudio/CMakeLists.txt")
    add_subdirectory(portaudio)
endif()

# -----------------------------------------------------------------------------
# Remote-desktop plan Track F (F5) — libsamplerate (sample-rate conversion).
#
# libsamplerate ships its OWN CMakeLists.txt at the submodule root, so
# the wrapper next to `src/` is added EXPLICITLY rather than through the
# helper above (the helper looks for `src/CMakeLists.txt`, which
# libsamplerate does not have — its root is the submodule root).
#
# The wrapper creates the target unconditionally — as an empty INTERFACE
# stub when the submodule is absent or the vendored switch is off — so
# the option can be flipped without a CMake error; the audio-device
# module then reports the resampler backend as "linear" instead of
# pretending it has a band-limited converter.
# -----------------------------------------------------------------------------
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/libsamplerate/CMakeLists.txt")
    add_subdirectory(libsamplerate)
endif()

# -----------------------------------------------------------------------------
# Remote-desktop plan WP-B — real software codecs.
#
#   openh264 : Cisco's BSD-2-Clause H.264 encoder + decoder.  Built from
#               source (portable C path, no NASM / GAS) so no assembler
#               toolchain is needed on the CI hosts.
#   dav1d    : VideoLAN's BSD-2-Clause AV1 decoder.  Built from source
#               (portable C path, no NASM / GAS), 8-bit only.
#
# NOTE: upstream ships a Meson build, not a CMakeLists.txt, so these two
# are added EXPLICITLY (their wrapper lives next to `src/`, not inside
# it, so the helper above would not find them).
#
# The wrappers are added only when the matching *plugin* is enabled:
# with the plugin off nothing links the codec, and compiling ~800
# upstream translation units on every CI push would be pure waste.  The
# wrapper itself creates the target unconditionally — as an empty
# INTERFACE stub when the submodule is absent or the vendored switch is
# off — so the options can be flipped without a CMake error; the codec
# then simply reports "not available" and the registry falls through to
# the software stub.
# -----------------------------------------------------------------------------
if(NIMRTC_PLUGINS_OPENH264 AND
   EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/openh264/CMakeLists.txt")
    add_subdirectory(openh264)
endif()
if(NIMRTC_PLUGINS_DAV1D AND
   EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/dav1d/CMakeLists.txt")
    add_subdirectory(dav1d)
endif()

# -----------------------------------------------------------------------------
# Remote-desktop plan B11 — the OPTIONAL software AV1 / VP9 encoders.
#
#   svt-av1 : AOMediaCodec's BSD-2-Clause-Clear AV1 *encoder*, with the
#              screen-content mode (intra block copy) a remote control
#              needs.  Upstream ships its own CMake build, so the wrapper
#              at src/third_party/svt-av1/CMakeLists.txt adds it with the
#              NASM requirement relaxed (the build degrades to the
#              portable C path when NASM is absent — R-11).
#   libvpx  : the BSD-3-Clause VP8 / VP9 codec.  Upstream ships a
#              hand-rolled `configure` script rather than a CMake
#              project, so the wrapper at src/third_party/libvpx/CMakeLists.txt
#              compiles the upstream sources directly.
#
# BOTH default OFF (NIMRTC_VENDORED_SVT_AV1 / NIMRTC_VENDORED_LIBVPX).
# They are heavy builds and they are not on the default path — the
# hardware encoders (Track B5 / B5a / B6) are.
#
# The wrappers are added unconditionally — they create the target as an
# empty INTERFACE stub when the option is off or the submodule is absent
# — so the options can be flipped without a CMake error; the codec then
# simply reports "not available" and the registry falls through to the
# software stub.
#
# NOTE: neither is added behind a NIMRTC_PLUGINS_<NAME> switch: the
# vendor switch IS the switch (there is no system fallback — L5 forbids
# linking a system codec).
# -----------------------------------------------------------------------------
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/svt-av1/CMakeLists.txt")
    add_subdirectory(svt-av1)
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/libvpx/CMakeLists.txt")
    add_subdirectory(libvpx)
endif()

# v0.14.0-beta.1 (ADR-014): msquic QUIC library.
# WebTransport / QUIC backend for the IWebTransportSession seam.
# Populated by: git submodule add https://github.com/microsoft/msquic src/third_party/msquic
#
# msquic's root CMakeLists.txt lives at src/third_party/msquic/ (not a src/ subdirectory
# like the other vendors), so _nimrtc_vendor_add_if_populated() would fail the existence
# check.  We handle it explicitly here:
#   1. Add the msquic subdirectory so its "msquic" SHARED library target is created.
#   2. Create a thin INTERFACE wrapper "nimrtc_vendor_msquic" that propagates the public
#      include dir (src/inc) to every consumer and links against the "msquic" DLL.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/msquic/CMakeLists.txt" AND NIMRTC_MODULE_WEB_TRANSPORT)
    if(NOT TARGET nimrtc_vendor_msquic)
        # Add the msquic build (produces the SHARED "msquic" target).
        # QUIC_BUILD_TOOLS/QUIC_BUILD_TEST/QUIC_BUILD_PERF are all OFF by default
        # so only the core library is built.
        set(QUIC_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
        set(QUIC_BUILD_TEST  OFF CACHE BOOL "" FORCE)
        set(QUIC_BUILD_PERF  OFF CACHE BOOL "" FORCE)

        add_subdirectory(msquic)

        # MSVC /analyze false-positive C28020: msquic's `core` target compiles
        # `src/core/crypto_tls.c` with `/analyze /WX /sdl`, which trips a
        # known false-positive C28020 (SAL value-range check) on the
        # long macro-driven TlsRead/Write switch.  Disable it from the
        # NimRTC side without modifying the submodule.  The flag is scoped
        # to the `core` static lib so it does not leak into NimRTC's own
        # targets (which use their own /W4 /WX settings).
        if(MSVC AND TARGET core)
            target_compile_options(core PRIVATE /wd28020)
        endif()

        # Thin INTERFACE wrapper: consumers link against this, not "msquic" directly.
        # The wrapper propagates include dirs and links the msquic DLL transitively.
        add_library(nimrtc_vendor_msquic INTERFACE)
        add_library(nimrtc::vendor::msquic ALIAS nimrtc_vendor_msquic)
        # SYSTEM: msquic is a vendor library — upstream headers must not be
        # subject to NimRTC's own -Werror warning set (e.g. -Wsign-conversion,
        # -Wconversion). Without SYSTEM, GCC/Clang apply those flags to every
        # #include of msquic_posix.h and similar vendor headers, turning
        # upstream warnings into NimRTC build failures.
        target_include_directories(nimrtc_vendor_msquic SYSTEM INTERFACE
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/msquic/src/inc>)
        target_link_libraries(nimrtc_vendor_msquic INTERFACE msquic)
    endif()
endif()
