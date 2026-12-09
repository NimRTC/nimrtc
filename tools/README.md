# tools/

Development and release utility scripts (not part of the NimRTC library itself).

## Directory structure

```
tools/
├── *.py            # Utility scripts (lint, release, codegen, CI helpers)
├── *.sh / *.cmd    # Thin wrappers for platform-specific commands
├── cmake/          # CMake helper scripts used at configure time
├── scripts/        # Shell / Python utilities (lint, release, codegen)
└── ci/             # CI-specific scripts (packaging, signing)
```

## Conventions

- All scripts must have a shebang (`#!/bin/bash` or `#!/usr/bin/env python3`)
- Scripts that modify source must be idempotent (safe to re-run)
- No credentials or secrets — use environment variables only
- Document usage in a `--help` block or a top-level comment

## Build scripts

| Script | Platform | Purpose |
|--------|----------|---------|
| `scripts/build.bat` | Windows | Interactive build: configure + build + test (MSVC preset) |
| `scripts/build.sh` | Linux/macOS | Interactive build: configure + build + test (GCC/Clang preset) |

Both scripts:
- Auto-detect the installed compiler
- Choose Debug/Release/asan preset interactively (or via flags)
- Run tests after build (ask confirmation, skippable)
- Support `--rebuild`, `--configure`, `--build`, `--test` flags

```
.\scripts\build.bat --rebuild --release   # Windows: clean + Release
bash scripts/build.sh --rebuild --preset=release  # Linux/macOS
```

## Documentation

| Script | Purpose |
|--------|---------|
| `check_md_links.py` | Verify relative Markdown links and `#anchor` targets in every non-vendored `.md` file. Wired into CI as the `docs / markdown links` job. |

```
python tools/check_md_links.py            # whole repo
python tools/check_md_links.py README.md  # specific files
```

Exit code is non-zero when a link points at a missing file or an anchor
that no heading produces.

## The README's release claims

| Script | Purpose |
|--------|---------|
| `check_readme_release.py` | Check the README's version badge, its "Latest release" paragraph and its "Current `main`" paragraph -- in both `README.md` and `README.zh.md` -- against the newest released section of `CHANGELOG.md` and the source version in `CMakeLists.txt`. Wired into CI as the `docs / markdown links` job. |

```
python tools/check_readme_release.py --verbose
python tools/check_readme_release.py --self-test
```

The badge names the newest *released* version, not the source version:
after a cut, `CMakeLists.txt` moves on to the next patch level while the
newest published version stays where it was, so a badge that tracked the
source version would advertise a release that does not exist.

This check exists because the README's release claims went stale for
eleven days after `v1.2.0`: the badge still read `v1.0.2`, the "Latest
release" paragraph still described `v1.0.2`, and the body of the same
file said `v1.2.0` was shipped. Documentation drift is invisible to the
compiler and to the test suite, so only an explicit check can catch it.

## The plugin-catalogue contract

| Script | Purpose |
|--------|---------|
| `check_doc_contract.py` | Check the §4 catalogue in `docs/plugin_author_guide.md` against the code: every `EngineConfig` knob it names must exist, every registration macro it names must exist, and every `NIMRTC_REGISTER_*` macro in the registry must be listed. Wired into CI as the `docs / markdown links` job. |

```
python tools/check_doc_contract.py
```

The catalogue is a promise about the code, so it has to be checked in both
directions. A knob the guide names but the engine does not have sends the
author to a runtime failure; a macro the guide forgot to list sends them
looking for a seam that exists but is undocumented. The check is a text
check rather than a C++ reflection check, which keeps it cheap enough to
run on every push.

## The dead-module guard

| Script | Purpose |
|--------|---------|
| `check_dead_modules.py` | Architecture-remediation D2: "either wire it in, or delete it." A module under `src/modules/` with a complete implementation and passing tests, but no path from the composition root, is the worst state — it manufactures the illusion that a feature exists. The check reads the CMake dependency graph and the plugin registrar table. Wired into CI and into CTest as `test_dead_modules`. |

```
python tools/check_dead_modules.py --verbose
python tools/check_dead_modules.py --self-test
```

Three failure shapes are reported separately, because the remedy differs:

| Verdict | Meaning | Remedy |
|---------|---------|--------|
| `[dead]` | consumed only by its own tests — a complete implementation the product never calls | wire it in, or delete it |
| `[unreach]` | linked only by a target that never ships (a benchmark) — the link line makes it look alive | wire it in, or delete it |
| `[orphan]` | nobody links it and nothing references its registrar | wire it in, or delete it |

A module that registers a plugin factory counts as live when the registrar
table references it: the registration *is* the consumption. The
`--self-test` builds a synthetic module tree and asserts that the checker
still distinguishes each shape, so the guard cannot silently degrade into
a no-op.

## The engine-layering guard

| Script | Purpose |
|--------|---------|
| `check_engine_layering.py` | ADR-025 Layout Invariant 4: the engine reaches a concrete module only through its `plugins::I*` seam, with a named set of exemptions. The check scans `src/engine/` for concrete-module includes and fails when a module outside the ADR-025 Decision 1 table appears. Wired into CI as the `docs / markdown links` job. |

```
python tools/check_engine_layering.py --verbose
python tools/check_engine_layering.py --self-test
```

The exemption list lives in the script, one commented entry per module,
so widening it is a visible act rather than an accident — an exemption
that grows silently is how the invariant stopped meaning anything in the
first place.

## The C-clean header guard

| Script | Purpose |
|--------|---------|
| `check_c_clean_headers.py` | ADR-026: a `.h` under `src/**/include/` is a promise that a C host can include it. The check compiles every such header as C11, in isolation, with a real C compiler. Wired into CI as the `docs / markdown links` job. |

```
python tools/check_c_clean_headers.py --verbose
python tools/check_c_clean_headers.py --self-test
python tools/check_c_clean_headers.py --require-compiler
```

Isolation is the point: a header that only compiles because some *other*
header was included first is exactly the header that breaks a C consumer
who includes it first. Each header is probed by its public name — the
path below its module's `include/` root — so the check tests the include
contract rather than the file system.

The scope is the extension: `.h` is C-consumable, `.hpp` is C++-only. A
header that was always C++-only opts out by being renamed; a header that
was always meant to be C cannot drift.

## CI sanitizer gate

`linux-sanitizers` in `.github/workflows/ci.yml` runs the test suite under
AddressSanitizer / UndefinedBehaviorSanitizer / ThreadSanitizer. The
vendored stacks trip the sanitizers on their own, so the job would either
be red all the time or have to ignore everything. `sanitizer_gate.py`
classifies each report by the ownership of its root frame and fails only
on the ones that are ours.

| Verdict | Meaning | Fails the job |
|---------|---------|----------------|
| `owned` | the root frame is in `src/` or `tests/` | yes |
| `vendor` | the root frame is in `src/third_party/` | no |
| `shared` | upstream root, NimRTC is the other party to the fault | only with `--fail-on-shared` |
| `unknown` | no frame could be attributed | no |

A test failure that no upstream report explains is a plain test failure
and fails the job as well.

```
python tools/sanitizer_gate.py build/sanitizer-ctest.log
python tools/sanitizer_gate.py --ctest-status build/ctest-exit.txt build/Testing/Temporary/LastTest.log
python tools/sanitizer_gate.py --self-test
```

The self-test runs in the `docs / markdown links` job on every push.

## The merge-gate guard

The repository's merge gate is a GitHub Ruleset, mirrored in
`.github/rulesets/protect-main.json` so that a change to the gate is a
pull request rather than a click in the web UI.

| Script | Purpose |
|--------|---------|
| `check_ci_ruleset.py` | Compares the ruleset mirror against the CI workflows and fails when the two disagree. Wired into CI as the `docs / markdown links` job and into CTest as `test_ci_ruleset`. |
| `apply_ci_ruleset.py` | Writes the mirror to the GitHub repository (`--apply`), or reports the difference (`--check`). Reads **every** mirror in `.github/rulesets/` -- `protect-main-and-releases`, `protect-release-branches` (deletion + non-fast-forward on `refs/heads/release/*`) and `protect-release-tags` (the same on `refs/tags/v*`) -- so the rulesets cannot drift from the files that document them. `--apply` needs a token with write access; `--check` needs only read access and runs in CI as the `docs / markdown links` job, next to `check_ci_ruleset.py` -- the two answer different questions (does the mirror agree with the workflows? does the live ruleset agree with the mirror?) and only the second can see the DXVA case. `--self-test` pins the comparison rules, including the one that matters most in CI: GitHub withholds `bypass_actors` from a caller without write access, so the script compares the fields the token could read and names the ones it could not -- an unseen field is not a difference. |
| `ci_retry_runner.py` | Re-runs the CI jobs that were **starved of a runner** (`steps == 0` and no runner assigned) and leaves every job that ran alone. Polls until the run reports `completed` before touching anything (a re-run issued at an `in_progress` run answers `403`), retries 5xx/429 with backoff, and keeps the loop guard per job name rather than per run attempt. `--self-test` pins all seven classifications plus the wait and budget behaviour; wired into CTest as `test_ci_retry_runner`. |
| `check_workflow_expressions.py` | Rejects `${{ ... }}` blocks that are not GitHub expressions. A shell expansion inside one (`${{ tag%.* }}`) parses as YAML, reads as legal bash, and makes the whole workflow refuse to run — it starts and produces **zero jobs**, with no failing step to read. That landed in `release.yml` on 2026-11-19 (commit `d6c3e38c`) and survived two pushes of diagnosis. Wired into CI as the `docs / markdown links` job and into CTest as `test_workflow_expressions`. |
| `check_workflow_powershell.py` | Parses every `run:` block that runs under `shell: pwsh` with the PowerShell parser itself. PowerShell reads `$var:` as a **drive reference** — the `:` is a drive qualifier, not punctuation — so `Write-Host "mirror $m: not a clone"` is a parser error, not a string with a colon in it; the step dies before it does anything and the log says `InvalidVariableReferenceWithDrive` without naming the mistake. That landed in the hardware job's mirror-fetching step on 2026-11-24: the step written to make the job survive a broken link was the step that failed. The `${{ ... }}` expressions are masked first, because GitHub substitutes them before the shell sees the script. Needs the PowerShell parser, so it only does anything on Windows; elsewhere it reports that it was skipped. Wired into CI as the `windows / msvc` job and into CTest as `test_workflow_powershell`. |
| `check_release_tag_filter.py` | Checks the `release.yml` `on.push.tags` filter against the repository's real refs: every tag form the project cuts must fire the workflow, and no branch may. GitHub evaluates those patterns as ECMAScript regexes anchored at the *start* of the ref, where `*`/`+` quantify the preceding *character* — so the old `v[0-9]+.[0-9]+.[0-9]+*` matched the branch `chore/release-1.2-followup`. The engine is Node's `RegExp`, not Python's `re` (`re` rejects the pattern shape outright). Wired into CI as the `docs / markdown links` job and into CTest as `test_release_tag_filter`. |
| `collect_licenses.py` | Copies every vendored component's licence text into `licenses/` in the install staging tree and writes `licenses/THIRD_PARTY_NOTICES.txt` (SPDX id + SHA-256 per file). Both BSD-3-Clause and Apache-2.0 require the notice to travel with a binary redistribution; the SBOM named the SPDX ids but the texts never reached the bundle. Finds `LICENSE` / `COPYING` / `PATENTS` at the vendor root **or the submodule mount point** (`dav1d`'s is `src/COPYING`), verifies and carries inline notices (`nv_codec_headers`, headers under `include/ffnvcodec/`), and fails the release cut if a distributed vendor has none; an uninitialised submodule is skipped, not failed. `--self-test`; CTest `test_collect_licenses`. |
| `make_release_bundle.py` | Packs **exactly** the install staging tree into a `.tar.xz` (the v1.0.1 Windows asset packed the whole CI workspace instead). Refuses an empty staging tree, warns above a 96 MiB budget, and fails above a 256 MiB mis-archive limit. |

```
python tools/check_ci_ruleset.py --verbose
python tools/check_ci_ruleset.py --self-test
python tools/apply_ci_ruleset.py --check
python tools/apply_ci_ruleset.py --self-test
python tools/apply_ci_ruleset.py --apply
```

The two sets have to be **equal**, not merely one a subset of the other,
because both directions fail badly:

| Failure | Symptom |
|---------|---------|
| the gate requires a check no workflow produces | every merge is blocked, forever, with nothing to fix from the PR page |
| the matrix produces a check the gate does not require | the check costs runner time and catches nothing |

The trap the guard was written for is `windows / fast`: it comes from
`ci-fast.yml`, which deliberately does *not* run on `main`
(`branches-ignore: [main, 'release/**']`), so requiring it would
deadlock the repository.

A check counts as "produced" only when its workflow runs both on a push
to `main` **and** on a pull request into `main`.  The second half is
the one that is easy to miss: `pull_request: branches: [main]` filters
on the PR's *base* branch, so a workflow that omits it never runs for
the merge it is supposed to be gating.

## The saturated-link benchmark (plan E6)

| Script | Purpose |
|--------|---------|
| `benchmark_saturation.py` | Drives `tests/bench/bench_saturation.cpp` — the shipped bandwidth estimator, the shipped rate controller with its resolution ladder, and the shipped pacer, over a **real UDP socket pair** whose receiving side enforces a token-bucket capacity and **drops the datagrams that overflow it**. The congestion is therefore real loss of real packets, not a simulated loss percentage. Asserts nine properties of the run (the saturation was real, the stream survived, the ladder reacted, the estimator never raised its target on a congested report, the delivered rate stayed within capacity, the offered load tracked the capacity, the ladder recovered, the throughput recovered, the ladder did not flap) and writes the artifact. Wired into CI as the `Benchmark saturated link (plan E6)` step in both the Windows and the Linux legs. |

```
python tools/benchmark_saturation.py --build-dir build/e6 \\
    --out docs/benchmarks/saturation_windows_x86_64.json
python tools/benchmark_saturation.py --build-dir build/e6 --dry-run
```

The binary is deliberately **not** a ctest case: every number in it is
machine-dependent (the loopback's real RTT, the host's real scheduling
jitter), so a threshold assertion would be a flaky test rather than a
measurement. The properties that must hold regardless of the machine
are asserted by the wrapper instead, and they are stated as
*properties* rather than as *thresholds against a reference number*.

Two scenarios are measured, and they differ **only** in the resolution
floor:

| Scenario | Floor | What it exercises |
|----------|-------|-------------------|
| `floor` | 720p | The product's legibility floor. The lowest allowed rung is twice the link's capacity, so the picture cannot be made small enough to fit — the ladder must hold the floor and let the bitrate be throttled instead. |
| `unfloored` | none | The ladder may descend to a rung that *does* fit, so the offered load converges onto the link's capacity. |

The estimator is a knob (`--bwe aimd` / `--bwe goog-cc`) rather than a
scenario, and the artifact records which one produced the numbers.

The `estimate_did_not_climb_while_congested` invariant is the
regression guard for the AIMD defect this benchmark uncovered: the
AIMD front-end used to resume its additive increase once the 500 ms
cooldown expired even while the link was *still* lossy, so the estimate
walked back up to (and past) the rate that had just been throttled. The
Goog-CC front-end already carried that guard; the AIMD one did not.

The guard is decided on the estimator's own **per-report verdict**
(`BweEstimate::raised_target`: true only on the reports where the
target actually moved up), on a report whose loss rate is at or above
the estimator's 2% congestion threshold.

Two other signals were tried, and both are wrong. The reported estimate
is an **exponentially smoothed** value, so it drifts upwards by a few
bits after a decrease without the estimator having raised anything —
the before/after pair therefore does not say whether the target was
raised. And the estimator's `reason` is **sticky**: it names the last
*change*, so it survives a report that changed nothing. A report that
found the link congested and therefore *held* the target still carries
the previous clean report's `aimd_increase` — which reads as a raise
that never happened. That is not a corner case: it is what happens
whenever a loss event is *deferred* by the estimator's `change_interval`
bound, which is the normal shape of a congested link.

A report that carries no `raised_target` field is a **hard error**, not
a report that raised nothing: the absence means the artifact came from a
binary that predates the field, and treating that as "no raise" would
turn the guard into a no-op that always passes.

The artifact's `reports` array carries the raw evidence, and a failure
itemises the offending reports rather than only reporting a count.

### The busy host

The sender is a *process on the host*, and a busy host cannot fill the
link: it delivers less than the controller asked for, so the link never
queues, nothing is dropped, and the two invariants that only mean
something under real saturation — *delivered stayed within the
capacity* and *offered load tracked the capacity* — have no answer.

That case is detected by comparing the delivered rate against the
controller's own target, and it is handled as a **skip**, not as a
failure: a measurement that did not happen is not a result, and failing
it would report a rate-control bug that is really a busy CI runner. The
wrapper re-runs the scenario up to `MAX_SCENARIO_ATTEMPTS` times, and
after that the scenario is a **failure** — a gate that cannot measure is
not a gate. The verdict's `skips` array lists every property that went
unchecked, so a green run cannot hide one.

## Release evidence (the seven-day soak)

The v1.1 release gate needs one evidence record per platform per day.
The operating procedure is `docs/plan/soak-runbook.md`.

| Script | Purpose |
|--------|---------|
| `run_soak.py` | Runs the acceptance cases and records one machine-readable record per platform per day under `build/soak/`. `--summary` prints the streak it can prove, `--require` turns that summary into a gate (exit 1 unless every platform has the streak the rule in force demands), `--self-test` pins the honesty rules. The gate rule is versioned and dated (`GATE_RULE`), and `--cut-date` selects the rule in force on the cut date — see `docs/plan/soak-runbook.md` §4.3.2. |
| `fetch_soak_evidence.py` | Pulls the CI-produced records back out of the workflow artifacts into `build/soak/`. Idempotent, and fails when an artifact cannot be read. |

```
python tools/run_soak.py --summary --require      # read the window
python tools/fetch_soak_evidence.py --days 21      # fold the CI half in
python tools/fetch_soak_evidence.py --self-test
```

## The two-machine SDK sample run (Gate B item 3)

| Script | Purpose |
|--------|---------|
| `sdk_sample_bridge.py` | One TCP NDJSON bridge per LAN host: `--mode listen` accepts one peer, `--mode connect` dials it, and each side runs its own `sdk-sample.exe` as a child in the executable's directory. Python 3.10+ standard library only (the remote host needs no packages). Forwards every signalling line **verbatim** — no candidate filtering — and writes `child.stdout.log`, `peer.stdout.log`, `child.stderr.log` and `evidence.json` into a new `--out` directory. Exit 0 requires the child to exit 0, the summary to report `rc=0` with all five counters positive, and (with `--require-relay`) `relayed=1`. |
| `package_sdk_sample.py` | Assembling step for the run: copies the built `sdk-sample.exe`, its runtime DLLs, `certs/` and the bridge into a new output directory and writes `bundle.json` (per-file SHA-256, platform, prerequisites, certificate scope). It refuses an existing output directory so a failed run's evidence is never overwritten. |

```
python tools/sdk_sample_bridge.py --mode listen --host 192.168.1.10 --port 9000 \
  --role caller --exe ./sdk-sample.exe --bind-address 192.168.1.10 --out ./runs/lan-caller
python tools/package_sdk_sample.py --binary-dir build/sdk-sample/Debug --out build/sdk-lan-bundle
```

A green bridge run is **per host**, not a verdict: the acceptance claim is
the TLS-only relay path (`relayed=1` on both physical machines, with the
relay's TLS log for the same window), and the operating procedure is
`docs/evidence/gate-b-item3-sdk-sample-two-machine.md`.

## Scripts planned

| Script | Phase | Purpose |
|--------|-------|---------|
| `check_prerequisites.py` | **P0 (done)** | Check CMake/compiler/Ninja/Python versions before build |
| `scripts/codegen.py` | P1 | Generate codec registration tables from SDP media types |
| `scripts/release.py` | P1 | Bump version, tag, build release artifacts |
| `scripts/lint.py` | P0 | Wrapper around clang-tidy, cmake-lint |
| `ci/package.sh` | P1 | Build distribution packages (.tar.gz, .zip) |
