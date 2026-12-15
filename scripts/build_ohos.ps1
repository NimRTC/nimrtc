# Build the NimRTC engine for OpenHarmony (aarch64) on Windows and link
# the smoke executable against it.
#
# Requires the unpacked OpenHarmony SDK.  Set OHOS_SDK_NATIVE to its
# `native/` directory (the one holding llvm/, sysroot/, build-tools/):
#
#   $env:OHOS_SDK_NATIVE = "D:\ohos-sdk\sdk\native"
#   .\scripts\build_ohos.ps1
#
# PowerShell counterpart of scripts/build_ohos.sh (same steps, same output).
param(
    [string]$BuildDir = "",
    # Target CPU: aarch64 for real OHOS devices, x86_64 for the
    # HarmonyOS Emulator (x86_64 system image).
    [ValidateSet("aarch64", "x86_64")]
    [string]$Arch = "aarch64",
    # The OHOS profile ships the GM/T backend (GMSSL DTLS).  Off by default
    # keeps the plain build; -EnableGmSsl builds the 国密 path too.
    [switch]$EnableGmSsl
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
if (-not $BuildDir) { $BuildDir = Join-Path $Root $(if ($Arch -eq 'aarch64') { "build-ohos" } else { "build-ohos-$Arch" }) }
$GmSsl = if ($EnableGmSsl) { "ON" } else { "OFF" }

$Sdk = $env:OHOS_SDK_NATIVE
if (-not $Sdk) { throw "set OHOS_SDK_NATIVE to the OHOS SDK native/ directory" }
$Sdk = $Sdk -replace '\\', '/'
$Build = $BuildDir -replace '\\', '/'

$Clang   = "$Sdk/llvm/bin/clang.exe"
$Clangxx = "$Sdk/llvm/bin/clang++.exe"
$Sysroot = "$Sdk/sysroot"

# Native tools write progress/warnings to stderr, and under
# $ErrorActionPreference="Stop" PowerShell 5.1 turns that into a terminating
# error (e.g. a harmless CMake deprecation warning).  Relax the preference
# around the native calls and rely on $LASTEXITCODE for failure instead.
$prevEap = $ErrorActionPreference
$ErrorActionPreference = "Continue"

& $Clang --version 2>&1 | Select-Object -First 1

cmake -S $Root -B $Build -G Ninja `
    "-DCMAKE_TOOLCHAIN_FILE=$Root/cmake/toolchains/ohos-$Arch.cmake" `
    -DCMAKE_BUILD_TYPE=Debug `
    -DNIMRTC_ASAN=OFF -DNIMRTC_UBSAN=OFF `
    -DNIMRTC_VENDORED_WEBRTC_APM=OFF `
    -DNIMRTC_MODULE_WEB_TRANSPORT=OFF `
    -DNIMRTC_ENABLE_DTLS_GMSSL=$GmSsl `
    -DOHOS_STL=c++_static `
    -DNIMRTC_BUILD_TESTS=OFF -DNIMRTC_BUILD_EXAMPLES=OFF 2>&1 | Out-Host
if ($LASTEXITCODE) { exit $LASTEXITCODE }

cmake --build $Build --target nimrtc_engine 2>&1 | Out-Host
if ($LASTEXITCODE) { exit $LASTEXITCODE }

# Smoke executable: the engine plus every module archive it registers,
# the vendor archives, and the OHOS sysroot for libc.  A response file
# keeps the command line under the Windows limit.
$SmokeSrc = Join-Path $Root "tests/ohos/engine_smoke.cpp"
$SmokeOut = "$Build/ohos_smoke.exe"
$Rsp = "$Build/ohos_smoke.rsp"
$lines = @()
$lines += Get-ChildItem (Join-Path $Root "src") -Recurse -Directory -Filter include |
    ForEach-Object { "-I" + ($_.FullName -replace '\\', '/') }
$lines += "$Build/src/engine/libnimrtc_engine.a"
$lines += Get-ChildItem $Build -Recurse -Filter "libnimrtc_*.a" | ForEach-Object { $_.FullName -replace '\\', '/' }
$lines += Get-ChildItem $Build -Recurse -Filter "*.a" |
    Where-Object { $_.Name -notmatch '^libnimrtc_' } | ForEach-Object { $_.FullName -replace '\\', '/' }
$lines += "-static-libstdc++"
$lines += "-lohaudio"
$lines | Set-Content $Rsp -Encoding ascii

& $Clangxx --target="$Arch-linux-ohos" "--sysroot=$Sysroot" -std=c++20 `
    $SmokeSrc -o $SmokeOut "@$Rsp" 2>&1 | Out-Host
if ($LASTEXITCODE) { exit $LASTEXITCODE }
$ErrorActionPreference = $prevEap

Write-Host "built: $SmokeOut"
Write-Host "push with:"
Write-Host "  hdc file send $SmokeOut /data/local/tmp/ohos_smoke"
Write-Host "  hdc shell chmod +x /data/local/tmp/ohos_smoke"
Write-Host "  hdc shell /data/local/tmp/ohos_smoke"
