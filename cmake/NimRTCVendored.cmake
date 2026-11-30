# NimRTCVendored.cmake
# ----------------------------------------------------------------------------
# Standardised integration of vendored third-party libraries.
#
# Vendored libraries are checked into src/third_party/<name>/ as source.
# Each has a CMakeLists.txt that creates an INTERFACE/STATIC target with
# a well-known name. We declare those target names here so other code
# can use them without knowing paths.
#
# All vendor targets:
#   - are STATIC (compiled into nimrtc, never dynamically linked to vendor)
#   - propagate their include directories via INTERFACE
#   - propagate their compile definitions (NIMRTC_USE_<NAME>, etc.)
#   - are optional: if third_party/<name>/ is absent, the target is a
#     stub that fails the build with a clear message
#
# Enterprise escape hatch:
#   Each library has a per-library NIMRTC_VENDORED_<NAME> cache option
#   (default ON).  When set to OFF, nimrtc_acquire_target() falls back to
#   find_package() against a system-installed copy, and exposes an ALIAS
#   target named `nimrtc_<name>_acquired` that consumers can link instead
#   of the vendor target.  This unblocks air-gapped / license-restricted
#   environments that cannot vendor the source tree.
# ----------------------------------------------------------------------------

# -----------------------------------------------------------------------------
# Per-library vendor switches (default ON — vendored is the default path).
# -----------------------------------------------------------------------------
option(NIMRTC_VENDORED_OPUS        "Use vendored libopus (default ON)"  ON)
option(NIMRTC_VENDORED_SRTP        "Use vendored libsrtp (default ON)"  ON)
option(NIMRTC_VENDORED_JUICE        "Use vendored libjuice (default ON)" ON)
option(NIMRTC_VENDORED_WOLFSSL      "Use vendored wolfSSL (default ON)"  ON)
option(NIMRTC_VENDORED_WEBRTC_APM   "Use vendored WebRTC APM (default ON)" ON)
option(NIMRTC_VENDORED_OPENH264     "Use vendored OpenH264 (default ON)"  ON)
option(NIMRTC_VENDORED_DAV1D        "Use vendored dav1d (default ON)"     ON)
# Remote-desktop plan C1 — libyuv (YUV/RGB scale + convert, BSD-3-Clause).
# Default ON: it is the cross-platform scale / colour library the plan
# names as the default (RD-10) and it builds on every platform NimRTC
# ships (Windows / macOS / Linux / Android / iOS).
option(NIMRTC_VENDORED_LIBYUV       "Use vendored libyuv (default ON)"    ON)
# Remote-desktop plan Track F (F2) — PortAudio (MIT, cross-platform audio
# I/O).  Default ON: it is the ONE platform dependency of the audio-device
# module, and it replaces the WASAPI + CoreAudio + ALSA/PulseAudio triple
# that RD-10 forbids hand-writing.
option(NIMRTC_VENDORED_PORTAUDIO    "Use vendored PortAudio (default ON)"  ON)
# Remote-desktop plan Track F (F5) — libsamplerate (BSD-2-Clause, the
# sample-rate converter).  Default ON: the plan's Q-1 decision puts the
# resampler IN scope (a 44.1 kHz capture device is the common case), and
# libsamplerate is the maintained, cross-platform implementation the plan
# names.  OFF compiles the module's pure-C++ linear-interpolation
# fallback; no system samplerate is ever linked (L5).
option(NIMRTC_VENDORED_LIBSAMPLERATE
       "Use vendored libsamplerate (default ON)"  ON)
# Remote-desktop plan B11 — the OPTIONAL software AV1 / VP9 encoders.
#
# Both are OFF by default: they are heavy builds (svt-av1 needs NASM on
# Windows x86-64, libvpx needs a hand-rolled configure step), and neither
# is on the default path — the hardware encoders (Track B5 / B5a / B6) are.
# With the option OFF the build still configures, the plug-in is simply
# absent from the backend registry, and the AV1 / VP9 rows fall through to
# the software stub.
#
# No system codec library is ever linked in their place (L5): OFF means
# "not available", not "use the system copy".
option(NIMRTC_VENDORED_SVT_AV1
       "Use vendored SVT-AV1 software AV1 encoder (default OFF)"  OFF)
option(NIMRTC_VENDORED_LIBVPX
       "Use vendored libvpx software VP8/VP9 encoder (default OFF)"  OFF)

# -----------------------------------------------------------------------------
# Public target names (primary)
# -----------------------------------------------------------------------------
set(NIMRTC_VENDOR_LIBS
    nimrtc_vendor_libsrtp
    nimrtc_vendor_libopus
    nimrtc_vendor_libjuice
    nimrtc_vendor_wolfssl
    nimrtc_vendor_webrtc_apm
    # Remote-desktop plan WP-B — real software codecs.
    nimrtc_vendor_openh264
    nimrtc_vendor_dav1d
    # Remote-desktop plan Track C — libyuv (YUV / RGB scale + convert).
    nimrtc_vendor_libyuv
    # Remote-desktop plan Track F (F2) — PortAudio (cross-platform audio I/O).
    nimrtc_vendor_portaudio
    # Remote-desktop plan Track F (F5) — libsamplerate (sample-rate conversion).
    nimrtc_vendor_libsamplerate
    # Remote-desktop plan B11 — the optional software AV1 / VP9 encoders.
    nimrtc_vendor_svt_av1
    nimrtc_vendor_libvpx
    # v1.2.0 (plan E7): `nimrtc_vendor_usrsctp` was removed here — the
    # usrsctp vendor tree and the usrsctp backend were deleted together.
)

# Convenience aliases (nimrtc::vendor::<name>) — created by src/third_party/CMakeLists.txt
# when the upstream source is populated. Consumers may use either form:
#   target_link_libraries(my_app PRIVATE nimrtc_vendor_libsrtp)          # primary
#   target_link_libraries(my_app PRIVATE nimrtc::vendor::libsrtp)         # alias

# -----------------------------------------------------------------------------
# Helper: require a vendored library to exist
# -----------------------------------------------------------------------------
function(nimrtc_require_vendor name)
    set(vendor_dir "${CMAKE_SOURCE_DIR}/src/third_party/${name}")
    if(NOT EXISTS "${vendor_dir}/CMakeLists.txt")
        message(FATAL_ERROR
            "Vendor library '${name}' not found at ${vendor_dir}.\n"
            "Either populate it (see docs/zh/architecture.md §11), "
            "or set NIMRTC_VENDORED_<NAME>=OFF (use the canonical name "
            "OPUS / SRTP / JUICE) to fall back to find_package().")
    endif()
endfunction()

# -----------------------------------------------------------------------------
# Helper: acquire a library either from the vendored tree or from the
# system.
#
#   nimrtc_acquire_target(<NAME> <vendored_target>)
#
# NAME            : one of OPUS, SRTP, JUICE, WOLFSSL (uppercase — selects
#                   the matching NIMRTC_VENDORED_<NAME> cache option and
#                   the system-target mapping).
# vendored_target : the in-tree STATIC/INTERFACE target created by the
#                   vendored CMakeLists.txt (e.g. nimrtc_vendor_libopus).
#
# Vendored path (default): require the on-disk tree under
#   src/third_party/<dir>/, then create an ALIAS
#   `nimrtc_<NAME>_acquired` → <vendored_target>.
#
# System path (NIMRTC_VENDORED_<NAME>=OFF): dispatch on NAME to the
#   matching find_package()/find_library()/find_path() recipe and produce
#   the same `nimrtc_<NAME>_acquired` ALIAS so consumers don't need to
#   change their target_link_libraries() calls.
#
# This function must be called AFTER add_subdirectory(src/third_party) so
# the vendored targets exist; for the system path it can be called any
# time.
# -----------------------------------------------------------------------------
function(nimrtc_acquire_target name vendored_target)
    if(NIMRTC_VENDORED_${name})
        # Vendored path: require the tree to be present and alias it.
        # The on-disk subdir name doesn't always match the canonical
        # uppercase NAME (libopus vs OPUS, libjuice vs JUICE, …), so we
        # map it explicitly here.
        if(${name} STREQUAL "OPUS")
            set(_vendor_subdir libopus)
        elseif(${name} STREQUAL "SRTP")
            set(_vendor_subdir libsrtp)
        elseif(${name} STREQUAL "JUICE")
            set(_vendor_subdir libjuice)
        elseif(${name} STREQUAL "WOLFSSL")
            set(_vendor_subdir wolfssl)
        elseif(${name} STREQUAL "WEBRTC_APM")
            set(_vendor_subdir webrtc_audio_processing)
        else()
            message(FATAL_ERROR
                "nimrtc_acquire_target: unknown library '${name}'. "
                "Expected one of OPUS, SRTP, JUICE, WOLFSSL, WEBRTC_APM.")
        endif()
        nimrtc_require_vendor(${_vendor_subdir})
        if(NOT TARGET ${vendored_target})
            message(FATAL_ERROR
                "nimrtc_acquire_target: vendor target '${vendored_target}' "
                "is not defined. Did src/third_party/${_vendor_subdir}/CMakeLists.txt "
                "fail to create it?")
        endif()
        if(NOT TARGET nimrtc_${name}_acquired)
            # Resolve ALIAS chains.  Some vendored wrappers (e.g. wolfssl)
            # create an ALIAS like `add_library(nimrtc_vendor_wolfssl ALIAS wolfssl)`.
            # CMake 3.20+ forbids `ALIAS -> ALIAS`, so we have to alias the
            # ultimate (non-ALIAS) target.  Walk the chain until we hit a
            # target that has no ALIASED_TARGET property.
            set(_root ${vendored_target})
            while(TRUE)
                get_target_property(_aliased ${_root} ALIASED_TARGET)
                if(_aliased)
                    set(_root ${_aliased})
                else()
                    break()
                endif()
            endwhile()
            add_library(nimrtc_${name}_acquired ALIAS ${_root})
        endif()
    else()
        # System path: dispatch on library name because the imported-target
        # names produced by each upstream config-file package differ.
        if(${name} STREQUAL "OPUS")
            find_package(Opus ${ARGN} REQUIRED)
            add_library(nimrtc_${name}_acquired ALIAS Opus::opus)
        elseif(${name} STREQUAL "SRTP")
            find_package(srtp2 ${ARGN} CONFIG QUIET)
            if(TARGET srtp2::srtp2)
                add_library(nimrtc_${name}_acquired ALIAS srtp2::srtp2)
            else()
                # manual imported target via find_library
                find_library(SRTP_LIB NAMES srtp2 srtp)
                find_path(SRTP_INCLUDE_DIR srtp2/srtp.h)
                add_library(srtp2_imported UNKNOWN IMPORTED)
                set_target_properties(srtp2_imported PROPERTIES IMPORTED_LOCATION "${SRTP_LIB}" INTERFACE_INCLUDE_DIRECTORIES "${SRTP_INCLUDE_DIR}")
                add_library(nimrtc_${name}_acquired ALIAS srtp2_imported)
            endif()
        elseif(${name} STREQUAL "JUICE")
            find_library(JUICE_LIB NAMES juice)
            find_path(JUICE_INCLUDE_DIR libjuice.h)
            add_library(juice_imported UNKNOWN IMPORTED)
            set_target_properties(juice_imported PROPERTIES IMPORTED_LOCATION "${JUICE_LIB}" INTERFACE_INCLUDE_DIRECTORIES "${JUICE_INCLUDE_DIR}")
            add_library(nimrtc_${name}_acquired ALIAS juice_imported)
        elseif(${name} STREQUAL "WOLFSSL")
            find_package(wolfssl ${ARGN} CONFIG QUIET)
            if(TARGET wolfssl::wolfssl)
                add_library(nimrtc_${name}_acquired ALIAS wolfssl::wolfssl)
            elseif(TARGET wolfssl_shared)
                add_library(nimrtc_${name}_acquired ALIAS wolfssl_shared)
            else()
                find_library(WOLFSSL_LIB NAMES wolfssl)
                find_path(WOLFSSL_INCLUDE_DIR wolfssl/ssl.h)
                add_library(wolfssl_imported UNKNOWN IMPORTED)
                set_target_properties(wolfssl_imported PROPERTIES
                    IMPORTED_LOCATION "${WOLFSSL_LIB}"
                    INTERFACE_INCLUDE_DIRECTORIES "${WOLFSSL_INCLUDE_DIR}")
                add_library(nimrtc_${name}_acquired ALIAS wolfssl_imported)
            endif()
        endif()
    endif()
endfunction()

# -----------------------------------------------------------------------------
# Per-library acquire helpers.  Call sites in module CMakeLists.txt files
# stay unchanged — they still call `nimrtc_link_libopus(target)` etc., and
# that function reaches `nimrtc_<name>_acquired` which is either the
# vendored target (default) or the system imported target.
#
# `nimrtc_acquire_all_vendored()` is called once from the top-level
# CMakeLists.txt AFTER `add_subdirectory(src/third_party)` so the vendored
# targets already exist.  Calling it earlier would fail the vendored-path
# check below because the vendor targets haven't been created yet.
# -----------------------------------------------------------------------------
function(nimrtc_acquire_all_vendored)
    nimrtc_acquire_target(OPUS    nimrtc_vendor_libopus)
    nimrtc_acquire_target(SRTP    nimrtc_vendor_libsrtp)
    nimrtc_acquire_target(JUICE   nimrtc_vendor_libjuice)
    nimrtc_acquire_target(WOLFSSL nimrtc_vendor_wolfssl)
    # WEBRTC APM is optional — its git submodule must be populated manually
    # (git clone of the webrtc-audio-processing tree is ~100 MB).  Skip it
    # gracefully if the source directory is absent so Linux builds without
    # the submodule still succeed.
    if(EXISTS "${CMAKE_SOURCE_DIR}/src/third_party/webrtc_audio_processing/src/CMakeLists.txt")
        nimrtc_acquire_target(WEBRTC_APM nimrtc_vendor_webrtc_apm)
    endif()
endfunction()

# -----------------------------------------------------------------------------
# Helper: convenience wrappers
# -----------------------------------------------------------------------------
function(nimrtc_link_libsrtp target)
    target_link_libraries(${target} PRIVATE nimrtc_SRTP_acquired)
    target_compile_definitions(${target} PRIVATE
        NIMRTC_USE_LIBSRTP=1
        # Suppress libsrtp's deprecation warnings if any
        SRTP_NO_DEPRECATED=1)
endfunction()

function(nimrtc_link_libopus target)
    target_link_libraries(${target} PRIVATE nimrtc_OPUS_acquired)
    target_compile_definitions(${target} PRIVATE NIMRTC_USE_LIBOPUS=1)
endfunction()

function(nimrtc_link_libjuice target)
    target_link_libraries(${target} PRIVATE nimrtc_JUICE_acquired)
    target_compile_definitions(${target} PRIVATE NIMRTC_USE_LIBJUICE=1)
endfunction()

function(nimrtc_link_wolfssl target)
    target_link_libraries(${target} PRIVATE nimrtc_WOLFSSL_acquired)
    target_compile_definitions(${target} PRIVATE
        NIMRTC_USE_WOLFSSL=1
        WOLFSSL_USER_SETTINGS=1)
endfunction()

# ADR-013: link GMSSL v3.x native library.
# v1.1 X1: vendored-first.  When the GmSSL submodule at
# src/third_party/gmssl/src is populated, the vendored STATIC `gmssl`
# target (via nimrtc_vendor_gmssl) is used and no system probing
# happens.  The find_path/find_library path below is retained
# ONLY as a fallback for environments that set NIMRTC_GMSSL_USE_SYSTEM=ON
# explicitly (e.g. a distro package that cannot vendor the source tree).
# Default builds (OFF) never reach this function.
#
# v1.4 (ADR-081, A6): this helper is now used by **two** consumers —
# the DTLS backend and the SM4-GCM SRTP backend.  So the
# `NIMRTC_HAS_DTLS_GMSSL` define it used to set unconditionally is
# WRONG for an SRTP-only build: that define means "the GmSSL **DTLS
# backend** is compiled in", and the DTLS module's own
# `NIMRTC_HAS_DTLS_GMSSL` guard (src/modules/dtls/src/dtls_plugin.cpp)
# would then register a DTLS factory that was never compiled — a link
# error, or worse, a factory that exists but cannot handshake.
#
# The define is therefore derived from the *option*, not from "we are
# linking GmSSL at all".  `NIMRTC_USE_GMSSL` (the vendor library is in
# use) stays unconditional.
function(nimrtc_link_gmssl target)
    if(TARGET nimrtc_vendor_gmssl AND EXISTS "${CMAKE_SOURCE_DIR}/src/third_party/gmssl/src/CMakeLists.txt" AND NOT NIMRTC_GMSSL_USE_SYSTEM)
        target_link_libraries(${target} PRIVATE nimrtc_vendor_gmssl)
        target_compile_definitions(${target} PRIVATE
            NIMRTC_USE_GMSSL=1)
        if(NIMRTC_ENABLE_DTLS_GMSSL)
            target_compile_definitions(${target} PRIVATE NIMRTC_HAS_DTLS_GMSSL=1)
        endif()
        message(STATUS "GMSSL: vendored submodule (v1.1 X1)")
        return()
    endif()
    # Propagate the GMSSL_ROOT hint from the caller (or the environment).
    set(_gmssl_roots
        "$ENV{GMSSL_ROOT}"
        "$ENV{GMSSL_ROOT}/lib"
        "$ENV{GMSSL_ROOT}/lib64"
        )
    # Only add system paths when no explicit root is set.
    if(NOT DEFINED ENV{GMSSL_ROOT} OR "$ENV{GMSSL_ROOT}" STREQUAL "")
        list(APPEND _gmssl_roots
            /usr/local
            /usr/local/lib
            /usr/local/lib64
            /usr
            )
    endif()

    # Find the include directory
    find_path(GMSSL_INCLUDE_DIR gmssl/tls.h
        PATHS ${_gmssl_roots}
        PATH_SUFFIXES include include/gmssl
        NO_DEFAULT_PATH)

    # Find the library
    find_library(GMSSL_LIB NAMES gmssl
        PATHS ${_gmssl_roots}
        PATH_SUFFIXES lib lib64
        NO_DEFAULT_PATH)

    if(NOT GMSSL_INCLUDE_DIR OR NOT GMSSL_LIB)
        message(FATAL_ERROR
            "NIMRTC_ENABLE_DTLS_GMSSL=ON but GMSSL v3.x not found.\n"
            "  GMSSL_INCLUDE_DIR = ${GMSSL_INCLUDE_DIR}\n"
            "  GMSSL_LIB         = ${GMSSL_LIB}\n"
            "  Searched roots: ${_gmssl_roots}\n"
            "  Set $ENV{GMSSL_ROOT} to your GMSSL install prefix.\n"
            "  Download & build GMSSL: https://github.com/guanzhi/GmSSL")
    endif()

    add_library(gmssl_imported UNKNOWN IMPORTED)
    set_target_properties(gmssl_imported PROPERTIES
        IMPORTED_LOCATION "${GMSSL_LIB}"
        INTERFACE_INCLUDE_DIRECTORIES "${GMSSL_INCLUDE_DIR}")

    target_link_libraries(${target} PRIVATE gmssl_imported)
    target_compile_definitions(${target} PRIVATE
        NIMRTC_USE_GMSSL=1)
    if(NIMRTC_ENABLE_DTLS_GMSSL)
        target_compile_definitions(${target} PRIVATE NIMRTC_HAS_DTLS_GMSSL=1)
    endif()
endfunction()

# v1.2.0 (plan E7): the planned `nimrtc_link_usrsctp()` helper is gone with
# the usrsctp vendor tree.
function(nimrtc_link_webrtc_apm target)
    target_link_libraries(${target} PRIVATE nimrtc_WEBRTC_APM_acquired)
    target_compile_definitions(${target} PRIVATE NIMRTC_USE_WEBRTC_APM=1)
endfunction()
# function(nimrtc_link_libvpx target) ...

# -----------------------------------------------------------------------------
# Remote-desktop plan WP-B — real software codecs.
#
# These two have NO system fallback: the whole point of the plan is that
# the CPU baseline carries a *real* codec, and the vendored source build
# is the only supported way to get one (L5: no system crypto/codec
# libraries).  When the submodule is not populated the wrapper declares an
# empty INTERFACE target and the calling module compiles the "unavailable"
# path instead — the codec then reports `available() == false` and the
# registry falls through to the software stub.
# -----------------------------------------------------------------------------
function(nimrtc_link_vendor_openh264 target)
    if(NIMRTC_VENDORED_OPENH264 AND TARGET nimrtc_vendor_openh264 AND
       EXISTS "${CMAKE_SOURCE_DIR}/src/third_party/openh264/src/codec/api/wels/codec_api.h")
        target_link_libraries(${target} PRIVATE nimrtc_vendor_openh264)
        target_compile_definitions(${target} PRIVATE NIMRTC_USE_OPENH264=1)
    else()
        message(STATUS "  OpenH264          : vendored source tree not populated — "
                       "the software-stub backend stays in charge")
    endif()
endfunction()

function(nimrtc_link_vendor_dav1d target)
    if(NIMRTC_VENDORED_DAV1D AND TARGET nimrtc_vendor_dav1d AND
       EXISTS "${CMAKE_SOURCE_DIR}/src/third_party/dav1d/src/include/dav1d/dav1d.h")
        target_link_libraries(${target} PRIVATE nimrtc_vendor_dav1d)
        target_compile_definitions(${target} PRIVATE NIMRTC_USE_DAV1D=1)
    else()
        message(STATUS "  dav1d             : vendored source tree not populated — "
                       "the software-stub backend stays in charge")
    endif()
endfunction()

# -----------------------------------------------------------------------------
# Remote-desktop plan Track C — libyuv.
#
# libyuv has NO system fallback for the same reason openh264 / dav1d do not:
# L5 forbids linking a system codec, and the whole point of the vendored
# copy is that every platform NimRTC ships gets the SAME SIMD scale and
# colour code (the remote-desktop plan's "same-result check", RD-10).
#
# When the vendored switch is off, or the submodule is absent, the module
# that consumes it compiles its "unavailable" path instead: the scaler
# reports available() == false and every call returns a clean error.
# -----------------------------------------------------------------------------
function(nimrtc_link_vendor_libyuv target)
    if(TARGET nimrtc_vendor_libyuv)
        # The vendor target carries NIMRTC_USE_LIBYUV=1 (real library) or
        # NIMRTC_USE_LIBYUV=0 (the "unavailable" stub) as an INTERFACE
        # definition, so linking it is what flips the module's
        # "unavailable" compile-time path on or off.
        target_link_libraries(${target} PRIVATE nimrtc_vendor_libyuv)
    endif()

    if(NIMRTC_VENDORED_LIBYUV AND
       EXISTS "${CMAKE_SOURCE_DIR}/src/third_party/libyuv/src/include/libyuv/scale.h")
        # Nothing to report — the SIMD backend is in.
    elseif(NIMRTC_VENDORED_LIBYUV)
        message(STATUS "  libyuv            : vendored source tree not populated — "
                       "the video_frame scaler reports 'unavailable'")
    else()
        message(STATUS "  libyuv            : NIMRTC_VENDORED_LIBYUV=OFF — "
                       "the video_frame scaler reports 'unavailable'")
    endif()
endfunction()

# -----------------------------------------------------------------------------
# Remote-desktop plan Track F (F2) — PortAudio.
#
# PortAudio has NO system fallback for the same reason openh264 / dav1d /
# libyuv do not: L5 forbids linking a system audio library, and the whole
# point of the vendored copy is that ONE implementation covers Windows /
# macOS / Linux (RD-10) instead of three hand-written platform backends.
#
# When the vendored switch is off, or the submodule is absent, the audio
# device module compiles its "unavailable" path instead: the PortAudio
# backend reports available() == false and every call returns a clean
# error, while the synthetic backend stays in charge.
# -----------------------------------------------------------------------------
function(nimrtc_link_vendor_portaudio target)
    if(TARGET nimrtc_vendor_portaudio)
        # The vendor target carries NIMRTC_USE_PORTAUDIO=1 (real library)
        # or NIMRTC_USE_PORTAUDIO=0 (the "unavailable" stub) as an
        # INTERFACE definition, so linking it is what flips the module's
        # "unavailable" compile-time path on or off.
        target_link_libraries(${target} PRIVATE nimrtc_vendor_portaudio)
    endif()

    if(NIMRTC_VENDORED_PORTAUDIO AND
       EXISTS "${CMAKE_SOURCE_DIR}/src/third_party/portaudio/src/src/common/pa_front.c")
        # Nothing to report — the PortAudio backend is in.
    elseif(NIMRTC_VENDORED_PORTAUDIO)
        message(STATUS "  PortAudio          : vendored source tree not populated — "
                       "the audio-device module has no PortAudio backend")
    else()
        message(STATUS "  PortAudio          : NIMRTC_VENDORED_PORTAUDIO=OFF — "
                       "the audio-device module has no PortAudio backend")
    endif()
endfunction()

# -----------------------------------------------------------------------------
# Remote-desktop plan Track F (F5) — libsamplerate.
#
# libsamplerate has NO system fallback: L5 forbids bypassing a vendored
# dependency with a system library, and the whole point of the vendored
# copy is that the SAME four upstream translation units build on every
# platform (Windows / macOS / Linux / aarch64), so the resampler's output
# is bit-comparable across them.
#
# When the vendored switch is off, or the submodule is absent, the audio
# device module compiles its pure-C++ linear-interpolation fallback
# instead: `resampler_backend()` then reports "linear" rather than the
# module pretending it has a band-limited converter.
# -----------------------------------------------------------------------------
function(nimrtc_link_vendor_libsamplerate target)
    if(TARGET nimrtc_vendor_libsamplerate)
        # The vendor target carries NIMRTC_HAS_LIBSAMPLERATE=1 (real
        # library) or NIMRTC_HAS_LIBSAMPLERATE=0 (the "unavailable"
        # stub) as an INTERFACE definition, so linking it is what flips
        # the module's backend on or off.
        target_link_libraries(${target} PRIVATE nimrtc_vendor_libsamplerate)
    endif()

    if(NIMRTC_VENDORED_LIBSAMPLERATE AND
       EXISTS "${CMAKE_SOURCE_DIR}/src/third_party/libsamplerate/src/src/samplerate.c")
        # Nothing to report — the libsamplerate backend is in.
    elseif(NIMRTC_VENDORED_LIBSAMPLERATE)
        message(STATUS "  libsamplerate     : vendored source tree not populated — "
                       "the audio-device resampler falls back to linear interpolation")
    else()
        message(STATUS "  libsamplerate     : NIMRTC_VENDORED_LIBSAMPLERATE=OFF — "
                       "the audio-device resampler falls back to linear interpolation")
    endif()
endfunction()

# -----------------------------------------------------------------------------
# Remote-desktop plan B11 — SVT-AV1 (the optional software AV1 encoder).
#
# SVT-AV1 has NO system fallback: L5 forbids bypassing a vendored dependency
# with a system library, and the plan's point of vendoring it is that its
# *screen-content mode* (intra block copy, `--scm`) is the feature a remote
# control needs — a system libaom would not carry it.
#
# The option is OFF by default because the build is heavy and because
# upstream's x86-64 fast paths need NASM on Windows (see the R-11 note in
# the wrapper: the build degrades to the portable C path when NASM is
# absent, and never fails because of it).
#
# When the switch is off, or the submodule is absent, the AV1 module
# compiles its "unavailable" path: the `svt_av1` row is simply NOT
# registered, and the AV1 encoder falls through to the hardware rows or
# to the software stub.
# -----------------------------------------------------------------------------
function(nimrtc_link_vendor_svt_av1 target)
    if(TARGET nimrtc_vendor_svt_av1)
        target_link_libraries(${target} PRIVATE nimrtc_vendor_svt_av1)
    endif()

    if(NIMRTC_VENDORED_SVT_AV1 AND
       EXISTS "${CMAKE_SOURCE_DIR}/src/third_party/svt-av1/src/Source/API/EbSvtAv1Enc.h")
        # Nothing to report — the SVT-AV1 encoder is in.
    elseif(NIMRTC_VENDORED_SVT_AV1)
        message(STATUS "  SVT-AV1           : vendored source tree not populated — "
                       "the software AV1 encoder is absent from the registry")
    else()
        message(STATUS "  SVT-AV1           : NIMRTC_VENDORED_SVT_AV1=OFF — "
                       "the software AV1 encoder is absent from the registry")
    endif()
endfunction()

# -----------------------------------------------------------------------------
# Remote-desktop plan B11 — libvpx (the optional software VP8 / VP9 codec).
#
# Same shape as SVT-AV1: no system fallback (L5), option OFF by default.
# libvpx upstream ships a hand-rolled `configure` script rather than a
# CMake project, so the wrapper compiles the upstream sources directly.
# -----------------------------------------------------------------------------
function(nimrtc_link_vendor_libvpx target)
    if(TARGET nimrtc_vendor_libvpx)
        target_link_libraries(${target} PRIVATE nimrtc_vendor_libvpx)
    endif()

    if(NIMRTC_VENDORED_LIBVPX AND
       EXISTS "${CMAKE_SOURCE_DIR}/src/third_party/libvpx/src/vpx/vpx_encoder.h")
        # Nothing to report — the libvpx encoder is in.
    elseif(NIMRTC_VENDORED_LIBVPX)
        message(STATUS "  libvpx            : vendored source tree not populated — "
                       "the software VP9 encoder is absent from the registry")
    else()
        message(STATUS "  libvpx            : NIMRTC_VENDORED_LIBVPX=OFF — "
                       "the software VP9 encoder is absent from the registry")
    endif()
endfunction()
