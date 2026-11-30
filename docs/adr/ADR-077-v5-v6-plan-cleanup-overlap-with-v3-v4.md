# ADR-077: v5/v6 计划与已落地的 v3/v4 重叠 —— 按实情清退

| | |
|---|---|
| Number | 077 |
| Status | **Proposed** |
| Date | 2026-11-26 |
| Phase | v1.4 (计划对齐) |
| Bound to | v1.4.x |
| Supersedes | 无（修正性清理，不推翻任何既往决策） |
| Related | `docs/adr/ADR-031`（N3）、`ADR-032`（N7）、`ADR-033`（N8）、`ADR-034`（N9）、`ADR-035`（D7）、`ADR-029`（D1）、`ADR-039`（模块闭包）、`docs/v14-切片-分支对照.md`、`.zelto/versions/plan-1795166129234.json` |

---

## 1. 背景

`plan-1795166129234`（NimRTC v1.4 版本计划）在 `version/v4` 之后排了两个"波"：

- **v5（波 2，模块内）**：`v5-d3-default-device-policy` / `v5-d1-engine-audio-device` /
  `v5-n6-conference-sample` / `v5-n9-macos-install`
- **v6（波 3，engine.hpp 公开面）**：`v6-n4-failure-vocab` / `v6-n3-reconnect-policy` /
  `v6-n7-turn-credentials` / `v6-n8-path-change-report` / `v6-d7-call-state` /
  `v6-d6-connectivity-profile`

计划的措辞是"波 2 只在各自模块里加能力 / 波 3 先立 N4 词汇，再接线 N3/N7/N8/D7/D6（同区域，必须顺序做）"。

**问题**：2026-11-26 以 `version/v4 @ e9d8b71b` 的树逐片核对（实现 + 单测 + 公开面三件套），
发现这两波 **10 片里有 9 片的能力已经在 v3/v4 上落地** —— 它们的实现、单测、公开面都在树上，
且每一片都能交叉对应到**已完成（`completed`）的 v1/v3 切片**。计划把它们当成"待办"是错的：
不是"代码丢了"，是"计划没跟上树"（与 ADR-121 的归属错位同一类病灶：声明与现实不一致）。

### 1.1 逐片实测（`version/v4 @ e9d8b71b`）

| v5/v6 切片 | 实现（树上已在） | 单测 / 验收 | 公开面 | 对应已完成切片 | 判定 |
|---|---|---|---|---|---|
| `v5-d3-default-device-policy` | `src/engine/src/engine_device_policy.{hpp,cpp}` | `src/engine/tests/test_engine_device_policy.cpp` | `engine.hpp:2998 default_device_policy()` | `v1-device-policy`（completed） | **已在** |
| `v5-d1-engine-audio-device` | `src/engine/src/engine_audio_device_pump.cpp`(224行) | `src/engine/tests/test_engine_audio_device.cpp` | `audio_source_name="auto"` 泵入 tick | `v1-audio-device-engine`（completed） | **已在** |
| `v5-n6-conference-sample` | **`examples/conference/` 不存在** | 无 | — | — | **真缺** |
| `v5-n9-macos-install` | `ci.yml` macos-clang leg `Install + downstream proof`（1900-1920） | `tests/acceptance/v1-macos-install-proof/`（33 条） | — | `v1-macos-install-proof`（completed） | **已在** |
| `v6-n4-failure-vocab` | `TransportStatsProjector::ice_failure_reason()`（`engine_transport_stats.hpp/.cpp`） | `src/engine/tests/test_engine_connectivity.cpp` | `engine.hpp:2457 ice_failure_reason` | `v3-n4-d6-connectivity`（completed） | **已在** |
| `v6-n3-reconnect-policy` | `src/engine/src/engine_ice_recovery.cpp`(157行) | `test_engine_ice_recovery.cpp` | `engine.hpp:588` reconnection policy | ADR-031 已落地 | **已在** |
| `v6-n7-turn-credentials` | `src/engine/src/engine_turn_credentials.cpp`(140行) | `test_engine_turn_credentials.cpp` | `EngineConfig::turn_credentials` | ADR-032 已落地 | **已在** |
| `v6-n8-path-change-report` | `src/engine/src/engine_path_change.cpp` | `test_engine_path_change.cpp` | `engine.hpp:3154 path_change_reason` | ADR-033 已落地 | **已在** |
| `v6-d7-call-state` | `src/engine/src/engine_call_state.cpp`(86行) | `test_engine_call_state.cpp` | `CallState` + `set_on_call_state`（`engine.hpp:3116-3171`） | `v1-call-state-surface`（completed） | **已在** |
| `v6-d6-connectivity-profile` | `src/engine/src/engine_connectivity_profile.cpp` + `profiles/connectivity/connectivity-profiles.json` | `test_engine_connectivity.cpp` | `engine.hpp:586 connectivity_profile` | `v3-n4-d6-connectivity`（completed） | **已在** |

**结论**：10 片里 **9 片已在，仅 `v5-n6-conference-sample` 真缺**。

### 1.2 计划写集的额外错误

即便那些切片真缺，它们的 `writes` 也有多处指向**不存在的路径**，`version start` 会因越界或改不动而失败：

- `v5-d3`：`src/modules/device/**` 不存在（真实在 `src/engine/src/engine_device_policy.*`）
- `v5-d1`：`src/modules/audio_tx/**` 不存在（真实在 `src/engine/src/engine_audio_device_pump.cpp`）
- `v6-n4`：`src/engine/tests/test_engine_transport_stats.cpp` 不存在（真实覆盖在 `test_engine_connectivity.cpp`）

这些错误的根因与 §1 相同：**计划在"按模块分波"时凭依赖图起草，没有对照 v3/v4 已落地的实际文件路径**。

## 2. 决策

### 2.1 决策一：9 片"已在"的切片从计划里移除（`zelto plan patch --remove-slice`）

用确定性流程 `zelto plan patch plan-1795166129234 --version v5 --remove-slice <id>` 等，
**只移除、不改其它**，且每次修正写一条 `draft.revised` append-only 事件（C4：动作留痕）。

移除的 9 片：v5 的 `v5-d3-default-device-policy` / `v5-d1-engine-audio-device` / `v5-n9-macos-install`；
v6 的全部 6 片。

**为什么是移除而不是"标 baseline"**：
- 版本计划里的切片语义是"待办的活"；`baseline` 是**切片状态文件层**的概念
  （`core/slice/baseline-kind.ts`），计划本身没有 `baseline` 字段；
- 这些能力已经由各自的 v1/v3 切片承接，**有独立的状态文件与事件流**。在 v5/v6 里再留一条
  "同名的待办"只会制造第二个真相，让 `resolveSliceOwnership` 在合并时歧义；
- 移除是**计划层**的更正，被移除能力的**实现与证据仍在 v3/v4 上**，追溯链不受影响。

### 2.2 决策二：`v5-n6-conference-sample` 保留，按真缺起草规格

它是唯一真缺的：`examples/conference/` 不存在。规格 `specs/slices/v5-n6-conference-sample.md`
已按 `version/v4 @ e9d8b71b` 的现状核实现状、按人确认的四个设计选择（mesh / 音视频+控制 / 复用信令 / 带渲染验收）起草。

### 2.3 决策三：fix-forward，不重写历史

已投进 v3/v4 的实现与事件不重放、不迁移，与 ADR-121 §"没修的部分"同一原则。
本 ADR 只更正**计划**（一份可 patch 的可变状态文件），不动 git 历史、不动已完成切片的证据。

### 2.4 决策四：v6 在清退后变空 —— 由人决定归属

移除 6 片后 v6 没有切片了。**必须由人决定**（本 ADR 不改这一点，留给计划 patch 时定）：

- 选项 A：`zelto plan patch ... --version v6 --remove-slice <每片>` 后，若 v6 空则一并移除 v6 版本条目
  （或保留空版本并标注"已并入 v5/v4"）；
- 选项 B：v6 保留占位，等 `v5-n6-conference-sample` 之后按需重排。

**本 ADR 只裁定"移除 9 片已在"与"保留 conference"，v6 的去留由执行计划 patch 的人拍板。**

## 3. 未决项

1. **v6 清空后的去留**（见 §2.4）—— 需人决定。
2. **v5-n6 的规格冻结** —— 起草后需人 `spec confirm` + `freeze`，本 ADR 不代冻。
3. **9 片"已在"的追溯完整性** —— 本 ADR 依据的是"实现 + 单测 + 公开面在树上"，未逐条验证
   它们与 v1/v3 切片验收标准的**逐条对应**（只做了切片级对应）。若后续发现某片有"部分未覆盖"，
   应新开切片补，而不是复活旧的 v5/v6 条目。
4. **计划写集错误（§1.2）** —— 随移除一并消失（被移除的切片不再有写集）；若未来重建同类切片，
   写集必须以当时树上的真实路径为准。

## 4. 后果

- **正向**：`zelto version status` / 驾驶舱的 v5/v6 不再显示一堆"待办"，与树一致；
  人不会再误以为 v5/v6 有 9 片活没做。
- **正向**：`v5-n6-conference-sample` 成为 v5 的唯一真缺项，焦点清晰。
- **代价**：v6 变空（或需重排），这是"计划没跟上树"的历史债务，fix-forward 接受。
- **不变量**：C1（状态在文件）、C4（每次 patch 写事件）、C7（规格仍由人确认）均不破。
```
