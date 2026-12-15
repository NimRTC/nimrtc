# Build the NimRTC engine for wasm32 (Emscripten) and the runtime smoke.
#
# Requires an activated emsdk (emcc/em++ on PATH):
#   C:\emsdk\emsdk_env.bat            (Windows)
#   source /path/to/emsdk/emsdk_env.sh (Linux/macOS)
#
#   ./scripts/build_wasm.sh
#
# The smoke is an ordinary CMake target (tests/wasm/CMakeLists.txt), so the
# link order is the one CMake computes from the dependency graph -- no
# `find`-based archive list, no dependence on filesystem traversal order.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${BUILD_DIR:-$ROOT/build-wasm}"

emcmake cmake -S "$ROOT" -B "$BUILD" --preset wasm
cmake --build "$BUILD" --target nimrtc_wasm_smoke

echo "built: $BUILD/tests/wasm/nimrtc_wasm_smoke.js"
echo "run with (from $BUILD/tests/wasm; npm install ws for the socket layer):"
echo "  node nimrtc_wasm_smoke.js /certs/server-ecc.pem /certs/ecc-key.pem"
