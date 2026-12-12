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

## Android is landed (C7)

The `android-arm64` slice added the Android leg:

- **Preset:** `android-arm64` (arm64-v8a, `android-26`, Ninja) in
  `CMakePresets.json`; it needs `ANDROID_NDK_HOME`.
- **Build switch:** `NIMRTC_MODULE_WEB_TRANSPORT` (default ON) turns off
  the msquic-backed WebTransport seam, which has no Android platform
  layer in this tree.  `NIMRTC_VENDORED_WEBRTC_APM` is off on the preset
  (the 3A prebuilt is a host artifact).
- **Audio:** the AAudio capture + playback backend
  (`aaudio_backend.cpp`) is compiled on every platform; off Android its
  factories return nullptr and `aaudio_available()` is false.
- **Video:** the MediaCodec rows compile for arm64-v8a but stay honest
  stubs (`available()` false) until the `AMediaCodec` integration lands.
- **CI:** the `android-arm64` job in `ci.yml` downloads the NDK and
  builds `nimrtc_engine` + `nimrtc_audio_device`.

What is still missing: real-device runtime verification (a device or
emulator), the `AMediaCodec` encoder/decoder bodies, and iOS.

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
- [x] A preset (`android-arm64`), a build switch (`NIMRTC_MODULE_WEB_TRANSPORT`)
      and a CI leg (`android-arm64`) (C7).
- [x] The AAudio audio backend and the MediaCodec codec rows compile for
      arm64-v8a (C7).
- [ ] Real-device runtime verification (needs a device / emulator).
- [ ] iOS (needs a Mac with Xcode).
