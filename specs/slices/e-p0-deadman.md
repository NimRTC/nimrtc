# Slice: e-p0-deadman

## 目的
给 `teleop` profile 默认打开 dead-man 心跳看门狗：操作端的控制心跳一旦停止，
设备端在声明的超时内进入配置的安全态，并把这次状态转移上报出来。
没有它，链路断开时机器人会保持上一条指令继续动作。

## 现状核实（写规格时的树状态，main @ db4f5ae）

- **已在**：`engine.hpp` 已有控制通道的心跳原语 ——
  `send_control_heartbeat()`、`last_control_heartbeat_us()`、
  `ControlChannelStats::heartbeats_received / heartbeats_sent`；
  注释里明说 dead-man watchdog（plan G6）消费 `last_control_heartbeat_us()`；
  `drain_control_messages()` 每个 tick 被调用（见 `src/engine/src/engine_transport.cpp` §控制通道）。
- **缺**：① 没有任何 watchdog 实现在消费它（`src/` 里无 `watchdog` / `safe_state` 实现）；
  ② `profiles/teleop.json` 没有心跳/dead-man 字段；
  ③ 「心跳停了 → 安全态」的状态转移既不执行也不上报，没有验收测试。

## 范围
要改的（这些是 agent 会去改的文件）：
- `profiles/teleop.json`
- `src/engine/include/nimrtc/engine/engine.hpp`
- `src/engine/src/engine_control.cpp`
- `src/engine/src/engine_deadman_state.hpp`
- `src/engine/src/engine_impl.hpp`
- `src/modules/assembly/include/nimrtc/assembly/assembly.hpp`
- `src/modules/assembly/include/nimrtc/assembly/profiles.hpp`
- `src/modules/assembly/include/nimrtc/assembly/engine_bridge.hpp`
- `src/modules/assembly/src/assembly.cpp`
- `src/modules/assembly/tests/test_assembly.cpp`
- `docs/profiles.md`
- `tests/acceptance/e-p0-deadman/**`

只读参考（**不得修改**，agent 只许读）：
- 只读 `docs/plan/remote-desktop-plan.md` G6 一节
- 只读 `src/modules/rd_input/`（控制输入词汇）
- 只读 `src/engine/src/engine_transport.cpp`（tick 在何处调用 `drain_control_messages()`）
- 只读 `src/engine/src/engine_control_seam.hpp`（心跳计数的来源）

## 设计

**引擎侧**（`engine_control.cpp` / `engine_impl.hpp` / `engine.hpp`）：

- `EngineConfig` 新增两个字段：`deadman_enabled`（默认 false）与
  `deadman_timeout_ms`（0 = 启用时的默认值 1000 ms）。
- 私有状态 `detail::DeadmanState`（`engine_deadman_state.hpp`，具名协作头文件
  —— `engine_impl.hpp` 有 400 行硬预算，D1 要求新状态放协作文件）：
  `armed_at_us`、`tripped`、`trips`、`recoveries`、`last_transition_us`；
  判定规则是同文件里的纯函数 `judge_deadman(...)`，便于无时钟单测。
- 判定点在 `drain_control_messages()` 的尾部（每个 tick 执行一次）：
  - 控制通道未激活时**不判定**（没有心跳路径，判定只会误报）；
  - 参考时刻 = `max(last_control_heartbeat_us(), armed_at_us)`；
  - `now - 参考时刻 > timeout` 且未触发 → 触发一次，回调 `DeadmanReport{tripped=true}`；
  - 已触发后收到新心跳 → 恢复，回调 `DeadmanReport{tripped=false}`。
- 公共面：`set_on_deadman(DeadmanCallback)`、`deadman_stats()`、
  `deadman_tripped()`。

**Profile 侧**（assembly）：

- `Profile` 新增 `deadman_enabled` / `deadman_timeout_ms`，JSON 键
  `"deadman": { "enabled": bool, "timeout_ms": int }`（schema v1.2 顶层
  `additionalProperties: true`，无需改 schema）；
- `kProfileTeleop` 打开它（enabled = true，timeout = 500 ms）；
- `engine_bridge.hpp` 把它映射到 `EngineConfig`。

## 需求
1. `EngineConfig` 暴露 dead-man 配置：超时（毫秒）、是否启用；
2. 启用后，超过超时未收到心跳 → 调用一次回调并计入 trips；
   心跳恢复 → 计入 recoveries；
3. 默认关闭（`call` 等 profile 行为不变）；`teleop` profile JSON 打开它；
4. 状态转移可观测（计数 + 最近一次转移时刻），可从引擎查询。

## 验收标准
1. 未配置时 watchdog 不生效，行为与现在完全一致；
   验证方式：验收脚本读源码断言默认值为 false，且判定入口有 `deadman.enabled` 守卫。
2. 超时后只触发一次（触发后不重复触发），心跳恢复后可再次触发；
   验证方式：验收脚本读源码断言 `if (!deadman.tripped)` 一次性守卫与恢复分支。
3. `profiles/teleop.json` 含 dead-man 字段且与 `kProfileTeleop` 一致；
   验证方式：现有 `JsonFileMatchesBuiltinConstant` 往返测试（assembly 标签）。
4. 文档说明 teleop 默认打开、超时值、以及「控制通道未激活时不判定」；
   验证方式：验收脚本读 `docs/profiles.md` 断言关键词。

## 风险
1. 超时值太小 → 网络抖动误触发安全态；应对：默认值取保守值，且配置由 profile 决定。
2. 回调在引擎线程上执行 → 回调里做重活会卡媒体线程；应对：文档声明回调不得阻塞，且只在状态转移时调用。
