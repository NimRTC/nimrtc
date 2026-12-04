# Slice: v3-dav1d-default-posture

## Spec

**计划 §6 V3-1 已经拍板：dav1d 保持默认 OFF，作为文档化的 variant；
但 `README.md` 的功能表 / 选项表与计划 §10 的 checker 探针没有反映这个决策。**
本片把 V3（计划 §2「coverage」）**收口**：记录 dav1d 默认姿态的决策与
理由（binary size 是卖点、CI 已证明 software path），让 `README.md` 与计划文档
一致，并给 checker 加 V3 探针行。

来源：只读 `docs/plan/v1.4x-loss-layers-plan.md` §2 V3、§5 V3 DoD 行、
§6 V3-1 决策；`docs/plan/post-v1.4-gap-inventory.md` §2.4.5。

## Summary

V3 收口：dav1d 默认 OFF 的决策记录 + `README.md` 对齐 + checker 探针。

## 目标

1. `README.md` 明确 dav1d 的 posture：`NIMRTC_PLUGINS_DAV1D` 默认 OFF，
   开启后得到真实的软件 AV1 解码（vendored `dav1d`）。
2. `docs/plan/v1.4x-loss-layers-plan.md` §10 增加 V3 行并标 CLOSED，
   §6 V3-1 的决策不被改写。
3. `tools/check_v14x_plan_status.py` 增加 V3 探针：断言 `README.md` 的 dav1d
   默认 OFF 表述与 CMake 的 `option(... OFF)` 同时成立；报告无 STALE，
   `--self-test` 通过。
4. 决策记录写进 `CHANGELOG.md`，说明 binary size 与 CI software path 两个理由。

## 与其它片的边界（本片**不做**）

- **不做** 修改 `CMakeLists.txt` 的 dav1d 默认值 —— 决策是**保持 OFF**。
- **不做** V2 的 SVT-AV1 往返验证。
- **不做** V4 的生产就绪文档。

> **只读清单**（分开成条）：
>
> - 只读 `CMakeLists.txt` —— 本片只需要它现状（dav1d 默认 OFF），不改
> - 只读 `src/modules/av1/src/dav1d_decoder.cpp` —— 软件解码实现不改
> - 只读 `src/third_party/dav1d/**` —— vendored 代码不改
> - 只读 `docs/plan/post-v1.4-gap-inventory.md` —— 决策来源不改
> - 只读 `src/engine/**` —— 引擎不改
> - 只读 `docs/plan/v1.4-plan.md` —— 上一条线已冻结

## 范围

- `README.md`（dav1d posture 表述）
- `docs/plan/v1.4x-loss-layers-plan.md`（§10 V3 行）
- `tools/check_v14x_plan_status.py`（V3 探针）
- `CHANGELOG.md`（V3 决策记录）
- `tests/acceptance/v3-dav1d-default-posture/**`（验收脚本）

## 设计

checker 的 V3 探针读 `README.md` 的 `NIMRTC_PLUGINS_DAV1D` 行与 CMake 的
`option(NIMRTC_PLUGINS_DAV1D ... OFF)`，两个都命中才算 `ok`。这样 `README.md`
与构建配置任何一方漂移，检查器都会报红 —— 这正是 §10「检查器是可执行的
真相」的意思。

## 验收标准

1. `README.md` 的 `NIMRTC_PLUGINS_DAV1D` 行含「默认 OFF」与软件解码语义。
   验证方式：验收脚本读 `README.md` 并断言。
2. `CMakeLists.txt` 的 dav1d option 仍为 OFF（本片未改）。
   验证方式：验收脚本读 CMakeLists 并断言。
3. checker 报告无 STALE、`--self-test` exit 0，V3 行 `ok`。
   验证方式：验收脚本跑两个命令并断言输出。
4. 计划 §10 表格有 V3 行且标 CLOSED（决策已落地）。
   验证方式：验收脚本 grep 计划文档。
5. 验收文件每条断言 `pass > 0`。
   验证方式：`node --test` 输出。

## Checklists

- [ ] `README.md` dav1d 表述对齐
- [ ] 计划 §10 V3 行 + checker 探针
- [ ] `CHANGELOG.md` V3 决策条目
- [ ] 验收套件绿

## 归属

**`version/v8`**（1.4.x Lane V 波次；V3 是文档/检查器片）。
