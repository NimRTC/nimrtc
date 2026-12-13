# Slice: C11 OpenHarmony SDK build and engine smoke

## Spec

Scope class: platform enablement (same shape as C7 Android / C9 iOS).
Platform: OpenHarmony (OHOS) aarch64, built on the Windows host with the
OpenHarmony public SDK.

## Summary

The OHOS toolchain, presets and plan predate this slice
(`cmake/toolchains/ohos-aarch64.cmake`, `debug.ohos-arm64`,
`docs/plan/openharmony-support.md`), but nothing had ever been built
against a real SDK on this machine.  This slice closes the build half:
the toolchain is made host-agnostic (the SDK layout is the same on
Windows, Linux and macOS), the engine cross-compiles to an OHOS
aarch64 static library, and a smoke executable that exercises the
registry, the engine lifecycle and threads is produced for running on
an emulator or device.

## 目标

- `OHOS_SDK_NATIVE` points at the unpacked SDK's `native/` directory;
  the toolchain detects `clang` / `clang++` there on any host.
- `cmake --build` produces `libnimrtc_engine.a` for
  `aarch64-linux-ohos` (ELF64, AArch64).
- `scripts/build_ohos.sh` builds the engine and links
  `tests/ohos/engine_smoke.cpp` against it into a runnable ELF.

## 边界（本片不做的）

- **不**在模拟器或真机上执行冒烟程序：DevEco 的本地模拟器需要登录并
  实名认证的华为账号下载镜像，这一步由人完成。
- **不**引入 HAP 工程、UI 或 OHAudio 音频 HAL（`docs/plan/openharmony-support.md`
  的后续阶段）。
- **不**改 GMSSL DTLS 后端（已有独立路径）。

## 范围

- `cmake/toolchains/ohos-aarch64.cmake`
- `CMakePresets.json`
- `scripts/build_ohos.sh`（新增）
- `tests/ohos/engine_smoke.cpp`（新增）
- `tests/acceptance/c11-ohos-runtime/**`（新增）
- `docs/guides/building-on-openharmony.md`

## 设计

工具链按 `OHOS_SDK_NATIVE` 探测编译器，而不是硬编码 Linux 路径：

- 有 SDK 时目标三元组是 `aarch64-linux-ohos`，sysroot 是
  `<SDK>/native/sysroot`；
- 没有 SDK 时退回 Debian/Ubuntu 的 `aarch64-linux-gnu` 交叉包或
  clang `--target` 的配置验证模式。

冒烟可执行文件用 `-DOHOS_STL=c++_static` 构建：静态链接 libc++，
`llvm-readelf -d` 的动态依赖只有 `libc.so`。默认的 `c++_shared`
会额外依赖设备上的 `libc++.so`，而该库在设备上的路径并不固定，
静态链接省掉一次运行时库查找。

冒烟程序静态链接引擎和全部模块归档（注册表引用它们）以及 vendor
归档。OHOS 的共享 libc **不导出** `pthread_cancel`（只有静态
`libc.a` 里有），而 portaudio 的 `pa_unix_util.c` 引用它；冒烟程序
提供一个空桩并注明原因，不改任何 vendor 源码。

## 验收标准

1. 工具链在设置了 `OHOS_SDK_NATIVE` 时选中 SDK 的 clang，且
   `CMAKE_SYSROOT` 指向 SDK 的 sysroot。
2. `libnimrth_engine.a` 的成员是 ELF64 AArch64。
3. 冒烟 ELF 是 AArch64，动态依赖只有 `libc.so`（`-DOHOS_STL=c++_static`，
   libc++ 静态链接）。
4. `scripts/build_ohos.sh` 与 `tests/ohos/engine_smoke.cpp` 在树上，
   且脚本先构建引擎再链接冒烟程序。
5. 冒烟程序覆盖注册表、引擎 open/close 和线程三项检查。
6. 构建指南记录 Windows SDK 布局与运行方式。

## Checklists

- [ ] 工具链 host-agnostic 探测
- [ ] 引擎交叉编译通过
- [ ] 冒烟程序链接通过
- [ ] 验收脚本通过
