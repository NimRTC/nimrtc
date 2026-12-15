# Slice: c6b-mobile-decision

## Spec

**C6 的后续（`docs/plan/v1.4x-base-capabilities-plan.md` §1 C6）。**
C6 交付了决策材料，决策栏是待定。owner 现在给出决定：**移动端要做**，
并且先做 **Android**（iOS 需要 Mac 与 Xcode，本机无法编译验证）。
本片把这个决定记进文档，并把 C6 的验收标准从「待定」改成「已决定」。

来源：只读 `docs/plan/v1.4x-base-capabilities-plan.md` §1 C6、
只读 `docs/plan/post-v1.4-gap-inventory.md` §4.2。

## Summary

`docs/plan/mobile-platform.md`：owner 决策改为 **Yes**，先 Android；
`tests/acceptance/c6-mobile-platform/acceptance.test.cjs` 同步改断言。

## 目标

1. 改 `docs/plan/mobile-platform.md`：
   - 决策栏从 **Pending** 改为 **Yes**（产品目标），并写明先做 Android；
   - 写明 iOS 需要 macOS 主机 / CI runner；
   - 保留 OHOS 不属于本决策的说明。
2. 改 `tests/acceptance/c6-mobile-platform/acceptance.test.cjs`：
   - 断言决策是 **Yes** 而不是待定；
   - 断言文档写明先做 Android。

## 与其它片的边界（本片**不做**）

- **不做** Android NDK preset、后端实现或 CI 腿（那是下一片的范围）。
- **不做** iOS 的工作。
- **不做** OHOS 的工作（独立轨道，被宿主 SDK 阻塞）。

> **只读清单**（分开成条）：
>
> - 只读 `docs/plan/v1.4x-base-capabilities-plan.md` —— 计划不改
> - 只读 `docs/plan/post-v1.4-gap-inventory.md` §4.2 —— 缺口清单不改
> - 只读 `docs/plan/openharmony-support.md` —— OHOS 计划不改
> - 只读 `CMakePresets.json` —— 本片不加 preset

## 范围

- `docs/plan/mobile-platform.md`
- `tests/acceptance/c6-mobile-platform/acceptance.test.cjs`

## 设计

决策是 owner 的输入，不是代码推断。文档记下决策与它的约束
（Android 先做、iOS 需 Mac），验收套件把「已决定」这个事实锁住，
避免文档与断言互相矛盾。

## 验收标准

1. `docs/plan/mobile-platform.md` 的决策栏是 **Yes**。
   验证方式：验收脚本读文件断言。
2. 文档写明先做 Android、iOS 需要 macOS。
   验证方式：验收脚本读文件断言。
3. 文档仍明确 OHOS 不在本决策内。
   验证方式：验收脚本读文件断言。
4. 移动端 preset 只由声明它的切片提供（无主 preset 视为漂移）。
   验证方式：验收脚本读 CMakePresets.json，断言 `android-arm64` /
   `ios-arm64` 的存在性与 C7 / C9 规格中的声明双向一致。
   > 原始形式是「不应出现 ios/android preset」，那描述的是本片刚落地时的事实。
   > C7（Android）与 C9（iOS）先后把 preset 加了进来，按 C9 规格「只读清单」的
   > 约定，这一条由实施切片按当时事实更新 —— 本片于此处跟进。
5. 验收文件没有遗留 `test.todo`。

## Checklists

- [ ] `docs/plan/mobile-platform.md`
- [ ] `tests/acceptance/c6-mobile-platform/acceptance.test.cjs`
- [ ] 验收套件绿

## 归属

**`1.4.x` Track C**（`docs/plan/v1.4x-base-capabilities-plan.md` C6）。
