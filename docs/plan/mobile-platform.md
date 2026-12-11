# Mobile platforms (iOS / Android) — scoping and the owner decision (C6)

> **Status:** scoping document for the `1.4.x` Track C item C6
> (`docs/plan/v1.4x-base-capabilities-plan.md` §1).  It records what shipping
> mobile would take and carries the **owner decision**: without one, no
> mobile work starts (`C6-1` has no default).

## The owner decision

| Question | Answer |
|---|---|
| Is mobile (iOS / Android) a product goal? | **Pending** — `C6-1` has no default and the decision is the owner's. |

What is decided *here* is only the scope below; the go/no-go itself waits
on the owner.  Until it is given, no code, preset or CI job is added and
this document is the whole deliverable.

The facts the decision will rest on (from
`docs/plan/post-v1.4-gap-inventory.md` §4.2):

- no plan document, no CMake preset, no CI leg exists today;
- the README positions mobile as roadmap, not a current-track item;
- the Android MediaCodec backend is an empty stub, and iOS would need a
  VideoToolbox-backed codec path plus Xcode in CI;
- OHOS (the strategic platform) is already blocked on an external SDK
  (`production-readiness.md`'s tree-external list) and is **not** part of
  this decision.

## What shipping mobile would take (the scope, for when it is revisited)

| Area | iOS | Android |
|---|---|---|
| Platform backend | CoreAudio / AudioToolbox, VideoToolbox codec | AAudio / AudioRecord, MediaCodec codec |
| Build | Xcode project or CMake with the iOS toolchain; a preset | NDK toolchain file; a preset |
| CI | macOS runner (GitHub-hosted is available) | NDK on the Linux runner |
| Packaging | XCFramework / CocoaPods/SPM | AAR / prefab |
| The gap the engine already has | device module is a plugin seam (`device`), so the backend is where the work is | same, plus filling the MediaCodec stub |

The architecture is already shaped for it (the `device` seam, the plugin
PAL); what is missing is the backend implementations and the delivery
machinery, which is exactly why this is a *product decision* rather than a
technical question.

## Relationship to OHOS

OHOS is **not** an item here.  It has its own plan
(`docs/plan/openharmony-support.md`), its own presets, and its own blocker
(the OHOS SDK on the host).  Mobile and OHOS are separate tracks.

## Done when

- [x] The scope of a mobile port is written down.
- [ ] An owner decision exists (`C6-1`): **pending**.
- [ ] (If the decision is yes) a plan document, a preset and a CI leg.
