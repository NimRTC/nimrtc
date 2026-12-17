# Slice: e-p2-preempt-rt

## 目的
建立 NimRTC 在 PREEMPT_RT Linux 上的实时性基线：文档化的调优方法
（CPU 隔离、`SCHED_FIFO`、`mlockall`）与可重复的 p99 抖动测量，
替代把引擎移植到 RTOS 这条低价值路线。

## 现状核实（写规格时的树状态，main @ db4f5ae）

- **已在**：`examples/soak-p2p` 可长时间驱动两个引擎；`net_sim` 可模拟网络损伤。
- **缺**：PREEMPT_RT 下的延迟基线文档与测量工具。

## 范围
要改的：
- `docs/guides/preempt-rt.md`
- `tools/`（测量脚本，例如 `tools/measure_rt_latency.py` 或 `.ps1`/`.sh`）
- `tests/acceptance/e-p2-preempt-rt/**`

只读参考：
- 只读 `examples/soak-p2p/`
- 只读 `src/modules/net_sim/`

## 需求
1. 文档：如何在 PREEMPT_RT 内核上隔离 CPU、设 `SCHED_FIFO`、`mlockall`，
   以及这些参数各自防的是什么抖动；
2. 工具：跑一段固定时长的回环，输出控制/媒体路的延迟 p50/p99/max；
3. 验收：在普通内核上也能跑（数值不同），断言工具输出格式合法且不崩溃。

## 验收标准
1. 工具可运行并输出 p50/p99/max 的 JSON；验证方式：验收脚本跑 10 秒短测断言字段。
2. 文档含可执行的调优命令与风险说明；验证方式：验收脚本读文档断言关键词。
3. 不引入任何全局可变状态（L6）；验证方式：评审 + 脚本仅做测量。

## 风险
1. 没有 PREEMPT_RT 测试机 → 数值无法验证；应对：文档声明数值随机器变化，工具只保证可重复测量格式。
2. 脚本不落 root（仓库规则）；脚本放 `tools/`，输出写 `build/`。
