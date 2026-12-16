# Slice: v1-4-3-rd-m2-closeout

## Spec

**v1.4.3 规划 WP-4（`docs/plan/v1.4.3-plan.md` §2 WP-4，P2-3）。**
远程桌面 M2 两项收尾：(1) AEC 在 vendored WebRTC APM 上激活的证据对账
（`linux-apm / real 3A` CI 腿在量测 ERLE，计划正文与 `next-development-plan.md`
表述需与证据对齐）；(2) input-to-photon 真实量测工件（现有
`tools/benchmark_remote_desktop.py` 是合成模型，量测形状的工具与工件缺失）。

来源：只读 `docs/plan/v1.4.3-plan.md` §2 WP-4。

## Summary

AEC 证据对账 + input-to-photon 量测工件，两项交付一片收口。

## 目标

1. 对账：`docs/plan/remote-desktop-plan.md` 中 AEC 激活条目给出证据路径
   （`linux-apm / real 3A` 腿与 `docs/interop/aec-erle-results.md`），
   状态与 `CHANGELOG.md` 现行表述一致，不留与树矛盾的 open。
2. 新增量测工具：真实 loopback 会话上量 input event → 反射帧延迟，
   经 ADR-017 timeline 取戳，输出 p50/p95 毫秒。
3. 工件 `docs/benchmarks/v1.4.3-input-to-photon.md`：真实量测数字，
   与合成模型工件并排标注「量测 vs 模型」。

## 与其它片的边界（本片**不做**）

- **不做** 新引擎行为（QoE seam 已落地，J3 引擎半已 met）。
- **不做** 远程桌面新里程碑功能（M4 照旧）。

> **只读清单**（分开成条）：
>
> - 只读 `docs/interop/aec-erle-results.md` —— ERLE 工件不改
> - 只读 `tools/benchmark_remote_desktop.py` —— 合成模型工具不改
> - 只读 `tests/test_engine_qoe.cpp` —— 引擎半验收不改

## 范围

- `docs/plan/remote-desktop-plan.md`
- `docs/plan/next-development-plan.md`
- `tools/measure_input_to_photon.py`（新）
- `docs/benchmarks/v1.4.3-input-to-photon.md`（新）
- `CHANGELOG.md`
- `tests/acceptance/v1-4-3-rd-m2-closeout/**`

## 设计

AEC 对账只动文档：把「open」改为「CI 腿每 PR 量测」并链证据文件。
量测工具走真实 loopback 会话：发送 input 事件，等待反射帧，
用引擎 timeline 时间戳差值（`qoe` input-to-photon 已由引擎半在
`tests/test_engine_qoe.cpp` 钉住）算百分位；无设备时诚实 SKIPPED 并写明。

## 验收标准

1. 远程桌面计划 AEC 条目链证据且不再与树矛盾。
   验证方式：验收脚本读计划断言证据路径存在。
2. 量测工具存在且调用 loopback 与 timeline。
   验证方式：验收脚本读工具源码断言。
3. 工件含百分位数字与「量测 vs 模型」标注。
   验证方式：验收脚本读工件断言。
4. `CHANGELOG.md` [Unreleased] 有本片条目。
   验证方式：验收脚本读 `CHANGELOG.md` 断言。
5. 验收文件没有遗留 `test.todo`。
   验证方式：验收脚本读自身文件断言。

## Checklists

- [ ] AEC 证据对账
- [ ] input-to-photon 量测工具与工件
- [ ] 验收套件绿

## 归属

**`v1.4.3` WP-4**（`docs/plan/v1.4.3-plan.md`）。
