# zelto Defect Report — NimRTC 1.4.x / Track R

> **To:** Zelto maintainers
> **From:** NimRTC 1.4.x / Track R development (zelto-driven)
> **Period:** 2026-11-26 → 2026-12-04, during Track R (R1–R7) + Lane V (V2–V4)
> **Defect repo:** `D:\MyOpen\Zelto` (branch `main`, report baseline HEAD `048c72a`)
> **Nature:** **Tool defects.** Everything below is zelto's own behaviour — not
> user misuse, and not a spec problem.
>
> **Status (re-verified 2026-12-04):** the fix for **all four** defects has
> landed in the Zelto **working tree**, each with its own regression test
> (`tests/zd066-*.test.ts` … `tests/zd069-*.test.ts`; 51 assertions, **51/51
> green** when actually run). But **none of it is committed yet** — the
> fixes are **on disk, not in any tag or release**. See the last column of
> the §1 table for the per-defect verdict.
>
> **What this document is:** the **single entry point for the Zelto team**.
> Each defect has an individual detailed report (minimal reproduction, root
> cause, suggested fixes, regression-test suggestions); this file does the
> **indexing, cross-cutting synthesis, and prioritisation**.
>
> **The NimRTC-side workarounds have been stripped out of this document.**
> Those are consumer-side patches and are not the Zelto team's repair target.
> Each detailed report keeps a "current workaround" section, but only as
> **evidence that the defect really blocked development**, not as a fix proposal.

---

## 0. One-paragraph summary

**All four defects share one root-cause family: the admission layer
(`check` / `freeze`) and the runtime guard (hook) each keep their own copy of
the same "fact", and the two copies drift.** The direction of the drift
determines how much work is wasted:

| Defect | Drift direction | Consequence |
|---|---|---|
| **ZD-066** | admission layer **thought it accepted it**, runtime **never got it** | artifacts are incomplete, and **silently** so |
| **ZD-069** | admission layer **let it through**, runtime **rejected it** | no artifact, but the agent knows to ask a human |
| **ZD-067** | gate says **it passed**, state machine says **it didn't** | the audit trail disagrees, and the CLI **lies** |
| **ZD-068** | budget says **it's a gate**, implementation is **a post-hoc tally** | random early stop, and it **guesses wrong** about the artifacts |

**The shared lesson** (ZD-069's own words — worth putting in Zelto's design docs):

> The admission layer and the runtime guard **must derive from the same source
> of truth**. Any place that keeps "a copy" of a list will silently drift the
> next time the core is extended.

---

## 1. Defect index

| ID | Title | Severity | First seen | Hits | Fix status (re-verified 2026-12-04) | Detailed report |
|---|---|---|---|---|---|---|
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

## 3. Cross-cutting analysis: what the four defects have in common

### 3.1 "Two copies of the same fact" is the only root-cause family

| Fact | Copy A | Copy B | Drift direction |
|---|---|---|---|
| Paths named in the spec | the parser in `src/core/spec/scope.ts` | the evaluator in `src/core/spec/write-set.ts` | A narrows / B lets through (ZD-066) |
| Protected-domain list | `PROTECTED_PATTERNS` in `src/core/policy/engine.ts` | the hand-written 4-entry list in `write-set.ts` | A grows / B lags (ZD-069) |
| Gate result | `applyGatePass()`'s return value | the CLI's unconditional print | state machine says no / CLI says yes (ZD-067) |
| Budget | the `budgetLimitUsd` config | the checkpoint in the agent run loop | config looks like a gate / implementation is a tally (ZD-068) |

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
   the wrong path".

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

---

## 4. One aggregate observation from the consumer's side (for context, not a defect)

One statistical fact falls out of these four defects combined: across Track R's
seven slices (R1–R7), **every human intervention pointed at tool behaviour** —
not once at spec quality or implementation quality. The quality of the
artifacts themselves was stable throughout (write sets compliant, ctest green,
acceptance green).

In other words: **the human cost in the current zelto workflow is produced
mainly by tool defects, not by "the agent didn't do a good enough job."**
Fixing these four should measurably reduce the "needs a human" rate per slice
— ZD-068 above all, since it hit 3 of the 7 slices.

---

## 5. Detailed reports

Each contains the minimal reproduction, root cause, suggested fix, and
regression-test suggestions.

| File | One-line summary |
|---|---|
| [`zelto-bug-zd066-scope-multipath-bullet.md`](./zelto-bug-zd066-scope-multipath-bullet.md) | Multiple paths in one scope bullet — **only the first** lands in the write set; the rest are **silently dropped** |
| [`zelto-bug-zd067-gate-state-mismatch.md`](./zelto-bug-zd067-gate-state-mismatch.md) | The post-gate state transition fails and is **silently swallowed**, but the CLI **reports** "transitioned to completed" |
| [`zelto-bug-zd068-budget-overrun-not-enforced.md`](./zelto-bug-zd068-budget-overrun-not-enforced.md) | `budgetLimitUsd` is a **post-hoc tally**, not a gate; 2–5× overruns with nothing stopping it |
| [`zelto-bug-zd069-writeset-protected-domain.md`](./zelto-bug-zd069-writeset-protected-domain.md) | The write set may name the core's hard-protected domain; the admission layer **accepts** it and the runtime **rejects** it — the two layers drift |

---

**Status:** the fix for all four defects has **landed in the Zelto working
tree with its regression tests green**, but is **not yet committed**
(re-verified 2026-12-04, Zelto `HEAD` = `246648c`). What is outstanding is
**"commit + release"**, not "fix" — see the note under the §1 table.

**Tracking:** once each fix is **committed and released** on the Zelto side,
please fill in the "Fix status" column of the §1 table above (commit +
version), so the consumer can verify the upgrade.

### Appendix: two things handled on the NimRTC side

1. **Cross-links added.** This file and the four detailed reports now link to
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
