# ZD-078 — 驾驶舱「退回待重跑」渲染成「续跑」，而这一片根本没停机过

> 状态（2026-12-09 复核）：修复已提交上游 `main`（[`d52bb80`](https://github.com/NimRTC/zelto/commit/d52bb80)）；未发布，功能回归待验证。
> 上游追溯使用 `d52bb80`，取代开发 worktree 提交 `03dfd9a`。
> 已检查提交中的 `actionKind` 派发与 `resumeSlice()` 退回片诊断；本次未运行功能回归。
> npm 最新版本仍为 `0.6.0`（`gitHead = fa5d86bddeee815163f818b701943cb37f7ae636`），不包含该提交。
> 以下现象、根因与修法建议保留为发现时的历史记录，不代表当前上游尚无修改。
> 发现时间：2026-12-08（nimrtc-zelto，`r6-svc-receive-vp9` 切片）
> 发现场景：nimrtc-zelto，`version/v7` 的 `r6-svc-receive-vp9` 切片 —— 驾驶舱「退回」待办
> 严重度：中 —— **不影响代码正确性**，但驾驶舱给出的那条命令**必然走不通**，
> 且与 CLI 对同一片给出的命令**相反**
>
> **汇总入口**：[`docs/zelto-defects-index.md`](./zelto-defects-index.md)（中文）
> / [`docs/zelto-defects-index.en.md`](./zelto-defects-index.en.md)（English）

## 现象

驾驶舱「退回」待办里挂着 `r6-svc-receive-vp9`，按钮是「↻ 续跑」。
点下去得到：

```
❌ 续跑失败：Slice "r6-svc-receive-vp9" is not stalled
```

**而 CLI 对同一片说的是另一件事**：

```
$ zelto next
Next: r6-svc-receive-vp9 (rerun)
  Sent back for rework — rerun with the reviewer notes
  Action: zelto run r6-svc-receive-vp9
```

**同一条待办，两个出口给出两条相反的命令** ——
一条能走通（`zelto run`），一条必然失败（`zelto resume`）。
人不知道该信谁，而**驾驶舱是默认出口**。

复核（2026-12-08，nimrtc-zelto）：

| 出口 | 给出的动作 | 实际结果 |
|---|---|---|
| CLI `zelto next` | `zelto run r6-svc-receive-vp9` | ✅ 准入通过（`admit` → `admitted`），可跑 |
| 驾驶舱「退回」待办 | 「↻ 续跑」→ `POST /api/slices/:id/resume` | ❌ `Slice "r6-svc-receive-vp9" is not stalled` |

## 根因

### 「退回待重跑」这一类待办的正确动作是 `run`，不是 `resume`

`src/core/pending/collect.ts` 造这条待办时**已经写对了动作**：

```ts
facts.rerun.push({
  id: req.sliceId,
  title: slice.title,
  prepare:
    req.status === 'revised'
      ? 'Sent back for rework — rerun with the reviewer notes'
      : 'Returned upstream — update the spec, then freeze and run',
  action:
    req.status === 'revised'
      ? `zelto run ${req.sliceId}`          // ← 这里就是对的
      : `zelto check ${req.sliceId} && zelto freeze ${req.sliceId}`,
  ...
});
```

CLI 侧直接打印 `action` 字段（`src/cli/commands/info-help.ts` 的
`printActions` → `console.log(a.action)`），所以 **CLI 是对的**。

### 驾驶舱把「类别」当成了「动作」，自己另找了一条命令

前端按 `kind` 分支渲染按钮 —— 而 `kind === 'rerun'` 这一支接的是
**停机续跑**那条路：

```js
case 'rerun': {
  // 退回待重跑 —— 续跑（恢复以便重跑）。
  const rrId = it.id;
  return [
    {
      label: '↻ 续跑',
      tone: 'warn',
      hint: '恢复这片以便重跑',
      run: (btn) => {
        doResume(rrId, btn, loc);        // ← 调的是「停机续跑」
      },
    },
  ];
}
```

`doResume` 打的是 `POST /api/slices/:id/resume` —— 那是**停机续跑**的端点。

**但「退回待重跑」和「停机」是两种完全不同的状态**：

| | 停机（stalled） | 退回待重跑（revised） |
|---|---|---|
| 产生方式 | agent 崩了 / 被拉闸 / 预算耗尽 | 人说「要改」，`zelto sign --revise` |
| 记录在哪 | `slice.stall.class !== null` | 签字请求 `status === 'revised'` |
| 切片状态 | `running` → 被退回 `frozen` | `completed` → 被退回 `frozen` |
| 正确的下一步 | `zelto resume`（清停机分类） | `zelto run`（带着评审意见重跑） |
| 端点 | `POST /resume` | `POST /run` |

### `resume` 的判据只有一条，而这一片不满足它

`src/core/sched/engine.ts` 的 `Scheduler.resume()`：

```ts
// `--reset-retry` 独立于停机状态（ADR-052）。
// ...
// 所以：带 `--reset-retry` 时，即使没有停机分类也允许执行；
// 它做的只是把预算清零。
if (slice.stall.class === null && !options.resetRetry) {
  throw new Error(`Slice "${sliceId}" is not stalled`);
}
```

判据是 **`stall.class !== null`** —— 只认停机。
`sign --revise` 走的是签字链，**从不写 `stall.class`**。

实测这一片的状态（`.zelto/slices/r6-svc-receive-vp9.json`）：

```json
"state": "frozen",
"stall": { "class": null, "autoResolved": 0, "gateRetries": 0 }
```

`stall.class` 是 `null` → `resume` 抛错。**不是竞态，不是偶发** ——
只要切片是被 `sign --revise` 退回的，这个按钮就**必然**失败。

### 为什么这个「退回」状态会发生（不是构造出来的边角）

事件流（`.zelto/events/r6-svc-receive-vp9/events.jsonl`）记得很清楚：

```
2026-12-08T07:00:43  sign.revised            (human)
2026-12-08T07:00:43  slice.state.changed     completed → frozen   (SIGN_REVISE)
2026-12-08T07:00:47  slice.state.changed     frozen → draft      (REFREEZE)
2026-12-08T07:00:47  spec.frozen
```

**这是一条被反复走过的正规路径** —— 规格在冻结后被修过（编码损坏修复），
按 `specs/slices/amendments/r6-svc-receive-vp9.amendment.md` §6 记载的
办法重新走了一遍签字链：`sign --revise` → `freeze --refreeze` →
`gate` → `sign --approve`。

**每一次 `sign --revise` 都会造出这个状态**，
而每一次都会在驾驶舱里挂出一个点下去必失败的「↻ 续跑」按钮。
R1 / R2 / R4 / R6 四片都因为 V5（配置键下沉）改判据而需要重签 ——
**四条片会同时中招**。

## 影响

| 后果 | 严重度 |
|---|---|
| 驾驶舱给出**必然失败**的命令（点一下就报错） | 中高 —— 人以为工具坏了 |
| 与 CLI 对同一片给出**相反**的命令 | 高 —— 两个出口打架，人不知道信谁 |
| 人为绕路：明明一条 `zelto run` 能解决的事，要去终端翻文档 | 中 |
| 每一次 `sign --revise` 都会命中 | — —— **不是偶发** |
| 命中面：所有走「退回重跑」路线的片 | 中 —— 命中面窄，但**每次命中都是必错** |

**命中面窄不等于低优先级**：签字链上的「退回重跑」是**正规流程**
（规格在冻结后被修、被退回重跑），不是异常路径。

## 复现

```powershell
# 1) 让一片处于「退回待重跑」：签字被退回
zelto sign r6-svc-receive-vp9 --revise --comment "要改"

# 2) CLI 说 A
zelto next
#    → Action: zelto run r6-svc-receive-vp9        ✅ 能走通

# 3) 驾驶舱说 B —— 点「↻ 续跑」
#    → ❌ 续跑失败：Slice "r6-svc-receive-vp9" is not stalled

# 3') 终端里点同一条也一样
zelto resume r6-svc-receive-vp9
#    → Error: 续跑失败：Slice "r6-svc-receive-vp9" is not stalled
```

**注意第 3 步**：这不是「驾驶舱自己画错了按钮」而已 ——
**这条命令在终端里同样跑不通**。所以人从驾驶舱跳到终端也解不开，
只能去读 `zelto next` 才找到真正的动作。

## 建议修法

### 修法 A（推荐）：前端按 `action` 派发，而不是按 `kind` 猜

「退回待重跑」这一类的正确动作**已经写在事实里了**（`zelto run <id>`）。
前端不该自己另找一条命令。

最小改法：给事实加一个**动作类型**，让前端据它选端点：

```ts
export interface PendingItem {
  ...
  /**
   * 这一类待办的**动作类型** —— 驾驶舱据此选端点。
   *
   * 为什么不让前端从 `kind` 反推：`kind` 是**分类**（给人看的），
   * 而动作有多个（run / resume / gate / sign…）。
   * `rerun` 类的正确动作是 `run`，不是 `resume` ——
   * 两者的区别不在分类里，在**人的决定**里。
   *
   * 种类**只从事实里来** —— 不许从 id 前缀或分类反推
   * （与 ADR-147 的 `draftKind` 同一纪律）。
   */
  actionKind?: 'run' | 'resume' | 'gate' | 'sign' | 'freeze' | 'merge';
}
```

`collect.ts` 造事实时带上 `actionKind: 'run'`，
前端 `case 'rerun'` 改成调 `doRun`（`POST /run`）。

### 修法 B（配套）：`resume` 的错误信息要说清「该用哪条命令」

现在的 `Slice "x" is not stalled` 是一句**否定**，不给出路。
人拿到它只能去翻文档。

建议 core 在判定时**分清两种「不处于停机」**，各给一条能走的命令：

```ts
if (slice.stall.class === null && !options.resetRetry) {
  // 「退回重跑」不是停机 —— 该走的是 run，不是 resume。
  // 给一条走不通的命令是本缺陷的另一半（修法 A 修的是前端派发）。
  const latest = await this.latestSignRequest(sliceId);
  if (latest?.status === 'revised' || latest?.status === 'returned') {
    throw new Error(
      `Slice "${sliceId}" 没有停机，但被退回重跑（签字请求 ${latest.status}）—— ` +
      `该走的是重跑，不是续跑：zelto run ${sliceId}`,
    );
  }
  throw new Error(`Slice "${sliceId}" is not stalled`);
}
```

**为什么这一条不能省**：即使前端修好了（修法 A），
人**仍可能**在终端里敲 `zelto resume`（历史习惯、文档、聊天记录）——
错误信息是最后一道防线。

### 修法 C（可选）：驾驶舱的按钮标签要说清区别

现在「↻ 续跑」这个标签被**两处**语义共用：
「停机片恢复以便重跑」与「退回片重跑」。这两件事对人的意义不同：

- 停机 → 续跑：**恢复**（产物大概率还在，恢复即可重跑）；
- 退回 → 重跑：**改**（带着评审意见做修改）。

建议标签分开（「↻ 续跑」/「▶ 重跑」），并在 `hint` 里点明区别。
**这是呈现层的小事，但它决定人点下去之前有没有预期。**

## 回归测试建议

1. **退回片的按钮走 `run` 端点**（**最关键**）：
   构造一片 `sign.revised` + `state: frozen` + `stall.class: null`，
   渲染驾驶舱「退回」待办 → 断言按钮发的是 `POST /run`，
   **不是** `POST /resume`。
2. **反向测试**：构造 `stall.class !== null` 的片
   → 断言「停机」待办仍然发 `POST /resume`（**修法 A 不能把停机那条路弄坏**）。
3. **错误信息带出路**（修法 B）：
   对「退回重跑」片调 `resume` → 断言错误信息**包含** `zelto run <id>`，
   而不只是 "is not stalled"。
4. **两个出口一致**：断言驾驶舱「退回」待办的 `action`
   与 CLI `zelto next` 给出的 `action` **完全一致**
   （`zelto run <id>`）—— 这一条能防住**任何**形式的分叉，
   不只是当前这一种。

## 关联

- **D-11**（待办的分组与顺序要有一份判据）——
  本缺陷是 D-11 的**分类与动作分离**那一半：
  分类统一了，**动作**没统一。
- **ADR-047**（agent 失败把切片解套）—— `resume` 的适用域（停机）的来源。
- **ADR-052**（自动重试预算）—— `--reset-retry` 与停机状态**正交**，
  说明「resume 能不能做」本来就有多个维度。
- ADR-086（驾驶舱油门与 CLI 同一份编排）—— **本缺陷是这条的反例**：
  `resume` 端点两侧都在用，但**该用哪个端点**判据没共享。
- ZD-067（门禁谎报状态转换）—— 同族：
  **「门禁过了」与「状态转了」是两件事**，别只报一个。
- ZD-075 / ZD-076 / ZD-077 —— 同一次驾驶舱核对里的其他缺陷。
