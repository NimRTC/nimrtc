#!/usr/bin/env bash
# Build the NimRTC engine for OpenHarmony (aarch64) and produce a smoke
# executable that links against it.
#
# Requires the unpacked OpenHarmony SDK.  Point OHOS_SDK_NATIVE at its
# `native/` directory (the one holding llvm/, sysroot/, build-tools/).
#
#   OHOS_SDK_NATIVE=/path/to/ohos-sdk/windows/native ./scripts/build_ohos.sh
#
# Set ENABLE_GMSSL=ON to also build the GM/T DTLS backend (GMSSL), which
# the OHOS profile selects with `EngineConfig::dtls_name = "gmssl"`.
#
# The smoke binary links libc++ statically (OHOS_STL=c++_static) so its
# only dynamic dependency is libc.so -- the device does not have to expose
# libc++.so at a known path.
#
# The engine drives ICE/DTLS/SRTP through the plugin registry; the smoke
# binary opens a session, closes it, and exercises a few threads so a
# broken musl/threads port shows up immediately when it runs on device.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SDK="${OHOS_SDK_NATIVE:?set OHOS_SDK_NATIVE to the OHOS SDK native/ directory}"
# Target CPU: aarch64 for real OHOS devices (default), x86_64 for the
# HarmonyOS Emulator (x86_64 system image).
ARCH="${OHOS_ARCH:-aarch64}"
BUILD="${BUILD_DIR:-$ROOT/build-ohos}"
if [ "${ARCH}" != "aarch64" ] && [ -z "${BUILD_DIR:-}" ]; then
    BUILD="$ROOT/build-ohos-$ARCH"
fi
CLANG="$SDK/llvm/bin/clang"
CLANGXX="$SDK/llvm/bin/clang++"
SYSROOT="$SDK/sysroot"

"$CLANG" --version | head -1

cmake -S "$ROOT" -B "$BUILD" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/toolchains/ohos-$ARCH.cmake" \
    -DCMAKE_BUILD_TYPE=Debug \
    -DNIMRTC_ASAN=OFF -DNIMRTC_UBSAN=OFF \
    -DNIMRTC_VENDORED_WEBRTC_APM=OFF \
    -DNIMRTC_MODULE_WEB_TRANSPORT=OFF \
    -DNIMRTC_ENABLE_DTLS_GMSSL="${ENABLE_GMSSL:-OFF}" \
    -DOHOS_STL=c++_static \
    -DNIMRTC_BUILD_TESTS=OFF -DNIMRTC_BUILD_EXAMPLES=OFF

cmake --build "$BUILD" --target nimrtc_engine

# Smoke executable: static libs from the build tree, OHOS sysroot for libc.
#
# The archive set is the engine plus every module archive it registers
# (the registry references all of them) and the vendor archives.  A
# response file keeps the command line short on Windows.
SMOKE_SRC="$ROOT/tests/ohos/engine_smoke.cpp"
SMOKE_OUT="$BUILD/ohos_smoke"
RSP="$BUILD/ohos_smoke.rsp"
{
    # Registry first, then every module archive: the linker resolves
    # symbols left to right, and the registrars in libnimrtc_registry.a
    # reference symbols defined in the individual module archives.
    for inc in $(find "$ROOT/src" -type d -name include); do
        echo "-I$inc"
    done
    echo "$BUILD/src/core/libnimrtc_registry.a"
    echo "$BUILD/src/engine/libnimrtc_engine.a"
    find "$BUILD" -name 'libnimrtc_*.a' ! -path '*/src/core/*' ! -path '*/src/engine/*'
    find "$BUILD" \( -name '*.a' ! -name 'libnimrtc_*' \)
    echo "-static-libstdc++"
} > "$RSP"

"$CLANGXX" --target="$ARCH-linux-ohos" --sysroot="$SYSROOT" -std=c++20 \
    "$SMOKE_SRC" -o "$SMOKE_OUT" "@$RSP" -lohaudio

echo "built: $SMOKE_OUT"
echo "push with:"
echo "  hdc file send $SMOKE_OUT /data/local/tmp/ohos_smoke"
echo "  hdc shell chmod +x /data/local/tmp/ohos_smoke"
echo "  hdc shell /data/local/tmp/ohos_smoke"
