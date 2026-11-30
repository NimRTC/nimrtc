# v1.4 Release Status — why there is no `v1.4.0` tag yet

> **This page exists to stop a specific misreading.**
> `docs/plan/v1.4-plan.md` §0a reports every one of the sixteen items as
> signed, and `scripts/check_v14_plan_status.py` exits 0.  Neither says
> anything about *release*.  The `v1.4.0` tag is **held by owner
> decision** — see §11 of the plan.  Anything that reads plan completion
> as release readiness is wrong, and this page is where that is written
> down outside the plan so it can be found without reading §11.

| | |
|---|---|
| **`v1.4.0` tag** | **not cut — held** (owner decision, 2026-11-26) |
| **Current git tags matching `v1.4*`** | none |
| **Released line** | `v1.3.1` (the last tag on this repository) |
| **`version/v3` branch** | delivered into `feat/v14-turn-tls` — the hold is on the *tag*, not on the branch |
| **`version/v5` branch** | delivered into `feat/v14-turn-tls` on 2026-11-28 (tag `plan-1795166129234/v5`) — carries A3, A4, A5 |
| **`version/v6` branch** | **in progress** (`dependsOn: v5`) — carries the remaining work: A1, A2, A6+A7, A8a, A8b.  Created 2026-11-30 (base commit `8da3f739`).  **A8a and A8b are signed and merged into it**: A8a's evidence chain was backfilled on 2026-11-30 (`zelto freeze` → `gate` → `sign` against the existing commit `6d42a28d`; gate green — build exit 0, ctest exit 0, slice acceptance 22/22), A8b was signed the same day (its gate had already run green), and both were then merged explicitly — per ADR-018 a signature does not merge, so `zelto merge` is a separate step.  **A6+A7 are signed and merged into it as well** (commit `2d8cbad0`, 2026-11-30) — that slice went through the full flow on its own merits (`zelto freeze` → `gate` (build exit 0, `ctest` 2647/2647, slice acceptance 23/23) → `sign --approve` → `zelto merge`), not by backfill.  A1 and A2 remain: specs written, `zelto check` green, not started |
| **zelto version tags** | `plan-1795166129234/v3`, `plan-1795166129234/v5` — zelto's *version addresses* (ADR-110), **not** release tags |

## The three gates (all must hold)

From `docs/plan/v1.4-plan.md` §11.2.  They are independent.

| Gate | Requirement | Status |
|---|---|---|
| **A** | The supplementary items (§11.4, A1–A8) are developed, each via a frozen slice merged into the current version branch | open — **seven of eight closed** (A3, A4, A5 — delivered on `version/v5`, 2026-11-28; A8a and A8b — merged into `version/v6`, 2026-11-30; A6 and A7 — merged into `version/v6` as commit `2d8cbad0`, 2026-11-30).  The remaining work is on **`version/v6`** (`dependsOn: v5`), **all five slices have written specs and pass `zelto check`**.  **A8a and A8b are signed and merged** (2026-11-30): A8a's evidence chain was backfilled with `zelto freeze` → `gate` → `sign` against the existing commit `6d42a28d` (gate green — build exit 0, ctest exit 0, slice acceptance 22/22), and A8b was signed the same day (its gate had already run green); both were then merged into `version/v6` as explicit, separate steps — per ADR-018 a signature does not merge.  (Writing the backfill into the specs changed their content, which invalidated the frozen hashes; both slices were revised, re-frozen, re-gated and re-signed through `zelto` so the signature covers the spec as written).  **A6 and A7 are signed and merged** (2026-11-30): `v1-gm-srtp-backend` carries both the SM4-GCM backend (A6) and its pinned test vectors (A7) — same slice, same PR, because "a backend without vectors is not evidence".  Its gate was green on the first run (build exit 0, `ctest` 2647/2647, slice acceptance 23/23) |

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
| **B** | M3's evidence exists (real-device real-NAT D7 call; archived two-machine run; no E/S/Q regression) | open — two items still open |
| **C** | `RELEASING.md` §3.3 + `scripts/check-release-freeze.sh` pass | not started — M2's seven-day window makes the earliest cut **2026-12-08** |

## What this page is *not* saying

It does **not** say the work is unfinished.  The sixteen planned items are
signed and merged; that is recorded in §0a and in the slice event
streams.  The hold is a *release* decision, not a *completion* verdict.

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
type, is "delivered to trunk, but the release tag is held".  zelto's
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
