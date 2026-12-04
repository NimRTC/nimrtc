# ZD-067 — 门禁通过但切片状态没转 `completed`（`running` 态吞掉 `GATE_PASS`）

> 状态：待修复
> 发现时间：2026-12-02
> 发现场景：nimrtc-zelto，Track R Wave 1 的 R3 切片（`r3-layering-model`）
> 严重度：中 —— 不影响代码正确性，但会让「门禁通过」这件事在追溯链里对不上
>
> **汇总入口**：[`docs/zelto-defects-index.md`](./zelto-defects-index.md)（中文）
> / [`docs/zelto-defects-index.en.md`](./zelto-defects-index.en.md)（English）——
> 四条缺陷的索引、横向汇总与优先级建议。

## 现象

R3 切片的 agent 进程中途死了（`liveness: dead`，切片状态仍停在 `running`）。
代码其实**全部写完并通过了**（我手工验证：build 绿、2778 个 ctest 全绿、
6 条验收标准全过）。但 `zelto gate` 跑完之后，切片状态**没有**变成
`completed`，而是原地不动。

```
zelto gate r3-layering-model --retry 1 --full
  ✔ build (48458ms, exit 0)
  ✔ test  (575096ms, exit 0)
  ✔ Acceptance: passed tests/acceptance/v1-4x-r3-layering
  Result:   ✔ Gate passed (627125ms)
  State:    ✔ Slice transitioned to "completed"      <-- 说了 transitioned
```

然而紧接着查状态：

```
$ zelto slice r3-layering-model --json | grep '"state"'
    "state": "running",                              <-- 其实是 running
```

`zelto sign` 自己也发现了这个矛盾：

```
⚠️  切片状态仍是 running — 签字已记录，但状态没跟着变
    这两件事在追溯链里对不上。
```

事件流里留下了 `sign.state_mismatch` 事件，期望态写得很清楚：
`"expected": "frozen or completed"`。

## 根因

`src/core/lifecycle/gate.ts` → `applyGatePass()`：

```ts
try {
  await store.transit(sliceId, 'GATE_PASS', actor);
  await events.append(sliceId, 'slice.state.changed', actor, { ... });
} catch {
  // 状态被别处改过 —— 不强改，门禁结果照样算过。
  // 「门禁过了但状态没转」是真实存在的状态（并发），
  // 把它说出来比硬转要诚实。
  return null;
}
```

`GATE_PASS` 迁移只接受 `frozen` 作为前态（以及别的合法前态）。
切片卡在 `running` 时，`store.transit` 抛异常，异常被上面的 `catch`
**吞掉**，`applyGatePass` 返回 `null`。

于是：

- `facts.state` / `facts.signRequestId` 从未被写入 `gate.result` 事件
  （实测 `gate.result` 里确实没有 `state` 字段）；
- CLI 却仍然打印 `Slice transitioned to "completed"` ——
  因为那句提示是**无条件打印**的，不看 `applyGatePass` 的返回值；
- 签字请求却**照发**（`applyGatePass` 里 `store.transit` 失败后仍继续走
  `SignManager` 那段），于是 `sign.state_mismatch` 事件出现。

一句话：**状态转换失败被静默吞掉，但成功话术照说**，两边对不上。

### 为什么 `running` 态会残留

agent 进程在 `running` 态中途死亡（OOM / 被外部 kill / 终端关掉）。
`src/core/activity/watchdog.ts` 的看门狗只恢复**带停机分类**的 stuck 切片
（`stall.class !== null`）。R3 这片在 agent 挂掉时**没有停机分类**，
于是它落进 `src/core/stall/reap.ts` 的「空壳」（orphan shell）分类：
状态是 `running`、没有停机分类、现场证据显示没人管。

判据本身没错，但看门狗和 reap **各管一半**：

- 看门狗（`watchdog.ts`）：`stall.class !== null` → 自动恢复 `running → frozen`
- reap（`reap.ts`）：`stall.class === null` → **只列出来，不自动改状态**，
  必须人显式跑 `zelto stall --reap`

也就是说「agent 挂了但没有停机分类」这一类，**只有人能救**，没有任何自动路径。
只要人没及时注意到 `zelto status` 里挂着的 `running`，这片就永久卡住，
而且**门禁再也跑不了**（`gate` 要求 `frozen`），也**合并不了**。

## 复现

```powershell
# 1) 起一个切片，跑 agent
zelto freeze my-slice
zelto run my-slice --agent claude --yes

# 2) agent 跑到一半，把它的进程杀掉（模拟 OOM / kill）
Stop-Process -Id <agent_pid> -Force

# 3) 这时切片状态是 running、stall.class 为 null —— 现场没人管
zelto status --json          # liveness: dead

# 4) 门禁其实能跑（加 --retry 绕过状态检查），而且会过
zelto gate my-slice --retry 1 --full
#    → Result: ✔ Gate passed
#    → State:  ✔ Slice transitioned to "completed"   <-- 谎报

# 5) 但状态根本没变
zelto slice my-slice --json   # "state": "running"

# 6) 签字时才发现矛盾
zelto sign my-slice --approve  # ⚠️ 状态仍是 running
```

## 建议修法

### 修法 A（推荐）：`applyGatePass` 失败时不要谎报

`gate.ts` 里那句无条件打印的「transitioned to completed」应该以
`applyGatePass` 的返回值为准：

```ts
const post = await applyGatePass(ctx, sliceId);
if (post) {
  facts.state = post.state;
  facts.signRequestId = post.signRequestId;
}
```

`post === null` 时应该：

1. **不要**打印「transitioned to completed」；
2. 在 `facts` 里带上 `stateTransition: 'failed'` 与 `stateFrom`，
   让 `gate.result` 事件如实记录；
3. **不要**在状态没转的情况下发签字请求 ——
   现在签字请求照发，才导致 `sign.state_mismatch`。
   更好的做法是：状态没转 → 门禁视为「未完成」，
   直接提示人先 `zelto stall --reap` 把状态清回 `frozen`，再重跑门禁。

### 修法 B：让 `GATE_PASS` 接受 `running` 作为前态

如果语义上认为「agent 死了但代码写完了的切片，门禁通过就应该能收口」，
那就在 `store.transit` 的状态机里给 `GATE_PASS` 加上 `running → completed`。
但要小心：这会允许**在 agent 还在跑**的时候把切片标成 completed。
更安全的做法是前态限定为 `running` **且** `liveness ∈ {dead, stale}`
（也就是「确实没人管了」），而不是无条件的 `running`。

### 修法 C（配套）：看门狗覆盖「无停机分类」的空壳

`watchdog.ts` 的自动恢复判据只有 `stall.class !== null`。
把 `reap.ts` 里 `findOrphanShells` 的判据（`stall.class === null` 且
liveness 为 `stale`/`dead`）也纳入看门狗的自动恢复范围，
这样 agent 一挂，状态自动回到 `frozen`，人不用手动 `--reap`。

**注意**：这条要加**自愈次数上限**（看门狗已有 `MAX_AUTO_RECOVERIES = 3`），
否则「反复挂 → 反复恢复」可能把人的预算吃光。

## 复用的绕过办法（本仓库这次的实际做法）

不修 zelto 也能走通，顺序是：

```powershell
# 1) 先把空壳退回 frozen（reap 只改状态，不动 worktree）
zelto stall --reap
#    → ✔ r3-layering-model: running → frozen（原为空壳，无停机分类）

# 2) 再跑门禁 —— 这次 `frozen → completed` 的迁移合法，状态真的转了
zelto gate r3-layering-model --full
#    → Result: ✔ Gate passed
#    → State:  ✔ Slice transitioned to "completed"

# 3) 签字、合入
zelto sign r3-layering-model --approve
zelto merge r3-layering-model
```

`reap` **不碰 worktree、不碰代码**（只写状态与事件），
所以已经写好的代码和已经通过的测试都不会丢。

## 回归测试建议

`tests/` 下加：

1. **状态迁移单元测试** — 构造一片 `state: running` / `stall.class: null`
   的切片，跑 `applyGatePass`：
   - 断言返回值（或事件）里**不出现** `state: 'completed'`；
   - 断言 `gate.result` 事件里带上了失败标记；
   - 断言**没有**生成签字请求（修法 A）。
2. **CLI 输出测试** — 断言门禁失败于状态迁移时，输出里
   **不**含「transitioned to "completed"」字样。
3. **看门狗覆盖测试** — 构造「`running` + 无停机分类 + 进程已死」的切片，
   触发看门狗，断言状态被退回 `frozen`（修法 C）。

## 关联

- ADR-047（死切片不再阻塞别人）
- ADR-052（自动重试预算）
- ADR-053（死切片清理，`zelto stall --reap`）
- ZD-066（`src/core/spec/scope.ts` 多路径 bullet 丢失）—— 同一次 R3 开发里撞到的另一个缺陷
