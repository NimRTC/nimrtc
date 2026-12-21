# Slice: p3-3a-apm-default

## Summary

让**真正的 3A** 成为默认：把 vendored 的 WebRTC APM 在各预设与 CI 里真正编译出来，
打开 `NIMRTC_VENDORED_WEBRTC_APM`，并让 ERLE / 行为测试**真正跑**而不是 `GTEST_SKIP`。

为什么值得做：当前默认构建里 APM 是 OFF，3A 退化成 `NullAudio3A`
（只有 RMS 计量、粗糙增益和简单 VAD，**没有回声消除、没有降噪**）。
对讲/遥操作场景里回声和噪声是可用性的第一道门槛，而「测试全部 skip」
意味着这条路径实际上没有被验证过。

## 目标

- 预设与 CI 默认打开 APM，`audio3a` 真正链接 APM。
- `test_webrtc_audio3a` / `test_audio3a_erle` 的行为用例从 skip 变为真实通过。
- 在 CI 日志里能看到 APM 已编译（不是静默降级）。

模块：`audio3a`

## 背景：现状与差距

- 已有：`IAudio3A` 公共 ABI；`webrtc_audio3a.cpp` 对 `webrtc::AudioProcessing` 的完整包装
  （AEC、NS 等级、GainController2、高通、VAD、10 ms 分块累积、交错/平面转换、
  电平计量、系统延迟、`reset()`、`webrtc_apm_compiled_in()`）；插件 id
  `"webrtc"`（Null）与 `"webrtc_apm"`（真实 APM，不可用时降级并标 `DEGRADED`）。
- 缺口：`NIMRTC_VENDORED_WEBRTC_APM` 在 `cmake/NimRTCVendored.cmake` 里默认 ON，
  但 `CMakePresets.json`（三个预设）与 `.github/workflows/ci.yml` 里是 **OFF**；
  因此 CI 里 APM 相关用例全部 skip，`NullAudio3A` 是实际路径。
- 只读参考：`src/modules/audio3a/include/nimrtc/audio3a/audio3a.hpp`。

## 范围

- `cmake/NimRTCVendored.cmake`
- `CMakePresets.json`
- `src/third_party/webrtc_audio_processing/CMakeLists.txt`
- `src/modules/audio3a/CMakeLists.txt`
- `src/modules/audio3a/src/webrtc_audio3a.cpp`
- `src/modules/audio3a/src/audio3a_plugin.cpp`
- `src/modules/audio3a/tests/test_webrtc_audio3a.cpp`
- `src/modules/audio3a/tests/test_audio3a_erle.cpp`
- `src/engine/src/audio_pipeline.cpp`
- `CHANGELOG.md`
- `tests/acceptance/p3-3a-apm-default/**`
- `specs/slices/p3-3a-apm-default.md`

## 前置切片

- v11

## Design

1. **预设**：`CMakePresets.json` 的三个预设改为 `NIMRTC_VENDORED_WEBRTC_APM=ON`。
2. **CI**：只读参考 `.github/workflows/ci.yml` 的对应开关，目标是改为 ON，
   但该文件属于内核保护域，**agent 不能改**；
   本切片的做法是让 CI 失败信息**明确指出需要人工打开**，并在切片的合并说明里
   给出那一行 diff，由人执行。其余文件由 agent 改。
3. **构建校验**：`audio3a/CMakeLists.txt` 在 APM 打开但未真正编译出来时
   **编译期报错**（而不是静默降级），错误信息说明缺哪个目标。
4. **测试去 skip**：APM 打开后，`test_webrtc_audio3a.cpp` 与
   `test_audio3a_erle.cpp` 的 `GTEST_SKIP` 分支不再命中；保留 skip 作为
   「APM 未编译」时的兜底，但验收断言在默认预设下必须跑到。
5. **引擎默认**：`audio3a_name` 默认仍为 `"webrtc_apm"`，
   降级时必须有可观测的 `DEGRADED` 原因（已有机制，补断言）。

## 验收标准

1. **预设打开 APM**：三个预设的缓存变量里 `NIMRTC_VENDORED_WEBRTC_APM` 为 `ON`（静态断言）。
2. **APM 真正编译进来**：默认预设构建后 `webrtc_apm_compiled_in()` 返回 true。
3. **不再静默降级**：插件在 APM 可用时不是 `DEGRADED` 状态。
4. **配置错误即失败**：故意把 APM 目标拿掉，构建必须失败并给出可读的错误（一条断言）。
5. **AEC 有效（ERLE）**：ERLE 测试在默认预设下**真实运行**并通过，回声衰减达到阈值。
6. **降噪有效**：注入稳态噪声后，输出信噪比高于输入（一条断言）。
7. **AGC 不削波**：小信号被放大、大信号不溢出（两条断言）。
8. **引擎路径**：`audio_pipeline` 在默认配置下使用真实 APM（一条集成断言）。
9. **变异验证**：把预设改回 OFF，第 1、2、5 条必须变红。

## 不在范围内

- 自研纯 C++ 的 AEC/ANS/AGC 实现（本切片只负责「把已有的真实 3A 打开」）。
- 移动端/嵌入式交叉编译的 APM 目标。

## 目录分级的默认授权（ADR-171）

| 目录 | 默认 |
|---|---|
| `tests/**`、`docs/**` | 可写（driver/工具/文档层） |
| `src/modules/audio3a/**` | 可写（仅限本切片所属模块） |
| `src/third_party/webrtc_audio_processing/**`、`cmake/**`、`CMakePresets.json` | 可写 |
| `src/engine/**` | 可写（编排层） |
| `CHANGELOG.md` | 可写 |
| `.github/workflows/**` | **不可写**（内核保护域，需人工执行） |
