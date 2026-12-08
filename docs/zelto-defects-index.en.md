# zelto Defect Report — NimRTC 1.4.x / Track R

> **To:** Zelto maintainers
> **From:** NimRTC 1.4.x / Track R development (zelto-driven)
> **Period:** 2026-11-26 → 2026-12-08, during Track R (R1–R7) + Lane V (V2–V4)
> + `version/v9` (`v1-bwe-loss-window`)
> **Defect repo:** `D:\MyOpen\Zelto` (branch `main`, report baseline HEAD `a24bd02`)
> **Nature:** **Tool defects.** Everything below is zelto's own behaviour — not
> user misuse, and not a spec problem.
>
> **Status (re-verified 2026-12-08):**
>
> - **ZD-066 … ZD-069** (batch one, four defects): the fix for **all four**
>   has landed in the Zelto **working tree**, each with its own regression test
>   (`tests/zd066-*.test.ts` … `tests/zd069-*.test.ts`; 51 assertions, **51/51
>   green** when actually run). But **none of it is committed yet** — the
>   fixes are **on disk, not in any tag or release**. See the last column of
>   the §1 table for the per-defect verdict.
> - **ZD-075 … ZD-077** (batch two, three defects, new on 2026-12-08):
>   **all three are unfixed.** They were found while running the
>   `v1-bwe-loss-window` slice on `version/v9` through the full
>   freeze → gate → sign → merge pipeline, so each has a **reproducible
>   minimal reproduction**.
> - **ZD-078** (new on 2026-12-08, one defect): **unfixed.** The cockpit
>   renders the "sent back for rework" to-do as "↻ 续跑" (resume), but the
>   slice **was never stalled** — the button always fails with
>   `is not stalled`, and it is the **opposite** of the command the CLI
>   gives (`zelto run`). Found on the `r6-svc-receive-vp9` re-sign chain
>   (`sign --revise` → `freeze --refreeze`).
>
> **What this document is:** the **single entry point for the Zelto team**.
> **Eight** defects each have an individual detailed report (minimal reproduction, root
> cause, suggested fixes, regression-test suggestions); this file does the
> **indexing, cross-cutting synthesis, and prioritisation**.
>
> **The NimRTC-side workarounds have been stripped out of this document.**
> Those are consumer-side patches and are not the Zelto team's repair target.
> Each detailed report keeps a "current workaround" section, but only as
> **evidence that the defect really blocked development**, not as a fix proposal.

---

## 0. One-paragraph summary

**Seven of the eight defects share one root-cause family: the admission layer
(`check` / `freeze`) and the runtime guard (hook) each keep their own copy of
the same "fact", and the two copies drift.** The direction of the drift
determines how much work is wasted:

| Defect | Drift direction | Consequence |
|---|---|---|
| **ZD-066** | admission layer **thought it accepted it**, runtime **never got it** | artifacts are incomplete, and **silently** so |
| **ZD-069** | admission layer **let it through**, runtime **rejected it** | no artifact, but the agent knows to ask a human |
| **ZD-067** | gate says **it passed**, state machine says **it didn't** | the audit trail disagrees, and the CLI **lies** |
| **ZD-068** | budget says **it's a gate**, implementation is **a post-hoc tally** | random early stop, and it **guesses wrong** about the artifacts |
| **ZD-076** | write-set audit **recognises** the commit, artifact evidence **does not** | the whole column reads red — **6/6 false negatives** |
| **ZD-077** | merge-candidate path says **"already merged"**, pending path says **"not merged"** | a phantom to-do; two exits disagree |
| **ZD-078** | pending fact says **"run"**, frontend button posts **"resume"** | a button that always fails; the two exits disagree on the command |

**The eighth (ZD-075) is a different family: the criterion asks the wrong
question.**

| Defect | The criterion asks | It should ask | Consequence |
|---|---|---|---|
| **ZD-075** | "does the worktree **directory exist**?" | "is this directory **a usable worktree**?" | the gate runs in an **empty directory** and reports an error that points nowhere |

**The shared lesson** (ZD-069's own words — worth putting in Zelto's design docs):

> The admission layer and the runtime guard **must derive from the same source
> of truth**. Any place that keeps "a copy" of a list will silently drift the
> next time the core is extended.

**ZD-076 takes it one step further:**

> "Derive from the same source of truth" applies not just to **lists** but to
> **criterion functions**. `declaredSliceIds()` is already an exported pure
> function; the evidence layer **re-copied a narrower version of it**.

---

## 1. Defect index

| ID | Title | Severity | First seen | Hits | Fix status (re-verified 2026-12-08) | Detailed report |
|---|---|---|---|---|---|---|
| **ZD-078** | The "sent back for rework" to-do renders as "↻ 续跑" (resume), but the slice **was never stalled** | medium-high | 2026-12-08 (R6 re-sign chain) | 1 (R1/R2/R4 take the same path) | ❌ **unfixed** | [`docs/zelto-bug-zd078-rerun-action-mapped-to-resume.md`](./zelto-bug-zd078-rerun-action-mapped-to-resume.md) |
| **ZD-077** | When the event's `target` differs from the computed landing point, the ancestor-relation fallback is skipped by a `continue` | medium-high | 2026-12-04 (cockpit review) | 1 (**12 more verified as non-matching**) | ❌ **unfixed** | [`docs/zelto-bug-zd077-pending-merge-ancestor-fallback.md`](./zelto-bug-zd077-pending-merge-ancestor-fallback.md) |
| **ZD-076** | Artifact evidence recognises only the `Refs-Slice:` trailer, so already-landed slices are judged "not merged yet" | medium | 2026-12-04 (cockpit review) | **6** (R5/R6/R7/V2/V3) | ❌ **unfixed** | [`docs/zelto-bug-zd076-artifact-evidence-trailer-only.md`](./zelto-bug-zd076-artifact-evidence-trailer-only.md) |
| **ZD-075** | A leftover empty directory is taken for a worktree, so the gate runs on an empty root and reports an error that points nowhere | medium-high | 2026-12-08 (v9 gate) | 1 | ❌ **unfixed** | [`docs/zelto-bug-zd075-worktree-existence-predicate.md`](./zelto-bug-zd075-worktree-existence-predicate.md) |
| **ZD-069** | A slice's write set may name zelto's hard-protected domain, and the admission check does not block it | medium | 2026-12-03 (R7) | 1 | ✅ fixed, **uncommitted** | [`docs/zelto-bug-zd069-writeset-protected-domain.md`](./zelto-bug-zd069-writeset-protected-domain.md) |
| **ZD-068** | A slice falls back to `frozen` on budget exhaustion, but the budget **overspent threefold** with nothing stopping it | medium-high | 2026-12-02 (R4) | **3** (R4/R2/R5) | ✅ fixed, **uncommitted** | [`docs/zelto-bug-zd068-budget-overrun-not-enforced.md`](./zelto-bug-zd068-budget-overrun-not-enforced.md) |
| **ZD-067** | Gate passes but slice state never reaches `completed` (`running` state swallows `GATE_PASS`) | medium | 2026-12-02 (R3) | 1 | ✅ fixed, **uncommitted** | [`docs/zelto-bug-zd067-gate-state-mismatch.md`](./zelto-bug-zd067-gate-state-mismatch.md) |
| **ZD-066** | Multi-path bullets in the spec's scope section are silently truncated | medium-high | 2026-12-02 (R1) | 1 (**3 consecutive failures**) | ✅ fixed, **uncommitted** | [`docs/zelto-bug-zd066-scope-multipath-bullet.md`](./zelto-bug-zd066-scope-multipath-bullet.md) |

**What "fixed, uncommitted" means** — the one thing the maintainers most need
to act on:

- **The fixes really are on disk.** The corresponding code changes are in the
  Zelto working tree, and each has a companion regression test file
  (`tests/zd066-…` / `zd067-…` / `zd068-…` / `zd069-…` — **51 assertions
  total, 51/51 green when actually run**).
- **But `git log` does not show them.** Against the `HEAD` at re-verification
  time (`246648c`), **all four** fixes are in the **uncommitted** state
  (`git show HEAD:<file>` cannot see them).
- **Consequence:** anyone who installs zelto **by tag** gets none of these
  fixes. Upgrading to the newest npm package leaves the defects exactly as
  they were — while this table would otherwise read "already fixed".

**Tracking changed accordingly:** please fill in the "Fix status" column of
the §1 table with the **commit and version** once the four fixes are
**committed and released**, so users can verify their upgrade.

**Batch two (ZD-075 … ZD-077) status:** all three are **unfixed**; there is
**no change on the Zelto side yet**. They were found while running the
`v1-bwe-loss-window` slice on `version/v9` through the full
freeze → gate → sign → merge pipeline, so each one has a **reproducible
minimal reproduction** (see the individual reports).

**Batch three (ZD-078):** **unfixed**; there is **no change on the Zelto side
yet**. Unlike the first two batches, this one was found on the **NimRTC side**
while walking the **spec re-sign chain** (`r6-svc-receive-vp9`'s
`sign --revise` → `freeze --refreeze`). It belongs to the family
"**the classification was unified, the action was not**": the pending fact's
`action` field was **already correct** (`zelto run <id>`), but the frontend
picked a *different* command of its own (`/resume`) based on `kind` — see the
"Root cause" section of the detailed report.

> ⚠️ **One exception:** ZD-068's **runtime budget gate**
> (`src/core/budget/runtime-guard.ts` and its wiring into the run loop) **is
> already in `HEAD`**; what is uncommitted is its companion
> `gate-availability.ts` (diagnostics for when the gate is unavailable) and
> the regression test files. In other words ZD-068 is the **earliest-fixed**
> of the four.

**On the ordering:** ZD-068 leads not because it is the most severe, but because
it is the **only one that recurred** — it hit 3 of 7 slices, and every time it
left the pipeline sitting at "waiting for a human".

**One environment incident** (not a code defect, but it can block an entire
slice): **ZD-066's report §8b** records that after an *interrupted*
`pnpm install` left `node_modules` half-built, **every zelto CLI command**
(even the read-only `zelto next`) died with `ERR_MODULE_NOT_FOUND` — because
`dist/cli/commands/shared.js` **statically** imports the ACP adapter, so a
missing dependency for an **optional** agent adapter took down commands that
have nothing to do with ACP. See that section on "fault-radius amplification".

---

## 2. Suggested priority

### P0 — ZD-068 (the budget gate is not a gate)

**Why P0:** it **repeatedly** knocks already-successful slices back to
`frozen`, so work whose artifacts are intact and which only needs
"gate + sign + merge" **always** needs a human. The overrun multiples differ
every time (2.5× / 5× / 2×), which shows **nothing is stopping it mid-flight**.

**The single most important observation** (please weigh this heavily when
evaluating fixes):

> The **absolute** overrun amounts ($15.34 / $30.61 / $12.32) have **no
> correlation with the agent's actual output quality**. R2 overran by 5× and
> produced a module whose tests were all green, a 100%-compliant write set,
> and an 8/8 acceptance suite. **The budget number tells you nothing about
> whether the slice succeeded** — so using it as a gate neither saves money
> nor guarantees quality. It just **randomly** stops work early. The metric
> that actually correlates with output is **whether acceptance passed**.

This means: a budget overrun **should not** be treated as a "slice failed"
verdict. The correct semantics of an overrun is "this slice cost more than
expected", not "this slice was done badly".

**Three suggested fixes** (details in the individual report):
- **A (recommended):** the budget must be able to **abort** the agent, not just
  tally it afterwards — the checkpoint must fire while the agent is **still
  running**.
- **B:** the overrun message must state **facts**, not guesses like
  "the dependencies in the worktree may be empty".
- **C:** give the "overran but artifacts are intact" case an **explicit
  recovery path** (artifacts in place → gate → sign → merge).

### P1 — ZD-066 (the write set is silently narrowed)

**Why P1:** it **silently** shrinks the C9 authorisation boundary — the spec
names the file, the human believes it is authorised, and in fact the agent is
blocked by the write-set guard from touching it. Worse, **the error message
blames the spec** — and the spec is **correct**. R1 failed three times in a row
because of this.

> **Deadlock risk:** the natural human reaction is to edit the spec (add the
> write-set entry) → but `refreeze` **re-derives** the write set from the spec
> → so the newly added entry is **overwritten by the spec** → editing it any
> number of times achieves nothing.

**Fix orientation** (details in the individual report): **fix it in the parser,
not in the evaluator** — every backticked segment inside one bullet counts as a
path, instead of only the first.

### P2 — ZD-069 (the write set may name the hard-protected domain)

**Why P2:** it is **friendly** (the agent raises a blocker rather than silently
doing half the work), but it still costs one agent turn plus one human round
trip.

**Core problem:** the core's `PROTECTED_PATTERNS` and the **hand-written
four-entry list** in the admission layer's `write-set.ts` drift apart. The core
added `scripts/**`, `.github/workflows/**`, `package.json` and the various lock
files; the **admission layer never followed**.

**Incidental finding:** bare directory names vs. `**` patterns —
`isInWriteSet()` performs no directory-containment check, which is
**inconsistent** with `resolveAcceptance()`'s directory semantics. The same
path gets opposite answers in the two places.

**There is also a project-config hazard** (needs Zelto-side exposure): NimRTC's
`policy/policy.yaml` carries an `allow-write-6` rule permitting writes to
`scripts/**` — but that rule **can never take effect** (the core's protected
domain has higher priority) — and **nothing tells the project "your rule is
dead"**. An allow rule that can never fire is **worse than no rule at all**,
because it makes the project author believe `scripts/` is writable.

### P0 — ZD-075 (the gate runs on an empty root)

**Why P0:** it makes the gate execute **in a directory that is not a
worktree**, and the **failure message points nowhere** (it says "directory
`build` does not exist", while `build` sits happily in the main worktree).
The human's first reaction is "the agent broke the CMake configuration" —
**and both of those are wrong**.

**Especially notable:** the gate failed in **75 milliseconds**, whereas a
normal gate run takes **20 minutes**. That "fast failure" is deeply
misleading: it looks like "the environment isn't set up", when in fact the
**root directory was wrong altogether**. The gate's **observability** is
destroyed here.

**Why ZD-016/017 did not catch it:** those two are about "**how to delete the
directory**"; this one is about "**when it cannot be deleted, how to stop
other commands from stepping on it**". Two clearly separated concerns.

**Fix orientation:** change `exists()`'s criterion from "the directory
exists" to "**this is a usable worktree**" (`looksLikeWorktree` and
`isRegistered` both already exist — they simply are not wired in); and the
gate must name the problem explicitly when the root is unusable.

### P1 — ZD-078 (a button that always fails, and two exits that disagree)

**Why P1:** it offers an action that **always fails** — "↻ 续跑" (resume) on
`r6-svc-receive-vp9` reports `is not stalled`, even though the slice **was
never stalled** (`stall.class === null`; it was sent back by a human via
`sign --revise`).

**Worse, it is the opposite of the CLI's command**: the CLI says
`zelto run <id>` (which works), the cockpit says "resume" (which cannot).
**Nobody knows which to trust** — and the cockpit is the default exit.

**Core problem:** the to-do **classification** (`kind: 'rerun'`) and the to-do
**action** were treated as the same thing — the frontend picks an endpoint from
`kind`, while the fact already carries the correct `action` (`zelto run <id>`).
**The classification was unified; the action was not.**

**Hit surface:** every `sign --revise` produces this state — R1 / R2 / R4 / R6
all needed re-signing because V5 (config-key sinking) changed the criterion,
so **four slices hit it at once**.

**Fix direction:** give the fact an **action kind** (`actionKind`) and let the
frontend dispatch on it; **and** make `resume`'s error message carry
"you want `zelto run <id>` instead" — the frontend fix alone does not help
someone who types `resume` in the terminal.

### P2 — ZD-077 (phantom to-do, and two exits that disagree)

**Why P1:** it produces a **phantom to-do** (an already-merged slice shows as
"waiting to merge"), and **the same thing gets opposite conclusions from the
CLI and the cockpit** — `zelto next --dry-run` says "artifacts already on
main, taking the no-op merge path", the cockpit says "waiting to merge into
target". **Two exits fight; the human does not know which to believe.**

**Core problem:** in `alreadyLandedIn`, the line
`if (h.target !== undefined) { ...; continue; }` **skips the
ancestor-relation fallback**. But D-74's design explicitly acknowledges that
the event's `target` and the computed landing point **may differ** (a slice
merged into `version/v1`, later that version shipped into trunk) — so that
`continue` is a **dead path**, and every slice in that shape is hit.

**Fix orientation:** the three criteria (event target matches / mergeCommit is
an ancestor / artifacts present on the tree) should be **parallel alternatives
("or")**, not chained into a short-circuit by `continue`.

### P2 — ZD-076 (6/6 false negatives in artifact evidence)

**Why P2:** it does **not** affect code correctness (the artifacts are on the
branch because they are on the branch; acceptance passed because it passed).
It is purely a **presentation-layer false negative**.

**But it turns the whole column red**, and it shows an **already-delivered**
version as "not done" — and that signal drives people to **redo work that is
already finished**. That is real, expensive waste.

**Core problem:** `artifact-evidence.ts` scans only the `Refs-Slice:` trailer,
while **Zelto already knows the trailer can be lost** (D-69) and **already
has** a fallback criterion (`declaredSliceIds()` in `core/sched/audit.ts`:
trailer **or** subject). **The same criterion exists in two modules, and the
evidence layer's copy is the narrower one.**

**Fix orientation:** `artifact-evidence.ts` should **reuse** the already
exported `declaredSliceIds()` — converging the copies into one rather than
adding a second criterion. **This changes no ADR-126 decision**; it only adds
the fallback Zelto already acknowledged elsewhere.

### P3 — ZD-067 (the gate lies about the state transition)

**Why P3:** it does not affect code correctness, but it makes "the gate passed"
disagree with the audit trail, and the CLI prints success **unconditionally**.

**Core problem:** in `applyGatePass()`, the exception from `store.transit` is
**silently swallowed** (the intent being "not forcing the state is more honest
than forcing it"), yet the **CLI still prints
`Slice transitioned to "completed"`** — the transition failed, and the success
wording is spoken anyway.

**Note:** ZD-067 and "the agent process died mid-run, leaving the state at
`running`" are **two separate problems**. The latter exposes a gap where the
watchdog and the reaper each cover **half**:

- watchdog (`watchdog.ts`): `stall.class !== null` → auto-recover `running → frozen`
- reap (`reap.ts`): `stall.class === null` → **lists only, does not change the
  state**; a human must run `zelto stall --reap` explicitly

In other words, the "agent died with no stall classification" class has **no
automatic path at all — only a human can rescue it**. As long as nobody
notices the `running` slice hanging in `zelto status`, that slice is **stuck
permanently** (`gate` requires `frozen`, so it cannot be merged).

---

## 3. Cross-cutting analysis: what the seven defects have in common

### 3.1 "Two copies of the same fact" is the largest root-cause family

| Fact | Copy A | Copy B | Drift direction |
|---|---|---|---|
| Paths named in the spec | the parser in `src/core/spec/scope.ts` | the evaluator in `src/core/spec/write-set.ts` | A narrows / B lets through (ZD-066) |
| Protected-domain list | `PROTECTED_PATTERNS` in `src/core/policy/engine.ts` | the hand-written 4-entry list in `write-set.ts` | A grows / B lags (ZD-069) |
| Gate result | `applyGatePass()`'s return value | the CLI's unconditional print | state machine says no / CLI says yes (ZD-067) |
| Budget | the `budgetLimitUsd` config | the checkpoint in the agent run loop | config looks like a gate / implementation is a tally (ZD-068) |
| "which slice owns this commit" | `declaredSliceIds()` in `core/sched/audit.ts` (trailer **or** subject) | the probes in `core/project/artifact-evidence.ts` (**trailer only**) | A accepts / B rejects (ZD-076) |
| "has this slice been merged" | `alreadyLandedIn` in `core/pending/merge-candidates.ts` | the cockpit's `/api/pending` assembly | A affirms / B denies (ZD-077) |
| "what should this to-do do" | the `action` field in `core/pending/collect.ts` (`zelto run <id>`) | the frontend's hard-coded `case 'rerun'` → `/resume` | A affirms / B denies (ZD-078) |

**ZD-076 is the most instructive member of this family**, because it proves
something:

> Criterion functions **can** be converged into a single exported pure
> function. `declaredSliceIds()` is already an `export function`, pure string
> parsing, no git, no state — the evidence layer **could** simply call it,
> and instead **re-copied a narrower version**.

**The eighth (ZD-077) adds a layer**: not "two copies", but "**one copy whose
criteria are short-circuited by a `continue`**". The `continue` turns
"or"-related criteria into an "and". That is more insidious than copying,
because **the code looks like it has only one criterion**.

**The unified fix orientation we suggest** (not four separate patches, but
converging the number of copies):

1. **The admission layer should derive from the core, not copy it.**
   `write-set.ts` already does `import { PROTECTED_PATTERNS }` — replace that
   hand-written enumeration with a direct call to
   `writeSetHitsProtectedDomain()`, or at minimum make it evaluate against the
   **full** `PROTECTED_PATTERNS` set. Then adding a protected pattern to the
   core automatically keeps the admission layer in step, and **drift becomes
   impossible**.
2. **A failed evaluation must make the success wording stop.** ZD-067's CLI
   output should be driven by `applyGatePass()`'s return value; when the
   return value is absent, `facts` should carry `stateTransition: 'failed'`
   and `stateFrom` so the event stream records the truth.
3. **Error messages must name the right party.** ZD-066 points at the spec
   (which is correct); ZD-069 reports "you are in the write set but this is a
   protected domain" as "not in the write set" — the former is a **permanent**
   refusal that deserves immediate recognition, the latter means "you wrote
   the wrong path". **ZD-075 is the most extreme form of this**: the gate runs
   in an empty directory and reports "directory `build` does not exist" —
   pointing at the **CMake configuration** and the **agent's code**, both of
   which are **correct**.
4. **Criteria that mean "or" must not be written as "and".** ZD-077's
   `continue` chains three parallel fallback criteria into a short-circuit.
   When writing such criteria, **each should return a boolean independently**
   and let the caller aggregate — rather than relying on control flow to
   implicitly "short-circuit" the ones after it.
5. **Several exits must use one criterion.** In ZD-077 the CLI and the cockpit
   reach opposite conclusions about the same slice because they take different
   paths. **One criterion, two exits.**
6. **A "classification" is not an "action".** In ZD-078 the pending fact's
   `action` field was **already correct** (`zelto run <id>`), yet the frontend
   picked a different command (`/resume`) from the `kind`. **Any render layer
   that dispatches an endpoint should read the action from the fact, never
   infer it from the classification** — the classification is for humans to
   read; the action is for humans to *execute*. They are not the same thing.

### 3.2 Reports and prompts must state facts, not guesses

ZD-068's overrun message, verbatim:

```
✖ 预算耗尽（$15.34 / 上限 $6.00）——未进入 gate，等人处理
    这些依赖 worktree 里可能是空的 —— 门禁可能会因此失败
```

"**May be empty**" — in fact it was **not** empty (all 16 write-set files had
landed, the build passed, ctest was green, acceptance passed). That sentence
misleads: **it makes a human think the artifacts may be worthless**, and
therefore inclined to abandon the slice, rewrite the spec and re-run it — and
**that** is the real waste.

### 3.3 Failures must land where the artifacts still are

ZD-066 and ZD-069 both fire while the agent **is still running**; ZD-068 and
ZD-067 both fire after the agent **has finished** and the artifacts **have
landed**.

**These are two different failure positions, each with its own correct
semantics**:

| Failure position | Correct semantics | Current behaviour |
|---|---|---|
| agent **still running** (ZD-066/069) | the admission layer **should have blocked it earlier** — don't let the agent hit a wall | blocked too late → one agent turn + one human round trip wasted |
| agent **already finished** (ZD-068/067) | artifacts are in place → **do not re-run**; just finish the remaining three steps | falls back to `frozen` / state stuck → a human must rescue it |
| **before** the gate runs (ZD-075) | root unusable → **name it explicitly**; don't let the build command take the blame | runs in an empty directory, reports "directory `build` does not exist" → the human looks in the wrong place |
| the **presentation** layer (ZD-076/077) | fact and presentation **must agree** | false negatives / phantom to-dos → people **redo finished work** |

ZD-068's report flags a **reverse cost effect** worth noting:

> The more the overrun, the more turns the agent takes, so the "post-hoc human
> rescue" gets *more* expensive — and the rescue content (run the gate, sign,
> merge) is precisely the **cheap** part. **The gate is in the wrong place**:
> it should stop in front of the agent, but it stops in front of "the gate" —
> and that work was going to happen anyway.

### 3.4 Consolidated regression-test suggestions

Each individual report carries its own regression-test suggestions. Merged
together, these are the tests worth having on the Zelto side:

1. **Admission-layer ↔ runtime-guard consistency test** (covers ZD-066 **and**
   ZD-069): assert that "write sets the admission layer accepts" ⊆ "write sets
   the runtime guard allows", and that `writeSetHitsProtectedDomain()` judges
   against the **full** `PROTECTED_PATTERNS` set. Once this test exists,
   neither defect **can** recur.
2. **Budget-abort test** (ZD-068): use a fake agent guaranteed to overrun (or
   set `budgetLimitUsd` very small), assert the agent is aborted **mid-run**
   and that cumulative cost at abort time is ≤ limit + margin.
3. **Message-wording test** (ZD-068): assert the overrun message contains no
   unverified guesses like "may be empty", and does describe the worktree's
   actual state.
4. **State-transition unit test** (ZD-067): build a slice with
   `state: running` / `stall.class: null`, run `applyGatePass`, assert the
   events contain **no** `state: 'completed'` and that **no** sign request was
   generated.
5. **CLI output test** (ZD-067): assert that when the gate fails on the state
   transition, the output does **not** contain "transitioned to "completed"".
6. **Watchdog coverage test** (ZD-067): build a slice that is `running` with no
   stall classification and a dead process, trigger the watchdog, assert the
   state falls back to `frozen`.
7. **Scope-parsing regression** (ZD-066): multiple paths in one bullet → **all**
   of them land in `paths`; and a backticked segment containing whitespace
   (`` `node --test ...` ``) still does **not** count as a path (ZD-006
   semantics must not be broken).
8. **Criterion-consistency test** (ZD-076, **the most important**): build a
   commit with only a `feat(<id>): slice approved` subject and **no** trailer,
   feed it to both the write-set audit and the artifact evidence, and assert
   that **both recognise it**. Once this test exists, ZD-076 **cannot recur**.
9. **Ancestor fallback is not skipped** (ZD-077): build "the event records
   `target: 'version/v1'`, `eventLabel` computes to `'main'`, and `mergeCommit`
   is an ancestor of `HEAD`" → assert `alreadyLandedIn` returns **`true`**.
   Once this test exists, ZD-077 **cannot recur**.
10. **Worktree-existence criterion test** (ZD-075): build an **empty
    directory** (no `.git` pointer file, not registered with git) → assert
    `exists()` returns **`false`**; build one **with** a `.git` pointer file →
    assert `true`.
11. **Gate-root-unusable error test** (ZD-075): assert the error message
    **contains** "not a usable worktree" or equivalent wording, and does
    **not** contain "Could not read directory "build"" — the wording that
    points nowhere.
12. **Negative tests (a fallback must not become "accept anything")**: all
    three of ZD-075/076/077 need negative cases — a directory with neither a
    pointer file nor a git registration; a commit matching neither trailer nor
    subject; a history event whose mergeCommit is not an ancestor of the target
    ref.
13. **Action-kind dispatch test** (ZD-078, **the most important**): build a
    slice with `sign.revised` + `state: frozen` + `stall.class: null`, assert
    the cockpit's "sent back" to-do posts `POST /run`, **not** `POST /resume`.
    Companion negative case: a slice with `stall.class !== null` still posts
    `POST /resume`.
14. **Two exits agree on the action** (ZD-078): assert the cockpit's "sent
    back" to-do `action` is **identical** to the CLI `zelto next` `action`
    (`zelto run <id>`). This prevents **any** form of divergence, not just the
    current one.
15. **The error message carries the way out** (ZD-078): call `resume` on a
    "sent back for rework" slice → assert the message **contains**
    `zelto run <id>`, not just "is not stalled".

---

## 4. One aggregate observation from the consumer's side (for context, not a defect)

One statistical fact falls out of these defects combined: across Track R's seven
slices (R1–R7) plus `version/v9`'s `v1-bwe-loss-window`, **every human
intervention pointed at tool behaviour** — not once at spec quality or
implementation quality. The quality of the artifacts themselves was stable
throughout (write sets compliant, ctest green, acceptance green).

In other words: **the human cost in the current zelto workflow is produced
mainly by tool defects, not by "the agent didn't do a good enough job."**

**Batch two (ZD-075…077) pushes that observation a little further.** On the
`v1-bwe-loss-window` slice, human intervention happened **three times**, and
each time for a **different, unrelated** tool defect:

| Human intervention | Defect triggered | Nature of the defect |
|---|---|---|
| the gate failed in 75 ms and the human had to work out "why so fast?" | ZD-075 | the criterion asks the wrong question |
| acceptance could not find the file, so the human rewrote `acceptance.dir` as an absolute path | ZD-075 (same root) | the same root showing up downstream |
| cockpit review found 6 false negatives | ZD-076 | two copies of the same fact |
| cockpit review found a phantom to-do | ZD-077 | "or"-related criteria short-circuited |

**One slice, three interventions, three different defect families.** That is
not bad luck — it means **every criterion layer of the tool has its own hole**.

**One positive observation worth recording**: ZD-075/076/077 are all of the
"the mechanism is right, the criterion is too narrow" kind. Zelto's design
skeleton (ADR-126 using git facts rather than state files; D-74 separating "the
target the event recorded" from "the computed landing point"; ZD-016/017
separating "fact" from "symptom") is **right**. The defects are all in the
**last mile of the criterion implementation**. That means **the fixes can be
local** — no design needs overturning.

---

## 5. Detailed reports

Each contains the minimal reproduction, root cause, suggested fix, and
regression-test suggestions.

| File | One-line summary |
|---|---|
| [`zelto-bug-zd075-worktree-existence-predicate.md`](./zelto-bug-zd075-worktree-existence-predicate.md) | A leftover **empty directory** is taken for a worktree; the gate runs on an empty root, fails in 75 ms, and reports "directory `build` does not exist" |
| [`zelto-bug-zd076-artifact-evidence-trailer-only.md`](./zelto-bug-zd076-artifact-evidence-trailer-only.md) | Artifact evidence recognises **only** the `Refs-Slice:` trailer, judging **6** already-landed slices "not merged yet" |
| [`zelto-bug-zd077-pending-merge-ancestor-fallback.md`](./zelto-bug-zd077-pending-merge-ancestor-fallback.md) | When "the event's `target` ≠ the computed landing point", the **ancestor fallback is skipped by a `continue`** → phantom to-do |
| [`zelto-bug-zd066-scope-multipath-bullet.md`](./zelto-bug-zd066-scope-multipath-bullet.md) | Multiple paths in one scope bullet — **only the first** lands in the write set; the rest are **silently dropped** |
| [`zelto-bug-zd067-gate-state-mismatch.md`](./zelto-bug-zd067-gate-state-mismatch.md) | The post-gate state transition fails and is **silently swallowed**, but the CLI **reports** "transitioned to completed" |
| [`zelto-bug-zd068-budget-overrun-not-enforced.md`](./zelto-bug-zd068-budget-overrun-not-enforced.md) | `budgetLimitUsd` is a **post-hoc tally**, not a gate; 2–5× overruns with nothing stopping it |
| [`zelto-bug-zd069-writeset-protected-domain.md`](./zelto-bug-zd069-writeset-protected-domain.md) | The write set may name the core's hard-protected domain; the admission layer **accepts** it and the runtime **rejects** it — the two layers drift |

---

**Status (in two batches):**

- **Batch one (ZD-066 … ZD-069):** the fixes have **landed in the Zelto
  working tree with their regression tests green**, but are **not yet
  committed** (re-verified 2026-12-04, Zelto `HEAD` = `246648c`). What is
  outstanding is **"commit + release"**, not "fix" — see the note under the
  §1 table.
- **Batch two (ZD-075 … ZD-077):** **all three are unfixed**; there is **no
  change on the Zelto side yet**. They were found while running the
  `v1-bwe-loss-window` slice on `version/v9` through the full
freeze → gate → sign → merge pipeline, so each has a **reproducible minimal
reproduction**.
- **Batch three (ZD-078):** **unfixed**; there is **no change on the Zelto side
  yet**. Found on the **NimRTC side** while walking the **spec re-sign chain**
  (`r6-svc-receive-vp9`: `sign --revise` → `freeze --refreeze`).
  It belongs to the family "**the classification was unified, the action was
  not**" — the pending fact's `action` field was **already correct**
  (`zelto run <id>`), but the frontend picked a *different* command of its own
  (`/resume`) based on `kind`.

**Tracking:** once each fix is **committed and released** on the Zelto side,
please fill in the "Fix status" column of the §1 table above (commit +
version), so the consumer can verify the upgrade.

### Appendix: three things handled on the NimRTC side

1. **Cross-links added.** This file and the seven detailed reports now link to
   each other, so the index is reachable from any single report.
2. **`policy/policy.yaml`'s `allow-write-6` (`scripts/**`) is still a dead
   rule** and **still has no effect** (`scripts/**` is in the kernel's
   `PROTECTED_PATTERNS`, and the protected domain outranks project rules).
   The Zelto side has now added `src/core/policy/shadowed-rules.ts` in its
   working tree and wired it into `zelto check`'s output — **exactly the
   thing §2 P2 asked for** ("nothing tells the project that this rule is
   dead").
   > But that is **uncommitted** too. So until that fix ships, the NimRTC
   > side can only state the fact **in a comment** — which it now does.

**中文版**: [`zelto-defects-index.md`](./zelto-defects-index.md) —— same content,
for the NimRTC side of the record.
