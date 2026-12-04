# ZD-069 — 切片写集可以指向 zelto 的硬保护域，而准入层不拦它

**状态**：报告给 Zelto 会话（等修）
**发现时间**：2026-12-03（Track R wave 5，R7 切片）
**严重度**：中（会浪费一次 agent 轮次 + 一次人工往返；不损坏产物）
**类别**：准入层与运行时守卫不一致 / 保护域与项目策略冲突

> **汇总入口**：[`docs/zelto-defects-index.md`](./zelto-defects-index.md)（中文）
> / [`docs/zelto-defects-index.en.md`](./zelto-defects-index.en.md)（English）——
> 四条缺陷的索引、横向汇总与优先级建议。

---

## 一句话

`zelto check`（门禁①，准入层）**允许**把 `scripts/**` 写进切片写集，
但运行时 hook（policy engine）会**逐条 deny** —— 因为 `scripts/**` 是
zelto 内核硬编码的保护域。

结果是：切片能冻结、能启动 agent，agent 却在第一次写文件时被拒，
只能把问题抛回来问人。**准入层本该拦住的那一刀，拦在了 agent 跑完之后。**

---

## 复现

```powershell
# 1. 写一个写集指向 scripts/ 的切片
zelto create r-demo --title "demo" --writes "scripts/measure.py,docs/out.md"

# 2. 门禁① —— 通过！
zelto check r-demo
#   （无阻断项）

# 3. 冻结 —— 通过！
zelto freeze r-demo

# 4. 启动 agent —— agent 第一次 Write 就被拒
zelto run r-demo --agent claude --yes
```

agent 侧看到的是：

```
permission_denials: [
  { tool_name: "Write",
    tool_input: { file_path: ".../scripts/measure.py" } },
  { tool_name: "Bash",
    tool_input: { command: "mkdir -p tests/acceptance/..." } }
]
```

---

## 根因

**两层保护域的语义不一致。**

### 1. 内核的硬保护域（C5 / C8）

`src/core/policy/engine.ts`：

```ts
export const PROTECTED_PATTERNS: readonly string[] = [
  'policy/**',
  '.zelto/**',
  'AGENTS.md',
  '.cursor/rules/**',
  'zelto-hook',
  'zelto-hook.exe',
  '.github/workflows/**',
  'scripts/**',        // ← 这里
  'package.json',
  'pnpm-lock.yaml',
  'package-lock.json',
  'yarn.lock',
];
```

注释写得很清楚：

> 保护域（C5 / C8）：硬编码，**不可被任何策略规则覆盖**。
> 变更保护域等于变更不变量，必须走 ADR。

### 2. 准入层**有**这个知识，但没有拦

`src/core/spec/write-set.ts` 里有现成的判定：

```ts
export function writeSetHitsProtectedDomain(pattern: string): boolean {
    const normalized = toPosix(pattern);
    const prefix = literalPrefix(normalized);
    if (prefix && PROTECTED_PATTERNS.some((p) => matchPath(p, prefix) || ...)) {
        return true;          // ← 判定是对的
    }
    ...
}
```

而且该文件顶部的注释明说：

> **写集本身有问题** → 阻断：写集要写进保护域（policy/**、.zelto/**、
> AGENTS.md、.cursor/rules/**）、或者路径逃出项目根。这是**运行前**
> 就能确定、且一定会出事的问题 —— **拦住它才是门禁①的价值**。

**但这条阻断没有生效。** `writeSetHitsProtectedDomain()` 只覆盖了
`policy/**`、`.zelto/**`、`AGENTS.md`、`.cursor/rules/**` 四条
—— 那段注释是**手写的枚举**，而不是从 `PROTECTED_PATTERNS` 派生的。
内核后来往 `PROTECTED_PATTERNS` 里加了 `scripts/**`（还有
`.github/workflows/**`、`package.json`、各种 lock 文件），
**准入层的注释没跟着更新，判断逻辑也没跟着派生。**

结果是两处漂移：

| 层 | `scripts/**` 的判定 |
|---|---|
| 准入层 `check`/`freeze` | **放行**（只看那四条老枚举） |
| 运行时 hook | **拒绝**（读 `PROTECTED_PATTERNS` 全集） |

### 3. 项目策略与内核保护域的冲突没有提示

NimRTC 的 `policy/policy.yaml` 里**明确允许**写 `scripts/**`：

```yaml
- id: allow-write-6
  match:
    path: "scripts/**"
    operation: "write"
  action: allow
  reason: "Source directory — agents may write"
```

这条规则**永远不会生效** —— 内核的保护域优先级更高。
但没有任何地方告诉项目：「你这条规则是死的」。
项目作者看到 `allow-write-6` 会合理地以为 `scripts/` 可写。

---

## 证据（R7 的实际经过）

R7（Track R wave 5，测量片）的规格要求两个 Python 脚本落在
`scripts/`。agent 第一次 `Write` 就被拒：

```
policy.decision (hook)
  decision: "deny"
  ruleId: "writes:r7-loss-measurement"
  reason: "写入目标 \"tests/acceptance/v1-4x-r7-measurement\" 不在切片
           \"r7-loss-measurement\" 的写集内（允许：…,
           tests/acceptance/v1-4x-r7-measurement/**）"
```

agent 随后抛了一个 blocker 提问：

> 写集与规格点名 `scripts/measure_loss_layers.py` 与
> `scripts/test_measure_loss_layers.py`，但 zelto 硬保护 `scripts/**`
> （hook 在写集检查之前就拒绝写入）——如何处理？

**注意这里还有第二个 bug**（见下）。

---

## 附带发现：裸目录名 vs 带 `**` 的模式

agent 的 `mkdir -p tests/acceptance/v1-4x-r7-measurement` 被拒了，
理由是：

> 写入目标 "tests/acceptance/v1-4x-r7-measurement" 不在写集内
> （允许：… **tests/acceptance/v1-4x-r7-measurement/\*\*）

写集里有 `tests/acceptance/v1-4x-r7-measurement/**`，
但 agent 写的是**裸目录名**（没有结尾的 `/**`，也没有具体文件名）。

`isInWriteSet()` 显然**不做**目录级包含判定：
`**` 只匹配**目录下的条目**，不匹配目录本身。

这与 `resolveAcceptance()` 的行为**不一致** —— 验收那边
`existsSync(sourceAbs) && statSync(sourceAbs).isDirectory()`
会把裸目录当作合法的验收目标（只要里面有测试文件）。

于是同一个路径，在**验收解析**里是「目录」语义，在**写集判定**里
是「不匹配」。agent 因此还得再问一次「这个目录怎么建」。

---

## 建议的修法

### 修法 A（推荐）：准入层从 `PROTECTED_PATTERNS` **派生**，而不是抄一份

`write-set.ts` 已经 `import { PROTECTED_PATTERNS }` 了 ——
把那段手写枚举换成直接调用 `writeSetHitsProtectedDomain()`，
或至少让它对 `PROTECTED_PATTERNS` 全集判定。

这样内核加一条保护域，准入层自动跟上，**漂移不可能发生**。
注释里那份「四条的枚举」应该改成指向 `PROTECTED_PATTERNS`
的引用（注释说「唯一真源在 engine.ts」，
代码却在维护第二份 —— 这就是漂移的根源）。

### 修法 B：写集**指向**保护域时，报「不可改」而不是「不在写集内」

R7 里 agent 看到的第一条 deny 理由是
「不在写集内」，但 `scripts/measure_loss_layers.py` **明明在写集里**。
真实原因是「你在写集里，但这个路径是保护域，写集对它无效」。

这两件事必须分开说清楚：前者是「你写错了路径」，
后者是「**这块地方你根本不能改**」——
后者是**永久性**的拒绝，值得人立刻知道并换方案。

### 修法 C：裸目录名按目录语义判定

`isInWriteSet('tests/acceptance/v1-4x-r7-measurement', [... 'tests/acceptance/v1-4x-r7-measurement/**'])`
应当为 **true** —— 目录本身落在 `目录/**` 的覆盖范围内。
与 `resolveAcceptance()` 的目录语义对齐。

### 修法 D：项目策略与内核保护域的冲突要**可见**

`policy.yaml` 里一条**永远不会生效**的 allow 规则，
比没有这条规则更糟 —— 它让项目作者以为 `scripts/` 可写。

建议：当 `policy.yaml` 的某条 allow 规则与
`PROTECTED_PATTERNS` 冲突时，**报告层**给出警告
（「allow-write-6 被内核保护域 `scripts/**` 覆盖，永不生效」）。
这不改变行为，只是把「静默失效」变成「明确告知」。

---

## 当前的绕法（本项目已采用）

把脚本从 `scripts/` 移到 `tools/`：

- `tools/` **不在** `PROTECTED_PATTERNS` 里；
- NimRTC 的 `policy.yaml` 有 `allow-write-9` 放行 `tools/**`；
- `tools/` 已经是本项目的脚本目录
  （`tools/check_v14x_plan_status.py` 就住在那里，
  而 R7 的自检纪律参照正是那个脚本 —— 放一起反而更自洽）。

代价：脚本不在 `scripts/` 了，与仓库里其他脚本的惯例不一致。
但这个不一致**换来一次能跑完的切片**，划算。

---

## 与 ZD-066 的关系

ZD-066 是「写集里的路径被**静默丢弃**」。
ZD-069 是「写集里的路径**被硬拒**」。

两者都是**准入层与运行时不一致**的家族成员，但方向相反：

- ZD-066：准入层**以为**收下了，运行时**没收到** → 产物少东西；
- ZD-069：准入层**放行**了，运行时**拒收** → 产物没有，但 agent 知道要问人。

ZD-069 比 ZD-066 **友好**（agent 抛了 blocker 而不是默默做一半），
但同样浪费了一个 agent 轮次 + 一次人工往返。

**共同教训**：准入层（`check`/`freeze`）与运行时守卫（hook）
必须**从同一个真源派生**。任何一处「抄一份」的清单，
都会在某次内核扩展时静默漂移。
