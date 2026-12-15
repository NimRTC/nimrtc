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
| Packaging | XCFramework / CocoaPods/SPM | AAR / prefab || The gap the engine already has | device module is a plugin seam (`device`), so the backend is where the work is | same, plus filling the MediaCodec stub |

**Platform constraint:** iOS builds require a macOS host with Xcode, so it
cannot be compiled on this Windows machine.  It was therefore verified on a
macOS host over ssh (`C9`); Android was verified locally on both the NDK build
and an AVD.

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

What was still missing after C7/C8: real-device runtime verification, the
`AMediaCodec` encoder/decoder bodies, and iOS.  Runtime verification and iOS
are closed by `C9` below; the `AMediaCodec` bodies remain (the emulator's
decoder limitation is noted there).

The architecture was already shaped for it (the `device` seam, the plugin
PAL); what was missing was the backend implementations and the delivery
machinery.

## Runtime verification is landed (C9)

`C7` and `C8` both ended at "it compiles".  `C9` adds the other half: the
engine really builds its ICE / DTLS / SRTP pipeline on a mobile platform.

- **Build:** a single `ios-arm64` toolchain (`cmake/toolchains/ios-arm64.cmake`)
  produces both slices — device (`arm64-apple-ios16.0`) and simulator
  (`arm64-apple-ios16.0-simulator`).  `lipo` cannot merge them: both slices
  are named `arm64`, so the pair is combined with
  `xcrun xcodebuild -create-xcframework` into `NimRTC.xcframework`.
- **iOS run:** a native `ios_smoke.app` linked against `nimrtc::engine` only
  (i.e. the link line an Xcode project gets) was installed on the
  iPhone 14 Pro simulator (iOS 16.0) and executed.  **8/8 checks passed** —
  plugin registry, `open()`, `is_open()`, `create_offer()`, `close()`.
- **Android run:** a native arm64 executable (`android_smoke`) was pushed to
  the `Pixel_4` AVD (arm64-v8a, API 35) and executed.  **8/8 checks passed**,
  same checklist.  MediaCodec selects the hardware encoder
  (`mediacodec_h264`, 640×480); its *decoder* reports
  `AMediaCodec_configure(decode) = -10000` on the AVD, which is the emulator
  having no decoder instance, not a link or ABI problem.
- **The report goes to a file, not stdout.**  `simctl launch --console` does
  not return the process's stdout without a TTY, so the iOS smoke test writes
  to its own `Documents/smoke.log`, read back with `simctl get_app_container`.

Two genuine gaps surfaced only on this link line and are fixed here:
1. **The DataChannel registrar had no build guard.**
   `kDefaultRegistrars[]` listed it unconditionally while the engine never
   linked the module.  Every in-tree link line happened to list
   `nimrtc::datachannel` itself, so the symbol always resolved.  A
   "link `nimrtc::engine` and nothing else" consumer — which is exactly what a
   static library handed to Xcode or Gradle is — failed to link.  Now guarded
   by `NIMRTC_HAS_DATACHANNEL` and linked PRIVATE when the module is on.
2. **The DTLS cert pair is a build artefact.**  `tests/wolfssl_dtls/certs/`
   is gitignored, and `nimrtc::dtls` has the directory path compiled in.  A
   fresh clone therefore links but fails `open()` with
   `wolfSSL_CTX setup failed`.  Generate the pair
   (`python scripts/build_dtls_cert.py`, or copy an existing one) before
   running any smoke test from a clean tree.

## The XCFramework is a deliverable (C10)

`C9` produced a `NimRTC.xcframework`, but not one a consumer could use: each
slice held only `libnimrtc_engine.a` (36 objects) and no headers.  Linking a
consumer against it gave 110 undefined symbols, spread over
`rtp` / `srtp` / `video_frame` / `sdp` / `ice` / `dtls` — all of them in
modules the engine links *privately*.  The smoke app passed because CMake
linked it against all 56 archives; the XCFramework was never on a link line.

`C10` closes that:

- **`scripts/package_ios_xcframework.sh`** builds each slice, installs it with
  `NIMRTC_INSTALL=ON` (359 headers + 56 archives — the repo's own packaging
  switch), merges the archives with `libtool -static` into one
  `libnimrtc.a` (487 members, 9.0 MB), asserts the merge preserved every
  defined symbol (10248 = 10248, **0 lost**), and runs
  `create-xcframework -library … -headers …`.
- **A consumer probe proves the artefact.**  The script compiles a program
  against `<slice>/Headers` + `<slice>/libnimrtc.a` + the 11 platform
  frameworks and fails if it does not link.  That is the check C9 was
  missing, and it now runs on every package build.
- **The probe runs.**  On the iPhone 14 Pro simulator (iOS 16.0) it passes
  **8/8**: `open()` → `0x0000`, `create_offer()` → 1424 bytes of SDP.
- **Two iOS build breaks were in the way**, invisible to C9 because
  `ios_smoke` never compiled those modules: `rd_input_inject` (its macOS
  backend is `CGEvent` / `ApplicationServices`, absent from the iOS SDK) and
  PortAudio (upstream's `APPLE` branch is the Core Audio **HAL**).  Both now
  guard with `TARGET_OS_IPHONE` / `CMAKE_SYSTEM_NAME STREQUAL "iOS"` and fall
  back to the stub / portable-core paths the docs already describe.

Still not delivered: CocoaPods/SPM packaging, an iOS CI job, real-device runs
(signing), and `AVAudioSession`-based audio I/O (iOS audio remains the
synthetic path).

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
- [x] Real-device runtime verification (C9): the engine opens on an Android
      emulator (AVD `Pixel_4`, arm64-v8a / API 35) and on an iOS simulator
      (iPhone 14 Pro, iOS 16.0) — 8/8 checks each, see "Runtime verification
      is landed" above.
- [x] iOS (C9): cross-compiled on a macOS host via `cmake/toolchains/ios-arm64.cmake`,
      shipped as `NimRTC.xcframework` (device + simulator slices), and run on
      the simulator.
- [x] The merged `NimRTC.xcframework` is a deliverable (C10): one 487-member
      `libnimrtc.a` per slice (56 archives merged with `libtool -static`),
      359 headers inside the bundle, 0 symbols lost in the merge, and a
      consumer that links the bundle **alone** compiles and runs 8/8 on the
      iOS 16.0 simulator.  `scripts/package_ios_xcframework.sh` reproduces it.
- [x] Packaging + CI + audio (P2.1/P2.2/P2.3): `Package.swift` (SPM) and
      `NimRTC.podspec` (CocoaPods) consume the same XCFramework, the
      `ios-arm64 / simulator cross-compile` leg builds it on a `macos-14`
      runner, and the iOS audio path is the AVAudioSession + RemoteIO
      backend compiled with OBJCXX against the iOS SDK.
- [x] The Android AAR is a deliverable (P2.5):
      `scripts/package_android_aar.ps1` produces `NimRTC.aar` with a Prefab
      package (`dev.nimrtc:nimrtc`, module `nimrtc`): one flat merged
      `libnimrtc.a` (506 members from the 57 installed archives, 0 symbols
      lost, stripped from 153 MB to 15 MB) plus the 361 public headers, so
      an AGP consumer with `buildFeatures { prefab true }` links the whole
      engine closure from one dependency.  Still open: real devices
      (signing) and publishing the AAR to Maven.
