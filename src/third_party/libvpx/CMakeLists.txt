# third_party/libvpx/CMakeLists.txt
# =============================================================================
# libvpx — the WebM project's VP8 / VP9 codec (optional software codec).
#
# Vendored from: https://github.com/webmproject/libvpx (v1.17.0) under src/.
#
# WHY IT IS HERE (remote-desktop plan B11)
# ----------------------------------------
# B11 asks for an *optional* software VP9 encoder behind
# `NIMRTC_VENDORED_LIBVPX`, which defaults OFF.  libvpx is the reference
# VP9 implementation and the only one with a permissive licence
# (BSD-3-Clause) that clears the plan's RD-2 licence filter.
#
# Licence: BSD-3-Clause (see src/third_party/libvpx/src/LICENSE).  The
# notice is reproduced in the tree's NOTICE file.
#
# WHY A HAND-WRITTEN WRAPPER
# --------------------------
# Upstream libvpx ships a hand-rolled `configure` script (borrowed from
# FFmpeg), NOT a CMake project.  Its build also *requires*:
#
#   - `perl`  — every `rtcd.pl` script generates the per-function C
#               dispatch tables (vpx_dsp_rtcd_defs.pl and friends), and
#               the generated `*_rtcd.c` files are NOT checked in;
#   - `make`  — the generated Makefiles drive the compile;
#   - `yasm` / `nasm` — the x86-64 assembly fast paths.
#
# On a stock Windows CI host NONE of `perl`, `make` or `nasm` is present.
# R-11 (the plan's toolchain-graceful-degradation rule) says a vendored
# dependency that cannot build everywhere is option-gated and defaults
# OFF where it does not build — and, more precisely for this wrapper, a
# missing tool must degrade the *speed* or the *availability*, never the
# *build*.
#
# So the wrapper probes the prerequisites itself:
#
#   - `NIMRTC_VENDORED_LIBVPX=OFF`  → an empty INTERFACE target.  The
#     option is the switch; there is NO system fallback (L5 forbids
#     linking a system codec), so OFF means "not available", not "use
#     the system copy".
#   - the vendored tree absent      → an empty INTERFACE target.
#   - `perl` / `make` absent        → an empty INTERFACE target, with a
#     clear diagnostic naming the missing tool.  The build still
#     configures; the VP9 row is simply *absent* from the registry.
#   - everything present            → the upstream sources are compiled
#     directly with CMake, and the resulting static archive is
#     re-exported as `nimrtc_vendor_libvpx`.
#
# WHY THE SOURCES ARE COMPILED DIRECTLY
# -------------------------------------
# The upstream Makefile build depends on the generated Makefiles and on
# `make` itself, so it cannot be driven from CMake on a host without
# `make`.  Compiling the upstream translation units directly from CMake
# (the same pattern the openh264 / dav1d wrappers use) removes the
# `make` dependency; the `perl` dependency remains for the `rtcd.pl`
# generators, so the wrapper *pre-generates* the `*_rtcd.c` files with
# perl at configure time when perl is available.
#
# The assembler is never required: upstream's assembly is optional, and
# the wrapper builds the portable C path only (`--disable-asm`).
# =============================================================================

set(_src_dir "${CMAKE_CURRENT_SOURCE_DIR}/src")

# The vendored switch is the "use the vendored source build" contract.
# There is NO system fallback (L5 forbids linking a system codec), so
# switching it off means the codec is simply not available and the
# registry falls through to the VP9 software stub.
if(NOT NIMRTC_VENDORED_LIBVPX)
    add_library(nimrtc_vendor_libvpx INTERFACE)
    add_library(nimrtc::vendor::libvpx ALIAS nimrtc_vendor_libvpx)
    set(NIMRTC_VENDORED_LIBVPX_AVAILABLE OFF CACHE INTERNAL
        "The vendored libvpx codec was actually built (needs a perl interpreter)")
    return()
endif()

if(NOT EXISTS "${_src_dir}/vpx/vpx_encoder.h")
    # The submodule is not populated.  Declare an empty stub target so the
    # configure step succeeds; a consumer that links it fails at link time
    # with a clear "unresolved external" rather than a CMake error.
    add_library(nimrtc_vendor_libvpx INTERFACE)
    add_library(nimrtc::vendor::libvpx ALIAS nimrtc_vendor_libvpx)
    target_compile_definitions(nimrtc_vendor_libvpx INTERFACE NIMRTC_USE_LIBVPX=0)
    return()
endif()

# -----------------------------------------------------------------------------
# Probe the toolchain.
#
# `perl` is mandatory: upstream's `rtcd.pl` generators produce the
# per-function C dispatch tables, and those generated files are not
# checked in.  Without perl the codec cannot be built at all — so the
# wrapper degrades to the empty stub rather than failing the configure
# step (R-11).
#
# `make` is *not* needed: the wrapper compiles the upstream translation
# units directly with CMake.
# -----------------------------------------------------------------------------
find_program(NIMRTC_LIBVPX_PERL_EXE
             NAMES perl perl.exe
             HINTS "$ENV{ProgramFiles}/Git/usr/bin"
             DOC "Perl interpreter (libvpx's rtcd.pl code generators require it)")

if(NOT NIMRTC_LIBVPX_PERL_EXE)
    message(STATUS "  libvpx            : perl not found — the software VP9 "
                   "encoder is absent from the registry (R-11: the build "
                   "degrades, it does not fail)")
    add_library(nimrtc_vendor_libvpx INTERFACE)
    add_library(nimrtc::vendor::libvpx ALIAS nimrtc_vendor_libvpx)
    target_compile_definitions(nimrtc_vendor_libvpx INTERFACE NIMRTC_USE_LIBVPX=0)
    set(NIMRTC_VENDORED_LIBVPX_AVAILABLE OFF CACHE INTERNAL
        "The vendored libvpx codec was actually built (needs a perl interpreter)")
    return()
endif()

message(STATUS "  libvpx            : perl found (${NIMRTC_LIBVPX_PERL_EXE})")

# -----------------------------------------------------------------------------
# The upstream source layout.
#
# libvpx's own build splits the sources into three sets, all of which are
# needed:
#
#   vpx/     — the codec-independent core (bitstream, decoder, encoder
#              plumbing, the public API in vpx/vpx_encoder.h and
#              vpx/vpx_decoder.h)
#   vpx_dsp/ — the SIMD kernels
#   vp8/     — the VP8 codec
#   vp9/     — the VP9 codec
#   third_party/ — the bundled dependencies (libyuv, pthreadpool-ish
#              shims)
#
# The list is generated by globbing rather than by a hand-maintained
# list, because upstream adds and removes files between releases and a
# stale hand-written list is a silent build break.
# -----------------------------------------------------------------------------

# Portable-C source set (upstream `--disable-asm` shape): every
# translation unit lives either at a module root or under generic/; the
# arch-specific subtrees (x86/, mips/, arm/, ...) are dropped wholesale
# and their generic/ counterparts cover the same symbols.
file(GLOB_RECURSE _nimrtc_libvpx_sources
     "${_src_dir}/vpx/*.c"
     "${_src_dir}/vpx_mem/*.c"
     "${_src_dir}/vpx_scale/generic/*.c"
     "${_src_dir}/vpx_scale/vpx_scale_rtcd.c"
     "${_src_dir}/vpx_util/vpx_thread.c"
     "${_src_dir}/vpx_util/vpx_write_yuv_frame.c"
     "${_src_dir}/vpx_dsp/*.c"
     "${_src_dir}/vp8/*.c"
     "${_src_dir}/vp9/*.c")

# Drop every arch-specific subtree; none of it is needed by the portable
# build and most of it needs an assembler or intrinsics headers.
list(FILTER _nimrtc_libvpx_sources EXCLUDE
     REGEX "/(x86|mips|arm|aarch64|ppc|loongarch|neon)/")

# RTCD dispatch headers (vp8_rtcd.h, vp9_rtcd.h, vpx_dsp_rtcd.h,
# vpx_scale_rtcd.h) are generated by upstream build/make/rtcd.pl from the
# *_defs.pl DSL files — exactly as libs.mk's rtcd_h_template does.  The
# checked-in *_rtcd.c stubs #include those headers, so they stay in the
# source list and the generated headers go on the include path.
set(_nimrtc_libvpx_rtcd_gen_dir "${CMAKE_CURRENT_BINARY_DIR}/rtcd")
file(MAKE_DIRECTORY "${_nimrtc_libvpx_rtcd_gen_dir}")

# rtcd.pl reads CONFIG_*/HAVE_*=yes lines from this file to decide which
# function families exist.  Portable build: VP8+VP9 encoders/decoders on,
# assembler/high-bit-depth/postproc off.
set(_nimrtc_libvpx_rtcd_config "${CMAKE_CURRENT_BINARY_DIR}/rtcd_config.txt")
file(WRITE "${_nimrtc_libvpx_rtcd_config}"
"CONFIG_VP8=yes
CONFIG_VP8_ENCODER=yes
CONFIG_VP8_DECODER=yes
CONFIG_VP9=yes
CONFIG_VP9_ENCODER=yes
CONFIG_VP9_DECODER=yes
CONFIG_ENCODERS=yes
CONFIG_DECODERS=yes
CONFIG_SPATIAL_RESAMPLING=yes
CONFIG_TEMPORAL_DENOISING=yes
CONFIG_VP9_TEMPORAL_DENOISING=yes
")

set(_nimrtc_libvpx_rtcd_headers)
foreach(_rtcd IN ITEMS
        "vp8_rtcd|${_src_dir}/vp8/common/rtcd_defs.pl"
        "vp9_rtcd|${_src_dir}/vp9/common/vp9_rtcd_defs.pl"
        "vpx_dsp_rtcd|${_src_dir}/vpx_dsp/vpx_dsp_rtcd_defs.pl"
        "vpx_scale_rtcd|${_src_dir}/vpx_scale/vpx_scale_rtcd.pl")
    string(REPLACE "|" ";" _rtcd_parts "${_rtcd}")
    list(GET _rtcd_parts 0 _rtcd_sym)
    list(GET _rtcd_parts 1 _rtcd_defs)
    set(_rtcd_out "${_nimrtc_libvpx_rtcd_gen_dir}/${_rtcd_sym}.h")
    add_custom_command(
        OUTPUT "${_rtcd_out}"
        COMMAND "${CMAKE_COMMAND}"
                "-DPERL_EXE=${NIMRTC_LIBVPX_PERL_EXE}"
                "-DRTCD_SCRIPT=${_src_dir}/build/make/rtcd.pl"
                "-DRTCD_DEFS=${_rtcd_defs}"
                "-DRTCD_CONFIG=${_nimrtc_libvpx_rtcd_config}"
                "-DRTCD_SYM=${_rtcd_sym}"
                "-DRTCD_OUT=${_rtcd_out}"
                "-DRTCD_STRIP_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/cmake/StripCR.pl"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/GenerateRtcd.cmake"
        DEPENDS "${_rtcd_defs}"
                "${_nimrtc_libvpx_rtcd_config}"
                "${_src_dir}/build/make/rtcd.pl"
                "${CMAKE_CURRENT_SOURCE_DIR}/cmake/GenerateRtcd.cmake"
                "${CMAKE_CURRENT_SOURCE_DIR}/cmake/StripCR.pl"
        COMMENT "Generating ${_rtcd_sym}.h"
        VERBATIM)
    list(APPEND _nimrtc_libvpx_rtcd_headers "${_rtcd_out}")
endforeach()

# -----------------------------------------------------------------------------
# The configuration header.
#
# libvpx's sources include "vpx/vpx_config.h", which upstream's build
# generates from `build/mk/config.h.in`.  The wrapper writes a minimal
# but *correct* one: it enables the features NimRTC needs and disables
# everything that would need an assembler or a system library.
#
# The generated header is written into the binary tree — the vendored
# source tree is never modified (the submodule must stay vendor-clean).
# -----------------------------------------------------------------------------
set(_cfg_dir "${CMAKE_CURRENT_BINARY_DIR}/include/vpx")
file(MAKE_DIRECTORY "${_cfg_dir}")
set(_cfg "${_cfg_dir}/vpx_config.h")

file(WRITE "${_cfg}"
"/* Generated by NimRTC's libvpx wrapper — do not edit. */
#ifndef VPX_CONFIG_H
#define VPX_CONFIG_H

#define RESTRICT
#define INLINE

#define CONFIG_ASM 0
#define CONFIG_EXTERNAL_BUILD 1
#define CONFIG_ENCODERS 1
#define CONFIG_DECODERS 1
#define CONFIG_MULTITHREAD 0
#define CONFIG_PTHREADS 0
#define HAVE_PTHREAD_H 0
#define HAVE_PTHREAD 0
#define CONFIG_RUNTIME_CPU_DETECT 0
#define CONFIG_SPATIAL_RESAMPLING 1
#define CONFIG_VP8 1
#define CONFIG_VP8_ENCODER 1
#define CONFIG_VP8_DECODER 1
#define CONFIG_VP9 1
#define CONFIG_VP9_ENCODER 1
#define CONFIG_VP9_DECODER 1
#define CONFIG_VP9_HIGHBITDEPTH 0
#define CONFIG_VP9_POSTPROC 0
#define CONFIG_POSTPROC 0
#define CONFIG_TEMPORAL_DENOISING 1
#define CONFIG_VP9_TEMPORAL_DENOISING 1
#define CONFIG_REALTIME_ONLY 0
#define CONFIG_INTERNAL_STATS 0
#define CONFIG_EMULATE_HARDWARE 0
#define CONFIG_BITSTREAM_DEBUG 0
#define CONFIG_MISMATCH_DEBUG 0
#define CONFIG_UNIT_TESTS 0
#define CONFIG_ERROR_CONCEALMENT 0
#define CONFIG_MULTI_RES_ENCODING 0
#define CONFIG_OS_SUPPORT 0

#define HAVE_MMX 1
#define HAVE_SSE 1
#define HAVE_SSE2 1
#define HAVE_SSE3 1
#define HAVE_SSSE3 1
#define HAVE_SSE4_1 1
#define HAVE_X86_ASM 0
#define HAVE_X86_64 1
#define VPX_ARCH_X86 0
#if defined(_M_X64) || defined(_M_AMD64) || defined(__x86_64__)
#define VPX_ARCH_X86_64 1
#else
#define VPX_ARCH_X86_64 0
#endif

#define HAVE_STDINT_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRING_H 1
#define HAVE_UNISTD_H 0
#define HAVE_SYS_TYPES_H 0
#define HAVE_SYS_TIME_H 0
#define HAVE_SYS_MMAN_H 0
#define HAVE_SYS_SOCKET_H 0
#define HAVE_LINUX_IOMUX_H 0
#define HAVE_PTHREAD_SETNAME_NP 0
#define EXPORT

#define SIZEOF_POINTER ${CMAKE_SIZEOF_VOID_P}
#define VPX_VERSION \"1.17.0\"

#endif /* VPX_CONFIG_H */
")

# Upstream sources include both <vpx/vpx_config.h> and "./vpx_config.h"
# (the latter resolves against the include dirs). Provide both layouts.
file(COPY_FILE "${_cfg}" "${CMAKE_CURRENT_BINARY_DIR}/include/vpx_config.h"
     ONLY_IF_DIFFERENT)

# Upstream also includes "./vpx_version.h" / "vpx_version.h" (generated by
# build/make/version.sh from CHANGELOG). Emit the v1.17.0 equivalent.
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/include/vpx_version.h"
"// This file is generated. Do not edit.\n"
"#ifndef VPX_VERSION_H_\n"
"#define VPX_VERSION_H_\n"
"#define VERSION_MAJOR  1\n"
"#define VERSION_MINOR  17\n"
"#define VERSION_PATCH  0\n"
"#define VERSION_EXTRA  \"\"\n"
"#define VERSION_PACKED ((VERSION_MAJOR<<16)|(VERSION_MINOR<<8)|(VERSION_PATCH))\n"
"#define VERSION_STRING_NOSP \"v1.17.0\"\n"
"#define VERSION_STRING      \" v1.17.0\"\n"
"#endif  // VPX_VERSION_H_\n"
)

# -----------------------------------------------------------------------------
# The library.
# -----------------------------------------------------------------------------
add_custom_target(nimrtc_libvpx_rtcd_headers DEPENDS ${_nimrtc_libvpx_rtcd_headers})

# vp8/common/x86/vp8_asm_stubs.c is a C file but declares asm-only symbols the
# portable build does not provide; drop it like its .asm siblings.
list(FILTER _nimrtc_libvpx_sources EXCLUDE REGEX "vp8_asm_stubs\\.c$")

# Files upstream only compiles under CONFIG_POSTPROC / CONFIG_MULTITHREAD /
# CONFIG_ERROR_CONCEALMENT (see vp8_common.mk / vp8dx.mk / vp8cx.mk). This
# portable wrapper disables all three, so they must not be globbed in.
list(FILTER _nimrtc_libvpx_sources EXCLUDE
     REGEX "(mfqe|postproc|threading|error_concealment|ethreading|mr_dissim)\\.c$")

add_library(nimrtc_vendor_libvpx STATIC
    ${_nimrtc_libvpx_sources})
add_dependencies(nimrtc_vendor_libvpx nimrtc_libvpx_rtcd_headers)

add_library(nimrtc::vendor::libvpx ALIAS nimrtc_vendor_libvpx)

target_include_directories(nimrtc_vendor_libvpx SYSTEM PUBLIC
    $<BUILD_INTERFACE:${_src_dir}>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/include>)

# The generated `*_rtcd.c` files include their siblings by relative path,
# so the *source* directories must be on the include path too.
target_include_directories(nimrtc_vendor_libvpx SYSTEM PRIVATE
    "${_src_dir}"
    "${_src_dir}/vpx"
    "${_src_dir}/vpx_dsp"
    "${_src_dir}/vp8"
    "${_src_dir}/vp8/common"
    "${_src_dir}/vp9"
    "${_src_dir}/vp9/common"
    "${_src_dir}/vpx_scale"
    "${_src_dir}/vpx_util"
    "${_nimrtc_libvpx_rtcd_gen_dir}")

target_compile_definitions(nimrtc_vendor_libvpx PUBLIC NIMRTC_USE_LIBVPX=1)

# The wrapper built the real codec: tell the consumers so they compile the
# encoder body and register the `libvpx_vp9` row.
set(NIMRTC_VENDORED_LIBVPX_AVAILABLE ON CACHE INTERNAL
    "The vendored libvpx codec was actually built (needs a perl interpreter)")

# Upstream's sources are not NimRTC's code: they must not be subject to
# NimRTC's own -Werror warning set.
if(MSVC)
    target_compile_options(nimrtc_vendor_libvpx PRIVATE /w)
else()
    target_compile_options(nimrtc_vendor_libvpx PRIVATE -w)
endif()

# The MSVC runtime must match the rest of the tree: upstream is built as
# part of the same process as every NimRTC target, so a /MD vs /MDd split
# produces two CRT heaps and an LNK4098 at link time.
if(MSVC AND CMAKE_MSVC_RUNTIME_LIBRARY)
    set_target_properties(nimrtc_vendor_libvpx PROPERTIES
        MSVC_RUNTIME_LIBRARY "${CMAKE_MSVC_RUNTIME_LIBRARY}")
endif()
