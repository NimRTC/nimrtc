#!/usr/bin/env bash
# =============================================================================
# run_gm_srtp_ci_leg.sh — local equivalent of the `gmssl-vendored / msvc`
# CI leg with the G2 patch applied (slice g2-gm-srtp-ci-leg, plan G2).
#
# The G2 patch (docs/plan/g2-ci-leg-patch.md) extends the existing
# gmssl-vendored job: the configure line gains
# -DNIMRTC_ENABLE_SRTP_SM4_GCM=ON and the build / ctest lines gain G1's
# SM4-GCM end-to-end target.  The CI leg itself is MSVC-only
# (gmssl-vendored / msvc, G2-1: same job, no new matrix dimension); this
# script is the Linux/macOS developer's local equivalent, running the SAME
# three phases with the same flags, targets and ctest filter.
#
#   configure:  cmake --preset debug -DNIMRTC_ENABLE_DTLS_GMSSL=ON
#               -DNIMRTC_ENABLE_SRTP_SM4_GCM=ON -DNIMRTC_BUILD_EXAMPLES=OFF
#               -DNIMRTC_VENDORED_WEBRTC_APM=OFF
#   build:      cmake --build --preset debug --target
#               nimrtc_dtls_seam nimrtc_gmssl_cli test_dtls_gmssl_tlcp
#               test_engine_srtp_sm4gcm_e2e -j 2
#   test:       ctest --preset tests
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
#   bash tools/run_gm_srtp_ci_leg.sh
# =============================================================================
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$repo_root"

if [ -f tests/test_engine_srtp_sm4gcm_e2e.cpp ]; then
    g1_present=1
else
    g1_present=0
fi

echo "==> configure: gmssl-vendored leg (+ NIMRTC_ENABLE_SRTP_SM4_GCM=ON)"
cmake --preset debug \
    -DNIMRTC_ENABLE_DTLS_GMSSL=ON \
    -DNIMRTC_ENABLE_SRTP_SM4_GCM=ON \
    -DNIMRTC_BUILD_EXAMPLES=OFF \
    -DNIMRTC_VENDORED_WEBRTC_APM=OFF

if [ "$g1_present" -eq 1 ]; then
    # CI verbatim build line (docs/plan/g2-ci-leg-patch.md).
    echo "==> build: GMSSL backend + TLCP test + G1 SM4-GCM e2e"
    cmake --build --preset debug \
        --target nimrtc_dtls_seam nimrtc_gmssl_cli test_dtls_gmssl_tlcp test_engine_srtp_sm4gcm_e2e -j 2
else
    # Pre-merge window: G1 is not in this tree.  Build the SM4-GCM backend
    # (nimrtc_srtp compiles sm4gcm_backend.cpp when the option is ON) and the
    # TLCP leg; the G1 e2e target is skipped with the reason printed below.
    echo "==> build: GMSSL backend + TLCP test + SM4-GCM backend (G1 target not in tree)"
    cmake --build --preset debug \
        --target nimrtc_dtls_seam nimrtc_gmssl_cli nimrtc_srtp test_dtls_gmssl_tlcp -j 2
fi

# test_dtls_gmssl_tlcp (and the G1 handshake cases) shell out to the
# vendored `gmssl` CLI for SM2 fixtures — put it on PATH first (AGENTS.md).
gmssl_bin="$(find build -type f -name gmssl 2>/dev/null | head -n1 | xargs -r dirname)"
if [ -n "$gmssl_bin" ]; then
    export PATH="$gmssl_bin:$PATH"
fi

if [ "$g1_present" -eq 1 ]; then
    # CI verbatim test line (docs/plan/g2-ci-leg-patch.md).  The filter runs
    # the whole G1 binary, so the positive control
    # (GmSrtpE2E.Positive_Sm4GcmHandshakeInstallsKeysAndRoundTripsMedia) and
    # both negative controls (GmSrtpE2E.Negative_*) are executed.
    echo "==> test: TLCP + G1 SM4-GCM e2e (positive + negative controls)"
    ctest --preset tests -R "test_dtls_gmssl_tlcp|test_engine_srtp_sm4gcm_e2e" --output-on-failure
else
    echo "==> SKIP G1 e2e: test_engine_srtp_sm4gcm_e2e is not registered in this tree"
    echo "    (slice g1-gm-srtp-e2e has not been merged here; the target lands with it)."
    echo "==> test: TLCP (G1 skipped)"
    ctest --preset tests -R test_dtls_gmssl_tlcp --output-on-failure
fi

echo "==> gm-srtp CI leg OK (exit 0)"
exit 0
