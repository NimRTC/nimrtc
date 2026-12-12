# Slice: s4-svc-measurement

## Spec

**S4（1.4.x / v10）：测量——在已提交的 hostile profile 上，对比 VP9 SVC 发送+接收、simulcast（R4/R5）、单层流三条基线：冻结次数、p95 延迟、图层切换、字节数。三者同剖面并排，artifact 落进 `docs/benchmarks/`。本片不追求「更好」，只追求「可信地量出来」。**

来源：只读 `docs/plan/v1.4x-svc-send-and-gm-interop-plan.md` §2 S4、§4 S4 DoD、§3 writeset。

## Summary

**三基线同剖面并排测量；artifact 提交；只量不结论。**

## 背景

- S1–S3 已交付发送、协商、拆分；缺的是同口径对比数据，支撑 M5 的完成定义。
- R7 已有测量脚本与 hostile profile 的既有形式；本片复用其剖面与报告形状，不另造。

## 目标

1. 测量脚本（`tools/`，仿 R7 形态）能一键产出三基线数据。
2. 指标：冻结次数、p95 延迟、切换次数、总字节数。
3. artifact 提交至 `docs/benchmarks/`，含剖面定义、机器/构建信息、原始数字（非仅汇总）。

## 边界（不做）

- 不据结果改算法（发现问题记录为后续项，不在本片顺手优化）。
- 不新增剖面参数；沿用已提交 hostile profile。
- 不改变被测路径的代码（脚本只测量）。

## 范围

- `tools/`（测量脚本，仿 R7）
- `docs/benchmarks/`（artifact：报告 + 原始数据）
- `CHANGELOG.md`（注明「测量切片，无代码行为变更」即可）
- 本规格文件

**只读、不改**：

- 只读 `docs/plan/v1.4x-svc-send-and-gm-interop-plan.md` —— 本片所属计划
- 只读被测路径代码（S1–S3 的实现，冲突时以既有文件为准，不兼容停下来问）

## 设计

- 同剖面三跑：SVC（S1+S2+S3）、simulcast（R4/R5）、单层；同一构建、同一 profile 文件。
- 每基线至少一次完整运行，数据落盘原始序列 + 汇总表。
- 报告首节写清：剖面 hash/版本、构建配置、机器信息、运行命令——无此四项 artifact 不算数。

## 验收标准

1. **三基线齐**：三条路径同剖面数据齐（缺一即未完成）。
2. **四指标齐**：冻结、p95、切换、字节四项每条基线都有（无数据写 N/A 并说明原因，不留空）。
3. **可复跑**：按报告内命令可复现（脚本自带 `--help`/等价入口）。
4. **artifact 提交**：`docs/benchmarks/` 下文件合入，含原始数据。

## DoD

- artifact 已合入且结构符合设计节。
- 被测代码零改动（除脚本与文档外）。
- `CHANGELOG.md` 一条条目。

## Checklists

- [x] 三基线同剖面
- [x] 四指标齐全或 N/A 说明
- [x] artifact 含剖面/构建/机器/命令
- [x] 可复跑

## 完成记录

- 测量脚本：`tools/measure_svc_layers.py`（三基线 `svc` / `simulcast` /
  `single_layer`，四指标 freeze / p95 / switches / bytes，`--help` 入口）。
- 自检：`tools/test_measure_svc_layers.py`（提取、字节模型、层选择判据两个方向）。
- artifact：`docs/benchmarks/v1.4x-svc-layers.md`（剖面 hash/版本、构建、
  机器、命令、结果表、逐秒原始序列、重跑说明）。
- 被测代码零改动；`CHANGELOG.md` 一条「测量切片，无代码行为变更」条目。

## 风险

- 机器噪声污染对比：单机同剖面多跑取中位，方法写进报告。
- 剖面与 R7 不一致：以已提交剖面为准，不自造新剖面（需要新剖面停下来问）。

## 归属

`1.4.x` / M5 收尾。依赖：S3 已合入。下游：无。
