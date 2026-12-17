# v1.4 Release Status

> **2026-12-16 update: `v1.4.2` is the current published line.**
> Tag `v1.4.2` (object `4d742e55`, peeling to `5cab1f8e`, the PR #235 merge
> of `release/1.4.2-cut` (`b900b9dd`)) was cut 2026-12-15 and its GitHub
> Release published 2026-12-15T15:32:56Z:
> <https://github.com/NimRTC/nimrtc/releases/tag/v1.4.2>. It supersedes the
> `v1.4.1` status below. **v1.4.2 is the first tag whose tree, README,
> CHANGELOG, version constants and preflight all agree** — the baseline
> every later review should sync from (`git fetch origin --prune --force
> --tags`, then read the server values from `git ls-remote --tags origin`;
> `scripts/check-release-freeze.sh` now does both and prints the server
> list at the top of its report). Note `release/1.4` itself is still frozen
> at `9c4a6dff` (the `v1.4.0` commit) — the 1.4.2 cut went through
> `release/1.4.2-cut`, not through that branch.
>
> **2026-12-14 update: `v1.4.1` supersedes the `v1.4.0` status below.**
> The `v1.4.1` tag was cut on 2026-12-11 and its GitHub Release was
> published the same day. The tag object points at `0613a0f4` (the
> PR #229 merge, which `release.yml` and the freeze checklist fixes
> landed on); the `chore(release): cut 1.4.1` commit `cae8a252` is 13
> commits *before* it and is an ancestor of the tag. The historical
> 2026-12-10 `v1.4.0` soak discussion below remains evidence for that
> cut; it no longer describes the latest published line.
>
> **2026-12-10 update: the `v1.4.0` tag now exists, but no GitHub Release has been published.**
>
> The annotated, SSH-signed tag `v1.4.0` was cut on 2026-12-09 at
> `9c4a6dff` (`chore(release): mark v1.4.0 final`) and is on `origin`.
> Two `release.yml` runs have since **failed**, so there is no `v1.4.0`
> entry in the GitHub Releases list:
>
> - Run `48300638876` (triggered by the tag push): the preflight failed
>   in *Verify the soak evidence for this release*. The tag-triggered job
>   also read the cut date from the tag object instead of the tagged
>   commit; that defect is fixed on `main` by PR #224 (`b8d83dc2`), but
>   the existing tag still points at the pre-fix commit.
> - Run `48317895467` (manual `workflow_dispatch` at `v1.4.0`): the same
>   soak step failed. It fetched 110 records from 55 artifacts and
>   reported `window NOT satisfied: windows (6/7), linux-x86_64 (6/7)`.
>
> **Why the soak gate says 6/7.** The release workflow fetches the
> window's artifacts and evaluates them at the tag. In that evidence
> there is **no record for 2026-12-02** (the scheduled soak run of that
> date was spawned late, at 2026-12-01T21:32Z, and its collector wrote the
> 12-01 record), so the streak is broken; 2026-11-25 Case D also has no
> PASS. A local read of `build/soak` (the Windows Scheduled Task's half)
> still reports `window satisfied`, which is why this page had been
> written as if the window were closed. The CI-fetched evidence is the
> authoritative set for the release gate, and it is short.
>
> **Decision (owner, 2026-12-10): wait for the next daily soak run**, which
> runs on `main` at cron `23 3 * * *` (UTC). `v1.4.0`'s commit is an
> ancestor of `main`, so a new green day measured on `main` counts toward
> this tag's window. Re-dispatch the release once the fetched window reads
> 7 consecutive green days on both platforms. The alternative (re-cutting
> the tag) was not chosen.

> **This page also exists to stop a specific misreading.**
> `docs/plan/v1.4-plan.md` §0a reports every one of the sixteen items as
> signed, and `scripts/check_v14_plan_status.py` exits 0.  Neither says
> anything about *release*.  The `v1.4.0` tag was cut on 2026-12-09; the GitHub Release is pending the CI soak window — see the update at the top of this page.  Anything that reads plan completion
> as release readiness is wrong, and this page is where that is written
> down outside the plan so it can be found without reading §11.

| | |
|---|---|
| **`v1.4.0` tag** | **cut** on 2026-12-09 at `9c4a6dff` (annotated, SSH-signed; on `origin`). The GitHub Release is **not published** yet: the `release.yml` runs failed at the soak-evidence gate (see the update at the top of this page) |
| **Gate C (release window)** | **closed** (re-checked 2026-12-05) — `tools/run_soak.py --summary --require` exits 0 with `window satisfied: 7 consecutive green days on windows, linux-x86_64`.  The freeze checklist now exits 0 with **`OK: 8 check(s) passed` and no skips** (2026-12-07 — the `hardware` item used to be the one skip; see the next row).  Every commit the green days were measured on is an ancestor of `origin/main`, so the window is credit-able.  **The window is not what is open** — the `v1.4.0` tag and Gate B's two-machine run are. |
| **`hardware` record** (the `--final-tag` check's demand) | **satisfied — procedure closed and exercised** (2026-12-07).  A real NVENC hardware-encode record: `tools/run_hardware_e2e.py --require-hardware` → **PASS**, `encoder=nvenc hw=True frames=3 rtp=3 decoded=3 mae=0.001 r=1.0`, driver `616.92`, GPU `NVIDIA GeForce RTX 3060`.  `--require-hardware` makes a host with no hardware encoder **fail** the run rather than skip it, so this is a measurement, not a skip.  The record is taken in a clean checkout of the commit being released (a throwaway worktree), so the tree it names is the tree it measured — `git_dirty: false`, and `tools/read_hardware_evidence.py <sha>` reads it back as `dirty=no tree=candidate pass=1`.  The worktree's submodules are restored from the main repo's **local** object stores (no network fetch); two of them (`openh264`, `svt-av1`) are *partial* clones upstream and hold no blobs, so they are reported as **skipped** with the reason rather than as pin failures — the `hw-e2e` build switches off exactly the plugins they back.  `scripts/check-release-freeze.sh` therefore reports **`[PASS] hardware — the hardware-encode evidence is a PASS on this tree`** and **`OK: 8 check(s) passed` with no skips** (verified against the tip on 2026-12-07).  Under `--final-tag` the only remaining failure is `version` (`NIMRTC_API_VERSION_PRE_RELEASE = "dev"`), which is the tag-cut procedure's own version bump (`RELEASING.md` §3.2 step 9) — not a defect.  **That transition has now been rehearsed** (2026-12-07): `python tools/bump_version.py --set 1.4.0 --pre-release=` clears the label in every version site, `bump_version.py --check` passes at every stage, the transition is **idempotent**, and the freeze checklist's own `sed` extraction of the macro yields an empty value afterwards — so the `--final-tag` `version` check PASSES.  The post-release bump to `1.4.1-dev` was exercised the same way.  `RELEASING.md` §3.2 step 9 was corrected in the process: it named a `version.hpp` that does not exist, and never mentioned the label at all.  **A hardware record is per-commit**: it has to be measured on whatever commit is actually tagged.  Tagging a commit does **not** change its SHA, so a record measured on commit `X` stays valid once `X` is tagged — but any **commit landed after the measurement** moves the tip to `Y ≠ X` and the record no longer answers the question.  So the order of operations at tag time is: land every remaining commit first, *then* measure, *then* tag.  Measuring and then committing invalidates the measurement. |
| **Current git tags matching `v1.4*`** | `v1.4.0` (tag object `75e5bbf7`, peeling to `9c4a6dff`); `v1.4.1` (2026-12-11, tag object `62cab22f`, peeling to `0613a0f4` — the PR #229 merge; the `chore(release): cut 1.4.1` commit `cae8a252` is an ancestor, not the tag target); `v1.4.2` (2026-12-15, tag object `4d742e55`, peeling to `5cab1f8e` — the PR #235 merge of `release/1.4.2-cut`) |
| **Released line** | `v1.4.2` (published 2026-12-15; see `CHANGELOG.md` `[1.4.2]`) |
| **Tag signing** | **verified against the real key** (2026-12-07).  The release-manager workstation's actual SSH signing key (`gpg.format = ssh`, `user.signingkey = C:/Users/Administrator/.ssh/nimrtc_signing_ed25519.pub`) signs and verifies end to end: a throwaway annotated tag was signed with `git tag -s -a`, and `python tools/verify_tag_signature.py --tag <tag>` reported `signature verified`, principal `realdesktop@163.com`, key `ED25519 SHA256:3z9Lz53tKDBFwsXxiJMvFHhPm/jLdnJUrVaw/QVSxkA` — the same fingerprint `RELEASING.md` §3.3 documents.  The throwaway tag was deleted; no release tag was cut.  The tool's own self-test is 10/10.  The **historical** release tags were read back too, and each failure is a fact about that tag rather than a defect in the tool: `v1.0.0` is a *lightweight* tag, `v1.0.1` and `v1.0.2` are annotated but **unsigned**, and `v1.3.0`'s tag object names itself `v1.3.0-staged` under a `v1.3.0` ref — the naming defect `release.yml`'s shape check exists to catch.  `v1.1.0`, `v1.2.0` and `v1.3.1` verify cryptographically.  The **shape** check (what CI can run, since CI does not hold the tag-signing key) accepts `v1.3.1`. |
| **`version/v3` branch** | delivered into `feat/v14-turn-tls` — the hold is on the *tag*, not on the branch |
| **`version/v5` branch** | delivered into `feat/v14-turn-tls` on 2026-11-28 (tag `plan-1795166129234/v5`) — carries A3, A4, A5 |
| **`version/v6` branch** | **delivered into `main`** on 2026-12-01 (PR #207, merge commit `26d4f933`) — carries A1, A2, A6+A7, A8a, A8b.  Created 2026-11-30 (base commit `8da3f739`).  **A8a and A8b are signed and merged into it**: A8a's evidence chain was backfilled on 2026-11-30 (`zelto freeze` → `gate` → `sign` against the existing commit `6d42a28d`; gate green — build exit 0, ctest exit 0, slice acceptance 22/22), A8b was signed the same day (its gate had already run green), and both were then merged explicitly — per ADR-018 a signature does not merge, so `zelto merge` is a separate step.  **A6+A7 are signed and merged into it as well** (commit `2d8cbad0`, 2026-11-30) — that slice went through the full flow on its own merits (`zelto freeze` → `gate` (build exit 0, `ctest` 2647/2647, slice acceptance 23/23) → `sign --approve` → `zelto merge`), not by backfill.  **A2 is signed and merged** (commit `4df5b30b`, 2026-11-30): full flow on its own merits (`zelto freeze` → `gate` (build exit 0, `ctest` 2738/2738, slice acceptance 30/30) → `sign --approve` → `zelto merge`).  **A1 is signed and merged** (2026-12-01): the code had landed on `version/v6` as commit `c7551a9a` without ever going through zelto, so its **evidence chain was backfilled** — the slice's `writes` list was corrected to name the three files the commit actually touched (`src/engine/src/engine.cpp`, `.github/workflows/ci.yml`, `docs/plan/v1.4-plan.md`), the spec's read-only references were given explicit `只读` markers and full POSIX paths (the D-4 gate reads bare filenames as distinct candidates), then `zelto freeze` → `zelto gate` (build exit 0, `ctest` exit 0, slice acceptance 23/23) → `sign --approve` → `zelto merge` (a no-op merge: the artifacts were already on the branch).  **Gate A is therefore 8 of 8.**  The branch **was shipped into the trunk on 2026-12-01** — PR #207 (`version/v6` → `main`), merged as `26d4f933`, with `version/v6` as a true ancestor of `main` (a merge commit, not a squash, so the version branch's commit chain stays intact as trunk ancestry per ADR-056) |
| **zelto version tags** | `plan-1795166129234/v3`, `plan-1795166129234/v5`, `plan-1795166129234/v6`, `plan-1796184654851/v7`, `plan-1796184654851/v8` — zelto's *version addresses* (ADR-110), **not** release tags |
| **`version/v7` branch (Track R)** | **delivered into `main`** on 2026-12-03 — ship ran with a no-op merge (the R1–R7 artifacts were already on `main` from merge commit `85c68eb0` + `6fb91168`); annotated tag `plan-1796184654851/v7` cut at `75ea719f`. Zelto marks v7 `delivered`. The post-merge gate was **build green / test red** (exit 8): the failing tests are the host-wide engine/video suites that abort at video/GPU init on this Windows machine (pre-existing, reproducible on a pristine `origin/main` tree, and green in GitHub Actions); the R7 measurement and the two plan-status acceptance suites are green here, while six engine-initializing R-suites abort locally for the same GPU/driver reason. No merge rollback (ADR-018); the `v1.4.0` tag was later cut on 2026-12-09. |
| **`version/v8` branch (Lane V)** | **delivered into `main`** on 2026-12-04 — the three Lane V slices (`v4-production-readiness`, `v3-dav1d-default-posture`, `v2-svt-av1-roundtrip`) were gated, signed and merged into `version/v8`; **V5 (`v1-4x-parallel-enablement`) is a fourth slice of v8 and is the one whose artifacts are NOT in the tag**: its code (`ec408e65`) landed on `main` directly at 2026-12-04 13:39, five hours before the tag was cut at 18:26, and it was retro-acknowledged into the v8 version plan afterwards (its slice ID `v1.4x-parallel-enablement` carried a dot, which zelto's slice-ID pattern rejects because `..` would be directory traversal, so the spec was renamed to `v1-4x-parallel-enablement` and the slice record created then).  The tag records the `version/v8` branch tip and is deliberately not re-pointed, so `git ls-tree plan-1796184654851/v8` shows no `*_config.hpp` owner headers.  **This is not a delivery gap** — V5's code, spec and acceptance suite (10/10) are all on `main`; it is a fact about what the tag covers.  the ship merged it into `main` (merge commit `82d7bc44`) and cut the annotated tag `plan-1796184654851/v8` at the branch tip `42fd1a2e`. Zelto marks v8 `delivered`. The post-ship acceptance on `main` was **build green / test green** (exit 0 on both legs) — unlike v7, the host-side GPU watchdog did not fire this round. **V2 also fixed a real defect**: the dav1d plugin converted Annex-B to low-overhead OBUs by dropping the start codes only, which left the OBUs without the `obu_size` field dav1d needs to find their boundaries — so the SVT-AV1 → dav1d round trip never produced a picture (dav1d answered `EAGAIN` forever). The fix (`annex_b_to_low_overhead` in `src/modules/av1/src/dav1d_decoder.cpp`) supports both Annex-B dialects and does not regress `test_dav1d_software`. This does **not** affect the `v1.4.0` release tag (cut 2026-12-09). |

## The three gates (all must hold)

From `docs/plan/v1.4-plan.md` §11.2.  They are independent.

| Gate | Requirement | Status |
|---|---|---|
| **A** | The supplementary items (§11.4, A1–A8) are developed, each via a frozen slice merged into the current version branch | **closed — eight of eight** (A3, A4, A5 — delivered on `version/v5`, 2026-11-28; A8a and A8b — merged into `version/v6`, 2026-11-30; A6 and A7 — merged into `version/v6` as commit `2d8cbad0`, 2026-11-30; A2 — merged as commit `4df5b30b`, 2026-11-30; A1 — merged 2026-12-01).  Every one of the eight went through zelto's own flow: `zelto freeze` → `zelto gate` → `zelto sign --approve` → `zelto merge`, as **separate** steps — per ADR-018 a signature does not merge.  A1's and A2's *code* had already landed on `version/v6` before their zelto flows ran (A1 as `c7551a9a`, A2 as `4df5b30b`), so for those two the slice's *evidence chain* was backfilled: A1's `writes` list was corrected to name the three files its commit actually touched, and the spec's read-only references were given explicit 只读 markers with full POSIX paths, because the D-4 gate reads a bare filename as a distinct candidate from a full path (a spec that names the right file in the wrong form is still a gate failure, and the failure is the spec's, not the code's).  A2's gate was green on its own merits (build exit 0, `ctest` 2738/2738, slice acceptance 30/30); A1's gate was green on its own merits too (build exit 0, `ctest` exit 0, slice acceptance 23/23).  **The trunk is no longer what is open**: `version/v6` was shipped into `main` on 2026-12-01 (PR #207, merge commit `26d4f933`), so all eight of A1–A8 are now on the trunk.  What is still open is the GitHub Release publication (tag cut 2026-12-09; see top of page); Gates B and C are closed |

> **2026-11-29 (owner decision).**  Gate A's list is **final**: A1 =
> `VideoPipeline`, A2 = `AudioPipeline`, A3 = `RtcpProcessor`, A4 =
> `TransportManager`, A5–A8 = the national-crypto SRTP items.  There is
> **no `1.5` line** — the next line is **`1.4.x`** — so Gate A is
> unambiguous: **A1–A8 are developed and merged *before* the `v1.4.0` tag**,
> and the post-tag work (FEC / simulcast / SVC) is planned in
> `docs/plan/v1.4x-loss-layers-plan.md`.
>
> **The deadlock this resolved.**  Until 2026-11-29, `v1.5-plan.md` said
> "this plan does not start until `v1.4.0` is published" *and* put A1 / A2
> on its own milestone — while Gate A said the tag needed A1–A8 merged
> first.  Both statements came from the owner and both were true of their
> own document, so neither could move.  The owner has now ruled that the
> collaborators belong to **this** gate, which closes it.
| **B** | M3's evidence exists (real-device real-NAT D7 call; archived two-machine run; no E/S/Q regression) | **closed** — **all three items done** (2026-12-09: the archived two-machine run — on both physical hosts both sides reported `relayed=1`, all five counters positive, `rc=0`, over the TLS-only relay with matching relay TLS logs; 2026-12-01: no E/S/Q regression — the full `ctest` matrix is green, 2759 / 2759, 0 failed, both SRTP backends; and the real-device real-NAT D7 call — record in `docs/evidence/gate-b-item1-real-device-real-nat.md`: a **real device machine** (Windows: real screen capture via Windows Graphics Capture on the RTX 3060, the **Realtek hardware microphone** at 48 kHz) called a **real NAT** (a Linux peer in the WSL2 namespace `peer-nat`, behind a kernel SNAT) through the **TLS-only** `coturn` relay, with the **D7 call-state surface** recording `connecting → connected` on both sides and `relayed: true` on both).  The verdicts are honest per the rule "no device on the host" is `SKIPPED`, never `PASS`: screen **PASS**, microphone **PASS** (366 frames), camera **SKIPPED** (no camera hardware on this host).  Two honesty notes are in the record rather than hidden: the camera is `SKIPPED` because the hardware is absent, and the peer is a network namespace on the *same physical host*, so the NAT is real but the host is not.  **The two-machine run was performed on 2026-12-09 on two physical Windows hosts** (Runshine-Workstation, 172.16.33.44; DESKTOP-HSRUK6P, 172.16.33.134); its record is [`docs/evidence/gate-b-item3-sdk-sample-two-machine-run-2026-12-09.md`](../evidence/gate-b-item3-sdk-sample-two-machine-run-2026-12-09.md).  LAN call, TLS-only TURN allocation, direct-path isolation and bidirectional audio/video/control were verified. **Gate B item 3 is now closed**: an early round had the callee report `relayed=1` while the caller reported `relayed=0` (the selected-path relay verdict defect, fixed), and the final rerun with bundle7 had `relayed=1` on both sides of both physical hosts with positive counters and `rc=0`. A separate relay-only-offer run also produced a callee access violation (`0xC0000005`), recorded in the evidence report; on 2026-12-09 it was traced to the bridge script (its `filter_line()` returned `str` into a binary socket, so the forwarding thread died and the callee's signalling was truncated) rather than to the answerer, and after the fix the relay-only flow passed 4/4 locally with `relayed=1` on both sides. The caller-side relay verdict fix also passed 116/116 targeted ICE/TURN tests. **The final two-machine rerun (2026-12-09 17:15–17:17, bundle7, exe `6180357e…`) closed the item**: on both physical hosts both sides reported `relayed=1` with all five counters positive and `rc=0`, and the relay's TLS log for the same window lists the two allocations (`49508`/`49504`, `49527`/`49531`) that match the samples' `Allocated TURN relayed address` lines. **N6's CI leg stopped being a false pass in the meantime** (2026-12-01): it used to assert only the frame counters, and because both processes run on one host their host candidates are reachable without the relay, the leg was green even when the TURN handshake had failed; it now passes the relay's trust anchor, hides the non-relay candidates (the spec's "simulated NAT"), and asserts `stats().transport.relayed == 1` on both sides.  **The real-NAT run above found and fixed a real bug in the meantime**: the engine's audio accumulator drain overran the buffer (`emitted_frames * frame_samples * channels` double-counted the frame size), which crashed the device machine with an access violation the moment the hardware microphone was pumped; fixed, and the audio suite is green (55 / 55 targeted, 881 / 881 across the engine / capture / opus / srtp / dtls / ice / transport run) |
| **C** | `RELEASING.md` §3.3 + `scripts/check-release-freeze.sh` pass | **closed — the window is satisfied** (re-checked 2026-12-05).  The collector is the authority: `python tools/run_soak.py --summary --require --expect-ref= --expect-ancestor-of HEAD --max-window-age-days 30` exits **0** with `window satisfied: 7 consecutive green days on windows, linux-x86_64` and `window closed within 30 day(s) of the candidate (2026-12-04)`.  (Write `--expect-ref=` **with no space**: bash accepts `--expect-ref ""`, but PowerShell drops the empty string argument and argparse fails outright — see `docs/plan/soak-runbook.md` §5.)  Both platforms are green: `linux-x86_64` reads **18** consecutive green days (best streak 18), `windows` reads **10** (best streak 10), against a required 7.  The two days that are neither green nor failed are named rather than hidden: 2026-11-06 and 2026-11-07 have no recorded tree state and no resolvable commit, so they do not count as green.  **The creditability question was checked, not assumed.**  The plan's operational rule 2 says an unpushed `main` makes every day measured on it un-creditable, because the release gate checks ancestry against the *tagged* tree — and `main` is currently 61 commits ahead of `origin/main`.  Every commit the green days were measured on (`8cec6a05f322`, `befbfdff7c16`, `b0191e0f7e91`, `e728d92b44b4`, `f21bd6addb7e`, `f7470a4d7f3e`, `e3da72d1860f` and the rest) was verified to be an **ancestor of `origin/main`**, so the window is credit-able as it stands.  **The freeze checklist passes too**: `bash scripts/check-release-freeze.sh` exits **0** with `OK: 8 check(s) passed` and **no skips** — `sfu`, `api` (209 public headers), `api-symbols` (1424 symbols, 0 missing), `vendor` (3 pins match), `version` (`NIMRTC_API_VERSION_PRE_RELEASE = "dev"`, a valid stage label outside a final tag), `submodules` (14 pins fetchable), `root` and `hardware` all PASS.  The `hardware` item used to be the one **SKIP** — its newest PASS record was on `081e1956f501` (2026-11-25), not on the tree being checked, and under `--final-tag` a stale record is a **FAIL**.  It is now a real **PASS**: a hardware record measured on the tree being released (2026-12-07 — see the `hardware` row above).  **What is still open is therefore not the window**: it is the GitHub Release publication (tag cut 2026-12-09; CI soak window 6/7 — see top of page). Gate B is closed (item 3 archived two-machine run, 2026-12-09 17:15).  Note that a hardware record is **per-commit** — one landed after the measurement invalidates it, so the order at tag time is *land every commit, then measure, then tag*. |

## What this page is *not* saying

It does **not** say the work is unfinished.  The sixteen planned items are
signed and merged; that is recorded in §0a and in the slice event
streams.  The tag is cut; the remaining *release* publication step is not a *completion* verdict.

## The zelto state, and why it says `delivered`

The zelto version plan (`plan-1795166129234`) marks `v3` as **`delivered`**
with a `version.delivered` event at **2026-11-25T14:43:23Z**.

That event predates the hold by roughly ten hours:  the hold decision
(`05e2bb36`) landed on `version/v3` at 2026-11-26 08:53 +0800, and the
ship ran at 2026-11-25 22:43 +0800.  At the time the event was written,
no decision existed that said "do not ship".

**The state is kept, not rewritten.**  C4 makes the event stream
append-only, and the event tells the truth about what happened: `v3`'s
content did reach `feat/v14-turn-tls` (merge commit `3365b29b`), with
`build` and `test` both green on the target.  Rewriting it to
`integrated` would make the record say something that did not happen.

What the zelto state does **not** express, and cannot without a new event
type, is "delivered to trunk, but the release tag was held at that time".  zelto's
`VersionStatus` has four values (`planned` / `in_progress` / `integrated`
/ `delivered`); none of them means "released".  So `delivered` here means
*shipped to trunk*, not *released*.  This page is the record of the
difference.

### The zelto version tag

`plan-1795166129234/v3` is zelto's **version address** (ADR-110 —
namespaced by plan), not a release tag.  It points at `a2bb408c`, the
`version/v3` tip at the moment of that ship.  It is deliberately *not*
re-pointed at later tips: it records which commit was shipped, the same
way the event does.

The same convention holds for `plan-1795166129234/v5` (`598c46e9`, the
`version/v5` tip shipped on 2026-11-28 via merge commit `9eb1b72c`) and for
`plan-1795166129234/v6` (`a672607a`, the `version/v6` tip shipped into
the trunk on 2026-12-01 via PR #207, merge commit `26d4f933`).

`plan-1796184654851/v7` is the Track R address: it was cut at `75ea719f`,
the `version/v7` tip where the eight R-slices converged.  The ship on
2026-12-03 was a no-op merge into `main` — the artifacts had already been
merged there explicitly (commits `85c68eb0` and `6fb91168`) — so the tag
records the version branch tip, not a new trunk commit.  Unlike v3/v5/v6,
the post-ship gate's test leg was red on this host (exit 8); that result is
a host GPU/driver limitation on the engine/video suite, not a merge
regression, and is recorded in the table at the top of this page.

> **All three addresses were declared but never cut (2026-12-02 → 2026-12-03).**
> The plan's own record (`versions/plan-1795166129234.json`) named
> `"tag": "plan-1795166129234/vN"` as soon as the branch was marked
> `delivered`, but no such ref existed — so the records pointed at tags
> that were not there.  All three have now been cut at the branch tip,
> which is what the convention says they mean, and all three are
> annotated and SSH-signed.
>
> The v5 address had a second defect.  This page named `331f10b4` for it,
> but that commit is the target of the bare `v5` **release** tag and sits
> on a divergent line — it is not reachable from `main`.  The address has
> the same shape as the v3 and v6 ones: the merge's second parent, i.e.
> the branch tip that was actually shipped.  For v5 that is `598c46e9`.

## Why Gate A's remaining five produced an ADR

A6/A7/A8 could not be written as ordinary slices, because **the thing
they implement does not exist yet in any standard.**

The SRTP protection profiles are registered with IANA
(<https://www.iana.org/assignments/srtp-protection/>).  That registry
carries the AES-CM family, the AES-GCM family (RFC 7714), DOUBLE_AEAD
(RFC 8723) and the ARIA family (RFC 8269).  **SM4-GCM is not in it.**
RFC 8269 is the closest precedent, and its own method is to define an
ARIA-CTR PRF and reuse the AES-GCM shape.

So A6 is not "implement a known profile" — it is **define** one, and
[`ADR-081`](../../docs/adr/ADR-081-sm4-gcm-srtp-profile.md) is where
that definition lives: the SM4-CTR PRF (hand-written mod-2^16 counter,
because GmSSL's is full-128-bit and diverges at packet 65536), the
128-bit GCM tag, the `SRTP_SM4_GCM` wire name (NimRTC's own, **not**
IANA-registered), and the seam id `kSm4Gcm = 4`.

**ADR-081's first open question is not a documentation detail**: it asks
who the interop counterpart is.  Until that is answered, A7's vectors
prove that **our implementation agrees with itself** — they do not prove
interoperability with any third-party national-crypto product, and
neither the `CHANGELOG` nor the slice spec may say they do.

## If you are about to cut a tag

Read §11.3 of the plan first.  The failure mode it guards against is
exactly the one a reader who runs a green script and stops thinking will
walk into.  Lifting the hold is an owner decision recorded in §11 — not
an inference from any script exit code.
