# Slice: c7-android-enablement

## Spec

**C6b 的实施（`docs/plan/v1.4x-base-capabilities-plan.md` §1 C6）。**
owner 已决定移动端要做、先做 Android。本片把 Android 变成可构建、
可验证、有 CI 的一条腿：NDK 工具链 preset、可关的 WebTransport
开关、AAudio 音频后端、MediaCodec 行的编译验证与 CI 作业。

来源：只读 `docs/plan/v1.4x-base-capabilities-plan.md` §1 C6、
只读 `docs/plan/post-v1.4-gap-inventory.md` §4.2。

## Summary

`android-arm64` preset + `NIMRTC_MODULE_WEB_TRANSPORT` 开关 +
AAudio 后端 + CI 腿，远端 arm64 引擎产物经 `llvm-readelf` 验证。

## 目标

1. `CMakePresets.json`：新增 `android-arm64` 配置与 build preset
   （arm64-v8a、`android-26`、NDK 工具链、关 WebTransport/APM）。
   只读 `CMakePresets.json` 不在写集内，见下方「写入集之外改的两处」。
2. `CMakeLists.txt` / `src/modules/CMakeLists.txt` /
   `src/third_party/CMakeLists.txt` / `src/core/*` / `src/engine/CMakeLists.txt`：
   把 msquic-backed WebTransport 变成可关的开关（默认 ON，现有产物不变）。
3. `audio_device`：新增 AAudio 采集/播放后端，非 Android 上诚实返回 nullptr。
4. 只读 `.github/workflows/ci.yml`：新增 `android-arm64` 作业（在保护域内，见下）。
5. `docs/plan/mobile-platform.md`：记录 Android 已落地。
6. 定向测试：`test_aaudio_backend` 在 Windows 上 3/3 通过；
   `web_transport` 相关 8/8 仍通过。

## 与其它片的边界（本片**不做**）

- **不做** 真机/模拟器运行验证（没有设备）。
- **不做** `AMediaCodec` 编解码实现（MediaCodec 行仍是诚实桩）。
- **不做** iOS（需要 Mac）。

> **只读清单**（分开成条）：
>
> - 只读 `docs/plan/v1.4x-base-capabilities-plan.md` —— 计划不改
> - 只读 `docs/plan/post-v1.4-gap-inventory.md` §4.2 —— 缺口清单不改
> - 只读 `docs/plan/openharmony-support.md` —— OHOS 计划不改

## 范围

- `CMakeLists.txt`
- `src/modules/CMakeLists.txt`
- `src/third_party/CMakeLists.txt`
- `src/core/CMakeLists.txt`
- `src/core/src/pal_default_registrars.cpp`
- `src/engine/CMakeLists.txt`
- `src/modules/audio_device/CMakeLists.txt`
- `src/modules/audio_device/src/audio_device.cpp`
- `src/modules/audio_device/src/aaudio_backend.cpp`
- `src/modules/audio_device/include/nimrtc/audio_device/aaudio_backend.hpp`
- `src/modules/audio_device/tests/CMakeLists.txt`
- `src/modules/audio_device/tests/test_aaudio_backend.cpp`
- `src/modules/h264/src/hw_backends.cpp`
- `docs/plan/mobile-platform.md`
- `tests/acceptance/c7-android-enablement/**`

> **写入集之外改的两处**（诚实记录）：
>
> 只读 `CMakePresets.json`、只读 `.github/workflows/ci.yml` —— 从 zelto 的
> 角度看这两处是只读（不在写集里）；实际上它们在本片被**操作者直接修改**：
> zelto 策略没有 `CMakePresets.json` 的 allow 规则，`.github/workflows/**`
> 又在 zelto 内核保护域里（项目规则不可覆盖）。扩大策略允许范围属于 L7
> 保护域变更流程，不在本片。

## 设计

移动端的难点不是引擎架构（`device` 已是插件接缝），而是**交付机器**：
交叉工具链、被 msquic 绑住的 WebTransport、以及平台后端。
本片先打通「arm64 上能配置、能编译、CI 能跑」这条最小闭环：
- WebTransport 在 Android 上没有 msquic 平台层，所以做成开关而不是移植；
- AAudio 是 NDK 平台库，像 Windows 的 ole32 一样作为系统库链接（L5 不受影响）；
- MediaCodec 行保留诚实桩，因为 `AMediaCodec` 的集成是单独的工作量。

## 验收标准

1. `CMakePresets.json` 有 `android-arm64` preset，`ANDROID_ABI=arm64-v8a`，toolchain 指向 NDK。
   验证方式：验收脚本读 JSON 断言（只读 `CMakePresets.json`）。
2. `NIMRTC_MODULE_WEB_TRANSPORT` 是默认 ON 的选项，且 `src/modules` 用它包裹 `web_transport`。
   验证方式：验收脚本读 CMake 文件断言。
3. AAudio 后端在非 Android 分支返回 nullptr。
   验证方式：验收脚本读源码断言。
4. 只读 `.github/workflows/ci.yml` 里的 `android-arm64` 作业存在且调用该 preset。
   验证方式：验收脚本读 workflow 断言。
5. 验收文件没有遗留 `test.todo`。

## Checklists

- [x] `CMakePresets.json`（写集之外）
- [x] 构建开关 + 引擎/核心接线
- [x] AAudio 后端与测试
- [x] CI 腿
- [x] 验收套件绿

## 归属

**`1.4.x` Track C**（`docs/plan/v1.4x-base-capabilities-plan.md` C6）。
