# Slice: p3-cmd-frame-api

## Summary

把**命令-画面绑定**从「宿主自己做」变成引擎提供的**稳定 API 面**：
引擎侧负责把控制命令绑定到当时的参考帧，参考帧登记表的查找语义写进契约，
并暴露端到端的命令到画面延迟指标。

为什么值得做：现在的绑定是宿主驱动的（宿主必须自己调 `RefFrameBinder`、
自己把 frame id 塞进控制消息）。这既是重复劳动，也让「命令对应哪一帧」
在不同宿主间不一致——而这正是遥操作里最要紧的可解释性。

## 目标

- 引擎提供绑定 API，宿主只需「发命令」。
- 参考帧登记表的查找语义有文档、有测试、标记为稳定。
- 暴露命令→画面的延迟指标。

模块：`rd_input`

## 背景：现状与差距

- 已有：ADR-017 跨端时间线（SR 重建、abs-send-time、NTP 换算、每 SSRC 斜率拟合）、
  参考帧登记表（`record_video_ref_frame` / `ref_frame_to_capture_ts` /
  `capture_ts_to_ref_frame` / `data_message_frame_age_us`，1024 条环形）、
  `RefFrameBinder`（给输入事件打上当前帧 id）、`last_displayed_ref_frame_id()`、
  `displayed_frame_for_ref_frame()`。
- 缺口：绑定是**宿主驱动**的（见 `ref_frame_binder.hpp` 与
  只读 `src/plugins/include/nimrtc/plugins/control_channel.hpp` 的说明）；登记表是 UNSTABLE 的环形，
  淘汰语义可能变；input-to-photon 只有只读脚本 `tools/rd_lan.py` 在量，
  引擎没有指标。
- 只读参考：`src/modules/rd_input/include/nimrtc/rd_input/input_event.hpp`、`event_codec.hpp`。

## 范围

- `src/modules/rd_input/include/nimrtc/rd_input/ref_frame_binder.hpp`
- `src/modules/rd_input/src/ref_frame_binder.cpp`
- `src/modules/rd_input/tests/test_rd_input_g5_g6.cpp`
- `src/engine/include/nimrtc/engine/engine.hpp`
- `src/engine/src/engine_control.cpp`
- `src/engine/src/engine_timeline.cpp`
- `src/engine/src/engine_render_state.cpp`
- `src/plugins/include/nimrtc/plugins/control_channel.hpp`
- `tests/test_engine_ref_frame.cpp`
- `tests/test_engine_cmd_frame_skew.cpp`
- `tests/CMakeLists.txt`
- `CHANGELOG.md`
- `tests/acceptance/p3-cmd-frame-api/**`
- `specs/slices/p3-cmd-frame-api.md`

## 前置切片

- v11

## Design

1. **引擎侧绑定**：新增 `Engine::send_control_command(payload)` 形状的入口，
   引擎内部取当前参考帧 id 并写进命令，宿主不再需要自己调 binder。
   既有的宿主驱动路径保留（不破坏兼容），但文档改为「推荐用引擎入口」。
2. **查找语义契约化**：`ref_frame_to_capture_ts` / `capture_ts_to_ref_frame` 的
   未命中语义（返回什么、是否报告）、环形淘汰顺序、容量上限写进 `engine.hpp`
   的注释，并把登记表从 UNSTABLE 提升为带明确语义的面（淘汰策略在文档中固定）。
3. **延迟指标**：新增命令→显示延迟统计
   （命令发出时刻、对应帧显示时刻、二者之差的最大/均值/p99），
   字段标注 API 稳定性，并与只读脚本 `tools/rd_lan.py` 的口径对齐（文档写清差异）。
4. **不改变时间线算法本身**（斜率和 abs-send-time 的解码不动）。

## 验收标准

1. **引擎入口可用**：`send_control_command` 发出的命令携带当前参考帧 id。
2. **与宿主路径一致**：引擎入口与手动 `RefFrameBinder` 对同一帧产生相同的 id。
3. **未命中有明确定义**：查询一个从未登记过的 id，返回文档规定的值且不崩溃。
4. **环形淘汰可预测**：登记超过容量后，最旧的条目按文档顺序被淘汰。
5. **延迟指标正确**：已知的注入延迟（测试里构造）下，指标的最大值/均值/p99
   与预期相符。
6. **既有用例保持绿色**：`test_engine_ref_frame.cpp`、
   `test_engine_cmd_frame_skew.cpp`（p99 ≤ 20 ms 的回环界）、
   `test_rd_input_g5_g6.cpp` 全部通过。
7. **兼容性**：旧的宿主驱动路径仍能工作（一条回归断言）。
8. **变异验证**：把引擎入口改成不写 frame id，第 1 条必须变红；
   把环形淘汰改成 FIFO-错误顺序，第 4 条必须变红。

## 不在范围内

- 输入到光子延迟的端到端度量（需要真实显示器与相机，仍由只读脚本 `tools/rd_lan.py` 负责）。
- 时间线斜率拟合算法的重写。

## 目录分级的默认授权（ADR-171）

| 目录 | 默认 |
|---|---|
| `tests/**`、`docs/**` | 可写（driver/工具/文档层） |
| `src/modules/rd_input/**` | 可写（仅限本切片所属模块） |
| `src/engine/**`、`src/plugins/**` | 可写（编排与接缝） |
| `CHANGELOG.md` | 可写 |
