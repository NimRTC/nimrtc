# Slice: v1-writeset-session-isolation

## Summary

**让写集边界判据只算「本片自己」的改动 —— 别的 agent 在同一个工作区里改的文件，不再被算成本片的越界。**

### 病灶（实测 2026-12-07 / 2026-12-08）

共享写集判据（`tests/acceptance/v5-writeset-acceptance/writeset-boundary.cjs`）
的改动清单是三个来源的并集：

| 来源 | 命令 | 覆盖什么 |
|---|---|---|
| 1 | `git diff HEAD --name-only` | 工作区未提交差异（**含别人的改动**） |
| 2 | 本片自己的提交（带 marker 的） | 本片已提交的工作 |
| 3 | `git ls-files --others --exclude-standard` | 未跟踪文件（**含别人的新文件**） |

来源 1 与来源 3 读的是**整个仓库的工作区**，而不是「本片的改动」。
于是当**第二个 agent 在同一个工作区里干活**时，它未提交的文件会被算进
**每一个**切片的 `changed` → 落在写集外 → **越界** → 假红。

实测（2026-12-07 晚，仓库里同时有另一个 agent 的 BWE 工作）：

```
$ node -e "...collectSliceChanges({sliceId:'v1-video-processing'})"
workingTree (11):  src/modules/bwe/src/bwe.cpp, bwe_plugin.cpp, goog_cc_bwe.cpp,
                    src/modules/net_feedback/**, src/plugins/include/.../bwe.hpp, ...
untracked  (1):    specs/slices/v1-bwe-loss-window.md
committed  (3):    src/modules/video_source/**   ← 本片真正的工作
```

本片（`v1-video-processing`）真正的工作是 `src/modules/video_source/**` 那 3 个文件，
另外 12 个文件是**另一个 agent 的**。判据却把 12 个都算成本片的改动 → 12 条越界。

**这不是某一个套件的问题**：30 个套件共用这份实现，其中 25 个自带 allow 清单、
5 个用共享的 `WRITE_SETS` 注册表 —— 全部受同一处影响。

实测一次全量扫（62 个套件）：**663 pass / 0 fail**（干净跑），
而同一时刻树是脏的 → 另一轮扫出 **19 条假红**（13–23 条，随并发程度浮动）。
2026-12-07 的两次后台扫分别报 `fail=13` 与 `fail=23`，逐条查下来**没有一条是真的**。

仓库里其实已经记录过这个病灶：

> `docs/plan/acceptance-mutation-test-review.md`（发现 5）：
> 「评审期间有**另一个 agent 在 nimrtc-zelto 里并行工作**，不断往仓库根目录放临时文件
> … 这些文件被写集判据算作「agent 的改动」→ **4 个套件的基线不绿** → 整轮结论作废。」

它当时的**对策是人工的**：「跑测试前把未跟踪文件**临时挪出仓库**，跑完放回」。
—— 那不是修判据，是绕开判据。

### 现状核实（写规格时的树状态）

- 共享实现被 **30** 个套件引用；`WRITE_SETS` 注册表只覆盖 **5** 个切片
  （`v1-video-processing` / `v2-ai-decision` / `v4-ai-teammate` / `v4-voice-agent` / `v5-writeset-acceptance`），
  其余 25 个套件各自维护一份内联 allow 清单。
- `collectSliceChanges` 的返回形状被这 30 个调用方依赖
  （`changed` / `sliceCommits` / `boundary` / `base` / `committed` / `workingTree` / `untracked`）。
- 仓库里**没有**任何「基线 / 会话起始快照」机制 —— 现有的「会话前已存在的脏状态」
  全是**手写的路径 allow 清单**（`src/third_party/wolfssl/src` 之类），
  记的是「哪条路径脏」，不是「会话开始时树长什么样」。
- `docs/adr/ADR-075-*.md` **不存在**（全仓库 0 个文件，历史里也从未有过），
  但被引用了 60+ 次 —— 它的规范内容实际落在
  `specs/slices/v5-writeset-acceptance.md` 与 `writeset-boundary.cjs` 的注释里。

## 目标

**让「本片改了哪些文件」只回答关于本片的问题。**

关键洞察：判据问的是**「本片的改动有没有跑出写集」**，而不是
**「工作区里有没有跑出写集的东西」**。后者把别人的工作也算成了本片的。

## 设计

### 归属判据：文件属于谁

一个未提交的文件是不是**本片的**改动，判据是**归属**，不是「树里有没有它」。

仓库里已经有两个套件自己实现了归属判据，可以直接复用其形状：

- `tests/acceptance/v4-d4-camera-hotplug/acceptance.test.cjs:173-194` ——
  `sliceOwnedPrefix(id)` + `ownedByThisSlice(f)`：
  落在本片允许清单里、**且不落在任何兄弟片的允许清单或专属前缀里**。
- `tests/acceptance/v1-macos-install-proof/acceptance.test.cjs:239-279` ——
  注释写得很直白：「工作区是**共享**的：别的片也在同一个工作区里改文件」。

**归属 = 本片写集 ∧ ¬(任何其它片的写集)**。

「其它片的写集」从哪来？**从切片规格的「范围」小节解析**：
`specs/slices/<id>.md` 的 `## 范围` 小节里反引号包着的路径。

实测：**85 / 94** 份规格有可解析的「范围」小节；
**52 / 62** 个验收套件的 id 与规格 id 同名。

### 三种情况

一个未提交文件 `f` 属于本片 `S` 的判据：

| 情况 | `f` 归属 | 处理 |
|---|---|---|
| `f` 落在 `S` 的写集里，且不落在任何其它片的写集里 | **本片** | 计入 `changed`，参与越界检查 |
| `f` 落在**别的**片 `T` 的写集里 | **T 的** | **不计入 `S` 的 `changed`** |
| `f` 不落在任何片的写集里 | **无人认领** | **计入** `S` 的 `changed` —— 真越界必须照旧被拦下 |

第三行是关键：**判据不能因为「不认识」就把文件放过**。
一个改了 `docs/plan/随便一个文件.md` 的 agent，它的改动仍然必须被判成越界。

### 「本片的写集」从哪来

两条来源**并起来**：

1. **套件自己的 allow 清单**（已有的、显式的、逐套件的）—— 优先级最高。
2. **规格「范围」小节解析出来的路径** —— 补上第 1 条没覆盖的。

来源 2 是**自动**的，所以本片不需要去改那 25 个自带清单的套件：
它们的清单已经是第 1 条，缺的部分由第 2 条补。

### 「别片的写集」从哪来（三个来源）

归属判据要回答「这个文件是不是**别的片**的」，那就得知道别片的写集。
有三个来源，**并起来**：

1. **规格的「范围」小节**（转述）。
2. **版本计划的 `writes` 数组**（正本）。
   规格自己就说了这件事 —— `specs/slices/v1-gm-srtp-backend.md` 与
   `v1-gm-srtp-negotiation.md` 都写着「只读 `versions/plan-*.json` ——
   **版本计划（写集的出处）**」。
   只认转述会漏掉转述没提到的路径：实测 `src/modules/rtp/**` 里的
   R4 stream-id 工作在规格的「范围」里一个字都没有，只在计划里。
3. **版本计划文件本身** —— 按「**哪一片的条目变了**」判。
   计划文件不在任何切片的 `writes` 里（计划记的是「本片改哪些**源码**路径」，
   不是「本片改计划本身」），规格里也只把它标成「只读」。
   改计划**就是**治理动作：某片把自己的写集登记进计划、或把状态从
   draft 翻成 integrated，改的是那条片目的条目。

第 3 条少了会怎样：计划文件成了「无人认领」→ 照旧计入**每一个**切片 →
**每一个**切片都因它判红（实测：`v4-ai-teammate` / `v4-production-readiness` /
`v4-voice-agent` / `v3-n4-d6-connectivity` / `v1-video-processing` 同时报
「改动超出写集范围：`versions/plan-1796184654851.json`」）。

三个来源都是**自动**的，都不需要知道任何具体路径。

### 切片 id 与验收目录名不一定同名 —— 索引要收全

归属索引要覆盖**所有**有规格的切片。Track R 就是反例：

| 规格 | 验收目录 | 版本计划里的 id |
|---|---|---|
| `r4-simulcast-negotiation.md` | `v1-4x-r4-simulcast/` | `r4-simulcast-negotiation` |
| `r1-redundancy-seam.md` | `v1-4x-r1-redundancy/` | `r1-redundancy-seam` |

只按「目录名 == 规格名」取，Track R 的 9 个切片**一个都进不了索引** ——
而它们的规格里写着 `src/modules/sdp/**`、`src/modules/redundancy/**`
这些写集。

索引因此取三条来源的**并集**：验收目录名 == 规格名、版本计划里的 slice
id、以及规格正文里点名了某个验收目录的那一片。

### 但索引不能收所有规格 —— v0 基线片的范围是兜底通配

仓库里有一批 **v0 基线片**（`v0-src-modules` / `v0-tests` / `v0-tools`
…），它们的「范围」是**兜底的通配**（整个 `src/modules` 树 / 整个
`tests` 树 / 整个 `tools` 树），验收标准只有一句「现有代码不变」——
是**基线快照**，不是在做活的切片。

把它们放进索引，它们会认领**整个仓库** —— 归属过滤变成「什么都不算
越界」，判据被彻底掏空。

所以索引只在「规格正文点名了某个验收目录」时才收它 —— 那说明这片
**真的在做**（它在跑验收）。v0 基线片没有验收目录，自然被排除。

**单独规格的兜底来源同样要排除 v0 基线片。** 来源 4（「独立规格点名了
具体文件」）收的是**具体文件**，看起来比通配型安全，实际更隐蔽：
`v0-15-0-web-transport-product-route` 认领的是
`src/engine/include/nimrtc/engine/engine.hpp`、`src/web_transport/`
这类**至今仍在演进**的路径。收进索引后，任何活跃切片改这些文件都会被
判成「明确属于 v0-15-0」→ 从改动清单里剔掉 → **真越界被静默放过**。
这与通配型是同一个「判据被掏空」的失败方向，只是发生在一个单独的、
看起来无害的规格上。

排除判据用规格 id 的 `v0-` / `v0.` 前缀：文档本身以
`# Slice: v0.15.0-...` 自报基线身份，前缀是作者写下的分类，不是从
路径形状猜的。历史上没有任何版本计划收录 v0 切片（来源 2 因此
不涉及），这条排除只作用于来源 4。

### 不动「产物检查」

产物检查（`git ls-files` 状态判据）**完全不动** —— 它本来就是状态判据，
与工作区脏不脏无关（ADR-075 的核心，本片不动）。

### 不动提交来源（来源 2）的边界语义

ADR-076 的四级 fallback 阶梯、`sliceAncestors`、汇总提交排除、
「边界找不到 → null → 退回当前行为、不判红」—— 全部保留。

## 范围

**可写**：

- `tests/acceptance/v5-writeset-acceptance/writeset-boundary.cjs`（加归属判据）
- `tests/acceptance/v5-writeset-acceptance/acceptance.test.cjs`（加归属的断言）
- `tests/acceptance/v1-writeset-session-isolation`（**新增**，本片自己的验收）
- `tests/acceptance/v4-production-readiness/acceptance.test.cjs`（**改**：它有一条直接读 `git diff HEAD` 的 `src/**` 判据，绕过了归属过滤 → 并发时假红。这是「既有套件自己抄了一份更窄的判据」的典型（与 ZD-076 同族）—— 见下方「对既有套件的改动」）
- `specs/slices/v1-writeset-session-isolation.md`（本片规格）
- `specs/slices/r4-simulcast-negotiation.md`（登记 Track R 的 RTP stream-id 扩展路径 —— 修归属索引时一并登记）
- `specs/slices/v1-bwe-loss-window.md`（登记饱和基准与丢字修复表）
- `versions/plan-1796184654851.json`（版本计划：写集的正本，归属判据要读它）
- `docs/adr/ADR-085-writeset-session-isolation.md`（**新增**）
- `docs/adr/README.md`（索引里登记本 ADR —— README 自己就是 ADR 的索引表）
- `docs/zelto-defects-index.md`（**可写**：写集判据的缺陷汇总 —— 跨片的治理记录）
- `docs/zelto-defects-index.en.md`（**可写**：同上，英文版）
- `docs/zelto-bug-zd075-worktree-existence-predicate.md`（**可写**：门禁在空根上跑）
- `docs/zelto-bug-zd076-artifact-evidence-trailer-only.md`（**可写**：产物证据只认 trailer）
- `docs/zelto-bug-zd077-pending-merge-ancestor-fallback.md`（**可写**：祖先关系兜底被跳过）
- `docs/zelto-bug-zd078-rerun-action-mapped-to-resume.md`（**可写**：驾驶舱把「退回待重跑」渲染成「续跑」）
- `tools/fix_lost_characters.py`（丢字修复表：本片的损坏字符登记在此）
- `CHANGELOG.md`

**只读**（不许改）：

- 只读 `src/`、`cmake/`、`tools/`、`examples/`
- 只读其它切片的验收文件（本片**不改**任何一个既有套件的 **allow 清单** —— 那正是本片要消灭的补丁式做法）

### 对既有套件的改动（唯一的例外，已登记）

`tests/acceptance/v4-production-readiness/acceptance.test.cjs` 里有一条判据
**绕过了归属过滤**：

```js
const diff = gitOut(['diff', 'HEAD', '--name-only']);
const srcInDiff = diff.filter((p) => p.startsWith('src/') && !isSubmodule(p));
assert.deepEqual(srcInDiff, [], ...);
```

它直接读**整个工作区**的 diff，不问「这些改动**是谁的**」。于是：

- 另一个 agent 在同一个工作区里改 `src/modules/bwe/**`（`v1-bwe-loss-window` 那片）
  → 这条判据报「`src/**` 被本片修改」 → **假红**；
- 而本片是**纯文档片**，一个 `src/` 文件都不碰。

这与 ZD-076 是**同一个家族**：「一份判据被抄成了更窄的一份」。共享实现
（`writeset-boundary.cjs`）的归属过滤再好，套件自己抄的那份不看它，
假红照旧。

改动只有一处：给这条判据接上**同一个**归属索引
（`writeset-ownership.cjs` 的 `buildOwnershipIndex` + `claimPlanFiles`），
并且**只豁免「明确属于别的片」的文件** —— 「无人认领」的 `src/` 改动
**仍然照旧判红**（越界检查的强度不变）。

本片**只改这一处**，不改它的 allow 清单、不改它的其它判据。

## 需求

1. 归属判据能区分「本片的改动」与「别的片的改动」。
2. 别片的改动**不计入**本片的 `changed`。
3. **无人认领**的改动**照旧计入**本片 —— 真越界必须被拦下。
4. 越界检查**不得削弱**：本片改了写集外的文件，**仍**被拦下（验收标准里有正面构造）。
5. 本片的写集来源是「套件自己的 allow 清单」∪「规格范围小节解析出的路径」。
6. 判据是**确定性**的：同一棵树、同样的提交历史，重复跑结果一致。
7. 判据**不触网**、**不调模型**、不依赖随机、不依赖时间、不依赖环境变量。
8. `collectSliceChanges` 的**返回形状不变** —— 30 个调用方依赖它。
9. 本片**不改**任何既有套件的 **allow 清单**。唯一例外是
   `v4-production-readiness` 的一条**绕过了归属过滤**的判据
   （见上方「对既有套件的改动」）。
10. 产物检查仍是状态判据（`git ls-files`），与工作区状态无关。

## 验收标准

### 一、归属判据

1. 一个文件落在别的片的写集里 → **不算**本片的改动。
2. 一个文件落在本片的写集里、且不落在别的片的写集里 → **算**本片的改动。
3. 一个文件**不落在任何**片的写集里 → **算**本片的改动（照旧参与越界检查）。
4. 规格「范围」小节能被解析成路径（前缀语义：目录以 `/` 结尾即前缀匹配）。
5. 「范围」小节缺失或解析不出路径 → 退回**当前行为**（不更差），**不**抛异常。
6. **版本计划的 `writes` 数组**参与归属 —— 计划是写集的**正本**，
   规格的「范围」小节是它的**转述**。
7. **版本计划文件本身**按「哪一片的条目变了」归属；`HEAD` 里没有的计划
   不认领任何片（保守方向）。

### 二、越界检查不得削弱

6. 在工作区里造一个**落在本片写集之外**的改动 → 判据**仍**报越界。
7. 同一个文件若落在**别的片**的写集里 → 本片**不**报越界（它是别片的）。
8. 越界检查的**强度**与改动前**一致** —— 归属过滤只去掉「明确属于别的片」的文件。

### 三、确定性

9. 同一棵树连跑两次 → `changed` 清单**完全一致**。
10. 判据源码里**没有**网络调用、模型调用、随机、时间依赖、环境变量依赖。
11. `collectSliceChanges` 的返回形状不变（七个字段都在）。

### 四、文档

12. `docs/adr/ADR-085-writeset-session-isolation.md` 存在，说明「为什么归属判据 / 三种情况为什么这么分 / 为什么不能靠白名单 / 为什么不动产物检查」。
13. `CHANGELOG.md` 记录本片。

## 本片不做

- **不做** 改写历史提交。
- **不做** 在各套件的 allow 清单里加路径 —— 那只把误伤合法化，漏洞还在。
- **不做** 放宽越界检查。
- **不做** 改任何既有套件的 **allow 清单**（唯一例外见上方「对既有套件的改动」）。
- **不做** 改产物检查（`git ls-files` 状态判据）。
- **不做** 改 ADR-076 的提交边界语义。
- **不做** 动 `src/`。

## 接口变更

**无引擎接口变更。** 本片只改验收判据与它的验收。

| 文件 | 变化 |
|---|---|
| `tests/acceptance/v5-writeset-acceptance/writeset-boundary.cjs` | 加归属判据 + 归属解析 |
| `tests/acceptance/v5-writeset-acceptance/acceptance.test.cjs` | 加归属的断言 |
| `tests/acceptance/v1-writeset-session-isolation/acceptance.test.cjs` | **新增** |
| `tests/acceptance/v4-production-readiness/acceptance.test.cjs` | 一条判据接上归属索引（并发时的假红） |
| `docs/adr/ADR-085-writeset-session-isolation.md` | **新增** |

## 测试策略

### 本地可跑

- `node --test tests/acceptance/v5-writeset-acceptance/acceptance.test.cjs`
- `node --test tests/acceptance/v1-writeset-session-isolation/acceptance.test.cjs`
- 逐个跑那 30 个共用实现的套件，确认写集边界断言**在脏工作区里也是绿的**。

### CI 上跑

- 本片的两套验收。

### 回归

- CI 已有的全部验收套件。

## 风险

| 风险 | 缓解 |
|---|---|
| 归属过滤把真越界也滤掉 | 归属只在「**明确落在别的片的写集里**」时生效；认领不到的文件照旧计入（验收标准 3、6）。 |
| 规格「范围」小节解析不出来 | 退回当前行为（= 今天的行为，不更差），不抛异常（验收标准 5）。 |
| 别的片的规格范围写得太宽，把本片的文件也认领了 | 规格「范围」是各片自己写的、写集判据的**同一口径** —— 认领走的是规格，不是另一份独立的清单。 |
| 两片的写集重叠 | 先到先得会引入顺序依赖 → 判据必须是**纯函数**（给定输入 → 同一输出），不依赖遍历顺序。 |
| 改了返回形状，30 个调用方全崩 | 返回形状不变（验收标准 11）；只在 `changed` 的**内容**上做过滤。 |

## 关联缺陷

- D-68：验收测试的写集断言读未提交差异，已提交树上必红（v5 已修）
- 并行 agent 的工作区改动污染写集基线（本片）
