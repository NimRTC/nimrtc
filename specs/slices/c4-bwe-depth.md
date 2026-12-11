# Slice: c4-bwe-depth

## Spec

**计划的 C4（`docs/plan/v1.4x-base-capabilities-plan.md` §1）。**
在已提交的弱网 profile 上，候选估计器（Hystart-lite 启动探测）必须
**不输于**当前默认的 AIMD / 简化 Goog-CC，并且**默认行为不变**（opt-in），
直到工件说明可以改。

来源：只读 `docs/plan/v1.4x-base-capabilities-plan.md` §1 C4、
只读 `docs/benchmarks/saturation_windows_x86_64.json`（现有饱和基准工件）。

## Summary

`BweConfig::startup_probe_factor`（新增字段，缺省 1.0 = 关闭）+ GoogCcBwe
的启动探测 + `goog-cc-startup` 插件 id + 饱和基准的第三种估计器 + 已提交的
对比工件 `docs/benchmarks/v1.4x-bwe-depth.md`。

## 目标

1. `nimrtc/plugins/bwe.hpp` 的 `BweConfig` 增加
   `double startup_probe_factor = 1.0;`（1.0 = 关闭，向后兼容）。
2. `goog_cc_bwe.cpp`：当 `startup_probe_factor > 1.0` 且尚未见到任何拥塞信号
   （丢包或延迟过载）时，干净报告按 `factor^elapsed_s` 乘性探测；第一次拥塞
   信号即退出启动阶段。关闭时行为与今天逐字一致。
3. `bwe_plugin.cpp` 注册 `goog-cc-startup`（factor 1.25 的 GoogCcBwe），使
   `EngineConfig::bwe_name = "goog-cc-startup"` 可用。
4. `tests/bench/bench_saturation.cpp` 接受 `--bwe goog-cc-startup`。
5. `tools/benchmark_saturation.py` 的 `--bwe` 增加该选项。6. 运行 AIMD / goog-cc / goog-cc-startup 三种估计器，写出
   `docs/benchmarks/v1.4x-bwe-depth.md`（含结论）。
7. 单元测试：启动探测更快到达高值；一次丢包立即终止启动阶段。

## 与其它片的边界（本片**不做**）

- **不做** 修改默认 `bwe_name = "aimd"`（opt-in，另有工件才可讨论）。
- **不做** 完整 trendline 端口。
- **不做** 修改饱和基准的判定不变量（`benchmark_saturation.py` 的 invariants 不变）。

> **只读清单**（分开成条）：
>
> - 只读 `docs/plan/v1.4x-base-capabilities-plan.md` —— 计划不改
> - 只读 `docs/benchmarks/saturation_windows_x86_64.json` —— 旧工件不改
> - 只读 `src/modules/bwe/src/arrival_trend.hpp` —— 趋势算法不改
> - 只读 `src/modules/bwe/src/loss_criterion.hpp` —— 判据不改
> - 只读 `src/engine/include/nimrtc/engine/engine.hpp` —— 默认值只检查，不改

## 范围

- `src/plugins/include/nimrtc/plugins/bwe.hpp`
- `src/modules/bwe/src/goog_cc_bwe.cpp`
- `src/modules/bwe/src/bwe_plugin.cpp`
- `src/modules/bwe/tests/test_bwe.cpp`
- `tests/bench/bench_saturation.cpp`
- `tools/benchmark_saturation.py`
- `docs/benchmarks/v1.4x-bwe-depth.md`（新）
- `tests/acceptance/c4-bwe-depth/**`

## 设计

Hystart-lite 的思想是：连接开始时链路没有队列，损失/延迟信号还没出现，
此时缓慢的 5%/s 探测浪费了可用带宽；启动阶段应乘性增长，并在**第一次**
拥塞信号时立刻交还给正常的 AIMD / delay 逻辑。关键是「交还」必须彻底：
一个布尔量 `startup_done_` 在丢包或延迟过载时置位，之后不再回升。
字段缺省 1.0 意味着零行为变化，这正是 ADR-015 允许的增量面。

## 验收标准

1. `BweConfig` 有 `startup_probe_factor` 字段且缺省为 1.0。
   验证方式：编译期小测试断言 `BweConfig{}.startup_probe_factor == 1.0`。
2. 关闭时（1.0）GoogCcBwe 的估计与旧逻辑一致。
   验证方式：既有 `test_bwe.cpp` 的 GoogCcBwe 用例全绿。
3. 启动探测生效：相同干净反馈序列下，factor 1.25 的估计高于 factor 1.0。
   验证方式：新增单元测试。
4. 一次丢包立刻终止启动阶段（之后估计不再按启动速率增长）。
   验证方式：新增单元测试。
5. `goog-cc-startup` 已注册且 bench 与工具脚本接受它。
   验证方式：验收脚本读源码断言 + 基准可运行。
6. `docs/benchmarks/v1.4x-bwe-depth.md` 含三种估计器的数值与结论，且结论是
   「不输于」或「输了」的明确判断（不许含糊）。
   验证方式：验收脚本读文件断言三种估计器名与结论行。
7. 默认 `EngineConfig::bwe_name` 仍是 `"aimd"`。
   验证方式：验收脚本读只读 `src/engine/include/nimrtc/engine/engine.hpp` 断言。
8. 验收文件没有遗留 `test.todo`。

## Checklists

- [ ] 配置字段 + 启动探测实现
- [ ] 插件注册与 bench/工具接线
- [ ] 单元测试（两种方向）
- [ ] 三估计器基准与工件
- [ ] 验收套件绿

## 归属

**`1.4.x` Track C**（`docs/plan/v1.4x-base-capabilities-plan.md` C4）。
