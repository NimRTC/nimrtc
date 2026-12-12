# Mobile platforms (iOS / Android) — scoping and the owner decision (C6)

> **Status:** scoping document for the `1.4.x` Track C item C6
> (`docs/plan/v1.4x-base-capabilities-plan.md` §1).  It records what shipping
> mobile takes and carries the **owner decision**.

## The owner decision

| Question | Answer |
|---|---|
| Is mobile (iOS / Android) a product goal? | **Yes** — decided by the owner on 2026-12-12. |
| Which platform first? | **Android** — it builds and verifies on this Windows host (NDK toolchain); iOS needs a Mac. |

The decision is now given, so mobile work is on the roadmap.  The concrete
implementation (NDK preset, device backend, MediaCodec path, CI leg) is its
own follow-up slice; this document records the decision and its constraints.

The facts the decision rests on (from
`docs/plan/post-v1.4-gap-inventory.md` §4.2):

- no plan document, no CMake preset, no CI leg existed before this decision;
- the README positions mobile as roadmap, not a current-track item;
- the Android MediaCodec backend is an empty stub, and iOS needs a
  VideoToolbox-backed codec path plus Xcode in CI;
- OHOS (the strategic platform) is already blocked on an external SDK
  (`production-readiness.md`'s tree-external list) and is **not** part of
  this decision.

## What shipping mobile takes (the scope)

| Area | iOS | Android |
|---|---|---|
| Platform backend | CoreAudio / AudioToolbox, VideoToolbox codec | AAudio / AudioRecord, MediaCodec codec |
| Build | Xcode project or CMake with the iOS toolchain; a preset | NDK toolchain file; a preset |
| CI | macOS runner (GitHub-hosted is available) | NDK on the Linux runner |
| Packaging | XCFramework / CocoaPods/SPM | AAR / prefab |
| The gap the engine already has | device module is a plugin seam (`device`), so the backend is where the work is | same, plus filling the MediaCodec stub |

**Platform constraint:** iOS builds require a macOS host with Xcode, so it
cannot be compiled or verified on this Windows machine; Android is first
because its NDK toolchain runs here.

The architecture is already shaped for it (the `device` seam, the plugin
PAL); what is missing is the backend implementations and the delivery
machinery.

## Relationship to OHOS

OHOS is **not** an item here.  It has its own plan
(`docs/plan/openharmony-support.md`), its own presets, and its own blocker
(the OHOS SDK on the host).  Mobile and OHOS are separate tracks.

## Done when

- [x] The scope of a mobile port is written down.
- [x] An owner decision exists (`C6-1`): **Yes**, Android first.
- [ ] A plan document, a preset and a CI leg (follow-up slice).
