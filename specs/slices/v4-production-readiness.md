# Slice: v4-production-readiness

## Spec

**「离生产还有多远」这个问题目前要读八份计划才能回答。** 计划 §2 V4 要求
`docs/plan/production-readiness.md`：一份跨发布的「done for production」
定义，聚合每个发布的 DoD，并点名**树内不可达**的部分（外部安全审计，
计划 §9）。本片写这份文档。

来源：只读 `docs/plan/v1.4x-loss-layers-plan.md` §2 V4、§5 V4 DoD 行、
§7「明确不做」、§9「被外部条件挡住」。

## Summary

V4 收口：一份跨发布的生产就绪判定文档，聚合 DoD，点名树外不可达项。

## 目标

1. `docs/plan/production-readiness.md` 存在，给出**一个**「done for
   production」的判定标准，并按发布聚合每个发布的 DoD。
2. 文档点名**树内不可达**的项：外部安全审计、AMF AV1 编码器（硬件）、
   国密 SRTP 的端到端证据（需要说 SM4-GCM 的对端）、双机归档运行
   （需要第二台物理主机）、OHOS 构建验证（需要宿主 SDK）。
3. 每条「已就绪」的断言都指向**具体的证据**（文件路径 / 工件名），
   而不是「计划里说完成了」。
4. \README.md\ 有一处指针指向这份文档，\CHANGELOG.md\ 有 V4 条目。

## 与其它片的边界（本片**不做**）

- **不做** 任何代码或构建改动。
- **不做** 替 owner 做「已就绪 / 未就绪」的最终发布决策 —— 文档给的是
  判定标准与现状，不是发版许可。
- **不做** 改写任何既有计划的 DoD（那是它们的权威）。

> **只读清单**（分开成条）：
>
> - 只读 `docs/plan/v1.4-plan.md` —— 上一条线的 DoD 权威
> - 只读 `docs/plan/v1.3-plan.md` —— 上一条线的 DoD 权威
> - 只读 `docs/plan/v1.4x-loss-layers-plan.md` —— 本线的 DoD 权威
> - 只读 `docs/plan/release-status-v1.4.md` —— 发布状态权威
> - 只读 `docs/plan/post-v1.4-gap-inventory.md` —— gap 清单权威
> - 只读 `docs/plan/remote-desktop-plan.md` —— 场景计划权威
> - 只读 `docs/adr/**` —— 已签 ADR 不因本片而变
> - 只读 `src/**` —— 本片一行代码都不动

## 范围

- `docs/plan/production-readiness.md`（新增）
- `README.md`（指针）
- `CHANGELOG.md`（V4 条目）
- `tests/acceptance/v4-production-readiness/**`（验收脚本）

## 设计

文档的结构：

1. **判定标准** —— 什么算「done for production」（可复核的门槛，而不是
   「感觉够了」）。
2. **按发布的现状表** —— v1.0 … v1.3.1 已发布、v1.4.0（tag held）、
   1.4.x Track R（v7）、Lane V；每行给 DoD 的出处与现状。
3. **树外不可达** —— 外部安全审计、硬件 leg、国密对端、双机归档、
   OHOS SDK；每项写明「卡在哪、需要什么」。
4. **证据索引** —— 每个「就绪」断言指向具体文件。

## 验收标准

1. `docs/plan/production-readiness.md` 存在，且含四个必需小节
   （判定标准 / 按发布现状 / 树外不可达 / 证据索引）。
   验证方式：验收脚本读文件并断言小节标题存在。
2. 文档点名计划 §9 的树外不可达项（外部安全审计、AMF AV1、国密对端、
   OHOS SDK、双机归档）。
   验证方式：验收脚本对每项关键词断言命中。
3. 每个「就绪」断言都带一个证据路径，且该路径在树里存在。
   验证方式：验收脚本抽出证据路径并逐个检查存在。
4. \README.md\ 有指向该文档的指针。
   验证方式：验收脚本 grep \README.md\。
5. `src/**` 未被本片修改（git diff 无 src 变更）。
   验证方式：验收脚本检查 `git diff --name-only`。
6. 验收文件每条断言 `pass > 0`。
   验证方式：`node --test` 输出。

## Checklists

- [ ] 文档四小节写全
- [ ] 树外不可达项点名
- [ ] 证据路径逐个核对存在
- [ ] \README.md\ 指针 + \CHANGELOG.md\ 条目
- [ ] 验收套件绿

## 归属

**`version/v8`**（1.4.x Lane V 波次；V4 是纯文档片）。
