# zelto 缺陷报告 —— ZD-066 规格「范围」章节多路径条目被静默截断

> **报告人**：NimRTC 1.4.x / Track R R1 开发（zelto 驱动）
> **日期**：2026-12-02
> **缺陷仓库**：`D:\MyOpen\Zelto`（分支 `main`，HEAD `048c72a`）
> **缺陷位置**：`src/core/spec/scope.ts` → `parseScopePathsWithDrops()`
> **发现场景**：NimRTC 切片 `r1-redundancy-seam` 的 `--refreeze` 反复被「规格提到 X，但它不在写集里」拦下
> **性质**：**工具缺陷（静默缩小授权边界）**，非规格问题、非用法错误
> **影响等级**：中高 —— 报错信息把矛头指向**规格**而不是解析器，人会被引去改一份**正确的**规格
>
> **汇总入口**：[`docs/zelto-defects-index.md`](./zelto-defects-index.md)（中文）
> / [`docs/zelto-defects-index.en.md`](./zelto-defects-index.en.md)（English）——
> 四条缺陷的索引、横向汇总与优先级建议。

---

## 1. 现象

规格「范围」章节里，把多个路径写在**同一个列表条目**中：

```markdown
## 范围

- `src/engine/CMakeLists.txt`、`tests/CMakeLists.txt`（构建接线）
- `tests/test_r1_redundancy.cpp`、`tests/test_r1_redundancy_engine.cpp`（模块/引擎测试）
```

解析器**只收进第一个路径**，第二个被静默丢弃：

```
paths   = ["src/engine/CMakeLists.txt"]
dropped = []          ← 连 dropped 都没进，报错信息里看不到「这条被丢了一半」
```

于是 `--refreeze` 阶段报：

```
- 规格提到「tests/CMakeLists.txt」，但它不在写集里 —— agent 改不了它
```

而 `tests/CMakeLists.txt` **明明就写在规格里**。

---

## 2. 最小复现

不依赖任何仓库状态，直接调解析器：

```js
// node -e
const S = require('D:/MyOpen/Zelto/dist/core/spec/scope.js');
const mk = (b) => '## 范围\n\n' + b + '\n';
const B = String.fromCharCode(96);

const cases = [
  `- ${B}a.cpp${B}、${B}b.cpp${B}（说明）`,
  `- ${B}src/x/a.cpp${B}、${B}src/x/b.cpp${B}（说明）`,
  `- ${B}src/x/a.cpp${B} ${B}src/x/b.cpp${B}（说明）`,
  `- ${B}src/x/a.cpp${B}`,
  `- ${B}src/x/a.cpp${B}、${B}src/y/b.cpp${B}`,
];
for (const b of cases) {
  const r = S.parseScopePathsWithDrops(mk(b));
  console.log(b);
  console.log('   paths  =', JSON.stringify(r.paths));
  console.log('   dropped=', JSON.stringify(r.dropped));
}
```

**实测输出**（zelto `main` @ `048c72a`）：

```
- `a.cpp`、`b.cpp`（说明）
   paths  = ["a.cpp"]
   dropped= []
- `src/x/a.cpp`、`src/x/b.cpp`（说明）
   paths  = ["src/x/a.cpp"]
   dropped= []
- `src/x/a.cpp` `src/x/b.cpp`（说明）
   paths  = ["src/x/a.cpp"]
   dropped= []
- `src/x/a.cpp`
   paths  = ["src/x/a.cpp"]
   dropped= []
- `src/x/a.cpp`、`src/y/b.cpp`
   paths  = ["src/x/a.cpp"]
   dropped= []
```

**只有一条路径的条目是对的**；**只要一条里有两个路径，第二个必丢**（分隔符用「、」或空格都一样）。

---

## 3. 根因

`src/core/spec/scope.ts` 第 58 行的匹配正则：

```ts
const match = line.match(/^(\s*)[-*]\s+(?:`([^`]+)`(.+)?|(.+))\s*$/);
```

第 70 行取路径：

```ts
// 反引号分支：路径是第 2 组；平路径分支：路径是第 4 组（整行）。
const p = (match[2] ?? match[4] ?? '').trim();
```

- `match[2]` 是**第一个**反引号捕获组，只能装**一个**反引号段。
- 正则的 `` `([^`]+)`(.+)? `` 分支里，第二个反引号段落进 `match[3]`（被当作「尾部说明」），**从未参与路径收集**。
- 第 83 行的去重与入列也只对 `cleaned` 这**一个**值生效：

```ts
if (cleaned && !paths.includes(cleaned) && (match[2] || looksLikePath(cleaned))) {
  paths.push(cleaned);
}
```

- 第 85–88 行的 `dropped` 兜底只在 `cleaned` 含 `/` 时触发；既然 `cleaned` 是第一个路径（通常合法），**第二个被丢的路径根本进不了 `dropped`** —— 这就是「静默」的来源。

### 与 ADR-122 决策 1 的叠加（为什么后果严重）

`src/core/lifecycle/freeze.ts` → `resolveEffectiveWrites()`：

```ts
// ADR-122 决策 1：refreeze 以规格为真源，跳过第 1 级「已有 writes 原样返回」。
if (refreeze) {
  const { paths, dropped } = parseScopePathsWithDrops(specContent);
  ...
  return { ok: true, writes: paths, issues: [] };
}
```

**`--refreeze` 时，写集 100% 来自本解析器的输出。** 于是这个 bug 不是「解析得不完整」，而是
**静默缩小 C9 的授权边界** —— 规格里写了、人以为授权了、实际上 agent 改那个文件会被写集守卫拦下。

`src/core/spec/scope.ts` 第 31–32 行的设计意图恰好写着这件事：

> `freeze` 在 refreeze 时用这个判据 fail closed —— 静默丢路径是 C9 授权边界
> 被悄悄缩小的根因，宁可让人多看一眼，也不许在没人知道的情况下少一条写集。

**当前实现与它自己声明的意图相违**：`dropped` 的存在正是为了「宁可让人多看一眼」，但多路径条目走不到 `dropped`。

---

## 4. 后果

| 影响面 | 说明 |
|---|---|
| **写集静默缩小** | `refreeze` 后的实际写集 < 规格「范围」章节所写。人读规格以为授权了，agent 却被拦 |
| **报错指错方向** | 错误信息是「规格提到 X，但它不在写集里 —— agent 改不了它」，把矛头指向**规格**。而规格是**对的** |
| **返工成本高** | 人的第一反应是改规格（加写集条目）→ 但 `refreeze` 会**再次从规格重推**写集，于是新加的写集条目被规格覆盖 → 死循环 |
| **无法自查** | `dropped` 为空，`zelto drift` 也不报（drift 只比哈希，不解析语义）—— 除了撞上守卫，没有别的信号 |

### 本次的实际代价

R1 切片在 `--refreeze` 阶段连续失败 3 次，错误信息每次都指向「规格提到 tests/CMakeLists.txt /
tests/test_r1_redundancy_engine.cpp / tests/test_api_classification.cpp，但不在写集里」——
而这三条**都明明白白写在规格「范围」章节里**。最终靠「一条列表只写一个路径」的人工改写绕过。

---

## 5. 建议修法

**改在解析层，不在判定层**（与 ZD-020 / ZD-024 的修法取向一致 —— 规格解析层是唯一能拿到确切证据的地方）。

### 5.1 主修：一条 bullet 内的**全部**反引号段都算路径

把第 58–89 行的「取一个路径」改成「取一组路径」：

```ts
// 反引号分支：一个列表条目里可以有**多个**反引号段，
// 每一个都可能是路径（`- `a.cpp`、`b.cpp`（说明）`）。
// 旧版只取第一个（match[2]），第二个落进 match[3]（当成了尾部说明），
// 于是「一条里两个路径」会静默丢掉第二个 —— 缩小 C9 授权边界。
const candidates: string[] = [];

if (match[2] !== undefined) {
  // 收集本行（条目内）全部反引号段。
  // 注意 match[3] 是第一个反引号之后、到行尾之间的剩余文本，
  // 它里面的反引号段必须一并收进来。
  const backticked = [...line.matchAll(/`([^`\n]+)`/g)].map((m) => m[1].trim());
  for (const cand of backticked) {
    // 含空白的反引号段是**命令/短语**（ZD-006），不是路径。
    if (/\s/.test(cand)) continue;
    candidates.push(cand);
  }
} else {
  // 平路径分支：整行截断（ADR-122 语义不变）
  candidates.push(p.split(/[\s\u3000（(]/)[0] ?? '');
}
```

然后逐个 candidate 走原有的「像路径吗 → 去重 → 入列 / 进 dropped」逻辑：

```ts
for (const cand of candidates) {
  if (!cand) continue;
  if (!paths.includes(cand) && (match[2] || looksLikePath(cand))) {
    paths.push(cand);
  } else if (/[/\\]/.test(cand)) {
    dropped.push(line.trim());   // 「像路径却没被收进」→ 人当场决定
  }
}
```

### 5.2 兜底：`dropped` 要能报「这一条收了几个、丢了几个」

即使 5.1 修好，仍建议让 `dropped` 的信息量更足 —— 例如某条目一行里出现 2 个反引号段、
只收进 1 个时，把该行原文记进 `dropped`。这样「静默」在**任何**解析回归下都不会重演
（这正是本文件第 31–32 行那句设计意图要的东西）。

### 5.3 回归测试

沿用既有命名习惯（`tests/zd0NN-*.test.ts`）：

**`tests/zd066-scope-multipath-bullet.test.ts`**

正向用例（一个 bullet 多个路径 → **全部**收进 `paths`）：

1. `` - `a.cpp`、`b.cpp`（说明） `` → `paths` 含 `a.cpp` 与 `b.cpp`
2. `` - `src/x/a.cpp`、`src/x/b.cpp`（说明） `` → 两个都收进
3. `` - `src/x/a.cpp` `src/x/b.cpp`（说明） `` → 空格分隔同样两个都收进
4. 跨目录 `` - `src/x/a.cpp`、`src/y/b.cpp` `` → 两个都收进
5. glob + 具体路径混写 `` - `src/x/**`、`src/y/b.cpp` `` → 两个都收进
6. **写集等值断言**：给定一份「范围」章节，把解析结果喂给 `evaluateWriteSetCoverage`，
   断言 `uncovered` 为空（端到端地证明 refreeze 能收全）

反向用例（**不许放松真判据** —— 与 ZD-006 的反向测试同取向）：

7. 一条里**只有一个**反引号段时，行为与修复前**逐字节一致**
8. 含空白的反引号段（`` `node --test tests/acceptance/x/acceptance.test.cjs` ``）
   仍**不**被当成路径（ZD-006 语义不许被破坏）
9. 平路径分支（无反引号）行为不变：`- src/modules/opus/**` → 收进；
   `- Read the config file` → 不收进
10. 散文说明里的裸路径仍**不**被误收

**跑法**（与既有缺陷记录一致）：

```bash
npm test -- --filter zd066
```

---

## 6. 回归影响面

改动落在 `parseScopePathsWithDrops()`，调用方只有两处：

- `src/core/spec/scope.ts:24` —— `parseScopePaths`（内部薄封装）
- `src/core/lifecycle/freeze.ts:139` —— `resolveEffectiveWrites()`（`refreeze` 分支）

行为变化的只有「**一条 bullet 里出现 ≥2 个反引号段**」这一种输入。此前这种输入的第二个路径
**一律被丢**，所以修复只会**增加**写集条目，不会让任何原本被收的条目消失。

唯一需要留意的是：**修复后同一份规格解析出的写集会变多**。对于已经在旧解析器下冻结过、
且「范围」章节含多路径条目的切片，下次 `--refreeze` 会得到**更大的**写集 —— 这是**修正**而非回归，
但 `boundaryHash` 会随之变化（写集是冻结边界的一部分），需要走一次 `--refreeze` 并留痕。

建议修复时顺带扫一遍历史规格，确认有多少切片受这条影响。

---

## 7. 当前的临时规避（已在 NimRTC 侧采用）

在 zelto 修好之前，规格「范围」章节**一条列表只写一个路径**：

```markdown
## 范围

- `src/engine/CMakeLists.txt`（构建接线）
- `tests/CMakeLists.txt`（构建接线）
- `tests/test_r1_redundancy.cpp`（模块格式测试，由 Q3-a 决定新增）
- `tests/test_r1_redundancy_engine.cpp`（引擎测试，由 Q3-a 决定新增）
```

这样 13 条路径全部被解析器收齐，`refreeze` 通过（`sha256:291dbafa…`）。

**代价**：规格可读性下降（一个语义分组被拆成多行）。
**收益**：写集边界与规格所见**完全一致**，不再依赖解析器的正确性。

---

## 8. 附：相邻观察（非本条缺陷，供参考）

- **`docs/api/public_headers.manifest` 的 `# count:` 注释陈旧**（NimRTC 侧，zelto 无关）：
  该注释由 `scripts/check_api_manifest.py --write` 自动生成，主仓里长期是「200 条但注释写 199」，
  且注释**不被任何校验读取** —— 所以这个漂移能一直静默存在。R1 借这次 `--write` 顺手修正为 203。
- **`zelto set --field writes` 与 `--refreeze` 的语义不对称**：
  `zelto set` 写入的 `slice.writes` 在 `--refreeze` 时会被**规格重推覆盖**（ADR-122 决策 1）。
  这个设计本身是对的（规格是真源），但两个命令摆在一起容易让人以为 `set` 是「最终边界」。
  建议在 `zelto set --field writes` 的输出里加一句提示：*该值会在下次 `--refreeze` 时被规格重推*。

---

## 8b. 附：同一时段发现的 zelto 环境事故（非代码缺陷，但会整片阻断开发）

**时间**：2026-12-02 约 17:43（`node_modules` 的 mtime）
**现象**：zelto CLI **所有命令**突然全挂 —— 连只读的 `zelto next` 都起不来：

```
Error [ERR_MODULE_NOT_FOUND]: Cannot find package '@agentclientprotocol/sdk'
  imported from D:\MyOpen\Zelto\dist\adapters\acp\index.js
```

**根因**：`D:\MyOpen\Zelto\node_modules` 被一次**中断的 `pnpm install`** 弄成了半成品状态：
顶层 `node_modules` 只剩 9 项（`@agentclientprotocol/sdk`、`@anthropic-ai/claude-agent-sdk`、
`zod` 三个是**空目录**），`.pnpm` store 里的软链没有建完。

**放大机制**（这一条值得 zelto 侧注意）：
`dist/cli/commands/shared.js` **静态** import 了 ACP adapter：

```js
import { AcpAdapter, DEFAULT_ACP_COMMAND } from '../../adapters/acp/index.js';
```

于是**只要 `shared.js` 被加载，ACP SDK 就必须能解析** —— 一个**可选的 agent 适配器**
的依赖缺失，会让 `merge` / `next` / `gate` 等**与 ACP 毫无关系**的命令一起挂掉。
这是「可选依赖被静态 import」造成的**故障半径放大**。

**修法（可做可不做）**：把 ACP adapter 改成**动态 import**（`await import(...)`），
只在真的要起 ACP 适配器时才加载；或者把它从 `shared.js` 的顶层静态依赖里摘出去。

**当时的恢复**（NimRTC 侧自救，1.2 秒）：

```powershell
cd D:\MyOpen\Zelto
$env:PATH = "C:\Users\Administrator\AppData\Roaming\npm;$env:PATH"
pnpm install --frozen-lockfile --prefer-offline
```

第一次只补回了顶层链接，但 `.pnpm` store 内部的嵌套软链仍缺
（`.../@agentclientprotocol+sdk@2.12.0_zod@4.6.7/node_modules/zod/v4` 找不到）；
加 `--force` 重建 store 后完全恢复：

```powershell
pnpm install --frozen-lockfile --force
```

**给 zelto 维护者的提示**：如果 `dist/` 是**预构建产物**、而 `node_modules` 由使用方安装，
那么「`dist` 里的静态 import 依赖了哪个包」这件事需要有明确约定 ——
否则使用方一次 `pnpm install` 中断就会让整个 CLI 不可用，而错误信息指向的是
「某个适配器缺包」，完全看不出「你的依赖装坏了」。

---

## 9. 怎么验证修好了

```bash
cd D:/MyOpen/Zelto

# 1. 单元测试
npm test -- --filter zd066

# 2. 端到端：解析结果与写集一致
node -e "
const S = require('./dist/core/spec/scope.js');
const r = S.parseScopePathsWithDrops('## 范围\n\n- \`a.cpp\`、\`b.cpp\`（说明）\n');
console.log(r.paths);   // 期望: [ 'a.cpp', 'b.cpp' ]
"
```

两条都过，且 §2 的 5 个用例输出全部正确，即算修好。
