# Slice: c3-english-architecture

## Spec

**计划的 C3（`docs/plan/v1.4x-base-capabilities-plan.md` §1）。**
权威技术文档只有中文（`docs/zh/architecture.md`，ADR-012 规定中文为真相源）。
本片新增一份**英文深潜**页面，覆盖新贡献者最先需要的三块：层级模型、
插件接缝、数据路径，并明确声明自己是中文文档的派生页。

来源：只读 `docs/zh/architecture.md`（权威内容）、
`docs/adr/ADR-012-zh-docs-layout.md`（双语布局决策）；
计划见 `docs/plan/v1.4x-base-capabilities-plan.md` §1。

## Summary

`docs/en/architecture.md`：导航性英文架构页。

## 目标

1. 新增 `docs/en/architecture.md`：开头声明「派生自中文权威文档，冲突时以中文为准」，
   正文覆盖层级模型（L0–L3 与规则）、插件接缝（接缝表 + 不可替换的 sdp/rtp）、
   数据路径（出站 / 入站 / 观测面），结尾指回中文文档与 ADR / API 文档。
2. 篇幅保持导航性（< 200 行）—— 全文翻译不是本片目标。

## 与其它片的边界（本片**不做**）

- **不做** 全文翻译，也不修改中文权威文档的内容。
- **不做** 渲染/托管文档站点。
- **不做** 翻译 ADR 与 API 参考。

> **只读清单**（分开成条）：
>
> - 只读 `docs/zh/architecture.md` —— 权威内容不改
> - 只读 `docs/adr/ADR-012-zh-docs-layout.md` —— 决策不改
> - 只读 `docs/plan/v1.4x-base-capabilities-plan.md` —— 计划不改
> - 只读 `policy.yaml` —— 保护域，不改

## 范围

- `docs/en/architecture.md`（新）
- `tests/acceptance/c3-english-architecture/**`

## 设计

英文页是**导航**而不是**副本**：它摘录层级图、接缝表与数据路径的骨架，
每个小节都指回中文文档的对应章节。这样它不会与权威文档漂移出两个真相，
而新读者又不必先把中文读完才能理解架构。

## 验收标准

1. `docs/en/architecture.md` 存在且指向 `docs/zh/architecture.md`、声明 canonical、引用 ADR-012。
   验证方式：验收脚本读文件断言。
2. 文档覆盖层级规则、插件接缝、数据路径三节，L0–L3 都出现，数据路径提到 `stats_snapshot()`。
   验证方式：验收脚本读文件断言。
3. 在只读 `README.md` 中确认它已链接到 `docs/en/architecture.md`（该链接行由同一提交在片外追加）。
   验证方式：验收脚本读 `README.md` 断言。
4. 篇幅 < 200 行（导航性，不是全文翻译）。
   验证方式：验收脚本断言行数。
5. 验收文件没有遗留 `test.todo`。

## Checklists

- [ ] `docs/en/architecture.md`
- [ ] 验收套件绿

## 归属

**`1.4.x` Track C**（`docs/plan/v1.4x-base-capabilities-plan.md` C3）。
