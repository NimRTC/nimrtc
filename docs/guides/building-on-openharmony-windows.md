# Building NimRTC for OpenHarmony on Windows

This is the concrete, command-by-command path used to produce the OHOS
aarch64 engine library.  It complements the background in
`building-on-openharmony.md` (SDK layout, presets, plan).

## 1. Get the SDK

The OpenHarmony public SDK is host-agnostic: one archive carries
`windows/`, `linux/` and `darwin/` subdirectories.  Download it from the
OpenHarmony release site, for example:

```powershell
# 3.4 GiB; adjust the version to the release you want
curl.exe -L -o ohos-sdk.tar.gz `
  https://repo.huaweicloud.com/openharmony/os/7.0-Release/ohos-sdk-windows_linux-public_20260829.tar.gz
```

Extract only the Windows slice, then unpack `native` and `toolchains`:

```powershell
tar -xzf ohos-sdk.tar.gz ohos-sdk/windows
cd ohos-sdk/windows
Expand-Archive native-windows-x64-*-Release.zip     -DestinationPath ..\..\sdk
Expand-Archive toolchains-windows-x64-*-Release.zip -DestinationPath ..\..\sdk
```

You now have `sdk/native/` with `llvm/`, `sysroot/` and `build-tools/`,
and `sdk/toolchains/` with `hdc.exe`.

## 2. Point the build at it

```powershell
$env:OHOS_SDK_NATIVE = "$PWD\build\ohos-sdk\sdk\native"
```

The `ohos-aarch64` toolchain reads that variable, selects
`llvm/bin/clang.exe` / `clang++.exe`, targets `aarch64-linux-ohos` and
sets the sysroot to `$OHOS_SDK_NATIVE\sysroot`.  On Linux/macOS the same
variable works -- the SDK layout is identical, only the compiler
suffix differs.

Configure and build:

```powershell
cmake -S . -B build-ohos -G Ninja `
  -DCMAKE_TOOLCHAIN_FILE=D:/MyOpen/NimRTC/cmake/toolchains/ohos-aarch64.cmake `
  -DCMAKE_BUILD_TYPE=Debug `
  -DNIMRTC_VENDORED_WEBRTC_APM=OFF `
  -DNIMRTC_MODULE_WEB_TRANSPORT=OFF `
  -DNIMRTC_BUILD_TESTS=OFF -DNIMRTC_BUILD_EXAMPLES=OFF
cmake --build build-ohos
```

The result is `build-ohos/src/engine/libnimrtc_engine.a` -- ELF64,
AArch64 objects.

> Why `NIMRTC_VENDORED_WEBRTC_APM=OFF`: the pre-built WebRTC APM archive
> is a host artifact and must be built for the target first; audio3a is
> optional for a smoke build.  `NIMRTC_MODULE_WEB_TRANSPORT=OFF` avoids
> msquic's quictls configure step, which is POSIX-shell based.

## 3. Run it on the emulator or a device

`hdc` (in `sdk/toolchains/`) talks to the emulator or device:

```powershell
$hdc = "build\ohos-sdk\sdk\toolchains\hdc.exe"
& $hdc list targets
& $hdc file send build-ohos\ohos_smoke /data/local/tmp/ohos_smoke
& $hdc shell chmod +x /data/local/tmp/ohos_smoke
& $hdc shell /data/local/tmp/ohos_smoke
```

The local emulator is created in DevEco Studio
(Tools > Device Manager > Local Emulator > New Emulator).  It needs a
Huawei account with real-name verification, and it downloads a system
image on first use.

Expected output:

```
PASS register_all_default_plugins
PASS engine starts closed
PASS engine.open() succeeds
PASS engine reports open
PASS engine closes cleanly
PASS std::thread runs 4 workers
nimrtc-ohos-smoke: OK (0 failures)
```

> On a locked-down image the pushed ELF may need code signing
> (`binary-sign-tool sign -inFile ... -selfSign 1`).  The emulator in
> debug mode usually runs unsigned executables from `/data/local/tmp`.
