# Slice: p3-adaptive-jb-default

## Summary

把**自适应抖动缓冲**从「可选」变成视频路径的**默认**，并修掉插件接缝里
「无论调用方要什么都硬开自适应」的缺陷；同时给音频 JB 的自适应行为补上真正的测试。

为什么值得做：具身场景的无线链路抖动是常态，固定窗口要么白等（高延迟）、
要么抖一下就丢帧。自适应已经是实现好的能力（RFC 3550 §6.4.1 抖动估计 +
`clamp(base + 4J, min, max)`），只是默认没开、且接缝不给关。

## 目标

- 视频 JB 与引擎视频调优默认启用 `adaptive_playout`。
- `plugins::JBConfig` 能真正表达「固定模式」。
- 音频 JB 的自适应目标延迟有直接行为断言（当前只有配置往返与空统计）。

模块：`video_jb`

## 背景：现状与差距

- 音频：`Config::adaptive = true` 已是默认；`pop()` 在自适应时更新 `target_delay_`。
- 视频：`Config::adaptive` 默认 **false**；`EngineConfig::VideoReceiverTuning::adaptive_playout` 默认 **false**。
- 缺陷：`src/modules/jb/src/jb_plugin.cpp` 的 `to_concrete_config()` **无条件** `c.adaptive = true;`，
  宿主无法通过接缝要固定模式。
- 测试缺口：`src/modules/jb/tests/test_jb.cpp` 没有自适应延迟的行为断言。
- 只读参考：`src/modules/jb_strategy/include/nimrtc/jb_strategy/adaptive_delay.hpp`。

## 范围

- `src/modules/jb/src/jb_plugin.cpp`
- `src/modules/jb/src/jitter_buffer.cpp`
- `src/modules/jb/include/nimrtc/jb/jitter_buffer.hpp`
- `src/modules/jb/tests/test_jb.cpp`
- `src/modules/jb_strategy/src/adaptive_delay.cpp`
- `src/modules/jb_strategy/tests/test_adaptive_delay.cpp`
- `src/modules/video_jb/src/video_jitter_buffer.cpp`
- `src/modules/video_jb/include/nimrtc/video_jb/video_jitter_buffer.hpp`
- `src/modules/video_jb/tests/test_video_jb.cpp`
- `src/engine/include/nimrtc/engine/engine.hpp`
- `src/engine/src/audio_pipeline.cpp`
- `tests/CMakeLists.txt`
- `CHANGELOG.md`
- `tests/acceptance/p3-adaptive-jb-default/**`
- `specs/slices/p3-adaptive-jb-default.md`

## 前置切片

- v11

## Design

1. **默认值**：`video_jb::Config::adaptive` 与
   `EngineConfig::VideoReceiverTuning::adaptive_playout` 的默认改为 `true`；
   两者都在 `engine.hpp` / 头文件里带注释说明「默认自适应，固定窗口需显式关闭」。
2. **接缝修复**：`to_concrete_config()` 改为传递调用方的意图
   （`plugins::JBConfig` 增加 `adaptive` 字段，默认 true），不再是常量。
3. **边界保护**：自适应目标延迟仍受 `jb_min_delay_ms` / `jb_max_delay_ms` 钳制；
   钳制值时不得静默丢弃抖动估计（统计里保留 `current_jitter`）。
4. **音频行为测试**：构造锯齿到达序列，断言 `target_delay` 随抖动上升，
   抖动平稳后收敛，且始终落在 `[min,max]` 内。
5. **不改 `video_jb` 的渲染调度语义**，只改延迟目标。

## 验收标准

1. **视频默认自适应**：`video_jb::Config{}.adaptive == true`，一条断言。
2. **引擎调优默认自适应**：`EngineConfig::VideoReceiverTuning{}.adaptive_playout == true`。
3. **接缝可表达固定模式**：传入 `adaptive = false` 时，造出的具体 JB 的 `adaptive` 为 false；
   传入 true 时为 true（两条断言，覆盖此前的硬编码缺陷）。
4. **音频目标延迟跟随抖动**：锯齿到达序列下 `target_delay` 单调上升。
5. **收敛**：抖动稳定后 `target_delay` 趋于稳定值（相差不超过一个抖动单位）。
6. **上下界**：极端抖动下 `target_delay` 不超过 `max_delay`，不低过 `min_delay`。
7. **既有用例保持绿色**：`test_jb.cpp` 的 `DefaultValues`、`JbMemoryBound.*`、
   `video_jb` 的 `VideoJbAdaptive.*` 全部通过。
8. **变异验证**：把 `to_concrete_config()` 改回硬编码 true，第 3 条必须变红；
   把视频默认改回 false，第 1、2 条必须变红。

## 不在范围内

- 重写自适应算法为百分位/加速-减速播放（另开切片）。
- 改变 JB 的内存上限（`max_packets` / `max_bytes`）。

## 目录分级的默认授权（ADR-171）

| 目录 | 默认 |
|---|---|
| `tests/**`、`docs/**` | 可写（driver/工具/文档层） |
| `src/modules/{jb,jb_strategy,video_jb}/**` | 可写（仅限本切片所属模块） |
| `src/engine/**` | 可写（编排层） |
| `CHANGELOG.md` | 可写 |
