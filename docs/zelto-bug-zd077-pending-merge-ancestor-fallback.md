# ZD-077 — 「事件记的 target 与算出的落点不等」时，祖先关系兜底被 `continue` 跳过

> 状态：待修复
> 发现时间：2026-12-04（驾驶舱核对时），2026-12-08 复核确认为真缺陷
> 发现场景：nimrtc-zelto，`r2r5r6r7-plan-status-flip` 切片的驾驶舱「待合并」待办
> 严重度：中 —— 制造**假待办**，把已经合并完的切片列成「等着合进目标」
>
> **汇总入口**：[`docs/zelto-defects-index.md`](./zelto-defects-index.md)（中文）
> / [`docs/zelto-defects-index.en.md`](./zelto-defects-index.en.md)（English）

## 现象

驾驶舱的「待合并」列表里挂着一片 `r2r5r6r7-plan-status-flip`，
UI 写着「已签字，等着合进目标 / Merge into main branch」。

**但这片早就合过了。** 它的 `merge.completed` 事件写明：

```
target: version/v7
mode: merged
mergeCommit: 75ea719f
```

而 `75ea719f` **是 `main` 的祖先**。zelto 自己的 CLI dry-run 也这么说：

```
noopSlices: ["r2r5r6r7-plan-status-flip"]
ℹ️ r2r5r6r7-plan-status-flip: 无 slice 分支，但产物已在 main — 走空操作合并
```

**同一件事，CLI 说是「空操作合并」（= 已经在 main 上了），
驾驶舱说是「等着合进目标」。** 两边对不上。

**对照组**：`r3r4-plan-status-flip`（登记在版本计划里的同一批 housekeeping 片）
判得**完全正确**，不出现在待办里。差别在**归属解析**。

### 事件流的完整证据（复核于 2026-12-08）

NimRTC 仓里 13 片有 `merge.completed` 事件。逐条列出
「事件记的 target」vs「算出的 eventLabel」：

| 切片 | 事件记的 target | 归属解析算出的 label | 是否相等 | mergeCommit 是 `main` 祖先？ |
|---|---|---|---|---|
| r1-redundancy-seam | `version/v7` | `version/v7` | ✅ | ✅ |
| r2-fec-ulpfec-flexfec | `version/v7` | `version/v7` | ✅ | ✅ |
| r2r5r6r7-plan-status-flip | `version/v7` | **`main`** | ❌ **不等** | ✅ |
| r3-layering-model | `version/v7` | `version/v7` | ✅ | ✅ |
| r3r4-plan-status-flip | `version/v7` | `version/v7` | ✅ | ✅ |
| r4-simulcast-negotiation | `version/v7` | `version/v7` | ✅ | ✅ |
| r5-ladder-split | `version/v7` | `version/v7` | ✅ | ✅ |
| r6-svc-receive-vp9 | `version/v7` | `version/v7` | ✅ | ✅ |
| r7-loss-measurement | `version/v7` | `version/v7` | ✅ | ✅ |
| v1-bwe-loss-window | `version/v9` | `version/v9` | ✅ | ❌（v9 尚未 ship） |
| v2-svt-av1-roundtrip | `version/v8` | `version/v8` | ✅ | ✅ |
| v3-dav1d-default-posture | `version/v8` | `version/v8` | ✅ | ✅ |
| v4-production-readiness | `version/v8` | `version/v8` | ✅ | ✅ |

**只有 `r2r5r6r7-plan-status-flip` 一片「不相等」** —— 因为它**没被登记进
任何版本计划**，归属解析落到第 4 级兜底「合入主干」。

**注意 `v1-bwe-loss-window`**：它是本次新合的片，`version/v9` 状态是
`integrated`（**不是** `delivered`），所以归属解析仍算出 `version/v9`，
与事件记的 target **相等** → 不触发本缺陷。

**这一条很重要**：它说明本缺陷的触发条件是
「**版本已 delivered**（落点变成主干）+ **切片没登记进版本计划**
（归属解析落到第 4 级）」。**两个条件同时满足**才会中招。

## 根因

### 归属解析落到「合入主干」兜底，`eventLabel` 变成 `main`

`r2r5r6r7-plan-status-flip` **没有被登记进任何版本计划** ——
`versions/plan-1796184654851.json` 的 v7 里有 `r3r4-plan-status-flip`，
**没有** `r2r5r6r7-plan-status-flip`；它的规格文件也没有 `version:` frontmatter。

于是归属解析落到第 4 级兜底「合入主干」
（`src/core/pending/merge-candidates.ts:380`）：

```ts
// 无版本归属 → 落点是主干当前分支。
if (ownership?.kind !== 'version') {
    return {
      branch: null,
      eventLabel: 'main',
      ref: 'HEAD',
      refs: ['HEAD'],
      delivered: false,
    };
}
```

`eventLabel` = `'main'`。

### `alreadyLandedIn` 的 `continue` 跳过了祖先关系兜底

`src/core/pending/merge-candidates.ts:552`：

```ts
const label = effective.eventLabel;      // = 'main'
for (const h of history) {
    // 事件记了落点 → 直接比
    if (h.target !== undefined) {
      if (h.target === label) return true;
      continue;                              // ← 这里
    }

    // 历史事件没记落点 → 用 mergeCommit 的祖先关系验证（git 事实，不猜）
    if (h.mergeCommit) {
      if (isAncestorOfAnyRef(h.mergeCommit, effective.refs, source.repoRoot, reachableCache)) {
        return true;
      }
      ...
```

事件记的是 `target: 'version/v7'`，算出的 `label` 是 `'main'`。
`h.target !== label` → **不 return** → **`continue`**。

而**祖先关系兜底在 `continue` 之后**（`if (h.mergeCommit)` 那段）。
`continue` 直接跳到下一个历史事件 —— **祖先关系验证永远没机会跑**。

于是明明 `75ea719f` 是 `HEAD` 的祖先，却判成「没合过」。

### 事件记的 target 与算出的落点**本来就会不等**

这不是偶然 —— 代码注释自己说了（`merge-candidates.ts:549`）：

> 事件里记的 `target` 是**那次合并**的目标（D-74）：
> 合进 `version/v1` 的切片记 `version/v1`，哪怕后来这一版 ship 进了主干。
> 所以事件比对用 eventLabel，不是落点。

**D-74 的设计意图**是：切片合进 `version/v1` 时事件记 `version/v1`，
后来这一版 ship 进主干了，于是「落点」变成 `main` 而「事件记的 target」
仍是 `version/v1` —— **两者必然不等**。

**而 `continue` 恰好在这个场景下把兜底判据跳过了。**
换句话说：**`continue` 让 D-74 自己的设计场景失去了唯一的兜底。**

### 修法 B（改代码）与「NimRTC 侧记录不全」是**两件事**

必须说清楚，否则容易修错方向：

- **NimRTC 侧的问题**（主因）：这片**没被登记进任何版本计划**。
  归属解析因此落到兜底。这是**使用方的记录缺口**，
  NimRTC 侧已经补上了（`versions/plan-1796184654851.json` 现在有这一片）。
- **Zelto 侧的问题**（本缺陷）：即使归属解析到了 `version/v7`，
  **只要事件记的 target 与算出的 label 不等**，
  祖先关系兜底就永远跑不到。归属解析是**四个兜底级别之一**，
  D-74 明确承认「事件记的 target」与「算出的落点」会不等 ——
  **那这条 `continue` 就是一条死路**。

**一个纯使用方的记录缺口，触发了工具侧的判据漏洞。**
本条报的是后者。

## 影响

| 后果 | 严重度 |
|---|---|
| 驾驶舱制造**假待办**（已合的片显示「等着合」） | 中高 —— 人会去点「合并」 |
| 同一件事，CLI 与驾驶舱**结论相反** | 高 —— 两个出口打架，人不知道信谁 |
| 点下去会走「空操作合并」—— 不会损坏代码，但**白跑一轮** | 低 |
| 触发需要**两个条件同时满足**（版本已 `delivered` **且** 切片未登记进版本计划） | 中 —— 命中面比想象的窄，但**每次命中都是必错** |

**命中面窄不等于低优先级**：这两个条件在**「版本交付完成之后」**的阶段
**必然同时成立**。NimRTC 现在的 v7/v8 都是 `delivered`，
任何**还没被登记进版本计划**的 housekeeping 片都会中招。

**特别值得注意**：这不是「偶发」。**凡是「事件记的 target ≠ 算出的 label」
的切片，全都会中招** —— 而 D-74 说这种情况是**常态**
（「合进 version/v1 的切片记 version/v1，哪怕后来这一版 ship 进了主干」）。

## 复现

```powershell
# 构造：一片切片，它的 merge.completed 事件记了 target: version/v7，
# 而它的归属解析落到「合入主干」（没登记进版本计划）→ eventLabel = 'main'

zelto next --json
#    → 把 r2r5r6r7-plan-status-flip 列成待合并

zelto next --dry-run
#    → noopSlices: ["r2r5r6r7-plan-status-flip"]
#    → "无 slice 分支，但产物已在 main — 走空操作合并"
#    （两个命令对同一片给出相反结论）
```

## 建议修法

### 修法 A（推荐）：`continue` 不该跳过祖先关系兜底

`continue` 的语义应该是「**这条事件记的落点对不上，换下一条**」，
而不是「**这条事件没提供任何可用信息**」。

正确的结构是把**三种判据并列为「或」关系**，而不是让 `continue` 把它们串成「短路」：

```ts
const label = effective.eventLabel;
for (const h of history) {
  // 判据一：事件记的落点与算出的落点一致
  if (h.target !== undefined && h.target === label) return true;

  // 判据二：mergeCommit 是目标 ref 的祖先（git 事实，不猜）
  //   —— 注意：这一条**必须**在「事件记了落点」时也跑。
  //   D-74 明确承认「事件记的 target」与「算出的落点」会不等
  //   （合进 version/v1 的片，后来这版 ship 进了主干），
  //   而祖先关系是**唯一**能跨这个不等成立的判据。
  if (h.mergeCommit) {
    if (isAncestorOfAnyRef(h.mergeCommit, effective.refs, source.repoRoot, reachableCache)) {
      return true;
    }
    // mergeCommit 不在目标上 —— 可能是历史重写/rebase 导致的孤儿 commit。
    // 此时的兜底判据是**产物是否在目标 ref 的树上**（写集核实）。
    if (await artifactsPresentOn(source, sliceId, effective, treeCache, deletedCache)) {
      return true;
    }
  }

  // 又没落点又没 commit → 只剩空操作事件可作证
  if (h.target === undefined && h.mergeCommit === undefined && h.mode === 'noop' && label === 'main') {
    return true;
  }
}
```

**关键改动**：把 `if (h.target !== undefined) { ...; continue; }`
拆成「**一个判据**」，而不是「**一条分支**」。
这样三条判据变成真正的「或」。

**为什么这个改法是安全的**：

- 判据二（祖先关系）是**纯 git 事实**（`merge-base --is-ancestor`），
  不猜、不靠文件名、不靠写集推断 —— 符合 ADR-079「git 事实，不猜」的判据原则；
- 判据二**只会让「已合」判得更准**，不会把「没合」判成「已合」
  —— 祖先关系为真就意味着那个 commit **确实**在目标分支的历史里。

### 修法 B（配套）：三个出口必须给出同一个结论

`zelto next`（CLI）与驾驶舱的 `/api/pending` **走的是不同的路径**
（一个是 `collectMergeCandidates` 的候选，一个是驾驶舱自己的组装），
所以它们能对同一片给出相反结论。

建议：驾驶舱的「待合并」列表**直接用 `collectMergeCandidates` 的结果**，
而不是自己再实现一遍「合没合过」的判定。
**一份判据，两个出口。**

### 修法 C（可选）：判据冲突时不要静默

即使修了 A，仍然可能出现「事件记的 target 不对」的情况
（比如人手改了事件、或 D-74 的降级链走了别的分支）。
建议在这种**判据之间互相矛盾**时，在候选里带一个
`evidenceConflict: true` 标记，UI 上显示「已合并？证据不一致」，
而不是二选一地给一个答案。

## 回归测试建议

1. **祖先兜底不被跳过**（**最关键**）：
   构造「`merge.completed` 事件记 `target: 'version/v1'`，
   而 `eventLabel` 算成 `'main'`，且 `mergeCommit` 是 `HEAD` 的祖先」
   → 断言 `alreadyLandedIn` 返回 **`true`**。
   **这条测试一旦存在，这条缺陷不可能再发生。**
2. **反向测试**：事件的 `mergeCommit` **不是**目标 ref 的祖先
   → 断言仍返回 `false`（兜底不能变成「什么都认」）。
3. **D-74 场景专项**：
   一片合进 `version/v1`（事件记 `version/v1`），
   后来 `version/v1` ship 进主干（`eventLabel` = `'main'`）
   → 断言**不出现**待办候选。
   （这条是本缺陷最直接的形态。）
4. **一致性测试**：断言 `zelto next --json` 的候选集合
   与驾驶舱 `/api/pending` 的候选集合**完全一致**
   （修法 B 的回归）。

## 关联

- D-74（事件记的 target 是「那次合并」的目标，不是落点）
  —— **本缺陷是 D-74 的配套判据的漏洞**
- ADR-079（降级链：事件记的 target → 祖先关系 → …）
  —— 本缺陷让降级链的第 2 级**永远到不了**
- ADR-056（版本 ship 进主干的语义）
- ADR-114（驾驶舱分支证据与计划覆盖）
- ZD-076（产物证据假阴性）—— **同一次驾驶舱核对里发现的另一条**
