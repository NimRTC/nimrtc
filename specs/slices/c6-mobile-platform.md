# Slice: c6-mobile-platform

## Spec

**计划的 C6（`docs/plan/v1.4x-base-capabilities-plan.md` §1）。**
移动端（iOS / Android）没有计划文档、没有 preset、没有 CI 腿，而
只读 `docs/plan/post-v1.4-gap-inventory.md` §4.2 把它列为长期路线。本片只做决策文档：
把「上移动端需要什么」写清楚，把「是否要做」交给 owner（C6-1 无缺省）。

来源：只读 `docs/plan/v1.4x-base-capabilities-plan.md` §1 C6、
只读 `docs/plan/post-v1.4-gap-inventory.md` §4.2。

## Summary

`docs/plan/mobile-platform.md`：移动端范围 + 待定的 owner 决策。

## 目标

1. 新增 `docs/plan/mobile-platform.md`：
   - 范围表（平台后端 / 构建 / CI / 打包 / 现有缺口，iOS 与 Android 两列）；
   - owner 决策一栏，状态为**待定**（不替 owner 做决定）；
   - 明确 OHOS 不属于本决策（它有自己的计划与阻塞）。
2. 不改代码、不加 preset、不加 CI 腿。
## 与其它片的边界（本片**不做**）

- **不做** 任何移动端后端实现（`device` 模块保持原样）。
- **不做** OHOS 的工作（OHOS 是独立轨道，被宿主 SDK 阻塞）。
- **不做** 替 owner 做 C6-1 的决定。

> **只读清单**（分开成条）：
>
> - 只读 `docs/plan/v1.4x-base-capabilities-plan.md` —— 计划不改
> - 只读 `docs/plan/post-v1.4-gap-inventory.md` §4.2 —— 缺口清单不改
> - 只读 `docs/plan/openharmony-support.md` —— OHOS 计划不改
> - 只读 `README.md` 的适用性段落 —— 不改
> - 只读 `CMakePresets.json` —— 本片确认其中没有移动端 preset，但不改它

## 范围

- `docs/plan/mobile-platform.md`（新）
- `tests/acceptance/c6-mobile-platform/**`

## 设计

C6 的完成标准就是「owner 决策存在」。在决策给出之前，本片交付的是
**决策材料**：每个平台要补什么、代价在哪、与 OHOS 的关系。把决策栏
写成「待定」而不是替 owner 选一个，是这片唯一诚实的状态。

## 验收标准

1. `docs/plan/mobile-platform.md` 存在，含 iOS 与 Android 两列的范围表。
   验证方式：验收脚本读文件断言。
2. 文档含 owner 决策一栏且状态是待定（不冒充已决定）。
   验证方式：验收脚本读文件断言。
3. 文档明确 OHOS 不在本决策内。
   验证方式：验收脚本读文件断言。
4. 仓库没有新增移动端 preset。
   验证方式：验收脚本读 CMakePresets.json 断言不含 ios/android 配置 preset。
5. 验收文件没有遗留 `test.todo`。

## Checklists

- [ ] `docs/plan/mobile-platform.md`
- [ ] 验收套件绿

## 归属

**`1.4.x` Track C**（`docs/plan/v1.4x-base-capabilities-plan.md` C6）。
