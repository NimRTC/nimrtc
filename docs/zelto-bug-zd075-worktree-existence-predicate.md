# ZD-075 — 残留的空目录被当成 worktree，门禁在空根上跑并报一个指不到原因的错

> 状态：待修复
> 发现时间：2026-12-08
> 发现场景：nimrtc-zelto，`version/v9` 的 `v1-bwe-loss-window` 切片门禁阶段
> 严重度：中高 —— 门禁在**错误的根**上执行，失败信息完全指不到原因
>
> **汇总入口**：[`docs/zelto-defects-index.md`](./zelto-defects-index.md)（中文）
> / [`docs/zelto-defects-index.en.md`](./zelto-defects-index.en.md)（English）

## 现象

`v1-bwe-loss-window` 切片的门禁（`zelto gate`）在 **75 毫秒**内就失败了。
一次正常的 C++ 门禁（configure + build + ctest + 验收）要 **20 分钟以上**。
75ms 这个数字本身就说明：**门禁命令几乎没有执行就退了**。

```
✔ configure (0ms, exit 0)   <- ? 实测 configure 也没真正跑
✖ build (75ms, exit 1)
```

失败信息是：

```
CMake Error: Could not read directory "build": The directory does not exist.
```

这句话有**三重误导**：

1. **它说的是 `build` 子目录不存在**，而实际上 `build` 目录在主工作区里好好地
   存在着（`D:\MyOpen\NimRTC\build\CMakeCache.txt` 就在那儿）——
   门禁找错了根。
2. **它没有说「为什么找错了根」** —— 没提 worktree、没提残留目录、
   没提「这个切片的工作目录现在是空的」。
3. **它长得像一个正常的 CMake 配置错误**，人第一反应是「agent 把
   `CMakeLists.txt` 改坏了」或「规格写错了路径」——**两个方向都是错的**。

## 根因

### 第一层：`exists()` 的判据是「目录在不在」，不是「里面是不是一个可用的 worktree」

`src/core/worktree/manager.ts:377`：

```ts
exists(sliceId: string): boolean {
    try {
      return existsSync(this.pathFor(sliceId));
    } catch {
      return false;
    }
}
```

`existsSync` 只回答「这个路径存在吗」。而 `pathFor` 指向
`.zelto/worktrees/<sliceId>` —— 一个**目录**。

于是一个**残留的空目录**、一个**被锁住删不掉的目录**、一个**只建了一半的目录**，
在 `exists()` 眼里**全都是「worktree 存在」**。

这个判据被直接用作「有没有 worktree」的答案：

`src/cli/commands/shared.ts:478`：

```ts
return manager.exists(sliceId) ? manager.pathFor(sliceId) : null;
```

`src/cli/commands/gate-sign.ts:121`：

```ts
const gateRoot = worktreePath ?? targetDir ?? undefined;
```

于是 `gateRoot` = 那个空目录，门禁的 build/test 命令**以它为 cwd** 执行。
`cmake --build build` 在一个空目录里找 `build` 子目录 → 找不到 → 75ms 退出。

### 第二层：为什么会有残留的空目录

这是 ZD-016 / ZD-017 覆盖的场景，但**是它们的第三种变体**，
而且这一种**兜底救不了**：

| 现象 | ZD-016 覆盖的 | ZD-017 覆盖的 | **本例** |
|---|---|---|---|
| git 侧登记 | 已注销 | 已注销 | 已注销 |
| 目录 | 还在（含内容） | 还在（**空**） | 还在（**空**） |
| 目录里有 `.git` 指针文件 | 有 | 无 | **无** |
| 兜底判据能否触发 | 能 | 能 | **不能** |

ZD-016 的兜底判据是三个「事实」之一：

```ts
const registeredBefore = this.isRegistered(target);
const wasWorktree = this.looksLikeWorktree(target);
const deregisteredSignal = /is not a working tree|not a working tree/i;

const deregistered =
  gitSaysDeregistered ||
  (registeredBefore && !registeredAfter) ||
  (wasWorktree && !registeredAfter);
```

第三项依赖 `looksLikeWorktree`（`manager.ts:1584`）：

```ts
private looksLikeWorktree(target: string): boolean {
    try {
      const gitPath = join(target, '.git');
      // 必须是**文件**：worktree 的 `.git` 是指针文件；
      // 目录形态说明这是一份普通 clone（或者主仓根），不是 worktree。
      return statSync(gitPath).isFile();
    } catch {
      return false;
    }
}
```

本例里目录是**空的**（连 `.git` 指针文件都没有了 —— `git worktree remove`
摘登记时已经把指针文件删了，但删目录时被占用失败），于是：

- `looksLikeWorktree` → `false`（`statSync` 抛错）
- `gitSaysDeregistered` → `false`（git 早就不认它了，不会再报这个）
- `registeredBefore` → `false`（事前就已注销）

**三项全 false → 兜底不适用 → 走 ZD-017 的 `diagnoseRemovalBlock()`。**

ZD-017 的诊断**是对的**：目录为空 → 判定为 **cwd 锁** → 给出读 PEB 定位持有者的
排查步骤。这是准确的诊断。

**但诊断没有解决后果**：目录仍然留着，而 `exists()` 仍然认为它是 worktree。
ZD-017 的定位是「**告诉人为什么删不掉**」，不是「**让系统不踩它**」。

这就是这条缺陷的形状：**诊断做对了，但没有任何一层把「诊断结果」反馈给
「worktree 是否可用」的判据**。

## 为什么这是 ZD-016/017 的漏洞而不是重复

ZD-016 和 ZD-017 都在 `remove()` 内部解决「怎么把目录删掉」。
它们**没有**覆盖「**目录删不掉时，后续命令怎么才能不踩它**」。

`remove()` 抛错后，`.zelto/worktrees/<id>` 留在盘上。而 `exists()` 是
**独立**的判据，它不问「这个目录还能用吗」，只问「它存在吗」。

**两个缺陷的边界很清楚**：

- ZD-016/017 = 「**怎么删**」
- ZD-075 = 「**删不掉的时候，怎么不让别的命令踩它**」

## 影响

| 后果 | 严重度 |
|---|---|
| 门禁在**空目录**上跑，失败在 75ms | 高 —— 一次完整门禁要 20 分钟，这个「快速失败」极具迷惑性 |
| 报错信息**指不到原因**（像是 CMake 配置错） | 高 —— 人会往错的方向查 |
| 人必须自己想到「worktree 是空的」 | 中 —— 本次就是这样才绕过去的 |
| 绕过办法极其昂贵 | 中 —— 本次靠 **NTFS 目录联接**把主工作区的每个顶层目录链过去才跑通 |

**特别值得注意的一点**：这个「快速失败」是**假的绿**的一种形态。
75ms 失败 vs 20 分钟失败，前者看起来像「环境没配好」，后者像「真的编译了」。
门禁的**可观测性**在这里被彻底破坏 —— 人无法从「75ms」这个数字里
读出「根找错了」。

## 复现

```powershell
# 1) 建一个切片并起 worktree
zelto freeze my-slice
zelto run my-slice --agent claude --yes

# 2) 模拟 Windows 上的目录占用：删掉 worktree 目录的内容，
#    但目录本身删不掉（被某个进程设成了 cwd —— 见 ZD-017）
Remove-Item .zelto\worktrees\my-slice\* -Recurse -Force
# 目录仍在（空）

# 3) 门禁
zelto gate my-slice
#    → ✖ build (75ms, exit 1)
#    → CMake Error: Could not read directory "build": The directory does not exist.
#
#    注意：主工作区的 build/ 是好好存在的。
```

## 建议修法

### 修法 A（推荐）：`exists()` 的判据从「目录在」改成「是一个可用的 worktree」

```ts
exists(sliceId: string): boolean {
    try {
      const target = this.pathFor(sliceId);
      if (!existsSync(target)) return false;
      // 目录在 ≠ worktree 在。残留的空目录、删到一半的目录、
      // 只建了一半的目录都必须被认成「没有 worktree」。
      return this.looksLikeWorktree(target) || this.isRegistered(target);
    } catch {
      return false;
    }
}
```

`looksLikeWorktree` 与 `isRegistered` **已经存在**（`manager.ts:1584` 与
`isRegistered`），不需要新写判定逻辑 —— 只是把它们接到 `exists()` 上。

**注意**：这会让 `exists()` 从「O(1) 一次 stat」变成「一次 stat + 一次 git 调用」。
`git worktree list` 有缓存的余地（`merge-candidates.ts` 里已经有
`buildBranchIndex` 这类批量索引的先例），但 `exists()` 是热路径
（`commitPendingWorktrees` 对每个切片都调它），所以更稳的做法是
**先做廉价的 `.git` 指针文件检查，只在它不存在时才查 git 登记**：

```ts
exists(sliceId: string): boolean {
    try {
      const target = this.pathFor(sliceId);
      if (!existsSync(target)) return false;
      // 快速路径：worktree 的 `.git` 是指针文件（是**文件**不是目录）
      if (this.looksLikeWorktree(target)) return true;
      // 慢速路径：指针文件没了但 git 还登记着（摘登记失败的中间态）
      return this.isRegistered(target);
    } catch {
      return false;
    }
}
```

### 修法 B（配套，也是必需的）：门禁的根不可用时**说清楚**

即使 `exists()` 修好了，也应该有**第二道防线** —— 门禁在跑之前
应该校验 `gateRoot` 是不是一个能用的根，并给出**指名道姓**的错误：

```ts
if (worktreePath && !isUsableWorktreeRoot(worktreePath)) {
    throw new Error(
      `切片 ${id} 的工作目录 ${worktreePath} 不是可用的 worktree\n` +
      `  目录存在，但里面没有 .git 指针文件，也不是 git 登记的 worktree。\n` +
      `  常见原因：上一次 git worktree remove 被文件占用打断（见 ZD-017）。\n` +
      `  处理：确认没有进程占用该目录后，删除它并重新 ` +
      `git worktree add，或跑 zelto worktree recreate ${id}`,
    );
}
```

**这一条的价值在于「错误信息指向正确的责任方」**（这正是
[`zelto-defects-index.md`](./zelto-defects-index.md) §3.1 提出的
横向建议第 3 条）。现在报的是「`build` 目录不存在」——
**把矛头指向了 CMake 配置和 agent 的代码**，而两者都是对的。

### 修法 C（可选）：残留目录的主动清理

`remove()` 失败时，除了抛错，还可以**记一笔「待清理」**，
并在下一次 `zelto status` / `zelto next` 时提示：

```
⚠️  v1-bwe-loss-window: 残留工作目录 .zelto/worktrees/v1-bwe-loss-window
   （空目录，git 侧已注销）。它会挡住该切片的下一次门禁。
   确认无进程占用后删除：rmdir /s /q ".zelto\worktrees\v1-bwe-loss-window"
```

这属于**主动暴露**而不是**被动踩坑**，与 ZD-017 的「诊断要给对方向」
是同一个思路。

## 回归测试建议

`tests/` 下加：

1. **`exists()` 判据测试**：
   - 造一个**空目录**（无 `.git` 指针文件、git 侧无登记）
     → 断言 `exists()` 返回 **`false`**；
   - 造一个**含 `.git` 指针文件**的目录 → 断言 `exists()` 返回 `true`；
   - 造一个**指针文件被删但 git 仍登记**的目录 → 断言 `exists()` 返回 `true`。
2. **门禁根不可用的报错测试**：构造上述空目录后跑门禁，断言
   错误信息里**含**「不是可用的 worktree」或等价措辞，
   且**不含**「Could not read directory "build"」这种指不到原因的措辞。
3. **端到端回归**：跑一次「remove 失败 → 目录残留 → 再跑门禁」，
   断言门禁**不会**在残留目录上执行（要么明确报错，要么用主工作区）。

## 关联

- ZD-016（worktree 删除失败时给出的建议是坏的）
- ZD-017（Windows 上「目录删不掉」的真因是 cwd 锁）
  —— **本缺陷是这两条的「删不掉之后怎么办」的缺口**
- D-67（worktree 移除失败时的重试契约）
- ADR-121（版本工作目录与 worktree 的分离）
