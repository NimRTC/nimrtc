# Slice: v1-4-3-bwe-default-decision

## Spec

**v1.4.3 规划 WP-3（`docs/plan/v1.4.3-plan.md` §2 WP-3，P2-4 / C4-1）。**
C4 工件只有一条饱和链路 profile，结论「不输于」但明确推迟了默认值决策。
本片扩到已提交弱网 profile 集复测，给出明确的改/不改结论。

来源：只读 `docs/plan/v1.4.3-plan.md` §2 WP-3。

## Summary

多 profile 弱网复测工件 + 明确的 BWE 默认值决策记录。

## 目标

1. 在已提交弱网 profile（`docs/benchmarks/v1.4x-weaknet-arena.json` 等）上
   复测三种估计器：aimd（现默认）、goog-cc、goog-cc-startup。
2. 写出 `docs/benchmarks/v1.4.3-bwe-default-decision.md`：逐 profile 的
   p95 延迟与交付率，结尾一句明确结论（改默认 / 不改）。
3. 若结论为改：`EngineConfig::bwe_name` 默认翻转单开新片（本片内注明）；
   若不改：工件末尾写明不改理由。

## 与其它片的边界（本片**不做**）

- **不做** 完整 trendline 端口（C4 已裁决先 Hystart-lite）。
- **不做** 修改饱和基准不变量；锚点 profile 逐字重跑对账 C4 工件。
- **不做** 无工件的默认翻转。

> **只读清单**（分开成条）：
>
> - 只读 `docs/benchmarks/v1.4x-bwe-depth.md` —— C4 工件不改
> - 只读 `src/modules/bwe/src/goog_cc_bwe.cpp` —— 除非结论为改，算法不改
> - 只读 `docs/benchmarks/v1.4x-weaknet-arena.json` —— 既有竞技场工件不改
> - 只读 `tools/benchmark_saturation.py` —— 饱和基准工具不改
> - 只读 `src/engine/include/nimrtc/engine/engine.hpp` —— 只核查默认值，不改

## 范围

- `docs/benchmarks/v1.4.3-bwe-default-decision.md`（新）
- `tools/benchmark_weaknet.py`
- `CHANGELOG.md`
- `tests/acceptance/v1-4-3-bwe-default-decision/**`

## 设计

复用 `tools/benchmark_weaknet.py` 的确定性 profile 与
`tools/benchmark_saturation.py` 的三估计器选项；每 profile 输出
三估计器的 p95 延迟与交付率，汇总表后写决策句。
决策若为改，默认翻转作为本片之外的第二片（见目标 3）。

## 验收标准

1. 工件列出三种估计器与每 profile 的 p95/交付数字。
   验证方式：验收脚本读工件断言三名字与数字行。
2. 工件含明确决策句（改默认或不改 + 理由），不许含糊。
   验证方式：验收脚本读工件断言决策句。
3. 决策与引擎配置头的默认值一致（不改则默认仍 aimd；改则本片说明第二片）。
   验证方式：验收脚本读 `src/engine/include/nimrtc/engine/engine.hpp` 断言。
4. `CHANGELOG.md` [Unreleased] 有对应条目。
   验证方式：验收脚本读 `CHANGELOG.md` 断言。
5. 验收文件没有遗留 `test.todo`。
   验证方式：验收脚本读自身文件断言。

## Checklists

- [ ] 多 profile 复测工件
- [ ] 明确决策句 + 变更日志条目
- [ ] 验收套件绿

## 归属

**`v1.4.3` WP-3**（`docs/plan/v1.4.3-plan.md`）。
