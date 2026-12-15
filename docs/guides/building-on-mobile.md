# Building NimRTC for iOS and Android

> **Audience**: integrators shipping a NimRTC-based client on iOS or
> Android.  This guide covers the two cross-compile legs and the runtime
> check to run before trusting either of them.
>
> **Status**: both legs build, link, and run.  iOS ships as an
> `XCFramework` that a consumer links **on its own** — one archive per
> slice, headers inside the bundle, every transitive module and vendored
> dependency merged in.  Android ships as an **AAR with a Prefab package**
> (`dev.nimrtc:nimrtc`), consumed by the Android Gradle Plugin with
> `buildFeatures { prefab true }`; the AAR carries one merged `libnimrtc.a`
> plus the 361 public headers.  On iOS the audio path is the
> `AVAudioSession` + RemoteIO backend (not PortAudio), and the XCFramework
> is consumable through `Package.swift` (SPM) or `NimRTC.podspec`
> (CocoaPods).  On Android the audio path is AAudio and the H.264 codec is
> MediaCodec.
>
> The reasoning behind every platform guard below is in
> [the mobile-platform plan](../plan/mobile-platform.md),
> [the C9 slice spec](../../specs/slices/c9-mobile-runtime.md) (runtime),
> and [the C10 slice spec](../../specs/slices/c10-ios-xcframework.md)
> (the XCFramework deliverable).

---

## 1. What you get

| Platform | Artefact | What is inside |
|---|---|---|
| iOS | `NimRTC.xcframework` | two slices, `ios-arm64` (device) + `ios-arm64-simulator`; each holds **one merged `libnimrtc.a`** plus a `Headers/` tree |
| Android | `NimRTC.aar` (Prefab `dev.nimrtc:nimrtc`) | `arm64-v8a`; one merged `libnimrtc.a` plus the 361 public headers, consumed with `buildFeatures { prefab true }` |

Both are **static**.  There is no shared object to install, and no dynamic
dependency beyond the platform frameworks.

### 1.1 Link the iOS bundle, not the engine archive

The merged `libnimrtc.a` is the whole closure: engine, the ~55 modules it
links privately, and the vendored archives (`libopus`, `libsrtp3`,
`libjuice`, `libwolfssl`, `libyuv`, `libsamplerate`).  You do **not** add
`libnimrtc_rtp.a` and friends to your target — they are already in there.

What you do add is the set of platform frameworks the modules reference:

```
AVFoundation  CoreFoundation  CoreGraphics  CoreMedia  CoreVideo
Foundation    Metal           QuartzCore     Security   UIKit
VideoToolbox
```

A consumer that links `libnimrtc.a` **alone** is the case that is
verified: `scripts/package_ios_xcframework.sh` compiles and links exactly
that probe before it declares the bundle good, so a new module that pulls
in a new framework shows up there rather than as a support ticket.

> **Why a merge, and why one archive.** An `XCFramework`'s `-library`
> interface takes a single `.a`.  Handing the consumer 56 archives would
> also hand them the link *order*, which is knowledge that lives in
> `cmake/NimRTCInstall.cmake`.  `libtool -static` folds that knowledge
> into the artefact.
>
> `libtool` prints `warning same member name (…) due to use of basename`
> for the ~15 object basenames that collide across archives (`aes.c.o`
> exists in both wolfSSL and libsrtp, `hash.c.o` in wolfSSL and libjuice,
> `decoder.cpp.o` in every codec module).  It keeps **every** member — the
> script asserts that (the defined-symbol union of the inputs equals the
> merged archive's, currently 10248 = 10248), so the warnings are known
> and benign rather than hoped-for.

## 2. iOS

### 2.1 Host requirements

macOS with Xcode (the command-line tools alone are not enough: you need
the iPhoneOS + iPhoneSimulator SDKs and `xcrun`), CMake ≥ 3.20, and Ninja
or Xcode's generator.

### 2.2 The one command

```sh
scripts/package_ios_xcframework.sh
```

It does, per slice: configure → build → **`cmake --install`** with
`NIMRTC_INSTALL=ON` → `libtool -static` merge → symbol-union check →
`xcrun xcodebuild -create-xcframework -library … -headers …`.

The install step is not incidental.  `NIMRTC_INSTALL=ON` is the repo's own
packaging switch (`cmake/NimRTCInstall.cmake`), and it is what produces
the header-complete tree (359 headers) and the full archive set (56
archives, including the vendored ones with no upstream install rule) in
one place.  Building the engine target alone gives you
`libnimrtc_engine.a` with 36 objects and no headers — that was the C9
artefact, and it does not link.

Useful flags:

| Flag | Effect |
|---|---|
| `--no-build` | package an existing stage (fails if a slice is missing) |
| `--skip-verify` | skip the consumer probe link (explicit; off by default) |
| `--output PATH` | where the `.xcframework` lands (default repo root) |
| `--stage PATH` | where the per-slice build/install trees live |

### 2.3 Doing it by hand

The script is the supported path, but the steps are legible enough to
reproduce.  Per slice:

```sh
cmake -B build-ios-sim -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/ios-arm64.cmake \
  -DNIMRTC_IOS_SDK=simulator \
  -DNIMRTC_IOS_DEPLOYMENT_TARGET=16.0 \
  -DCMAKE_BUILD_TYPE=Release \
  -DNIMRTC_BUILD_TESTS=OFF -DNIMRTC_BUILD_EXAMPLES=OFF \
  -DNIMRTC_MODULE_WEB_TRANSPORT=OFF \
  -DNIMRTC_VENDORED_WEBRTC_APM=OFF \
  -DNIMRTC_INSTALL=ON \
  -DCMAKE_INSTALL_PREFIX=$PWD/_inst-sim
cmake --build build-ios-sim -j
cmake --install build-ios-sim

xcrun --sdk iphonesimulator libtool -static -o _inst-sim/libnimrtc.a \
  $(find _inst-sim/lib -name '*.a' | sort)
```

Then, with the device slice staged the same way:

```sh
xcrun xcodebuild -create-xcframework \
  -library _inst-device/libnimrtc.a -headers _inst-device/include \
  -library _inst-sim/libnimrtc.a    -headers _inst-sim/include \
  -output NimRTC.xcframework
```

`NIMRTC_VENDORED_PORTAUDIO=OFF` is implied on iOS by the vendor wrapper
(see §2.5); passing it explicitly is harmless.

### 2.4 The two slices cannot be `lipo`'d

Both are named `arm64` — the architecture is the same, only the *platform*
differs (Mach-O `LC_BUILD_VERSION` platform 2 vs 7).  `lipo` refuses them
as duplicates.  `xcrun xcodebuild -create-xcframework` is the one tool that
understands the distinction.

The toolchain makes the simulator target triple explicit
(`arm64-apple-ios16.0-simulator`).  Swapping only `-isysroot` is not
enough: the objects keep a **device** `LC_BUILD_VERSION` and
`simctl install` rejects the result — with no link or run-time error to
point at it.

### 2.5 What the port changed

| Area | macOS | iOS |
|---|---|---|
| Codec | VideoToolbox, hardware keys settable | VideoToolbox, **keys not exported** — an empty specification is the correct request |
| Camera | `AVCaptureDeviceTypeExternalUnknown` + built-in | built-in types only (`ExternalUnknown` is `API_UNAVAILABLE(ios)`) |
| Screen capture | ScreenCaptureKit | not available; no framework to link (ReplayKit owns it) |
| Video sink | `NSView`, and the engine may create its own `NSWindow` | `UIView`; the engine **never** creates a window (that is `UIScene`'s) |
| Audio | CoreAudio / PortAudio | no PortAudio host API; the synthetic device path |
| Input injection | `CGEvent` (`ApplicationServices`) | no shared window server — the stub reports why |

Two of those deserve a note, because they are *compile-time* absences
rather than runtime "no device":

- **PortAudio.** Upstream's `APPLE` branch is the Core Audio **HAL**
  (`AudioObjectGetPropertyData`, `AudioObjectPropertyAddress`,
  `AudioDeviceID`, `AudioStreamID`).  None of that is in the iOS SDK — its
  AudioToolbox exposes `AVAudioSession` and `AudioServices*` instead.  The
  vendor wrapper therefore builds only the portable core on iOS: the
  archive exists and `Pa_GetVersion()` works, but there is **no host API**,
  so `portaudio_available()` is false and the synthetic backend takes
  over.  Wiring `AVAudioSession` + RemoteIO is a separate piece of work.
- **Input injection (`rd_input_inject`).** `__APPLE__` is true on iOS too,
  but every call in the macOS backend is `CGEvent*` /
  `AXIsProcessTrusted()`.  Synthesising input into *another* process is
  not something an iOS app can do at all.  The guards use
  `TARGET_OS_IPHONE` (from `TargetConditionals.h`) — the same idiom as the
  VideoToolbox and AVFoundation guards — and the factory returns the stub
  with an honest reason.

Two consequences worth knowing before you wire the sink:

1. **Pass `native_window`.**  The value is an opaque `void*` that must
   carry a `UIView*` already backed by a `CAMetalLayer` (i.e. an
   `MTKView`, or a view whose `+layerClass` is `CAMetalLayer`).
   `UIView.layer` is read-only — unlike `NSView`, it cannot be swapped at
   runtime — so a plain `UIView` cannot be promoted.  The renderer logs
   this and falls back to the offscreen target rather than drawing
   nowhere.
2. **`create_viewport_window` does nothing on iOS.**  It returns false by
   design.

### 2.6 Run it

The engine binds a UDP socket and opens DTLS during `open()`, so run the
smoke test from an app context (an `UIApplicationDelegate` is enough):

```sh
xcrun simctl install booted MyApp.app
xcrun simctl launch  booted com.example.myapp
```

`simctl launch --console` does **not** return the process's stdout
without a TTY.  If you need the output, redirect it to a file:

```sh
xcrun simctl launch --stdout=/tmp/out.log --stderr=/tmp/err.log \
    booted com.example.myapp
```

or have the app write to its own `Documents` directory and read it back:

```sh
xcrun simctl get_app_container booted com.example.myapp data
```

### 2.7 Consuming it: SPM or CocoaPods

The XCFramework at the repository root is consumed by either manifest,
both of which point at the same artefact:

```sh
scripts/package_ios_xcframework.sh     # produces ./NimRTC.xcframework
```

- **SPM** (`Package.swift`): a binary target on `NimRTC.xcframework`.
  `swift build` after packaging.  The manifest needs Swift 5.7+.
- **CocoaPods** (`NimRTC.podspec`): `s.vendored_frameworks` points at the
  same bundle, with the platform frameworks a consumer must link
  (AVFAudio, AVFoundation, AudioToolbox, CoreAudio, ... UIKit).

Both manifests describe the *same* artefact, so a release only has to
publish the XCFramework once.  The iOS CI leg (`ios-arm64 /
simulator cross-compile` in `ci.yml`) builds the engine and the audio
device for the simulator and fails if either stops compiling.

## 3. Android

### 3.1 Host requirements

The Android NDK (`ANDROID_NDK_HOME`), CMake ≥ 3.20, Ninja, and PowerShell 5+
(the packaging script is PowerShell).  No JDK and no Gradle are needed to
*package* the AAR — the Prefab metadata is written by the script and
`classes.jar` is an empty stub.

### 3.2 The one command

```powershell
scripts/package_android_aar.ps1
```

It does: configure → build → **`cmake --install`** with `NIMRTC_INSTALL=ON`
→ extract every archive member and re-add them to one flat `libnimrtc.a` →
symbol-union check → strip → probe link → zip the AAR.

Useful flags:

| Flag | Effect |
|---|---|
| `-NoBuild` | package an existing `build/android-aar/install` tree |
| `-SkipVerify` | skip the probe link (explicit; off by default) |
| `-Output PATH` | where the `.aar` lands (default `build/NimRTC.aar`) |
| `-Stage PATH` | where the build/install/prefab trees live |

### 3.3 What the AAR contains

```
NimRTC.aar
├── AndroidManifest.xml          package="dev.nimrtc.nimrtc", minSdk 26
├── classes.jar                  empty stub (no Java code)
├── R.txt                        empty (no resources)
└── prefab/
    ├── prefab.json              schema_version 2, name "nimrtc", version "1.4.0"
    └── modules/nimrtc/
        ├── module.json          library_name "nimrtc"
        ├── include/             the 361 public headers
        └── libs/android.arm64-v8a/
            ├── abi.json         abi/api/ndk/stl/static
            └── libnimrtc.a      ONE flat merged archive (506 members)
```

### 3.4 Consuming it with the Android Gradle Plugin

Enable Prefab in the consuming module and add the AAR as a dependency:

```kotlin
android {
    buildFeatures { prefab = true }
}
dependencies {
    implementation(files("libs/NimRTC.aar"))
}
```

In CMake the package is then available by name:

```cmake
find_package(nimrtc REQUIRED CONFIG)
target_link_libraries(app PRIVATE nimrtc::nimrtc)
```

The modules reference four platform libraries, so the app's link line
needs them too (NDK import libs, not third-party deps):

```cmake
target_link_libraries(app PRIVATE
    nimrtc::nimrtc aaudio mediandk log android)
```

`aaudio` is the audio HAL, `mediandk` is MediaCodec (H.264), `log` is the
logger, and `android` is the base NDK library.  The runtime is `c++_shared`
(the `abi.json` says so), so the app must ship the NDK's `libc++_shared.so`
(AGP does that automatically when the module uses `c++_shared`).

> **Why one merged archive.**  A Prefab module is a single library.
> Handing a consumer 57 archives would also hand them the link *order*,
> which lives in `cmake/NimRTCConfig.cmake.in`.  The script extracts every
> member and re-adds it to one archive; the symbol-union check proves no
> definition was lost (10944 = 10944, 0 lost), and the probe link proves
> the merged archive links **alone**.

### 3.5 Configure and build by hand

```sh
export ANDROID_NDK_HOME=$HOME/Library/Android/sdk/ndk/27.0.12077973
cmake -B build-android -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-26 \
  -DCMAKE_BUILD_TYPE=Release \
  -DNIMRTC_BUILD_TESTS=OFF -DNIMRTC_BUILD_EXAMPLES=OFF \
  -DNIMRTC_MODULE_WEB_TRANSPORT=OFF \
  -DNIMRTC_VENDORED_WEBRTC_APM=OFF \
  -DCAN_COMPILE_SME=FALSE
cmake --build build-android -j
```

`NIMRTC_MODULE_WEB_TRANSPORT=OFF` is required: the msquic-backed seam has
no Android platform layer in this tree.  `CAN_COMPILE_SME=FALSE` is
required too: the NDK clang cannot assemble libyuv's SME kernels
(`unknown register name 'za'`).

### 3.6 Run it

A plain native executable is enough to prove the engine works — it does
not need to be an APK:

```sh
adb push build-android/nimrtc_consumer /data/local/tmp/nimrtc/
adb shell "cd /data/local/tmp/nimrtc && ./nimrtc_consumer"
```

For a check that exercises MediaCodec / AAudio, run inside an Activity:
those go through the Android framework, which a bare `adb shell` process
cannot reach.

What to expect on an emulator:

- the **encoder** opens (`mediacodec_h264`, hardware);
- the **decoder** may fail with
  `AMediaCodec_configure(decode) = -10000` on an emulator without a decoder
  instance.  On a real device it works: the decoder needs the geometry in
  its format (the backend sets it from the negotiated config), and it is
  verified on a Xiaomi 2410DPN6CC (arm64-v8a / Android 16) with an
  encode → decode roundtrip inside an app process;
- the EGL video sink degrades to `headless` (no display server).

## 4. The runtime check

Both legs run the same checks, and they are the ones worth keeping:

1. `core::register_all_default_plugins()` — proves the module archives are
   linked in, not just the engine's own object files;
2. a fresh `NimRTCEngine` reports `!is_open()`;
3. `open()` returns 0 and `is_open()` becomes true — this is the step that
   builds the ICE / DTLS / SRTP pipeline and binds a UDP socket;
4. `create_offer()` returns SDP with `v=0` and an `m=audio` line;
5. `close()` returns the engine to a closed state.

If step 3 fails, `last_open_rc()` names the subsystem
(`0x2000` = DTLS, `0x1FFF` = transport, …) and `set_on_error` gives you the
message.

There is a second, stronger check for the **iOS bundle** specifically:
the probe that `scripts/package_ios_xcframework.sh` compiles against the
`XCFramework` alone (see §1.1).  It is not a smoke test — it is the
build-time proof that the artefact is self-contained.  Latest result:
8/8 checks pass in the iPhone 14 Pro simulator (iOS 16.0), `open()`
returning `0x0000` and `create_offer()` producing 1424 bytes of SDP.

The **Android AAR** gets the same treatment: `scripts/package_android_aar.ps1`
links a probe (`-shared -Wl,--no-undefined`) against the merged archive
alone plus the four platform libraries, and fails if any symbol is
undefined.  A consumer that includes only the Prefab headers and links
only `libnimrtc.a` therefore compiles and links by construction.

## 5. Three gotchas that cost a run each

### 5.1 The DTLS certificate pair is generated, not checked in

`tests/wolfssl_dtls/certs/` is gitignored (it is a build artefact), and
`nimrtc::dtls` has that directory path **compiled in**.  On a fresh clone:

```sh
python scripts/build_dtls_cert.py   # needs `cryptography<42`
```

Without it the library links fine and every `open()` fails with
`wolfSSL_CTX setup failed` (`kDtlsOpenFailed`, `0x2000`).  If you cannot
run the generator on the build host, copy an existing pair into the
directory — the cert's SAN must cover the addresses you actually connect
over, so regenerate rather than copying when you can.

### 5.2 "Link `nimrtc::engine` and nothing else"

`kDefaultRegistrars[]` used to name the DataChannel registrar
unconditionally while the engine never linked that module.  Every in-tree
link line happened to list `nimrtc::datachannel` itself, so the symbol
always resolved — and the gap only appeared on the link line a mobile
consumer actually has.  The entry is now guarded by
`NIMRTC_HAS_DATACHANNEL`, and the engine links the module PRIVATE when it
is enabled.  If you hit that undefined symbol on an older tree, that is
the fix.

### 5.3 A partial build can hide a platform break

C9's `ios_smoke` target built and ran while the tree did **not** compile
for iOS as a whole: `ios_smoke` never pulled in `rd_input_inject` (whose
`CGEvent` backend is macOS-only) or PortAudio's Core Audio HAL.  A target
that links `nimrtc::engine` does not, by itself, compile every module.

When you change anything platform-conditional, build the **default**
target set, not one smoke target:

```sh
cmake --build build-ios-sim -j     # no --target
```

The packaging script does exactly this, per slice, which is how those two
breaks surfaced.

