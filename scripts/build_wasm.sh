# Build the NimRTC engine for wasm32 (Emscripten) and produce a smoke
# executable that runs under Node.
#
# Requires an activated emsdk (emcc/em++ on PATH):
#   C:\emsdk\emsdk_env.bat            (Windows)
#   source /path/to/emsdk/emsdk_env.sh (Linux/macOS)
#
#   ./scripts/build_wasm.sh
#
# The smoke links the engine archive plus every module archive the
# registry references, with -pthread (Emscripten workers) so the ICE
# loopback and DTLS handshake can open sockets under Node.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${BUILD_DIR:-$ROOT/build-wasm}"

cmake -S "$ROOT" -B "$BUILD" --preset wasm
cmake --build "$BUILD" --target nimrtc_engine

SMOKE_SRC="$ROOT/tests/wasm/wasm_smoke.cpp"
SMOKE_OUT="$BUILD/wasm_smoke.js"
RSP="$BUILD/wasm_smoke.rsp"
{
    for inc in $(find "$ROOT/src" -type d -name include); do
        echo "-I$inc"
    done
    echo "$BUILD/src/core/libnimrtc_registry.a"
    echo "$BUILD/src/engine/libnimrtc_engine.a"
    find "$BUILD" -name 'libnimrtc_*.a' ! -path '*/src/core/*' ! -path '*/src/engine/*'
    find "$BUILD" \( -name '*.a' ! -name 'libnimrtc_*' \)
} > "$RSP"

# -pthread:    Emscripten workers; libjuice's recv thread needs them.
# --preload-file: the wolfSSL test certs land at /certs in the virtual FS.
em++ -std=c++20 -O1 -pthread \
    -sALLOW_MEMORY_GROWTH=1 \
    -sEXIT_RUNTIME=1 -sPROXY_TO_PTHREAD=1 \
    --preload-file "$ROOT/src/third_party/wolfssl/src/certs/server-ecc.pem@/certs/server-ecc.pem" \
    --preload-file "$ROOT/src/third_party/wolfssl/src/certs/ecc-key.pem@/certs/ecc-key.pem" \
    "$SMOKE_SRC" -o "$SMOKE_OUT" "@$RSP"

echo "built: $SMOKE_OUT"
echo "run with (from the build dir; npm install ws for the socket layer):"
echo "  node $SMOKE_OUT /certs/server-ecc.pem /certs/ecc-key.pem"
