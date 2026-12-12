# Releasing NimRTC

This document describes how NimRTC versions its releases, tags source-tree
milestones, and ships binaries. It is the single source of truth for release
managers and the source for the §16.3 DoD checklist in
`docs/zh/architecture.md`.

If you are looking for how to **contribute** a change, see
[`CONTRIBUTING.md`](CONTRIBUTING.md) instead. This document is about how a
change becomes a numbered, tagged artefact that other people depend on.

---

## 1. Versioning scheme (SemVer 2.0.0)

NimRTC follows [Semantic Versioning 2.0.0](https://semver.org/spec/v2.0.0.html).
Every release is identified by a three-part `MAJOR.MINOR.PATCH` number with an
optional pre-release suffix:

```
MAJOR.MINOR.PATCH[-PRERELEASE][+BUILD]
```

| Component       | When it changes                                                                                                    |
|-----------------|---------------------------------------------------------------------------------------------------------------------|
| `MAJOR`         | Breaking changes to the **public API** (headers under `include/nimrtc/`, exported symbols, ABI). Resets `MINOR` and `PATCH` to `0`. |
| `MINOR`         | New backwards-compatible features or new modules. Resets `PATCH` to `0`.                                            |
| `PATCH`         | Backwards-compatible bug fixes, performance work, dependency bumps that preserve public-API surface.                |
| `PRERELEASE`    | Optional. See §2.                                                                                                  |
| `BUILD`         | Optional SemVer build metadata. Ignored by SemVer precedence; we use it only for local/non-distributed artefacts.  |

### 1.1 Public-API breaking changes

A change is **breaking** if it requires a downstream user to edit their code,
re-link against a different symbol set, or rebuild with new flags. Examples:

- Removing or renaming a header under `include/nimrtc/<module>/`
- Changing the signature of an exported function in a `nimrtc::*` namespace
- Changing the layout of a type passed by value across an ABI boundary
- Changing the on-the-wire format of any public codec (RTP/RTCP/SDP/DTLS/SRTP
  extension point) without an opt-in transition window
- Raising the minimum toolchain floor (C++ standard, CMake, MSVC/GCC/Clang
  major versions) by more than one major version

Pure-internal refactors that keep the public headers and exported symbols
identical are **not** breaking — they ship in `PATCH`.

### 1.2 Pre-1.0 special case

While `MAJOR == 0`, the SemVer spec says the API is not yet stable. NimRTC
treats `0.x.y` as "Tech Preview" — every `MINOR` bump may include breaking
changes, but every `PATCH` bump on a given `0.MINOR` line must stay backwards
compatible within that line. This matches the §13 release plan:

| Phase | Tag form          | Audience           | Stability promise                             |
|-------|-------------------|--------------------|-----------------------------------------------|
| P0    | `v0.1.0`          | internal only      | nothing stable                                |
| P1    | `v0.5.x`          | first public (TP)  | Tech Preview, no API guarantees               |
| P2    | `v0.7.x`          | public Beta        | Beta API, freezes before `v0.9.0`             |
| P3    | `v0.9.0-rc.N`     | RC + interop       | candidate API, frozen until `v1.0.0`          |
| P4    | `v1.0.0`          | first stable       | SemVer backwards compatibility from this tag  |

`v1.0.0` is the API-stability gate. From `v1.0.0` onward, `MAJOR` bumps only on
documented, communicated breaking changes per the schedule in §3.3.

---

## 2. Tag strategy

### 2.1 Tag naming

All release tags are prefixed with a literal `v`:

```
v<MAJOR>.<MINOR>.<PATCH>[-<PRERELEASE>]
```

Examples that already exist or are planned:

| Tag                 | Meaning                                                        |
|---------------------|----------------------------------------------------------------|
| `v0.1.0`            | P0 scaffold (internal)                                         |
| `v0.5.0`            | P1 public Tech Preview                                         |
| `v0.7.0`            | P2 public Beta                                                 |
| `v0.9.0-rc1`        | First release candidate toward `v1.0.0`                        |
| `v0.9.0-rc2`        | Subsequent release candidate (resets `rc.N`, not `MINOR`)      |
| `v0.9.0`            | Final `0.9.x` patch release (post-RC hot-fixes only)           |
| `v1.0.0`            | First API-stable release                                       |

### 2.2 Pre-release identifiers

NimRTC uses [SemVer pre-release identifiers](https://semver.org/#spec-item-9)
in two cases:

1. **Release candidates** — `v0.MINOR.0-rc.N` (or `v1.0.0-rc.N` for the
   first-stable gate). The integer `N` is incremented for each successive RC.
   Per SemVer, `v0.9.0-rc2 > v0.9.0-rc1 > v0.9.0-beta > v0.9.0-alpha`.
2. **Experimental milestones** (rare, internal-only) — `v0.MINOR.PATCH-<word>`
   where `<word>` ∈ {`alpha`, `beta`}. These are not advertised externally and
   must not be installed by `cmake --build` consumers via `find_package`.

Separately, `NIMRTC_API_VERSION_PRE_RELEASE` carries a `dev` label on
trunk between two releases. It is a **source-tree** label, never a tag:
the cycle is `"dev"` → `"alpha.N"` → `"beta.N"` → `"rc.N"` → `""`, and the
label returns to `""` when the tag is cut. `scripts/check-release-freeze.sh`
accepts `dev` outside a final tag and still requires the label to be empty
under `--final-tag`.

Pre-release tags **must**:

- Carry an annotated tag object (`git tag -a v0.9.0-rc1 -m "..."`), not a
  lightweight tag, so `git describe` and `cmake --build` both pick up the
  annotated ref.
- Sign with the release manager's GPG/SSH key (`git tag -s ...` or
  `git tag -u <keyid> ...`) once the project enables tag signing.
- Be pushed explicitly with `git push origin v0.9.0-rc1` — pushing the branch
  alone does **not** propagate the tag.

### 2.3 Tag immutability

Once a tag is published to the public mirror:

- The commit it points at is **frozen**. Any further change to that line of
  development MUST go into a new tag (`v0.9.0-rc2`, `v0.9.1`, ...).
- Hot-fix commits land on a dedicated release branch (see §3.2) and the tag is
  re-pointed **only** before public announcement. After announcement, a fix
  becomes `v0.9.1`.

### 2.4 Branch ↔ tag mapping

| Branch        | Receives                            | Tags emitted          |
|---------------|-------------------------------------|-----------------------|
| `main`        | day-to-day development              | pre-release tags only (`*-rc.*`, `*-alpha.N`, `*-beta.N`) |
| `release/0.9` | stabilisation commits for `v0.9.x`  | `v0.9.0-rc.N`, `v0.9.N` |
| `release/1.0` | stabilisation commits for `v1.0.x`  | `v1.0.0-rc.N`, `v1.0.N` |

`release/X.Y` is cut from `main` immediately after the last feature PR merges
for that milestone. After `vX.Y.0` ships, only `PATCH`-level fixes land on
`release/X.Y`; new development continues on `main`.

---

## 3. Release process

The full release flow for any tag, including `v0.9.0-rc.N`, is below. Steps
3.4–3.9 are mandatory for the first stable `v1.0.0`; for pre-`1.0` RCs,
sections 3.5 (security audit) and 3.6 (external comms window) are skipped.

### 3.1 Pre-flight (T-7 days)

1. Confirm the milestone's DoD items in `docs/zh/architecture.md` §16.3
   and the matching release-plan table row are green.
2. Open a tracking issue titled `Release: vX.Y.Z` and assign the release
   manager.
3. Cut the `release/X.Y` branch from `main` per §2.4.
4. Run a full `cmake --build` + `ctest --preset tests.msvc` cycle on all four
   CI runners (windows, linux-gcc, linux-aarch64, macos-clang). All four must
   be green before proceeding.

   **aarch64 hard-gate policy (W5 closed 2026-11-05).** The `linux-aarch64` leg of
   `release.yml` is a hard gate: no `continue-on-error`, listed in
   `publish-release`'s `needs:`. The `v1.0.2` release published the aarch64
   bundle, which counts as the first observed green run of the *release*
   aarch64 leg with the corrected `ubuntu-24.04-arm` label (review
   2026-11-05). A missing aarch64 bundle now blocks the release instead of
   publishing a partial set. The `dist/` bundle scan still prints a
   "Partial release" banner naming any missing bundle, so a regression
   stays visible.

   **The runner label is `ubuntu-24.04-arm`**, which is in GitHub's
   documented runner-label set. The older `ubuntu-22.04-arm64` label was
   never a valid label, so jobs requesting it sat in `queued` forever —
   that, not runner-pool capacity, is what the historical "ARM64 queued
   for hours" reports were. See `docs/plan/ci-workarounds.md` §4.1.

   W5 is retained in `docs/plan/ci-workarounds.md` as history only.

5. Run the release freeze checklist:

   ```bash
   sh scripts/check-release-freeze.sh                  # mid-cycle / pre-release tags
   sh scripts/check-release-freeze.sh --final-tag      # final tags only (v1.0.0, vX.Y.0)
   ```

   This covers the repo-level invariants that no unit test asserts:

   | Check | What it guards |
   |---|---|
   | `sfu` | The SFU track stays inert. Closed as NO on 2026-10-19 (`docs/plan/v1.0-plan.md` §7); the Profile JSONs are documentation-only and must not acquire engine wiring. A failure means a closed decision was reopened without a `v1.1.0-plan.md`. |
   | `api` | Every public header under `src/<mod>/include/nimrtc/` carries a `NIMRTC_API_STABLE` / `NIMRTC_API_UNSTABLE` marker (ADR-015). |
   | `api-symbols` | Every *symbol* at namespace scope in a public header carries a marker (ADR-015 §Decision 1). Runs the same `scripts/api_freeze_scan.js` scanner CI runs on all four platforms, so the tag cut cannot disagree with the merge gate. Skipped with a note when `node` is not on `PATH`. |
   | `version` | `NIMRTC_API_VERSION_PRE_RELEASE` tracks the release stage, and is `""` under `--final-tag` (ADR-015 Verification table). |
   | `vendor` | Every vendored submodule SHA matches the pin recorded in `src/third_party/vendor.json`. |
   | `submodules` | Every git submodule pin sits on an upstream remote branch. The `v0.14.0-rc.1` cycle pinned `src/third_party/msquic` at a local-only commit (`a88383e`) and had to be reverted (`ef6ff11`); such a pin breaks every clone but the author's. |
   | `root` | No scratch scripts, captured logs, TLS keylogs or CTest output at the project root. |
   | `hardware` | A real hardware-codec evidence record exists for the commit being tagged. SKIP outside a final tag (the GPU runner's record may not be readable locally), but a hard FAIL under `--final-tag`: a missing, stale, or non-PASS record means the hardware-codec claim is unproven at tag-cut time. See `RELEASING.md` §3.3 step 12. |

   The eight ids, in the order the script runs them, are `sfu`, `api`,
   `api-symbols`, `vendor`, `version`, `submodules`, `root`, `hardware`.
   `--list` prints them; `--only sfu,api` runs a subset.

   Pass `--no-network` on an offline machine to skip the submodule query
   (run it at least once with network before cutting the tag).

   **CI vs release build differ on WebRTC APM**: `.github/workflows/ci.yml`
   passes `-DNIMRTC_VENDORED_WEBRTC_APM=OFF` to all four Configure steps so
   the runner doesn't need a `meson`+`abseil-cpp` prebuild. The actual release
   artefact built by `.github/workflows/release.yml` **carries real 3A**, so
   the release pipeline runs `python tools/fetch_webrtc_apm.py` once per
   platform before Configure and configures with
   `-DNIMRTC_VENDORED_WEBRTC_APM=ON`.

   The prebuild is a **hard gate** (W3 was closed on 2026-11-06). A failed
   prebuild therefore **aborts the release cut** — the degraded "ship the
   built-in stub 3A path" fallback no longer exists — and Configure is
   pinned to a literal `-DNIMRTC_VENDORED_WEBRTC_APM:BOOL=ON` on all four
   legs. Each build job still records its mode in
   `build/3a-status-<platform>.txt`; `publish-release` reads those files
   and writes the per-platform 3A status into the release body and the run's
   Step Summary. See `docs/zh/architecture.md` §11.5.5 for the rationale.

   **A green prebuild does not mean the bundle ships the APM.** The
   `3a-status-<platform>.txt` record is a *build-time* fact: it says the
   WebRTC APM was compiled into the NimRTC libraries of that build. What
   the consumer downloads is a separate fact — the bundle only carries a
   usable 3A when the install rules actually ship the APM archives under
   `lib/webrtc_apm/` (`cmake/NimRTCInstall.cmake`; Track D). The release
   body therefore checks the published tarball for `lib/webrtc_apm/` and
   reports the build mode and the shipped content separately: a platform
   is described as "real 3A bundled" only when the archives are actually
   in the tarball. Before that check existed, the `v1.0.2` body claimed
   "real 3A bundled" for the three platforms whose prebuild had succeeded
   while none of the four bundles shipped the APM archives — and blamed a
   failed prebuild for the `windows` line although that step succeeded in
   the final release run.

   **Why the `windows` leg used to fail — and why that is not a platform
   limit.** The `v0.14.0` cut was aborted by a genuine meson/abseil
   compile failure in `webrtc_audio_processing` (commit `dc15ad8`), but
   the *persistent* Windows stub-3A outcome that shipped through
   `v1.0.2` had a different cause: three defects in
   `tools/build_webrtc_apm.cmd` — LF-only line endings that cmd.exe
   mis-parses, a `powershell -Command` wrapper that turns ninja's stderr
   progress line into a terminating error, and a ninja invocation
   without `call`. All three are fixed in `9c3c522`, and
   `.gitattributes` now pins `*.cmd` / `*.bat` to CRLF in the working
   tree. The final `v1.0.2` release run therefore had a **green**
   `Prebuild WebRTC APM` step on all four legs — the Windows failures
   were defects, and they were fixed before that cut. Do not copy the
   pre-`9c3c522` wording ("the meson prebuild is known to fail on the
   windows-2022 runner") into new documents.

   Note when reading a CI run: since 2026-11-06 the `Prebuild WebRTC APM`
   step is a hard gate, so a red `Prebuild WebRTC APM` step fails the
   build job and no bundle is cut for that platform. There is no longer a
   hidden outcome to read from `steps.apm_prebuild.outcome` — the step
   either succeeds or the release stops there.

### 3.2 Stabilisation window (T-7 … T-1)

6. Cherry-pick hot-fixes from `main` to `release/X.Y`. Each hot-fix PR must
   carry the `release-blocker` label and be reviewed by the module's
   `CODEOWNERS` owner (§16.3 DoD).
7. Update `CHANGELOG.md`: move entries from `## [Unreleased]` into a new
   `## [X.Y.Z] - YYYY-MM-DD` heading following
   [Keep a Changelog](https://keepachangelog.com/en/1.0.0/).  **Use
   `tools/release_changelog.py`, not a hand edit** — it regroups the
   entries into the canonical order and *asserts that the entry multiset
   is unchanged*, so the release step cannot silently drop or reword an
   entry:

   ```sh
   python tools/release_changelog.py --version X.Y.Z --date YYYY-MM-DD \
     --status-file /path/to/status.md
   ```

   The `### Status` paragraph is a multi-line markdown block, so pass it
   through `--status-file` rather than `--status` — a long argument is
   awkward to thread through a shell, and `--status-file` removes the
   question.  `--check` reports whether the file is regroupable without
   writing anything; `--self-test` exercises the tool.

   > **The `--pre-release ""` in the version bump below is the same empty
   > -argument trap as `--expect-ref=` in the soak gate (§3.2 step 5 and
   > `docs/plan/soak-runbook.md` §5): bash takes `--pre-release ""`, but
   > PowerShell drops the empty string. Use the equals form.
8. Run `python tools/check_ci.py --release` (or equivalent) to verify:
   - `reuse lint` is clean (or a documented waiver exists in `cmake/REUSE.toml`).
   - `scancode-toolkit` reports no new licence conflicts vs. `NOTICE`.
   - Dependabot PRs are merged or explicitly deferred.
9. Bump the version. **Use the tool, not a hand edit** — it rewrites every
   site that carries the version together, so the three sites cannot drift
   apart (the `v1.1.0` → `v1.1.1` bump `059cc29` was done by hand and the
   drift only surfaced as a `static_assert` failure inside four platform
   builds):

   ```sh
   python tools/bump_version.py --set X.Y.Z --pre-release=
   ```

   > **Use the `--pre-release=` equals form, with no space.** In bash,
   > `--pre-release ""` works too, but in **PowerShell the empty string
   > argument is dropped** and argparse fails with *"argument
   > --pre-release: expected one argument"*. The equals form works in
   > both shells.

   The `--pre-release=` is **not optional at a final tag**. It clears
   `NIMRTC_API_VERSION_PRE_RELEASE` in
   `src/core/include/nimrtc/core/api_version.hpp`, and that macro is the
   only thing `scripts/check-release-freeze.sh --final-tag` blocks on:
   with a stage label still in place the `version` check FAILs, so the tag
   cut cannot proceed. The cycle is `"dev"` → `"alpha.N"` → `"beta.N"` →
   `"rc.N"` → `""` (§2.2), and `""` is the label a final tag carries.

   The tool rewrites three sites: the header above (the public API
   contract, and the source of truth), the `project(nimrtc VERSION ...)`
   call in `CMakeLists.txt`, and the pinned expectation in
   `tests/api_version_expectations.hpp` that the version smoke test
   compares against. Verify with `python tools/bump_version.py --check`,
   which runs on every push and names any site that drifted.

   > **The tool targets the repo it lives in.** `bump_version.py` resolves
   > its files relative to its own location (`REPO_ROOT` is
   > `Path(__file__).resolve().parent.parent`), **not** relative to the
   > current directory. Running it from another directory does not redirect
   > it at that directory's tree — it still rewrites this repo. Copy the
   > tool along with a scratch tree if you want to rehearse a bump
   > somewhere else.

   > **Do not hand-edit the version sites**, and do not run the bump
   > through an editor that rewrites line endings: the tool matches the
   > doc comment above `NIMRTC_API_VERSION_PRE_RELEASE` with a pattern
   > anchored on `\n`, so a CRLF working copy fails to match and the bump
   > aborts with *"could not locate the NIMRTC_API_VERSION_PRE_RELEASE
   > doc comment"*. `.gitattributes` pins `*.hpp` to `eol=lf`, so a normal
   > checkout is fine; the failure only appears if the file's endings were
   > mangled beforehand.
10. Smoke-test the example binaries: `examples/loopback-p2p` must complete a
    full ICE+DTLS+SRTP+RTP handshake against itself and exit 0.

### 3.3 Tag day (T)

11. Tag from `release/X.Y` HEAD:

    ```bash
    git checkout release/X.Y
    git pull --ff-only
    git tag -s -a vX.Y.Z -m "NimRTC vX.Y.Z"
    git push origin vX.Y.Z
    ```

    **The signature path is SSH, not OpenPGP.** This repository signs
    with `gpg.format = ssh` and
    `user.signingkey = C:/Users/Administrator/.ssh/nimrtc_signing_ed25519.pub`
    (ed25519, fingerprint `SHA256:3z9Lz53tKDBFwsXxiJMvFHhPm/jLdnJUrVaw/QVSxkA`,
    principal `realdesktop@163.com`). That key is already registered on the
    account's SSH key list, so GitHub renders an SSH-signed tag as
    "Verified" exactly as it would a GPG-signed one. `git tag -s -a` needs no
    extra flags under this configuration.

    Verify before pushing:

    ```bash
    git tag -v vX.Y.Z                                   # git's own verdict
    python tools/verify_tag_signature.py --tag vX.Y.Z   # the release tool
    ```

    `tools/verify_tag_signature.py` is the check of record. It confirms
    that the tag is an *annotated* tag object, that it carries a signature
    block, and that the signature verifies against
    `~/.ssh/allowed_signers` under the principal `realdesktop@163.com`.
    It exits non-zero on an unsigned tag, on a lightweight tag, and on a
    signature that does not verify. Run `--self-test` to exercise all of
    those cases.

    An OpenPGP path remains available for anyone who prefers it: set
    `gpg.format = openpgp` and `user.signingkey` to the release key
    `114154CFEC3F5EE5A8D2D313BEACFBB55871CC06` (ed25519, uid
    "NimRTC Release <realdesktop@163.com>"), whose public block ships as
    the `nimrtc-signing-key.asc` asset of `v1.0.2` and is published on
    `keyserver.ubuntu.com` and `keys.openpgp.org`. Under that path
    `git tag -v vX.Y.Z` must report "Good signature", and the key must
    also be on the account's GitHub GPG key list
    (`https://github.com/settings/keys`) for the badge to appear; see
    `docs/plan/v1.1-plan.md` Track C6 for the current status of that step.
    Note that the "Verified" badge does **not** depend on C6 when the SSH
    path is used.

    **The tag object must name itself the way the ref does.** An
    annotated tag object carries the name it was *created* with, and
    `git update-ref` can move a ref onto an object whose name says
    something else — so the ref can say `v1.3.0` while the object says
    `v1.3.0-staged`. The `v1.3.0` tag is exactly that: it is reached
    through `refs/tags/v1.3.0`, but the object names itself
    `v1.3.0-staged`, so `git tag -v`, `git describe` and the GitHub
    release page all report the staged name. The signature verified —
    it was a valid signature over a valid object — and nothing
    complained, because nothing was looking at the object's *name*.

    `tools/verify_tag_signature.py` now checks this, and it is a SHAPE
    property, so it fires under `--shape-only` too: the release
    workflow's preflight refuses a tag whose object names itself
    differently from its ref. Sign the tag **under the name it will be
    released as**; do not sign under a probe name and move the ref
    afterwards.

    #### Historical tags carry no signature

    Every tag released so far is unsigned. `v1.0.0` is a *lightweight*
    tag (it points straight at a commit); `v1.0.1`, `v1.0.2` and every
    `v0.x`/`v0.y` tag are *annotated* but were created with `git tag -a`
    rather than `git tag -s -a`, so they carry no signature block at all.
    `tools/verify_tag_signature.py` reports this state exactly rather
    than passing them. Only tags cut after this procedure was adopted
    are signed; the pre-`v1.1.0` tags cannot be signed retroactively
    without rewriting published history.

12. **Collect the hardware evidence (Q7) before the tag.** The
    hardware-codec claim is proved by a record, not by a build: the
    `hardware.yml` workflow runs on the self-hosted GPU runner
    (`nimrtc-gpu-nvenc`) and writes a record to
    `build/hardware/<platform>-<date>.jsonl`. That record has to be
    fetched onto the tree being tagged, and it has to be a **PASS on
    that tree** — a record measured on another commit, or on a dirty
    tree, is not evidence about the release.

    ```bash
    # Run the hardware job on the tree being tagged (the runner needs
    # the ref; a SHA is the most precise thing to ask for):
    gh workflow run hardware.yml -f ref=<the-tagged-commit-sha>

    # Then fetch its record down onto the tag cut, and check it:
    gh api repos/NimRTC/nimrtc/actions/workflows/hardware.yml/runs \
      --jq '.workflow_runs[] | select(.head_sha=="<the-tagged-commit-sha>")'
    # ... and place the record at build/hardware/<platform>-<date>.jsonl
    python tools/run_hardware_e2e.py --summary --expect-green
    sh scripts/check-release-freeze.sh --only hardware --final-tag
    ```

    **Measuring locally, on a machine that has the encoder.**  The
    self-hosted GPU runner is not the only way to produce the record.
    On a developer machine with an NVENC-capable GPU,
    `tools/measure_hardware_on_commit.py` does the whole job: it
    materialises a throwaway worktree at the target commit, restores
    the submodules from the local object stores, applies the ADR-082
    GmSSL patch, builds `hw-e2e`, runs the harness with
    `--require-hardware`, and appends the record to
    `build/hardware/`.

    ```bash
    python tools/measure_hardware_on_commit.py --commit <the-tagged-commit-sha>
    python tools/read_hardware_evidence.py <the-tagged-commit-sha>
    sh scripts/check-release-freeze.sh --only hardware --final-tag
    ```

    `--require-hardware` makes a host **without** a hardware encoder
    *fail* the run rather than skip it — so a PASS from this path is a
    measurement, never a skip.

    **A hardware record is per-commit.**  Tagging a commit does not
    change its SHA, so a record measured on commit `X` stays valid
    once `X` is tagged — but any commit landed *after* the measurement
    moves the tip to `Y ≠ X`, and the record then says nothing about
    the tree being tagged.  So the order of operations is:

    > land every remaining commit  →  measure  →  tag

    Measuring and then committing invalidates the measurement.

    The `hardware` check in the freeze checklist is what the release
    workflow runs, and under `--final-tag` a missing record is a
    **FAIL**, not a skip: at tag-cut time there is no later CI run to
    catch it. The same rule the `api-symbols` check uses for a missing
    `node`.

    > **The `hardware` job's history.** Through `v1.4.0` every run of
    > the job had failed, most at the checkout stage on the runner's
    > link. The first green run was on 2026-12-11 (`v1.4.1`), after the
    > checkout's submodule recursion and the runner's environment were
    > fixed (see `docs/guides/self-hosted-runner-environment.md`). The
    > check stays in the checklist regardless: a green run is per-commit
    > evidence, and a missing or stale record still means the hardware
    > claim is unproven at tag-cut time.

13. The push triggers `.github/workflows/release.yml` which:
    - Builds the four-platform release artefacts (`nimrtc-{windows,linux,linux-aarch64,macos}.tar.xz`
      containing headers, CMake config files, and the static `.lib`/`.a`).
    - Signs the artefacts with the release manager's GPG key (see
      "GPG signing tier" below for the pre-1.0 carve-out).
    - Generates the SBOM (`reuse` + `scancode-toolkit` + `cyclonedx-bom`).
    - Drafts a GitHub Release with `CHANGELOG.md`'s `## [X.Y.Z]` block as the
      body.

    #### Tag signing and artefact signing are two independent paths

    The tag signature (step 11, SSH or OpenPGP, made on the release
    manager's workstation) and the artefact signatures (the detached
    `.asc` files produced by the release workflow from the
    `GPG_PRIVATE_KEY` secret) are separate mechanisms that happen to use
    the same word "signing". Switching the tag to the SSH path does not
    weaken the artefacts: the artefacts keep their detached GPG
    signatures, verified by `tools/verify_release_signature.py` and by
    any consumer that has the public key. Conversely, the artefacts'
    GPG signature says nothing about the tag, which is why the release
    workflow runs `tools/verify_tag_signature.py --shape-only` as a
    preflight step: the CI runner holds `GPG_PRIVATE_KEY` but not the
    tag-signing key, so it cannot verify the tag cryptographically. It
    can still refuse to release a tag that carries no signature block.

#### GPG signing tier (pre-1.0 carve-out)

| Release | GPG requirement |
|---|---|
| `v0.x.y` (Tech Preview, current) | **Optional**. If `GPG_PRIVATE_KEY` and `GPG_FINGERPRINT` are not configured in the repo's Secrets/Variables, the release workflow logs a `::warning::` and uploads assets **without** detached `.asc` signatures. The release body and Step Summary carry an explicit "UNSIGNED pre-1.0" banner. Consumers verify integrity via the per-platform `.sha256` files. |
| `v1.0.0` and later (API-stable) | **Required**. The release will FAIL preflight until the release manager generates a GPG key pair and configures both `GPG_PRIVATE_KEY` (Secret) and `GPG_FINGERPRINT` (Variable) per the workflow header comment. |

Generating the GPG key pair (v1.0.0+):

```bash
# One-time, on a secure workstation.
gpg --full-generate-key --default-new-key-algo "ed25519/cert,sign,auth"
GPG_FPR=$(gpg --list-secret-keys --with-colons \
  | awk -F: '/^fpr/ {print $10; exit}')
echo "Fingerprint: $GPG_FPR"

# ASCII-armoured private key → paste into Settings → Secrets → Actions → GPG_PRIVATE_KEY
gpg --armor --export-secret-keys "$GPG_FPR"

# Same fingerprint → Settings → Variables → Actions → GPG_FINGERPRINT
# Also upload the public key to a public keyserver so consumers can verify.
gpg --send-keys "$GPG_FPR"
```

### 3.4 Post-tag (T+1 day)

14. Merge `release/X.Y` back into `main` (fast-forward) so the version bump
    is visible on `main` too. This merge commit is **not** a new release.
15. Open a PR titled `chore: post-release version bump` that advances
    the project version to `X.Y.(Z+1)-dev` on `main` so
    `find_package(NimRTC)` cannot accidentally pick up an in-progress build
    as `X.Y.Z`. Make the change with

    ```sh
    python tools/bump_version.py --bump patch --pre-release dev
    ```

    The script rewrites the three sites that carry the version together:
    `src/core/include/nimrtc/core/api_version.hpp` (the public API
    contract, and the source of truth), the `project(nimrtc VERSION ...)`
    call in `CMakeLists.txt`, and the pinned expectation in
    `tests/api_version_expectations.hpp` that the version smoke test
    compares against. **Do not edit those sites by hand.** The
    `v1.1.0` → `v1.1.1` bump (`059cc29`) did, and the resulting drift
    only surfaced as a `static_assert` failure inside four platform
    builds — a report that says nothing about the real cause.
    `python tools/bump_version.py --check` runs on every push and names
    any site that drifted.
16. Mark the milestone as `100% complete` on GitHub.
17. Announce:
    - GitHub Release (auto-created in step 13) — pinned to the repo front page.
    - Project mailing list / Discussions thread for public RCs and stable
      releases only (not for `*-alpha.*` / `*-beta.*` internal tags).

### 3.5 Backports and security releases

Security fixes skip the normal cadence:

- A security advisory is published via GitHub Private Vulnerability Reporting
  (see `SECURITY.md`) **before** the tag is pushed.
- The fix lands on `main` and is cherry-picked to every supported
  `release/X.Y` branch listed in `SECURITY.md` ("Supported versions").
- A `vX.Y.(Z+1)` (or `vX.(Y+1).0`) tag is cut following §3.3 with an extra
  label `security` on the GitHub Release.

---

## 4. CMake / package manager integration

> **Status (as of the `v1.2.0` cut):**
> install rules are implemented behind `NIMRTC_INSTALL` (default OFF).
> `cmake/NimRTCInstall.cmake` centralises the coverage — public headers
> to `<prefix>/include/`, every built `nimrtc_*` STATIC archive (plus
> `opus`, which has no upstream install coverage) to `<prefix>/lib/`, and a
> hand-written `NimRTCConfig.cmake`
> + `SameMajorVersion` version file to `<prefix>/lib/cmake/NimRTC/`.
> `release.yml` already passes `-DNIMRTC_INSTALL=ON` on all five
> configure legs. Windows downstream proof verified 2026-11-03
> (staging holds `include/` + `lib/` + `lib/cmake/NimRTC/`; minimal
> `find_package(NimRTC 1.0 REQUIRED)` consumer linking `nimrtc::engine`
> builds and runs exit 0). Linux downstream proof runs in `ci.yml` on every
> push via the install + downstream-proof leg.
> The **published `v1.2.0` bundles carry this layout** — verified against the
> released `nimrtc-1.2.0-linux-x86_64-gcc.tar.xz`: `include/nimrtc/**` (204
> public headers), `lib/libnimrtc_*.a`, `lib/cmake/NimRTC/NimRTCConfig.cmake`
> and `NimRTCConfigVersion.cmake`, plus `lib/webrtc_apm/` with the real AEC/ANS/AGC
> and `apm_link_order.txt`. The `v1.0.2` bundles shipped only the vendored
> third-party stack; that gap is closed.

The target layout is: NimRTC installs CMake config files under
`lib/cmake/NimRTC/NimRTCConfig.cmake` plus a version file
`lib/cmake/NimRTC/NimRTCConfigVersion.cmake` that uses the
standard `AnyNewerThan` / `SameMajorVersion` SemVer matching rules.

Downstream consumers can therefore write:

```cmake
find_package(NimRTC 1.0 REQUIRED)         # any 1.x
find_package(NimRTC 1.2.3 REQUIRED)       # exactly 1.2.3 or any 1.2.x
find_package(NimRTC 1.2 EXACT REQUIRED)   # exactly 1.2.0
```

Per SemVer:

- `find_package(NimRTC 1 REQUIRED)` accepts `v1.0.0`, `v1.2.3`, `v1.9.99` —
  but **not** `v2.0.0` or any `v0.x.y` (including `v0.9.0`).
- `find_package(NimRTC 0.9 REQUIRED)` accepts `v0.9.0` and `v0.9.7`, but **not**
  `v0.8.4` or `v1.0.0`.
- Pre-release tags (`v0.9.0-rc1`) are **not** matched by default. To opt in:
  `find_package(NimRTC 0.9.0-rc1 REQUIRED)` — CMake's version-file matching
  treats `-rcN` as a pre-release identifier per SemVer.

---

## 5. Deprecation policy

When a public API must be removed:

1. **Deprecate** in a `MINOR` release. The header keeps the symbol but adds
   `[[deprecated("Use nimrtc::foo::bar instead; will be removed in v2.0.0")]]`
   or the equivalent `NIMRTC_DEPRECATED(msg)` macro.
2. **Document** the deprecation in `CHANGELOG.md` under the same `MINOR`
   release with a clear migration path and the `MAJOR` version that will
   remove it.
3. **Remove** no earlier than the next `MAJOR` bump, and never within the
   same `MAJOR` line. `v0.x.y` may accelerate this for Tech Preview APIs (a
   `MINOR` bump is enough).
4. **Announce** the removal in `RELEASING.md`'s corresponding tag section
   (`§6`) at the start of the deprecation cycle, not just at removal time.

---

## 6. Per-tag notes

This section is appended at release time. Each entry cross-references the
`CHANGELOG.md` heading for the tag and links the GitHub Release.

| Tag            | Date       | Highlights                                          | GitHub Release |
|----------------|------------|-----------------------------------------------------|----------------|
| `v0.1.0`       | 2025-??    | P0 scaffold (§13 / §16.3)                           | TBD            |
| `v0.5.0`       | TBD        | P1 first public Tech Preview (Chrome ↔ NimRTC TP)   | TBD            |
| `v0.9.0-rc1`   | 2026-09-06 | RC1 — see `CHANGELOG.md` `[0.9.0-rc1]`; Case D interop **known issue** | TBD |
| `v0.9.0`       | TBD        | Final `0.9.x` line; only hot-fixes since `rc1`      | TBD            |
| `v0.14.0`      | 2026-10-16 | WebTransport seam + DTLS Case D fragment reassembler (v1.0.0-alpha.2 alias). Tag was force-re-pointed twice on tag day to include the release.yml follow-ups (PR #20 `-DNIMRTC_VENDORED_WEBRTC_APM=OFF` for the four Configure steps, then `dc15ad8` `if: ${{ false }}` on the four `Prebuild WebRTC APM` steps). See `CHANGELOG.md` `[0.14.0]` for full notes; the `release.yml` artefact matrix is windows-msvc + linux-gcc + linux-aarch64 + macos-clang (linux-aarch64 / macos-clang depend on GHA runner capacity at push time). | https://github.com/NimRTC/nimrtc/releases/tag/v0.14.0 |
| `v1.0.0`       | 2026-10-30 | Source milestone only (lightweight tag `f740f2e`); **never published** as a GitHub Release. Superseded by `v1.0.1`. | n/a — superseded |
| `v1.0.1`       | 2026-11-02 | First **published** stable release; source milestone `v1.0.0` + Case D forward-DTLS fix + CI e2e-on-push. SemVer guarantees apply from this tag. See `CHANGELOG.md` `[1.0.1]`. | https://github.com/NimRTC/nimrtc/releases/tag/v1.0.1 |
| `v1.0.2`       | 2026-11-02 | Patch release fixing the WebTransport ALPN mismatch, the oversized Windows bundle, and the missing signing public key. All four platform bundles ship with detached `.asc` signatures plus the `nimrtc-signing-key.asc` public key (fingerprint `114154CFEC3F5EE5A8D2D313BEACFBB55871CC06`). Known limitation: the bundles carry only the vendored third-party stack, not NimRTC's own headers/static lib/`NimRTCConfig.cmake` (§4) — tracked for `v1.1.0` (Track D). See `CHANGELOG.md` `[1.0.2]`. | https://github.com/NimRTC/nimrtc/releases/tag/v1.0.2 |
| `v1.1.0`       | 2026-11-08 | Feature release — the GM/T TLCP backend (GmSSL), the WebRTC APM 3A path, the v1.1 transport/strategy surface and the `nimrtc::engine` bundle that `v1.0.2` did not ship (Track D closed). The tag is annotated and SSH-signed (tag object `4177d00`, peeling to commit `50358b8`) and GitHub reports it as `verified: true`. The `release.yml` run [42463218202](https://github.com/NimRTC/nimrtc/actions/runs/42463218202) built all four platform bundles and left a **draft** release; the draft was published on 2026-11-09 after the 7-day soak window (§12.3.6 Gate 6) closed. See `CHANGELOG.md` `[1.1.0]`. | https://github.com/NimRTC/nimrtc/releases/tag/v1.1.0 |
| `v1.2.0`       | 2026-11-18 | The release that closes the `v1.2` plan: **Track E** (the eight convergence gates E1–E8) and **Track S** (the `getStats()` observability surface, S1–S8) are both complete, and the **remote-desktop** track ships with it. The tag is annotated and SSH-signed (tag object `e7d28e8f`, peeling to commit `6295ed47`); `tools/verify_tag_signature.py --tag v1.2.0` reports the signature verified against the ed25519 key `SHA256:3z9Lz53tKDBFwsXxiJMvFHhPm/jLdnJUrVaw/QVSxkA` (principal `realdesktop@163.com`). All four platform bundles ship with detached `.asc` signatures plus the `nimrtc-signing-key.asc` public key (fingerprint `114154CFEC3F5EE5A8D2D313BEACFBB55871CC06`) and an `sbom.json`. The bundles carry NimRTC's own headers, static libraries and `NimRTCConfig.cmake` (§4), plus the WebRTC APM archives in `lib/webrtc_apm/` — so `find_package(NimRTC)` works from a downloaded bundle. The published release body is the **digest** produced by `tools/release_body.py` (the full `## [1.2.0]` section is 367 858 characters, over GitHub's 125 000-character limit). Published 2026-11-18, not a prerelease. See `CHANGELOG.md` `[1.2.0]`. | https://github.com/NimRTC/nimrtc/releases/tag/v1.2.0 |
| `v1.3.0`       | 2026-11-23 | The release that closes the `v1.3` plan: **Track Q** (Q1–Q7) is complete, and the release's headline is that the engine now **degrades gracefully under a hostile network** — the axis `v1.2.0` explicitly did not claim. The tag is annotated and SSH-signed (tag object `7ac9881f`, peeling to commit `0fd6f0b8`); `tools/verify_tag_signature.py --tag v1.3.0` reports the signature verified against the ed25519 key `SHA256:3z9Lz53tKDBFwsXxiJMvFHhPm/jLdnJUrVaw/QVSxkA` (principal `realdesktop@163.com`). All four platform bundles ship with detached `.asc` signatures plus the `nimrtc-signing-key.asc` public key (fingerprint `114154CFEC3F5EE5A8D2D313BEACFBB55871CC06`) and an `sbom.json`; the bundles carry NimRTC's own headers, static libraries and `NimRTCConfig.cmake` (§4), plus the WebRTC APM archives in `lib/webrtc_apm/`. **This tag was re-cut** — the original cut at `df71a37a` did not survive the release-blocker review, and four fixes landed between the two cuts: the licence collector missed a vendored dependency whose licence file carried an extension (PR #150), the Windows job did not fail on a failed licence check (PR #151), the re-cut's own final step signed `HEAD` instead of its target (PR #152), and the release body claimed a seven-day window the gate no longer asks for (PR #154). The bundles that shipped were built from `fd244475` by run [45118362383](https://github.com/NimRTC/nimrtc/actions/runs/45118362383); the later re-run [45123680856](https://github.com/NimRTC/nimrtc/actions/runs/45123680856) built all four platforms successfully but its publish step died on a stale draft, and the published assets are the earlier run's. **Published 2026-11-23** (GitHub's `published_at`), not a prerelease; the `CHANGELOG.md` heading still reads `2026-11-20`, which is the date of the *first* cut, and it is left as it is — that heading is what produced the published release body, so rewriting it now would make the tree disagree with the release it documents. See `CHANGELOG.md` `[1.3.0]`. | https://github.com/NimRTC/nimrtc/releases/tag/v1.3.0 |
| `v1.3.1`       | 2026-11-24 | The patch release that fixes the `v1.3.0` line's licence/sidecar problems, and the first release whose body carries an **in-band digest table**. The release notes live in `CHANGELOG.md` `[1.3.1]`. The tag is annotated and SSH-signed (tag object `9db729a8`, peeling to commit `afded4a5`); `tools/verify_tag_signature.py --tag v1.3.1` reports the signature verified against the ed25519 key `SHA256:3z9Lz53tKDBFwsXxiMJvFHhPm/jLdnJUrVaw/QVSxkA` (principal `realdesktop@163.com`). All four platform bundles ship with detached `.asc` signatures plus the `nimrtc-signing-key.asc` public key (fingerprint `114154CFEC3F5EE5A8D2D313BEACFBB55871CC06`) and an `sbom.json`. Three things are new here: (1) the `.sha256` sidecars are `sha256sum -c` compatible — they name the bundle next to them with no directory component and carry no carriage return, which `v1.3.0`'s did not; (2) the release body ends with a **Bundle digests (SHA-256)** markdown table, so a consumer can verify a bundle against the release page itself, with no second download; (3) the body's 125 000-character length guard now runs **after** the signing, digest and 3A-status footers are appended, so the guard measures the body that actually ships rather than a truncated one. The `release.yml` run [45323043368](https://github.com/NimRTC/nimrtc/actions/runs/45323043368) built all four platforms and left a draft; the draft was published on 2026-11-24. The release also carries the Q1b H.265 mid-stream parameter-set switch hardware verification, which `v1.3.0` deferred. **Published 2026-11-24** (GitHub's `published_at`), not a prerelease. See `CHANGELOG.md` `[1.3.1]`. | https://github.com/NimRTC/nimrtc/releases/tag/v1.3.1 |
| `v1.4.0`       | *pending* | The release that closes the `v1.4` plan: **Track N** (N1–N9, the real TURN / TLS transport) and **Track D** (D1–D7, the device layer).  **There is no `v1.3.2`** — the work that landed after `v1.3.1` changed the public surface (§1.1), so the tree moved to `1.4.0-dev` on 2026-11-25 and `[Unreleased]` is this release's notes in progress.  Cut when M3 is reached; the seven-day soak window that precedes it puts the earliest cut at 2026-12-08.  See `docs/plan/v1.4-plan.md`. | — |

---

## 7. Vendor migration status (as of 2026-09-11)

The `v1.0.0` tag requires the vendor migration to be complete per
`docs/plan/vendor-migration.md`. Current status:

| Phase | Description                                    | Status |
|-------|------------------------------------------------|--------|
| Phase 1 | Schema + manifest — `vendor.json` + `.gitmodules` | ✅ Done |
| Phase 2 | Tools — `check_vendor.py` + `vendor_update.py` | ✅ Done |
| Phase 3 | Submodule switch — one PR per vendor (8 PRs)   | ⬜ Pending |
| Phase 4 | CI gate — `check_vendor.py` in `ci.yml` / `interop.yml` | ✅ Done |
| Phase 5 | Remove `src/third_party/SOURCE_VERSIONS`      | ⬜ Pending |

Phase 3 and Phase 5 are blocked on the Phase 3 PRs merging. Until then,
`tools/check_vendor.py` is wired into CI as `continue-on-error: true`
(warning-only) per Phase 4 policy. Phase 5 is a one-line `git rm`
after Phase 3 completes.

### 7.1 WebRTC APM prebuild (non-migration note)

WebRTC APM is **not** part of the Phase 3 migration — it is already vendored
in `src/third_party/webrtc_audio_processing/` and built by meson (not CMake).
Its conditional prebuild guard (`NIMRTC_VENDORED_WEBRTC_APM`) is documented in
`docs/zh/architecture.md` §11.5.5. The short version: CI uses `=OFF`; the
release pipeline **always uses** `=ON` after running
`python tools/fetch_webrtc_apm.py` once per platform, and the prebuild is a
**hard gate** since 2026-11-06 (W3 closed) — a failed prebuild aborts the
cut instead of falling back to `=OFF` (the built-in stub 3A path). The
per-platform mode is still recorded in `build/3a-status-*.txt` and surfaced
in the release body. That record is a *build-time* fact only:
whether the published bundle carries a usable 3A depends on the install
rules shipping the APM archives under `lib/webrtc_apm/`, so the release body
lists the tarball and reports the two facts separately (§3.1 step 4). The
`windows` leg's prebuild failures
through `v1.0.2` were caused by defects in `tools/build_webrtc_apm.cmd`,
fixed in `9c3c522` — not by a platform limitation; the final `v1.0.2` run
prebuilt the real APM on all four legs. See §3.1 step 4.

---

## 8. Cross-references

- [`CONTRIBUTING.md`](CONTRIBUTING.md) — DCO signing, Conventional Commits,
  PR process.
- [`CHANGELOG.md`](CHANGELOG.md) — Keep a Changelog format, current
  `[Unreleased]` queue.
- [`SECURITY.md`](SECURITY.md) — vulnerability disclosure + supported-versions
  matrix used by §3.5.
- [`CODEOWNERS`](CODEOWNERS) — per-module reviewers who must approve
  release-blocker PRs.
- `docs/zh/architecture.md` §13 (release plan) and §16.3 (release
  hygiene DoD), and §11.5.5 (WebRTC APM conditional prebuild guard).
- `docs/plan/vendor-migration.md` — submodule + `vendor.json` migration that
  is a **blocker** for `v1.0.0` (see CHANGELOG "Deferred for 1.0.0").
