# g2-ci-leg-patch — the `gmssl-vendored / msvc` CI patch (verbatim)

Slice `g2-gm-srtp-ci-leg` (plan **G2**) extends the existing
`gmssl-vendored / msvc` job so it builds the SM4-GCM SRTP backend and runs
G1's SM4-GCM end-to-end proof.  G2-1 decided: **together in the existing
job**, not a new job — the job already builds the vendored GmSSL.

`.github/workflows/ci.yml` is in the kernel protection domain (C5/C8), so
**this slice does not write it**.  The orchestrator applies the patch below
by hand, outside the slice, serially with B4's out-of-slice wiring.  The
slice's local scripts (`tools/run_gm_srtp_ci_leg.ps1` / `.sh`) run the
**same** command sequence, so the patch is verified before it is pasted.
After a manual apply, a green job is out-of-slice acceptance (not in this
slice's DoD); if the job goes red, roll back **the patch**, not the code.

- **File**: `.github/workflows/ci.yml`
- **Job id**: `gmssl-vendored` (unchanged)
- **Job name**: `gmssl-vendored / msvc` (unchanged)

## What changes

Three steps inside the `gmssl-vendored` job:

1. **Configure (GMSSL ON)** → the configure line gains
   `-DNIMRTC_ENABLE_SRTP_SM4_GCM=ON`.
2. **Build GMSSL backend + TLCP test** → the target list gains
   `test_engine_srtp_sm4gcm_e2e` (G1's engine-level e2e proof; links
   `nimrtc::srtp`, which compiles `sm4gcm_backend.cpp`).
3. **Run TLCP test** → the ctest filter becomes
   `-R "test_dtls_gmssl_tlcp|test_engine_srtp_sm4gcm_e2e"`.  The regex runs
   the whole G1 binary, so the **positive control**
   (`GmSrtpE2E.Positive_Sm4GcmHandshakeInstallsKeysAndRoundTripsMedia`) and
   both **negative controls** (`GmSrtpE2E.Negative_ProfileMismatchFailsNamedWithoutKeysOrMedia`,
   `GmSrtpE2E.Negative_UnknownProfileIsRejectedAtOpen`) execute.  The
   existing `test_dtls_gmssl_tlcp` stays in the filter (TLCP non-regression,
   same job, sequential).  `--output-on-failure` is retained (failure
   visibility, unchanged convention).

## Replacement (verbatim)

Replace the three steps below **as one block**:

```yaml
      - name: Configure (GMSSL ON)
        # NIMRTC_VENDORED_WEBRTC_APM=OFF: this leg is about the GMSSL DTLS
        # backend, not the 3A stack.  The WebRTC APM prebuilt archive is
        # not present on a CI runner (it is produced by the release
        # workflow's out-of-tree meson prebuild), and the default ON
        # contract hard-fails at configure time when the archive is
        # missing.  Every other CI leg passes the same flag.
        run: cmake --preset debug.msvc -DNIMRTC_ENABLE_DTLS_GMSSL=ON -DNIMRTC_BUILD_EXAMPLES=OFF -DNIMRTC_VENDORED_WEBRTC_APM=OFF

      - name: Build GMSSL backend + TLCP test
        run: cmake --build --preset debug.msvc --target nimrtc_dtls_seam nimrtc_gmssl_cli test_dtls_gmssl_tlcp -j 2

      - name: Run TLCP test
        # test_dtls_gmssl_tlcp shells out to `gmssl sm2keygen`/`gmssl certgen`
        # for SM2 fixtures — put the vendored CLI on PATH first.
        run: |
          $gmsslBin = Get-ChildItem -Recurse -Filter gmssl.exe build | Select-Object -First 1 -ExpandProperty DirectoryName
          if ($gmsslBin) { $env:PATH = "$gmsslBin;$env:PATH" }
          ctest --preset tests.msvc -R test_dtls_gmssl_tlcp --output-on-failure
```

with:

```yaml
      - name: Configure (GMSSL + SM4-GCM ON)
        # NIMRTC_VENDORED_WEBRTC_APM=OFF: this leg is about the GMSSL DTLS
        # backend, not the 3A stack.  The WebRTC APM prebuilt archive is
        # not present on a CI runner (it is produced by the release
        # workflow's out-of-tree meson prebuild), and the default ON
        # contract hard-fails at configure time when the archive is
        # missing.  Every other CI leg passes the same flag.
        #
        # NIMRTC_ENABLE_SRTP_SM4_GCM=ON (G2): build the SM4-GCM SRTP backend
        # (id gmssl-sm4, ADR-081) in the same job that already builds the
        # vendored GmSSL for DTLS — G2-1: together, no new job.
        run: cmake --preset debug.msvc -DNIMRTC_ENABLE_DTLS_GMSSL=ON -DNIMRTC_ENABLE_SRTP_SM4_GCM=ON -DNIMRTC_BUILD_EXAMPLES=OFF -DNIMRTC_VENDORED_WEBRTC_APM=OFF

      - name: Build GMSSL backend + TLCP test + SM4-GCM e2e
        run: cmake --build --preset debug.msvc --target nimrtc_dtls_seam nimrtc_gmssl_cli test_dtls_gmssl_tlcp test_engine_srtp_sm4gcm_e2e -j 2

      - name: Run TLCP + SM4-GCM e2e tests
        # test_dtls_gmssl_tlcp (and the G1 handshake cases) shell out to
        # `gmssl sm2keygen`/`gmssl certgen` for SM2 fixtures — put the
        # vendored CLI on PATH first.
        run: |
          $gmsslBin = Get-ChildItem -Recurse -Filter gmssl.exe build | Select-Object -First 1 -ExpandProperty DirectoryName
          if ($gmsslBin) { $env:PATH = "$gmsslBin;$env:PATH" }
          ctest --preset tests.msvc -R "test_dtls_gmssl_tlcp|test_engine_srtp_sm4gcm_e2e" --output-on-failure
```

## Prerequisites on the runner

- The vendored GmSSL submodule must be checked out
  (`src/third_party/gmssl/src`, pin v3.2.0) — already the case for this job.
- The G1 slice must be merged before the job is expected to go green: the
  build target `test_engine_srtp_sm4gcm_e2e` and its ctest registration are
  G1's write-set.  Until then the patched job fails at the build step — that
  is the G1 → G2 dependency, not a code defect.  The local scripts print the
  same skip reason when the target is absent.
- `gmssl.exe` must be on PATH for the two handshake cases (the step above
  prepends the built CLI, matching the pre-existing TLCP step).

## Rollback boundary

If the job is red after the orchestrator applies this patch, roll back the
patch (this doc's replacement block) — do not edit `src/modules/srtp/**`,
`src/engine/**`, or the workflow's other steps.
