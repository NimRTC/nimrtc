# Build the NimRTC engine for wasm32 (Emscripten) and the runtime smoke.
#
# Requires an activated emsdk (emcc/em++ on PATH):
#   C:\emsdk\emsdk_env.bat
#
#   ./scripts/build_wasm.ps1
#
# The smoke is an ordinary CMake target (tests/wasm/CMakeLists.txt), so the
# link order is the one CMake computes from the dependency graph -- no
# `find`-based archive list, no dependence on filesystem traversal order.
$ErrorActionPreference = "Stop"
$Root  = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$Build = if ($env:BUILD_DIR) { $env:BUILD_DIR } else { Join-Path $Root "build-wasm" }

emcmake cmake -S $Root -B $Build --preset wasm
if ($LASTEXITCODE -ne 0) { throw "cmake configure failed" }
cmake --build $Build --target nimrtc_wasm_smoke
if ($LASTEXITCODE -ne 0) { throw "smoke build failed" }

Write-Host "built: $Build/tests/wasm/nimrtc_wasm_smoke.js"
Write-Host "run with (from $Build/tests/wasm; npm install ws for the socket layer):"
Write-Host "  node nimrtc_wasm_smoke.js /certs/server-ecc.pem /certs/ecc-key.pem"
