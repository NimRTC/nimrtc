#!/usr/bin/env bash
#
# scripts/package_ios_xcframework.sh
# ==================================
# Build NimRTC's iOS slices and assemble a *linkable* `NimRTC.xcframework`.
#
# ## Why this script exists
#
# The C9 slice produced an `NimRTC.xcframework`, but it was not something a
# consumer could use: each slice held only `libnimrtc_engine.a` (36 objects),
# no headers, and the compile of the samples in the slice referenced 110
# symbols that live in the other ~55 module archives the engine links
# privately.  A `"link nimrtc::engine and nothing else"` consumer — which is
# exactly what an Xcode target consuming an XCFramework is — failed at link
# time.  The smoke app that passed on the simulator never exercised the
# XCFramework; it was linked by CMake against the full archive list.
#
# This script closes that gap in three steps:
#
#   1. configure + build + **install** each slice with `NIMRTC_INSTALL=ON`,
#      which is how the repo already ships a header-complete tree
#      (`cmake/NimRTCInstall.cmake`): 359 headers + one archive per module
#      plus the vendored archives they need.
#
#      `NIMRTC_VENDORED_PORTAUDIO=OFF` is required on iOS: PortAudio's
#      Apple backend is Core Audio *HAL* (`AudioObjectGetPropertyData`,
#      `AudioObjectPropertyAddress`, ...), and those symbols are macOS-only
#      — the iOS SDK's AudioToolbox exposes `AudioServices*` instead.  The
#      documented iOS audio story is "no PortAudio; the synthetic device
#      path" (`docs/guides/building-on-mobile.md`), so the switch is off
#      rather than left to the platform detection.
#   2. **merge** those archives into a single `libnimrtc.a` per slice with
#      Apple's `libtool -static`, so one archive carries the whole closure.
#   3. **verify** the merge preserved every symbol, then link a probe
#      program against the merged archive *alone* — the same link line a
#      consumer has — before the XCFramework is declared good.
#
# ## The duplicate-member warnings are expected
#
# Fourteen object basenames collide across archives (`aes.c.o` in wolfSSL
# and libsrtp, `hash.c.o` in wolfSSL and libjuice, `decoder.cpp.o` in every
# codec module, ...).  `libtool` prints
# `warning same member name (...) due to use of basename` for each and then
# **keeps every member** — the merged archive has all 485 of them and the
# symbol-union check below proves no definition was dropped.  Suppressing
# the warning would hide a real regression if a future `libtool` changed
# that behaviour, so the script keeps the warning and asserts the property
# instead.
#
# ## Why the slices cannot be `lipo`'d
#
# Both the device and the simulator slice are `arm64` — same architecture,
# different Mach-O platform (2 vs 7).  `lipo` treats them as duplicates and
# refuses.  `xcrun xcodebuild -create-xcframework` is the one tool that
# understands the distinction.
#
# ## Usage
#
#   scripts/package_ios_xcframework.sh                 # full: build + package
#   scripts/package_ios_xcframework.sh --no-build     # package existing builds
#   scripts/package_ios_xcframework.sh --skip-verify  # skip the probe link
#   scripts/package_ios_xcframework.sh --output /tmp/NimRTC.xcframework
#
# Environment:
#   NINJA            path to ninja (default: `ninja` on PATH)
#   CMAKE           path to cmake (default: `cmake` on PATH)
#   NIMRTC_DEPLOYMENT_TARGET   default 16.0
#   NIMRTC_IOS_EXTRA_FRAMEWORKS  extra `-framework X` args for the probe
#
# ## The framework list
#
# A consumer of the merged archive must link the platform frameworks the
# modules reference: Metal / QuartzCore / AVFoundation / VideoToolbox for
# the Apple media paths, Core* for CoreMedia/CoreVideo, Security for the
# keychain-backed paths, and UIKit for the sink's `UIView` host surface.
# The probe link below names exactly this set, so a new module that pulls
# in a new framework shows up as a probe failure rather than as a support
# ticket.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

CMAKE="${CMAKE:-cmake}"
NINJA="${NINJA:-ninja}"
DEPLOYMENT_TARGET="${NIMRTC_DEPLOYMENT_TARGET:-16.0}"
EXTRA_FRAMEWORKS="${NIMRTC_IOS_EXTRA_FRAMEWORKS:-}"

DO_BUILD=1
DO_VERIFY=1
OUTPUT=""
STAGE=""

#
# The framework *names* a consumer needs.  See the header note above.
FRAMEWORK_NAMES=(
    AVFoundation
    CoreFoundation
    CoreGraphics
    CoreMedia
    CoreVideo
    Foundation
    Metal
    QuartzCore
    Security
    UIKit
    VideoToolbox
)
if [ -n "${EXTRA_FRAMEWORKS}" ]; then
    # shellcheck disable=SC2206
    FRAMEWORK_NAMES+=(${EXTRA_FRAMEWORKS})
fi

# Turn the names into `-framework X` argument pairs.  Kept as an array of
# single words so the expansion below needs no word-splitting.
FRAMEWORK_ARGS=()
for _fw in "${FRAMEWORK_NAMES[@]}"; do
    FRAMEWORK_ARGS+=("-framework" "${_fw}")
done
unset _fw

# ---------------------------------------------------------------------------
# Argument parsing
# ---------------------------------------------------------------------------
while [ $# -gt 0 ]; do
    case "$1" in
        --no-build)      DO_BUILD=0; shift ;;
        --skip-verify)   DO_VERIFY=0; shift ;;
        --output)        OUTPUT="$2"; shift 2 ;;
        --stage)         STAGE="$2"; shift 2 ;;
        -h|--help)
            sed -n '3,50p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
            exit 0 ;;
        *)
            echo "unknown argument: $1" >&2
            exit 2 ;;
    esac
done

OUTPUT="${OUTPUT:-${PROJECT_ROOT}/NimRTC.xcframework}"
STAGE="${STAGE:-${PROJECT_ROOT}/build/ios-xcframework}"

if [ -z "${NINJA}" ] || ! command -v "${NINJA}" >/dev/null 2>&1; then
    if [ -x /usr/local/bin/ninja ]; then NINJA=/usr/local/bin/ninja; fi
fi
command -v "${CMAKE}" >/dev/null 2>&1 || {
    echo "error: cmake not found (set CMAKE=/path/to/cmake)" >&2; exit 1; }
command -v "${NINJA}" >/dev/null 2>&1 || {
    echo "error: ninja not found (set NINJA=/path/to/ninja)" >&2; exit 1; }

log()  { printf '\n\033[1m==> %s\033[0m\n' "$*"; }
note() { printf '    %s\n' "$*"; }
die()  { printf 'error: %s\n' "$*" >&2; exit 1; }

log "NimRTC iOS XCFramework"
note "project      : ${PROJECT_ROOT}"
note "stage        : ${STAGE}"
note "output       : ${OUTPUT}"
note "deployment   : iOS ${DEPLOYMENT_TARGET}"
note "cmake / ninja: ${CMAKE} / ${NINJA}"

# ---------------------------------------------------------------------------
# Step 1 — per-slice build + install
#
# `NIMRTC_INSTALL=ON` is the repo's own packaging switch
# (cmake/NimRTCInstall.cmake): it installs every public header plus every
# `nimrtc_*` archive and the vendored archives without an upstream install
# rule (opus, portaudio, dav1d, libsamplerate, gmssl, libvpx, yuv).
# ---------------------------------------------------------------------------
build_slice() {
    local sdk="$1"          # device | simulator
    local prefix="${STAGE}/${sdk}"
    local build="${STAGE}/build-${sdk}"

    log "slice: ${sdk}"
    note "build dir     : ${build}"
    note "install prefix: ${prefix}"

    if [ "${DO_BUILD}" -eq 1 ]; then
        rm -rf "${build}" "${prefix}"
        "${CMAKE}" -S "${PROJECT_ROOT}" -B "${build}" -G Ninja \
            -DCMAKE_MAKE_PROGRAM="${NINJA}" \
            -DCMAKE_TOOLCHAIN_FILE="${PROJECT_ROOT}/cmake/toolchains/ios-arm64.cmake" \
            -DNIMRTC_IOS_SDK="${sdk}" \
            -DNIMRTC_IOS_DEPLOYMENT_TARGET="${DEPLOYMENT_TARGET}" \
            -DCMAKE_BUILD_TYPE=Release \
            -DNIMRTC_BUILD_TESTS=OFF \
            -DNIMRTC_BUILD_EXAMPLES=OFF \
            -DNIMRTC_MODULE_WEB_TRANSPORT=OFF \
            -DNIMRTC_VENDORED_WEBRTC_APM=OFF \
            -DNIMRTC_VENDORED_PORTAUDIO=OFF \
            -DNIMRTC_INSTALL=ON \
            -DCMAKE_INSTALL_PREFIX="${prefix}" \
            > "${STAGE}/configure-${sdk}.log" 2>&1 \
            || { tail -20 "${STAGE}/configure-${sdk}.log" >&2
                 die "configure failed for ${sdk} (see ${STAGE}/configure-${sdk}.log)"; }

        "${NINJA}" -C "${build}" -j"$(sysctl -n hw.ncpu 2>/dev/null || echo 4)" \
            > "${STAGE}/build-${sdk}.log" 2>&1 \
            || { tail -30 "${STAGE}/build-${sdk}.log" >&2
                 die "build failed for ${sdk} (see ${STAGE}/build-${sdk}.log)"; }

        "${CMAKE}" --install "${build}" > "${STAGE}/install-${sdk}.log" 2>&1 \
            || { tail -20 "${STAGE}/install-${sdk}.log" >&2
                 die "install failed for ${sdk}"; }
    fi

    [ -d "${prefix}/include" ] || die "no headers installed for ${sdk}"
    [ -d "${prefix}/lib" ]     || die "no archives installed for ${sdk}"

    local archives
    archives=$(find "${prefix}/lib" -name '*.a' | sort)
    [ -n "${archives}" ] || die "no .a archives installed for ${sdk}"

    note "archives      : $(printf '%s\n' "${archives}" | wc -l | tr -d ' ')"
    note "headers       : $(find "${prefix}/include" \( -name '*.h' -o -name '*.hpp' \) | wc -l | tr -d ' ')"
}

mkdir -p "${STAGE}"
build_slice device
build_slice simulator

# ---------------------------------------------------------------------------
# Step 2 — merge each slice into one archive
#
# `libtool -static` on the whole set.  The warnings about duplicate member
# names are noted in the header; step 3 proves nothing was dropped.
# ---------------------------------------------------------------------------
merge_slice() {
    local sdk="$1"
    local prefix="${STAGE}/${sdk}"
    local merged="${prefix}/libnimrtc.a"

    log "merge: ${sdk} -> $(basename "${merged}")"
    # shellcheck disable=SC2046
    xcrun --sdk "iphone$( [ "${sdk}" = simulator ] && echo simulator || echo os )" \
        libtool -static -o "${merged}" \
        $(find "${prefix}/lib" -name '*.a' | sort) \
        2> "${STAGE}/libtool-${sdk}.log" \
        || die "libtool failed for ${sdk} (see ${STAGE}/libtool-${sdk}.log)"

    local warnings
    warnings=$(grep -c 'same member name' "${STAGE}/libtool-${sdk}.log" || true)
    note "merged        : $(du -h "${merged}" | cut -f1)"
    note "members       : $(ar t "${merged}" | grep -vc '^__.SYMDEF')"
    note "dup-name warns: ${warnings} (expected; step 3 asserts nothing was lost)"
}

merge_slice device
merge_slice simulator

# ---------------------------------------------------------------------------
# Step 3 — verify the merge preserved every defined symbol
#
# The union of the per-archive definitions must equal the merged archive's
# definitions.  This is the check that turns `libtool`'s duplicate-member
# warnings from "probably fine" into a proven property.
# ---------------------------------------------------------------------------
verify_merge() {
    local sdk="$1"
    local prefix="${STAGE}/${sdk}"
    local merged="${prefix}/libnimrtc.a"
    local tmp
    tmp=$(mktemp -d)

    log "verify merge: ${sdk}"

    : > "${tmp}/inputs.txt"
    local a
    for a in $(find "${prefix}/lib" -name '*.a' | sort); do
        nm -g --defined-only "${a}" 2>/dev/null \
            | awk 'NF >= 2 && $1 ~ /^[0-9a-fA-F]+$/ {print $NF}' >> "${tmp}/inputs.txt"
    done
    sort -u -o "${tmp}/inputs.txt" "${tmp}/inputs.txt"

    nm -g --defined-only "${merged}" 2>/dev/null \
        | awk 'NF >= 2 && $1 ~ /^[0-9a-fA-F]+$/ {print $NF}' \
        | sort -u > "${tmp}/merged.txt"

    local n_in n_merged n_lost
    n_in=$(wc -l < "${tmp}/inputs.txt" | tr -d ' ')
    n_merged=$(wc -l < "${tmp}/merged.txt" | tr -d ' ')
    comm -23 "${tmp}/inputs.txt" "${tmp}/merged.txt" > "${tmp}/lost.txt"
    n_lost=$(wc -l < "${tmp}/lost.txt" | tr -d ' ')

    note "inputs symbols: ${n_in}"
    note "merged symbols: ${n_merged}"
    note "lost          : ${n_lost}"

    if [ "${n_lost}" -ne 0 ]; then
        head -20 "${tmp}/lost.txt" >&2
        rm -rf "${tmp}"
        die "${n_lost} defined symbols did not survive the ${sdk} merge"
    fi
    rm -rf "${tmp}"
}

verify_merge device
verify_merge simulator

# ---------------------------------------------------------------------------
# Step 4 — assemble the XCFramework
# ---------------------------------------------------------------------------
log "assemble: $(basename "${OUTPUT}")"
rm -rf "${OUTPUT}"
xcrun xcodebuild -create-xcframework \
    -library  "${STAGE}/device/libnimrtc.a" \
    -headers  "${STAGE}/device/include" \
    -library  "${STAGE}/simulator/libnimrtc.a" \
    -headers  "${STAGE}/simulator/include" \
    -output   "${OUTPUT}" > "${STAGE}/xcframework.log" 2>&1 \
    || { cat "${STAGE}/xcframework.log" >&2; die "create-xcframework failed"; }

for d in "${OUTPUT}"/*/; do
    note "$(basename "${d}"): $(ls "${d}" | tr '\n' ' ')"
done

# ---------------------------------------------------------------------------
# Step 5 — probe link: "link the XCFramework and nothing else"
#
# This is the consumer's link line.  It is the check the C9 slice was
# missing: the old XCFramework linked here with 110 undefined symbols.
# ---------------------------------------------------------------------------
if [ "${DO_VERIFY}" -eq 1 ]; then
    log "verify: link a consumer against the XCFramework alone"

    probe_tmp=$(mktemp -d)
    cat > "${probe_tmp}/probe.cpp" <<'PROBE'
#include <nimrtc/engine/engine.hpp>

#include <cstdio>

int main() {
    nimrtc::engine::EngineConfig cfg;
    cfg.local_bind_address = "127.0.0.1";
    nimrtc::engine::NimRTCEngine engine(cfg);
    std::printf("probe: is_open=%d\n", static_cast<int>(engine.is_open()));
    return 0;
}
PROBE

    sim_slice=$(find "${OUTPUT}" -maxdepth 1 -type d -name '*simulator*' | head -1)
    [ -n "${sim_slice}" ] || die "no simulator slice in ${OUTPUT}"

    # The headers travel inside the XCFramework (that is the point), so the
    # probe includes them from there rather than from the source tree.
    if [ ! -d "${sim_slice}/Headers" ]; then
        die "the ${sim_slice##*/} slice carries no Headers/ directory"
    fi

    set +e
    xcrun --sdk iphonesimulator clang++ \
        -target "arm64-apple-ios${DEPLOYMENT_TARGET}-simulator" \
        -std=c++20 -O0 \
        -I "${sim_slice}/Headers" \
        "${probe_tmp}/probe.cpp" \
        "${sim_slice}/libnimrtc.a" \
        "${FRAMEWORK_ARGS[@]}" \
        -o "${probe_tmp}/probe" > "${STAGE}/probe-link.log" 2>&1
    probe_rc=$?
    set -e

    if [ "${probe_rc}" -ne 0 ]; then
        grep -E 'undefined symbol|^  "' "${STAGE}/probe-link.log" | head -30 >&2
        die "a consumer cannot link the XCFramework alone (see ${STAGE}/probe-link.log)"
    fi
    note "probe linked   : $(du -h "${probe_tmp}/probe" | cut -f1)"
    rm -rf "${probe_tmp}"
else
    log "verify: skipped (--skip-verify)"
fi

log "done"
note "artefact: ${OUTPUT}"
note "logs    : ${STAGE}"
