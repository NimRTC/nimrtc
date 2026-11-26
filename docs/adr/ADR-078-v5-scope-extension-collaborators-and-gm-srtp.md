# ADR-078: v5 定位扩展 —— 从「模块内」到「引擎协作类拆分 + 国密 SRTP」

| | |
|---|---|
| Number | 078 |
| Status | **Accepted** |
| Date | 2026-11-27 |
| Phase | v1.4 (计划对齐) |
| Bound to | v1.4.x |
| Supersedes | 无（扩展 v5 的定位，不推翻 ADR-077） |
| Related | `ADR-077`（v5/v6 与 v3/v4 重叠清退）、`ADR-025`（引擎协作类目标形态）、`ADR-040`（音频设备接缝）、`docs/plan/v1.4-plan.md` §11.4、`docs/plan/post-v1.4-gap-inventory.md` §5.2 / §6.3 |

---

## 1. 背景

ADR-077 把 v5/v6 里 9 片「已在 v3/v4 落地」的切片清退，v5 只剩
`v5-n6-conference-sample` 一片真缺。v5 当时的定位是：

> 「波 2：模块内 —— 只在各自模块里加能力，不碰 `engine.hpp` 的公开面」

清退后 v5 只剩 1 片，且该片已 `completed` 并合入 `version/v5`（`dc255420`）。
**V5 从「一批活」退化成「一片活」**，并行度归零。

同时，`docs/plan/v1.4-plan.md` §11.4 定义了 8 个「1.4 线补充项」A1–A8，
来源是 `post-v1.4-gap-inventory.md` §5.2（引擎四个协作类）与 §6.3（国密 SRTP）：

| # | 补充项 | 写集 | 现状（2026-11-27 核实） |
|---|---|---|---|
| A1 | `VideoPipeline` 协作类 | `engine_media.cpp`, `engine_impl.hpp` | ❌ 缺 |
| A2 | `AudioPipeline` 协作类 | `engine_media.cpp`, `engine_audio_frames.cpp` | ❌ 缺 |
| A3 | `RtcpProcessor` 协作类 | `engine_rtcp*.cpp`, `engine_media.cpp`, `engine_transport.cpp` | ✅ **已完成**（`version/v3 @ 6b935a5d`，后合入 v5） |
| A4 | `TransportManager` 协作类 | `engine_transport.cpp`, `engine_impl.hpp` | ❌ 缺 |
| A5 | `SecuritySuite::Sm4Gcm` 枚举 | `srtp.hpp` | ❌ 缺 |
| A6/A7 | SM4-GCM SRTP 后端 + 向量 | `src/modules/srtp/` | ❌ 缺（依赖 A5） |
| A8 | 引擎国密 profile 配置面 | `engine.hpp` | ❌ 缺（碰公开面） |

**A3 的成果未回流**：它以 `6b935a5d` 落在 `version/v3` 分支上，
但 `version/v4` / `version/v5` / 主干 `feat/v14-turn-tls` **都不含它**
（`git cat-file -e <branch>:src/engine/src/rtcp_processor.cpp` 在 v4/v5/主干均失败）。
ADR-077 处理的是「计划与树的重叠」，本 ADR 处理的是「**树上成果在分支间悬空**」。

## 2. 决策

### 2.1 决策一：v5 定位扩展

v5 的 description 从：

> 「波 2：模块内 —— 只在各自模块里加能力，不碰 `engine.hpp` 的公开面
> （N2/D4/D5 已在 v4 排定，这里不重复）。」

改为：

> 「引擎协作类拆分（ADR-025 目标形态）+ 国密 SRTP。剩余补充项 A1/A2/A4/A5–A8
> 在此版本落地；**A8 需改 `engine.hpp` 公开面，单独评审**。」

**为什么放 v5 而不是新建版本**：

- v3 已 `delivered`，剩余补充项不能再进 v3；
- v5 是当前唯一还 `planned`（未 ship）的版本，且已含 A3 的成果（`54263683`）；
- 新建 v6 会重演 ADR-077 的「计划没跟上树」——先把手头的版本用起来。

**扩宽定位的代价**：v5 原本「不碰 `engine.hpp`」的干净约束被打破（A8 要改
`EngineConfig`）。本 ADR 明确：**A8 单独评审、单独签字**，不与 A4/A5 的
「纯搬移」混在一起。

### 2.2 决策二：A3 合入 v5（fix-forward）

`version/v5` merge `version/v3`（只带进 A3 一个提交 `6b935a5d`，实测
`git log --oneline version/v5..version/v3` 为空，方向反过来是 v3 领先 v5 一个提交）。
合并后 `version/v5 = 54263683`：同时含 `rtcp_processor.cpp`（A3）与
`examples/conference/`（v5-n6）。

**不重写历史**：v3 分支保留，A3 在 v3 上的证据不动；v5 通过 merge 获得同一份代码。

### 2.3 决策三：并行分组照 `v1.4-plan.md` §11.4.4

> "A1 and A2 both touch `engine_media.cpp` — they serialise.
> **A3, A4, A5–A7, A8 touch disjoint files and can run together.**"

本 ADR 的执行分组：

| 波次 | 切片 | 依据 |
|---|---|---|
| 第一波（并行） | **A4**（`v1-transport-manager-collaborator`）+ **A5**（`v1-gm-srtp-suite`） | 写集完全不相交（A4: `engine_transport.cpp`/`engine_impl.hpp`；A5: `srtp.hpp`） |
| 第二波 | A6/A7（依赖 A5）、A8（碰公开面，单独评审） | A6/A7 需 A5 的枚举；A8 碰 `engine.hpp` |
| 第三波（串行） | A1 → A2 | 均改 `engine_media.cpp` |

**一个已知冲突**：A1 / A2 / A4 都要动 `engine_impl.hpp`（A3 已把它顶到 400 行满）。
若其中两片同时在跑，`engine_impl.hpp` 的写必须串行 —— 由门禁的写集冲突检测
兜底（自动降级）。第一波只放 A4 一片碰 `engine_impl.hpp`，不冲突。

### 2.4 决策四：计划登记 A3 / A4 / A5

计划层从未登记 A3（它在 v3 worktree 上独立跑）。本 ADR 连同计划 patch：

- v5 追加 `v1-rtcp-processor-collaborator`（A3，`state=completed`）、
  `v1-gm-srtp-suite`（A5）、`v1-transport-manager-collaborator`（A4）；
- `v5-n6-conference-sample` 的 `state` 从 `draft` 更新为 `completed`；
- v5 `description` 按 §2.1 改写。

每次修正写一条 `draft.revised` append-only 事件（C4）。

## 3. 未决项

1. **A1 / A2 的排期** —— 第三波，需在 A4 落地后评估 `engine_impl.hpp` 行数余量。
2. **A8 的公开面评审** —— 改 `EngineConfig` 是 `MINOR` 增量但属公共契约，须单独签字。
3. **A4 的体量** —— 2587 行起点 + `engine_impl.hpp` 零余量。若一次跑不完，
   可退回拆 A4a/A4b，但那会改两次 `engine_impl.hpp`，需 owner 决定。

## 4. 后果

- **正向**：v5 恢复并行度（第一波 A4 + A5 两片同时跑）；A3 不再悬空；
  引擎协作类拆分与国密 SRTP 有了明确的版本归属。
- **代价**：v5 定位从「不碰公开面」扩宽，A8 的公开面改动混入同一版本（已用
  「单独评审」隔离）。
- **不变量**：C1（状态在文件）、C3（判定确定性）、C4（每次 patch 写事件）、
  C7（规格仍由人确认）均不破。
