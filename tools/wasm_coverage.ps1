# tools/wasm_coverage.ps1 -- merge and report wasm coverage.
#
# The wasm unit tests are instrumented with LLVM source-based coverage when
# the `wasm` preset is configured (NIMRTC_WASM_COVERAGE=ON).  Each run writes
# a .profraw file into build-wasm/coverage through a NodeFS mount
# (tests/wasm/coverage_pre.js); this script merges them and renders an lcov
# report with the emsdk's llvm-profdata / llvm-cov.
#
# Usage:
#   ./tools/wasm_coverage.ps1                  # run the tests, then report
#   ./tools/wasm_coverage.ps1 -NoRun           # report the profiles already there
#
# Output: build-wasm/coverage/wasm-lcov.info (upload it to a coverage service
# or inspect it with `llvm-cov show`).

param(
    [switch]$NoRun,
    [string]$BuildDir = "build-wasm"
)

$ErrorActionPreference = "Stop"

# The llvm tools ship with emsdk, not with the system PATH.
$llvmBin = $null
foreach ($candidate in @("$env:EMSDK\upstream\bin", "C:\emsdk\upstream\bin")) {
    if ($candidate -and (Test-Path (Join-Path $candidate "llvm-cov.exe"))) {
        $llvmBin = $candidate
        break
    }
}
if (-not $llvmBin) {
    # Fall back to a PATH lookup.
    $cov = Get-Command llvm-cov -ErrorAction SilentlyContinue
    if ($cov) { $llvmBin = Split-Path $cov.Source }
}
if (-not $llvmBin) {
    throw "llvm-cov not found: activate emsdk or add its upstream/bin to PATH"
}

$covDir = Join-Path $BuildDir "coverage"
New-Item -ItemType Directory -Force $covDir | Out-Null
Get-ChildItem $covDir -Filter *.profraw -ErrorAction SilentlyContinue | Remove-Item -Force

# NIMRTC_COV_DIR is what coverage_pre.js mounts inside the wasm FS.
$env:NIMRTC_COV_DIR = (Resolve-Path $covDir).Path

if (-not $NoRun) {
    ctest --test-dir $BuildDir -R "wasm_test_" --output-on-failure
    if ($LASTEXITCODE -ne 0) { throw "wasm tests failed (exit $LASTEXITCODE)" }
}

$profraw = Get-ChildItem $covDir -Filter *.profraw
if (-not $profraw) {
    throw "no .profraw files in $covDir -- were the tests built with NIMRTC_WASM_COVERAGE=ON?"
}

$profdata = Join-Path $covDir "wasm.profdata"
& (Join-Path $llvmBin "llvm-profdata.exe") merge -o $profdata @($profraw.FullName)
if ($LASTEXITCODE -ne 0) { throw "llvm-profdata merge failed" }

# Collect the lcov records of every instrumented test binary.  The binary is
# the .wasm next to each test's .js; llvm-cov reads the coverage from it.
$lcov = Join-Path $covDir "wasm-lcov.info"
if (Test-Path $lcov) { Remove-Item $lcov -Force }

foreach ($wasm in Get-ChildItem (Join-Path $BuildDir "tests/wasm") -Filter "wasm_test_*.wasm") {
    $out = & (Join-Path $llvmBin "llvm-cov.exe") export $wasm.FullName `
        "--instr-profile=$profdata" --format=lcov 2>&1
    if ($LASTEXITCODE -ne 0) { throw "llvm-cov export failed for $($wasm.Name): $out" }
    # Drop the vendored gtest sources and the test drivers themselves: the
    # number is meant to say how much of NimRTC's *library* code the wasm
    # suites exercise, and a test file is 100 % covered by construction.
    $out | Where-Object { $_ -notmatch '^SF:.*(third_party|\\tests\\|\/tests\/)' } |
        Add-Content $lcov
}

Write-Host "wasm coverage -> $lcov"
