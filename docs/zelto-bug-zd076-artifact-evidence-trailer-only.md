# ZD-076 — 产物证据只认 `Refs-Slice:` trailer，把已落地的切片判成「尚未合并」

> 状态：待修复
> 发现时间：2026-12-04（驾驶舱核对时），2026-12-08 复核确认为真缺陷
> 发现场景：nimrtc-zelto，`version/v7` / `version/v8` 全部切片的驾驶舱计划表
> 严重度：中 —— **不影响代码正确性**，但让「产物在不在分支上」这个事实**说谎**
>
> **汇总入口**：[`docs/zelto-defects-index.md`](./zelto-defects-index.md)（中文）
> / [`docs/zelto-defects-index.en.md`](./zelto-defects-index.en.md)（English）

## 现象

驾驶舱的版本计划表里，`version/v7` 和 `version/v8` 的**几乎所有**切片
都显示红色的「⚠ 仅在盘上 / 尚未合并」，并且被归入「两边都查不到」那一列。

**但这些切片的产物全部已经在分支上、且已经是 `main` 的祖先。**

逐条核对（2026-12-04，NimRTC 仓 `version/v7` / `version/v8`）：

| 切片 | 提交 | 在 `version/v7`/`v8`？ | 是 `main` 祖先？ | `Refs-Slice:` trailer |
|---|---|---|---|---|
| R5 `r5-ladder-split` | `3b9c242e` | ✅ | ✅ | **无** |
| R6 `r6-svc-receive-vp9` | `3e8ef3b8` | ✅ | ✅ | **无** |
| R7 `r7-loss-measurement` | `5304c412` | ✅ | ✅ | **无** |
| V2 `v2-svt-av1-roundtrip` | `42fd1a2e` | ✅ | ✅ | **无** |
| V3 `v3-dav1d-default-posture` | `4698b1c0` | ✅ | ✅ | **无** |
| V5 `v1-4x-parallel-enablement` | `19a2b2f7` | ❌（ADR-148 刻意） | ✅ | **无** |

（2026-12-08 复核：`git branch --contains` 确认这六条提交**全部**在 `main` 上，
其中五条同时在 `version/v7` / `version/v8` 上；V5 按 ADR-148 的刻意形态
不在版本分支上 —— 它那一行属于**另一种**事实，不是本缺陷。）

**六片全部是假阴性。** 它们的验收套件全过（7/7、10/10），
产物全在分支上，人工逐条核对无误。

## 根因

### 产物证据只扫 trailer，而 trailer 在**提交那一刻**就可能已经丢了

`src/core/project/artifact-evidence.ts` 的四处探针全部是同一个形态：

```ts
['log', branch, '--format=%H%x00%s%x00%(trailers:key=Refs-Slice,valueonly)'],
```

`artifact-evidence.ts` **没有** `slice approved` 标题的兜底。
我核对过整个文件 —— `src/core/project/artifact-evidence.ts` 里**一处**
`slice approved` 都没有。

### 但 Zelto 自己**已经知道** trailer 会丢，且**已经有**兜底判据

`src/core/sched/audit.ts`（写集审计）用的是**两个判据**：

```ts
export function declaredSliceIds(message: string): string[] {
  const ids: string[] = [];
  const text = message ?? '';

  // 1. trailer：`Refs-Slice:` / `Refs-Slices:`
  const trailerPattern = /^Refs-Slices?:\s*(.+)$/gim;
  for (;;) {
    const match = trailerPattern.exec(text);
    if (match === null) break;
    for (const part of match[1].split(/[,;\s]+/)) {
      const id = part.trim();
      if (id) ids.push(id);
    }
  }

  // 2. 标题约定
  const subject = text.split('\n', 1)[0].trim();
  const feat = /^feat\(([^)]+)\): slice approved$/.exec(subject);
  if (feat) ids.push(feat[1].trim());
  const merge = /^Merge slice (.+)$/.exec(subject);
  ...
}
```

`audit.ts:511-514` 把原因写得很清楚：

> trailer 是精确声明，但它**会丢** —— Windows 上 `execSync` → cmd.exe
> 命令里的换行被当成命令分隔符，`git commit -m "a\n\nb"` 实际只拿
> 第一行，trailer 被静默吞掉（实测 nimrtc-zelto：全部切片提交都没了 trailer）
>
> - 标题 `feat(<id>): slice approved` —— zelto 自己的提交约定，
>   **标题不会丢**（cmd.exe 只吞第一行，标题是第一行）

**D-69（`491b6b6`，2026-11-18）修了 `merge-runner.ts` 的提交路径** ——
把 `execSync` 换成 `execFileSync` + 参数数组，trailer 不再丢。
`audit.ts` 的双判据就是那次修复的**配套兜底**。

**但 `artifact-evidence.ts` 没有跟上。**

### 这就是缺陷的形状：同一件事的判据，在两个模块里各有一份

| 事实 | 副本 A | 副本 B | 漂移方向 |
|---|---|---|---|
| 「这个提交属于哪一片」 | `core/sched/audit.ts` 的 `declaredSliceIds` —— **trailer 或标题** | `core/project/artifact-evidence.ts` 的四处探针 —— **只有 trailer** | A 放行 / B 否定 |

这与 [`zelto-defects-index.md`](./zelto-defects-index.md) §3.1 归纳的
「同一事实的两份副本」是**同一个根因家族**，只是这次的副本在
**证据层**而不是准入层。

`declaredSliceIds` 已经是一个**导出的、可复用的**纯函数
（`export function declaredSliceIds`），而且它**不碰 git**、不落状态、
只解析字符串 —— 完全可以被 `artifact-evidence.ts` 直接调用。

## 为什么这六片的 trailer 真的丢了

逐条看这六条提交的**正文**（不是只看 trailer）：

```
$ git log -1 --format="%B" 3b9c242e     # R5
feat(r5-ladder-split): slice approved

Split each video stream's bandwidth share among its encodings by weight
using the existing largest-remainder rule (allocate_bandwidth — one rule,
not two). Ladder rungs move high→low as bandwidth tightens, ...
Also fix a fresh-worktree engine-test bootstrap: ...
Full gate: build green (0 errors), ctest 100% passed (2845 tests),
acceptance 10/10.

Signed-off-by: Runshine <runshine@users.noreply.github.com>
Co-Authored-By: Claude Sonnet 4.6 <noreply@anthropic.com>
```

```
$ git log -1 --format="%B" 4698b1c0     # V3
feat(v3-dav1d-default-posture): slice approved
```

```
$ git log -1 --format="%B" 42fd1a2e     # V2
v2: drop TODO marker word from acceptance criterion
```

（V2 的切片提交本身是 `7d910b7c`「v2: SVT-AV1 -> dav1d round trip + …」，
`42fd1a2e` 是其后的一个收尾提交；`7d910b7c` 是 `42fd1a2e` 的祖先。
**两条都没有 trailer**，所以 V2 落在同一组里。）

**三种形态，都不是 `merge-runner.ts` 产生的**：

1. **R5 / R6 / R7** —— 标题是 `feat(<id>): slice approved`（zelto 的约定），
   但**正文是人写的详细说明**，不是 `Auto-commit from zelto run`。
   这说明提交是**人（或 agent 手动）**在 worktree 里做的，
   走的不是 `commitWorktreeChanges()` 那条自动提交路径 ——
   所以 `merge-runner.ts` 的 D-69 修复**管不到它**。
2. **V3** —— 标题对，但**正文是空的**。
3. **V2** —— 标题**不是** `feat(<id>): slice approved` 形态
   （是 `v2: drop TODO marker word from acceptance criterion`），正文也空。

### 把 13 片全部归类，问题就一目了然了

按 `merge.completed` 事件的 `mergeCommit` 反查提交本身，
**13 片恰好分成三组**（复核于 2026-12-08）：

| 组 | 特征 | 片 | 产物证据认得吗 |
|---|---|---|---|
| **A** | zelto 自动提交：**有** `Auto-commit from zelto run` **且有** trailer | r1 / r3 / r3r4 / r4 / v4（5 片） | ✅ 认得 |
| **B** | **无** trailer，且提交是**单父**（快进合并） | r2r5r6r7 / r5 / r6 / r7 / v2 / v3（6 片） | ❌ **不认得** |
| **C** | 其它（真合并提交，`parents=2`） | r2-fec（`49408a9d`） | ✅ 认得（合并提交自带 trailer） |

**B 组正好是「产物证据认不得」的那 6 片。**
这不是巧合 —— B 组的成因是**同一条**：`merge.completed` 事件的
`mergeCommit` **就是切片提交本身**（快进合并没有额外的合并提交），
而这条提交**既没有 trailer、也不带 `Auto-commit from zelto run` 标记**。

**所以 trailer 丢掉的机制只有一个**：提交不是 zelto 的自动提交路径产出的。
D-69 修了「自动提交路径」，**管不到「人/agent 手动提交」那条路** ——
而 ADR-126 把 trailer 当成了**唯一**的产物证据来源。

**附带一条对 ZD-077 的重要交叉验证**：B 组这 6 片的 `mergeCommit`
**全部是 `main` 的祖先**（实测 6/6），所以 ZD-077 修法 A 的
**祖先关系兜底对这 6 片同样有效** —— 也就是说 ZD-077 和 ZD-076
**修的是同一批切片上的两个不同侧面**，不是两批。

**关键对比**：同一批里，走过 `merge-runner.ts` 的提交**都有 trailer**：

```
$ git log -1 --format="%B" 1b60cb85
feat(v1-bwe-loss-window): slice approved

Auto-commit from zelto run

Refs-Slice: v1-bwe-loss-window
```

```
$ git log -1 --format="%B" 6da96cde
feat(r3r4-plan-status-flip): slice approved

Auto-commit from zelto run

Refs-Slice: r3r4-plan-status-flip
```

**所以 D-69 修的是「zelto 自动提交的那条路径」，而这六片走的是
「人/agent 手动提交」的那条路径 —— 那条路径从来没有被规定要写 trailer。**

这就让 ZD-076 的性质变了：

> **它不只是「`artifact-evidence.ts` 漏了一个兜底判据」。
> 它是「`AGENTS.md` 规定的提交约定，在人手动提交时没有强制力」，
> 而证据层把「约定没被遵守」直接读成「产物不存在」。**

## 影响

| 后果 | 严重度 |
|---|---|
| 计划表整列红字，**6/6 假阴性** | 高 —— 界面在说谎 |
| 「两边都查不到」被当成「这版没做」 | 高 —— 人会重做已经做完的活 |
| 与实际进展严重脱节，**驾驶舱不可信** | 高 —— 不可信的仪表比没有仪表更糟 |
| 产物证据与写集审计**对不上**（审计说「是本片的」，证据说「不是」） | 中 |

**好消息**：这**不影响代码正确性**，也不影响门禁、签字、合并。
产物在分支上就在分支上，验收过就过。这纯粹是**呈现层的假阴性**。

**坏消息**：它把一个「**已经交付**」的版本显示成「没做」，
而这个信号会驱动人去**重做**。这是真金白银的浪费风险。

## 复现

```powershell
# 在一个产物已合并、但提交没有 Refs-Slice trailer 的仓库里：

# 1) 确认产物在分支上
git log --format="%h %s" --grep="slice approved" --fixed-strings
git branch --contains <commit>

# 2) 问 zelto 的产物证据
node D:\MyOpen\Zelto\dist\cli\index.js ... # 或驾驶舱 /api/plan-coverage
#    → artifactOnBranch: false
#    → 界面显示「仅在盘上 / 尚未合并」

# 3) 同样问写集审计（同一份提交）
#    → 审计认得它（标题兜底生效）
#    → 两边对不上
```

## 建议修法

### 修法 A（推荐，最小改动）：`artifact-evidence.ts` 复用已有的双判据

四处探针的 `%(trailers:...)` 改成「标题 + trailer」两个来源，
直接复用 `core/sched/audit.ts` 里**已经导出**的 `declaredSliceIds`：

```ts
import { declaredSliceIds } from '../sched/audit.js';

// 原来：
// ['log', branch, '--format=%H%x00%s%x00%(trailers:key=Refs-Slice,valueonly)']
// 改成（把完整提交信息带回来）：
['log', branch, '--format=%H%x00%B']
```

然后解析时：

```ts
const ids = declaredSliceIds(body);   // trailer 或标题，两个都认
```

`declaredSliceIds` 已经是**纯函数、无 git 依赖、不落状态**，
符合 `core/` 的 C1/C2/C3 约束。**这是把副本收敛成一份**，而不是加第二份判据 ——
正是 [`zelto-defects-index.md`](./zelto-defects-index.md) §3.1 建议的方向。

**注意格式串**：原来用 `%(trailers:key=Refs-Slice,valueonly)` 只取 trailer 值，
改成 `%B` 会带**整个提交信息**（含正文）。这会让 `git log` 的输出变大 ——
但 `parseTrailerLog` 的注释说这个 `git log` 是**一次全量**调用
（实测 nimrtc-v14 一次 30~200ms，25 片注册进来只跑一次 `git log`），
量级不变。

**配套**：`parseTrailerLog` 要改名为 `parseSliceCommits`（它解析的不再只是 trailer）。

### 修法 B（配套）：把「提交约定」变成**强制**而不是**约定**

ZD-076 的深层原因是：**`Refs-Slice:` trailer 是 `AGENTS.md` 里的「约定」，
而证据层把它当成了「事实」。**

两个方向：

- **B1**：zelto 的合并/提交路径**保证** trailer 一定在
  （包括「人手动提交」的场景 —— 但 zelto 管不到人手动提交）；
- **B2**：**约定没被遵守时，证据层应该说得出来**，
  而不是静默地把这一片判成「没有产物」。

B2 的具体形态：探针在「分支上找到了一条**看起来像**本片的提交
（标题形态对）但**没有** trailer」时，应该报
`artifactOnBranch: true` + 一个**说明字段**（比如
`evidenceSource: 'subject'`），而不是简单地 `false`。

这样前端就能区分三件事：

- 「分支上有一条带 trailer 的提交」→ 强证据
- 「分支上有一条只有标题约定的提交」→ 弱证据（**要显示出来**）
- 「分支上什么都没有」→ 真的没有

**现在的问题是第二和第三被压成了同一个 `false`。**

### 修法 C（不建议作为主修法，但值得记录）

**祖先关系兜底**：如果某片的产物提交是 `main` 的祖先、而 `version/vN`
分支从 `main` 拉出，那它**按定义**在 `version/vN` 的历史里。

但这条**不能**作为主修法，原因是 ADR-126 §「被否决的替代方案」已经明确
否决了「按文件路径推断产物」—— 而祖先关系推断在栈式版本里会产生
**跨版本归属错位**（v3 的分支是 v2 的后代，于是 v2 的所有片在 v3 上
都「在」，ADR-126 §五正是为此才把 `artifactOnAncestor` 拆成独立一列）。

**修法 A 已经足够**，且它**不动 ADR-126 的任何决策**，只是补上
Zelto 自己已经在别处承认的兜底判据。

## 回归测试建议

1. **双判据一致性测试**（**最关键**）：
   造一条只有 `feat(<id>): slice approved` 标题、**没有** trailer 的提交，
   分别喂给写集审计与产物证据，断言**两边都认**它。
   **这条测试一旦存在，这条缺陷不可能再发生** ——
   它正是「同一事实的两份副本」的通用防漂移测试。
2. **产物证据的标题兜底测试**：断言
   `artifactOnBranch === true`（而不是 `false`）当
   分支上存在一条标题形态匹配的提交。
3. **反向测试**：一条**既无** trailer **又无**标题匹配的提交
   → 断言 `artifactOnBranch === false`（兜底不能变成「什么都认」）。
4. **`Refs-Slices:` 复数形态测试**：squash 合并的提交
   （`Refs-Slices: a, b`）→ 断言两个 id 都被认出来。
5. **输出体积回归**：断言改用 `%B` 之后，
   `git log` 的调用次数**没有增加**（仍然是一次全量调用）。

## 关联

- ADR-126（产物证据不跟状态文件，用 git 事实）—— 本缺陷**不动**它的任何决策
- ADR-114（驾驶舱分支证据与计划覆盖）
- ADR-081（`null` ≠ `false` 的三态口径）—— 修法 B2 与它同向
- D-69（`491b6b6`，`execSync` 吞掉 trailer）—— 本缺陷是它的**下游**
- [`zelto-defects-index.md`](./zelto-defects-index.md) §3.1
  （「同一事实的两份副本」共性）—— 本缺陷是该共性的第 5 个实例
