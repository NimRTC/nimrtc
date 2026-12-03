# Slice: r3r4-plan-status-flip

## Spec

**把 `tools/check_v14x_plan_status.py` 里 **R1** 与 **R4** 的探针行从 `absent`
翻成 `present`，并把计划 §10 的对照表同步 —— 因为 R1、R3、R4 已经落地并合入
`version/v7`，继续断言「不存在」是一个**永久的假警报**。**

    10|来源：只读 `docs/plan/v1.4x-loss-layers-plan.md` §10「A row flips when its
item lands」与 §5 的 R1/R3/R4 DoD 行；`tools/check_v14x_plan_status.py` 的
`PROBES` 表与 CLOSED 条款。

本片是 R1 / R3 / R4 合入后的**收尾**，不是新功能。
计划 §10 说得很直白：

> **A row flips when its item lands**（v1.4 学到的惨痛教训：
> 一个还在断言「某东西不存在」的行，在那东西真的存在之后会永远报 STALE）。
> 翻转在脚本里做，不在计划里做 —— 下面的表是计划的**叙述**，
> 脚本的 `PROBES` 表才是权威。

现状（`version/v7` 合入 R1 / R3 / R4 之后）：

```
$ python tools/check_v14x_plan_status.py
  STALE R1   there is no redundancy codec seam
  STALE R1   the SDP writer emits no RED payload type
  STALE R1   there is no redundancy module
  STALE R4   there is no simulcast negotiation (sdp)
  STALE R4   there is no simulcast negotiation (engine)
  ok    R3   a stream still carries exactly one encoding
```

**R3 也已经落地**，但它的行是 `ok` —— 因为 R3 用的探针模式是
`encoding_list`（一个**不存在**的名字），而 R3 落地时把字段叫
`encodings`。这行**没有**指向真实的东西，属于**探针猜错了名字**，
本片一并修正（R3 的行也翻成 `present`，模式改成 `encodings`）。

## Summary

**5 行 STALE 归零；探针指向真实存在的符号；计划 §10 的表与脚本一致。**
    20|
## 目标

1. `tools/check_v14x_plan_status.py` 的 `PROBES` 表里，
   **R1** 的三行与 **R4** 的两行的 `expect` 从 `absent` 翻成 `present`。
2. **R3** 的行修正：模式从 `encoding_list`（R3 落地时不存在的名字）
   改成 `encodings`（真实字段名），`expect` 翻成 `present`。
3. 计划 §10 的对照表（`| R1 | ... | R1 lands → ... |`）**同步**成
   「已翻转」的状态，不再让下一个读者以为这些行还指向未来。
4. `python tools/check_v14x_plan_status.py` 与 `--self-test` **都**绿。

## 与其它片的边界（本片**不做**）

- **不做** R2 / R5 / R6 / R7 的翻转：那些片还没落地，行还该是 `absent`。
- **不做** 任何功能代码改动：本片只碰**文档**与**检查器脚本**。
- **不做** 检查器逻辑的重构：只改 `PROBES` 表里的**数据**。

> **只读清单**（与其它片同批在途文件，分开成条以免只读作用域扩散）：
>
> - 只读 `cmake/NimRTCStageCerts.cmake` —— 不由本片修改
> - 只读 `scripts/test_stage_dtls_certs.py` —— 不由本片修改
> - 只读 `src/plugins/include/nimrtc/plugins/redundancy_codec.hpp` —— R1 已落地的缝，本片只作参照
> - 只读 `src/modules/sdp/src/redundancy.cpp` —— R1 已落地的 RED 写出，本片只作参照
> - 只读 `src/modules/sdp/include/nimrtc/sdp/session_description.hpp` —— R4 已落地的 SDP 模型，本片只作参照
> - 只读 `src/modules/sdp/src/munger.cpp` —— R4 已落地的 SDP 写出，本片只作参照
> - 只读 `src/modules/sdp/src/parser.cpp` —— R4 已落地的 SDP 解析，本片只作参照
> - 只读 `src/engine/src/video_simulcast_negotiation.hpp` —— R4 已落地的协商状态，本片只作参照
> - 只读 `src/engine/src/video_stream_set.hpp` —— R3 已落地的 encoding 模型，本片只作参照

## 范围

- `docs/plan/v1.4x-loss-layers-plan.md`（§10 对照表同步）
- `tools/check_v14x_plan_status.py`（`PROBES` 表的 `expect` 与模式）

## 设计

### 翻转的判据

`PROBES` 表里每一行是 `(item, claim, expect, where, pattern)`。
`expect` 只有两个取值：

- `absent` —— 这个东西**还不该存在**（片没落地）；
- `present` —— 这个东西**应该存在**（片落地了）。

翻转的判据不是「我合入了这个片」，而是**「树里真的出现了那个符号」** ——
这正是探针机制的意义：它不看 git 历史，只看**树的事实**。

所以翻转必须**同时**满足两件事：

1. 探针的模式在树里**真的**能匹配到东西（否则翻成 `present` 会得到
   「探针找不到它期望的东西」这种反向失败）；
2. `expect` 翻成 `present`。

### 每一行翻成什么

| 行 | 现在的模式 | 落在哪（**只读参考**，本片不改这些文件） | 翻成 |
|---|---|---|---|
| R1 · 冗余编解码缝 | `IRedundancyCodec`（在 `src/plugins`） | `src/plugins/include/nimrtc/plugins/redundancy_codec.hpp` | `present` |
| R1 · SDP 写出 RED payload type | `red/`（在 `src/modules/sdp/src`） | `src/modules/sdp/src/redundancy.cpp` | `present` |
| R1 · 冗余模块 | `modules/redundancy`（在 `src/modules`） | `src/modules/redundancy/**` | `present` |
| R3 · 一个流仍然只带一个 encoding | `encoding_list`（在 `src/engine/src/video_stream_set.hpp`） | 真实字段名是 **`encodings`** | `present`（模式改成 `encodings`） |
| R4 · simulcast 协商（SDP） | `a=simulcast\|a=rid`（在 `src/modules/sdp`） | `src/modules/sdp/include/nimrtc/sdp/session_description.hpp`、`src/modules/sdp/src/munger.cpp`、`src/modules/sdp/src/parser.cpp` | `present` |
| R4 · simulcast 协商（引擎） | `video_simulcast_negotiation`（在 `src/engine/src`） | `src/engine/src/video_simulcast_negotiation.hpp` | `present` |

**R3 那行要特别注意**：它现在报 `ok`，但**不是因为它对**，
而是因为模式 `encoding_list` 在树里**根本不存在** ——
一个永远匹配不到东西的 `absent` 探针，**永远 ok**。
这是**假 ok**：它从来没有验证过任何东西。
翻成 `present` 之前必须先把模式改成真实存在的 `encodings`，
否则这一翻会立刻失败（这正好是它该失败的时候）。

### 计划 §10 的表

计划里那张表是**叙述**，脚本的 `PROBES` 是**权威**。
本片把叙述也更新成「已翻转」，让读计划的人知道这些行的当前状态，
而不是从「R1 lands → the row expects present」这种**未来时**去推断。

**不删行、不删条目** —— 行的**历史价值**在于「这个片落地时该翻哪一行」，
那是给下一个片（R2 / R5 / R6 / R7）用的。

## 验收标准

1. `python tools/check_v14x_plan_status.py` 报 **0 个 STALE**，
   且 R1 / R3 / R4 的行都报 `ok`：
   验证方式：跑检查器，断言输出里没有 `STALE`。
2. `python tools/check_v14x_plan_status.py --self-test` 通过：
   验证方式：跑自检，退出码 0。
3. 每一行 `present` 的探针**真的**匹配到东西：
   验证方式：检查器在 `expect=present` 而匹配不到时必须报错（不是 ok）——
   这由检查器自身的逻辑保证，本片不改动它。
4. R2 / R5 / R6 / R7 的行**仍然是** `absent` 且仍报 `ok`：
   验证方式：检查器输出里这四组行保持 `ok`，且它们的模式在树里确实不存在。

## Checklists

- [ ] R1 三行翻成 `present`
- [ ] R3 的模式改成 `encodings` 并翻成 `present`
- [ ] R4 两行翻成 `present`
- [ ] 计划 §10 的表同步
- [ ] `check_v14x_plan_status.py` 与 `--self-test` 都绿，0 个 STALE
- [ ] R2 / R5 / R6 / R7 的行不受影响

## 归属

`version/v7`（1.4.x Track R 的收尾片）。
依赖：**R1 / R3 / R4 必须先合并**（它们落地了，行才该翻）。
下游：R7 的测量产物落地时，同样的翻转要再做一次（R7 那行）。
