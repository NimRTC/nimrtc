# Build the NimRTC engine for wasm32 (Emscripten) and produce a smoke
# executable that runs under Node.
#
# Requires an activated emsdk (emcc/em++ on PATH):
#   C:\emsdk\emsdk_env.bat
#
#   ./scripts/build_wasm.ps1
#
# The smoke links the engine archive plus every module archive the
# registry references, with -pthread (Emscripten workers) so the ICE
# loopback and DTLS handshake can open sockets under Node.
$ErrorActionPreference = "Stop"
$Root  = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$Build = if ($env:BUILD_DIR) { $env:BUILD_DIR } else { Join-Path $Root "build-wasm" }

cmake --preset wasm
if ($LASTEXITCODE -ne 0) { throw "cmake configure failed" }
cmake --build $Build --target nimrtc_engine
if ($LASTEXITCODE -ne 0) { throw "engine build failed" }

$SmokeSrc = Join-Path $Root "tests/wasm/wasm_smoke.cpp"
$SmokeOut = Join-Path $Build "wasm_smoke.js"
$Rsp      = Join-Path $Build "wasm_smoke.rsp"

$lines = New-Object System.Collections.Generic.List[string]
Get-ChildItem -Path (Join-Path $Root "src") -Directory -Recurse -Filter include |
    ForEach-Object { $lines.Add("-I$($_.FullName)") }
$lines.Add("$Build/src/core/libnimrtc_registry.a")
$lines.Add("$Build/src/engine/libnimrtc_engine.a")
Get-ChildItem -Path $Build -Filter 'libnimrtc_*.a' -Recurse |
    Where-Object { $_.FullName -notmatch '\\src\\(core|engine)\\' } |
    ForEach-Object { $lines.Add("$($_.FullName)") }
Get-ChildItem -Path $Build -Filter '*.a' -Recurse |
    Where-Object { $_.Name -notmatch '^libnimrtc_' } |
    ForEach-Object { $lines.Add("$($_.FullName)") }
$lines | Set-Content -Path $Rsp -Encoding ASCII

em++ -std=c++20 -O1 -pthread `
    -sALLOW_MEMORY_GROWTH=1 `
    -sEXIT_RUNTIME=1 -sPROXY_TO_PTHREAD=1 `
    --preload-file "$Root/src/third_party/wolfssl/src/certs/server-ecc.pem@/certs/server-ecc.pem" `
    --preload-file "$Root/src/third_party/wolfssl/src/certs/ecc-key.pem@/certs/ecc-key.pem" `
    $SmokeSrc -o $SmokeOut "@$Rsp"
if ($LASTEXITCODE -ne 0) { throw "smoke link failed" }

Write-Host "built: $SmokeOut"
Write-Host "run with (from the build dir; npm install ws for the socket layer):"
Write-Host "  node $SmokeOut /certs/server-ecc.pem /certs/ecc-key.pem"
