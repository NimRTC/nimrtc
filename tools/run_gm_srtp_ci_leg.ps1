# =============================================================================
# run_gm_srtp_ci_leg.ps1 — local equivalent of the `gmssl-vendored / msvc`
# CI leg with the G2 patch applied (slice g2-gm-srtp-ci-leg, plan G2).
#
# The G2 patch (docs/plan/g2-ci-leg-patch.md) extends the existing
# gmssl-vendored job: the configure line gains
# -DNIMRTC_ENABLE_SRTP_SM4_GCM=ON and the build / ctest lines gain G1's
# SM4-GCM end-to-end target.  This script runs the SAME three command
# sequences locally, so a developer can prove what the patched job will
# run before the orchestrator pastes the patch into .github/workflows/ci.yml.
#
#   configure:  cmake --preset debug.msvc -DNIMRTC_ENABLE_DTLS_GMSSL=ON
#               -DNIMRTC_ENABLE_SRTP_SM4_GCM=ON -DNIMRTC_BUILD_EXAMPLES=OFF
#               -DNIMRTC_VENDORED_WEBRTC_APM=OFF
#   build:      cmake --build --preset debug.msvc --target
#               nimrtc_dtls_seam nimrtc_gmssl_cli test_dtls_gmssl_tlcp
#               test_engine_srtp_sm4gcm_e2e -j 2
#   test:       ctest --preset tests.msvc
#               -R "test_dtls_gmssl_tlcp|test_engine_srtp_sm4gcm_e2e"
#               --output-on-failure
#
# G1 preflight: test_engine_srtp_sm4gcm_e2e is owned by slice
# g1-gm-srtp-e2e.  Until that slice is merged into the tree the target is
# absent.  The script then verifies what IS present — the SM4-GCM backend
# (nimrtc_srtp compiles sm4gcm_backend.cpp when the option is ON) and the
# existing TLCP test — and reports the G1 skip with the reason.  When G1 is
# present the script executes the CI command sequence verbatim (DoD:
# "补丁文档与脚本命令序列逐字一致").
#
# Usage (from anywhere):
#   pwsh -NoProfile -File tools/run_gm_srtp_ci_leg.ps1
# =============================================================================

$ErrorActionPreference = "Stop"
Set-Location (Join-Path $PSScriptRoot "..")

$g1TestSource = Join-Path (Get-Location) "tests\test_engine_srtp_sm4gcm_e2e.cpp"
$g1Present    = Test-Path $g1TestSource

Write-Host "==> configure: gmssl-vendored / msvc (+ NIMRTC_ENABLE_SRTP_SM4_GCM=ON)"
cmake --preset debug.msvc `
    -DNIMRTC_ENABLE_DTLS_GMSSL=ON `
    -DNIMRTC_ENABLE_SRTP_SM4_GCM=ON `
    -DNIMRTC_BUILD_EXAMPLES=OFF `
    -DNIMRTC_VENDORED_WEBRTC_APM=OFF
if ($LASTEXITCODE -ne 0) { throw "configure failed ($LASTEXITCODE)" }

if ($g1Present) {
    # CI verbatim build line (docs/plan/g2-ci-leg-patch.md).
    Write-Host "==> build: GMSSL backend + TLCP test + G1 SM4-GCM e2e"
    cmake --build --preset debug.msvc `
        --target nimrtc_dtls_seam nimrtc_gmssl_cli test_dtls_gmssl_tlcp test_engine_srtp_sm4gcm_e2e -j 2
} else {
    # Pre-merge window: G1 is not in this tree.  Build the SM4-GCM backend
    # (nimrtc_srtp compiles sm4gcm_backend.cpp when the option is ON) and the
    # TLCP leg; the G1 e2e target is skipped with the reason printed below.
    Write-Host "==> build: GMSSL backend + TLCP test + SM4-GCM backend (G1 target not in tree)"
    cmake --build --preset debug.msvc `
        --target nimrtc_dtls_seam nimrtc_gmssl_cli nimrtc_srtp test_dtls_gmssl_tlcp -j 2
}
if ($LASTEXITCODE -ne 0) { throw "build failed ($LASTEXITCODE)" }

# test_dtls_gmssl_tlcp (and the G1 handshake cases) shell out to the
# vendored `gmssl` CLI for SM2 fixtures — put it on PATH first (AGENTS.md).
$gmsslBin = Get-ChildItem -Recurse -Filter gmssl.exe build |
    Select-Object -First 1 -ExpandProperty DirectoryName
if ($gmsslBin) { $env:PATH = "$gmsslBin;$env:PATH" }

if ($g1Present) {
    # CI verbatim test line (docs/plan/g2-ci-leg-patch.md).  The filter runs
    # the whole G1 binary, so the positive control
    # (GmSrtpE2E.Positive_Sm4GcmHandshakeInstallsKeysAndRoundTripsMedia) and
    # both negative controls (GmSrtpE2E.Negative_*) are executed.
    Write-Host "==> test: TLCP + G1 SM4-GCM e2e (positive + negative controls)"
    ctest --preset tests.msvc -R "test_dtls_gmssl_tlcp|test_engine_srtp_sm4gcm_e2e" --output-on-failure
} else {
    Write-Host "==> SKIP G1 e2e: test_engine_srtp_sm4gcm_e2e is not registered in this tree"
    Write-Host "    (slice g1-gm-srtp-e2e has not been merged here; the target lands with it)."
    Write-Host "==> test: TLCP (G1 skipped)"
    ctest --preset tests.msvc -R test_dtls_gmssl_tlcp --output-on-failure
}
if ($LASTEXITCODE -ne 0) { throw "ctest failed ($LASTEXITCODE)" }

Write-Host "==> gm-srtp CI leg OK (exit 0)"
exit 0
