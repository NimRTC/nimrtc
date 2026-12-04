# r2r5r6r7-plan-status-flip —— 把 R2/R5/R6/R7 的探针行翻成 present

## Summary

R2（R5 之后）、R5、R6、R7 都已落地，`tools/check_v14x_plan_status.py`
现在报 **4 个 STALE**。检查器的设计意图是「一项标 CLOSED，它的行就
必须期望 `present`」—— 一行在对应的项落地之后仍然断言 `absent`，
就是**永久的假警报**。

这一片把那四行翻成 `present`，并**不**翻两行依然成立的断言
（R2「SDP 不发 FEC 属性」、R3「单 encoding 行为不变式」）。
翻过去的每一行，探针模式都指向这次落地**真正引入**的东西 ——
一个匹配不到东西的 `present` 探针永远报 `ok`，等于没有断言。

产物：21 行全 `ok`、0 STALE 的检查器输出。

## 为什么是这一片

R1、R3、R4 落地后，已经有一片 `r3r4-plan-status-flip` 把它们对应的
探针行翻成了 `present`。此后 **R2（R5 之后）、R5、R6、R7 也陆续落地**，
于是 `tools/check_v14x_plan_status.py` 现在报 **4 个 STALE**：

```
STALE R2   there is no FEC scheme   <- src/modules/fec/**
STALE R5   there is no per-encoding share   <- src/engine/src/engine_video_state.hpp
STALE R6   there is no spatial-layer receive   <- src/modules/vp9/**
STALE R7   there is no committed loss artifact   <- docs/benchmarks/v1.4x-loss-layers.md
```

检查器的设计意图（`docs/plan/v1.4x-loss-layers-plan.md` §10）是：
**一项标 CLOSED，它的行就必须期望 `present`**。
一行在它对应的项落地之后仍然断言 `absent`，就是一个**永久的假警报** ——
下一个读这张表的人会以为树没跟上。

Track R 全部落地了（R1…R7），所以这一片把这四行翻过来，
让这张表**重新为真**。

## 范围

- `docs/plan/v1.4x-loss-layers-plan.md`
- `tools/check_v14x_plan_status.py`
- `tests/acceptance/v1-4x-r2r5r6r7-plan-status/acceptance.test.cjs`

> - 只读 `src/engine/src/engine_video_state.hpp` —— R5 的产出，本片不改它
> - 只读 `src/modules/vp9/include/nimrtc/vp9/svc.hpp` —— R6 的产出，本片不改它
> - 只读 `docs/benchmarks/v1.4x-loss-layers.md` —— R7 的产出，本片不改它
> - 只读 `src/modules/fec/**` —— R2 的产出，本片不改它
> - 只读 `src/modules/sdp/**` —— 用于断言「SDP 不发 FEC 属性」这一行依然为真

## 设计

### 翻哪几行，不翻哪几行

**要翻（`absent` → `present`）**：

| 行 | 翻转后 |
|---|---|
| R2 「there is no FEC scheme」 | `present` on `src` :: `ulpfec\|flexfec` |
| R5 「there is no per-encoding share」 | `present` on `src/engine/src` :: `encoding_share\|per_encoding_share` |
| R6 「there is no spatial-layer receive」 | `present` on `src/modules/vp9` :: `spatial_layer\|ss_structure\|dependency_descriptor` |
| R7 「there is no committed loss artifact」 | `present` on `docs/benchmarks` :: `rtx_only\|fec_recovered` |

**不翻（仍然是 `absent`，而且仍然是 `ok`）**：

- **R2「the SDP emits no FEC attributes」** —— `src/modules/sdp` 里没有
  `ulpfec|flexfec`。这是**故意的**：R2 的 FEC 走 R1 缝协商出来的
  payload type，**不**在 SDP 里写 FEC 属性。这一行断言的是
  「SDP 不出现 FEC 属性」，它现在依然为真，**翻了它反而会说谎**。
- **R3「a stream still carries exactly one encoding」** —— R3 改的是
  模型（`encodings` 列表），单 encoding 仍是 `encodings[0]`。
  这一行说的是**行为不变式**，不是「模块是否存在」。
- **R4 / F 各行** —— 都已经是 `present`。

**判据**：一行要么在「这项落地了」之后断言 `present`，
要么它断言的是一个**依然成立的性质**。
「不存在」这种断言，只在**这项还没落地**时才成立。

### 探针模式必须真的匹配到东西

R3 那一行曾经把模式写成 `encoding_list` —— 一个 R3 **从未引入**的字段名。
一个匹配不到东西的 `present` 探针**永远**报 `ok`，
所以那是个假 ok，等于没有断言。

这一片翻的每一行，模式都指向**这次落地真正引入**的东西：

- R2 → `src/modules/fec/`（模块目录名 + `ulpfec`/`flexfec`）
- R5 → 只读 `src/engine/src/engine_video_state.hpp` 里的
  `allocate_encoding_shares` / `EncodingShareResult`
- R6 → 只读 `src/modules/vp9/include/nimrtc/vp9/svc.hpp` 里的
  `select_spatial_layer_mask` / `ScalabilityStructure`
- R7 → 只读 `docs/benchmarks/v1.4x-loss-layers.md` 里的
  `rtx_only` / `fec_recovered` 标记

翻转后**每一行的模式都必须在树里真的命中**。
验收标准会逐行断言这一点。

### 自检仍然必须过两个方向

检查器自带的 `--self-test` 用**合成语料**钉住「closed 项 + `absent` 行
必须被标出来」这条规则 —— 不受这次翻转影响，因为它用的是合成数据，
不是真实的表。这一片**不改**自检逻辑，只保证它还绿。

## 验收标准

1. `python tools/check_v14x_plan_status.py` 报 **0 个 STALE**，
   且 21 行全 `ok`：
   验证方式：跑检查器，断言输出里没有 `STALE`，且每一行都是 `ok`。
2. 翻转的四行（R2 FEC、R5 encoding share、R6 spatial layer、
   R7 loss artifact）都期望 `present`，且**模式真的命中**：
   验证方式：检查器的输出里这四行是 `ok`；验收脚本另外直接断言
   这四个模式在树里各自至少命中一个文件。
3. **没有**被翻的行保持原状：
   验证方式：R2「the SDP emits no FEC attributes」仍是 `absent` 且仍是 `ok`
   —— 树里只读 `src/modules/sdp/**` 确实不含 `ulpfec|flexfec`；
   R3「a stream still carries exactly one encoding」仍是 `absent` 且仍是 `ok`。
4. `python tools/check_v14x_plan_status.py --self-test` 通过：
   验证方式：跑自检，退出码 0，输出含 `PASS`。
5. 计划的 §10 表格与检查器的探针**一致**：
   验证方式：计划文档里 R2/R5/R6/R7 四项标 **CLOSED**，
   而 R2「SDP 不发 FEC 属性」那一行仍标着它断言的性质。

## Checklists

- [ ] R2/R5/R6/R7 四行 `absent` → `present`
- [ ] 四个模式都指向这次落地**真正引入**的东西
- [ ] R2「SDP 不发 FEC 属性」保持 `absent`
- [ ] R3「单 encoding 行为不变式」保持 `absent`
- [ ] 计划 §10 的表格同步标 CLOSED
- [ ] 检查器自检仍绿
- [ ] 验收脚本断言 0 STALE + 四行命中 + 两行未动
