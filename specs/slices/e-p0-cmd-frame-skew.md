# Slice: e-p0-cmd-frame-skew

## 目的
把「所见即所控」从 API 承诺变成可量化的验收：命令携带 `ref_frame`，
接收端能回放对应画面，并测出「命令生成时刻」与「该帧采集/显示时刻」的偏差。

## 现状核实（写规格时的树状态，main @ db4f5ae）

- **已在**：`engine.hpp` 已有 `ref_frame_to_capture_ts()`、
  `record_video_ref_frame()`、`last_displayed_ref_frame_id()`、
  `displayed_frame_for_ref_frame()`（plan G5）。
- **缺**：没有端到端测试把「发命令 → 回放帧 → 偏差数值」串起来，
  也没有对偏差的判定阈值。

## 范围
要改的：
- `src/engine/include/nimrtc/engine/engine.hpp`（只加统计访问器，若必需）
- `tests/acceptance/e-p0-cmd-frame-skew/**`

只读参考：
- 只读 `src/modules/video_sink/`
- 只读 `docs/plan/remote-desktop-plan.md` G5 一节

## 需求
1. 一条可重复的本地回环验收：发送带 `ref_frame` 的命令，接收端解析出该帧；
2. 输出偏差（命令时刻 − 帧时刻）的样本与 p50/p99，并断言 p99 不超过声明阈值；
3. 统计可通过引擎 API 读取（若已有访问器足够，则不新增 API）。

## 验收标准
1. 回环中 100 条命令全部解析到已知帧（`has_ref_frame == true`）；
   验证方式：验收脚本断言。
2. 偏差 p99 ≤ 声明阈值（本地回环取 20 ms，文档写明该值仅代表回环）；
   验证方式：验收脚本统计并断言。
3. 未知 `ref_frame` 返回 `has_ref_frame == false` 而不是崩溃；
   验证方式：验收脚本喂一个未知 id 断言。

## 风险
1. 本地回环数值不能代表真实网络；应对：文档声明阈值仅用于回归，不用于产品承诺。
