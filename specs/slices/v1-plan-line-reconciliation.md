# Slice: v1-plan-line-reconciliation

> **状态（2026-11-29）：已解决。** 本节下面描述的是**修复前**的状态
> （截至 2026-11-28）—— 保留它是刻意的：规格要说的是「当时错在哪」，
> 而不是「现在是什么样」。修复的形状见 §Owner 决策 与 §实施记录。

## Summary

**三份计划文档对同一批工作说了三件互相打架的事 —— 而且形成了死锁。**

`docs/plan/v1.4-plan.md` §11.4.1、`docs/plan/v1.5-plan.md`、
`docs/plan/post-v1.4-gap-inventory.md` 都在给**同一批**工作项分配版本线与编号。
2026-11-26 到 2026-11-28 之间，这三份文档被**分别**改过，于是它们对
A1–A8 / R1–R7 / V1–V4 的归属各说各话。

### 矛盾一：A 编号在两份活文档里撞车

| 编号 | `v1.4-plan.md` §11.4.1 | `v1.5-plan.md` §2 / §8 |
|---|---|---|
| A1 | `VideoPipeline` | `VideoPipeline` ✅ |
| A2 | **`AudioPipeline`** | **`RtcpProcessor`** ❌ |
| A3 | **`RtcpProcessor`** | **`AudioPipeline`** ❌ |
| A4 | `TransportManager` | `TransportManager` ✅ |
| A5–A8 | 国密 SRTP（enum / backend / vectors / profile） | — |
| V1 | — | 国密 SRTP（= A5–A8） |

同一个切片 id `v1-audio-pipeline-collaborator` 在两份**都还活着**的文档里挂在
**不同的 A 编号**上。而 `v1.4-plan.md` §11.4.1 明写：

> The inventory called A1–A4 "v1.5 candidates" when it was written
> against `cef0a0ab`.  That label is **withdrawn** (corrected in place
> on 2026-11-26).

也就是说 v1.4 计划**主动撤回**了 v1.5 计划的归属 —— 但 v1.5 计划（2026-11-27
写的，比撤回晚一天）又把同一批东西按自己的编号排了一遍。撤回没有传导到下游文档。

### 矛盾二：死锁

- `docs/plan/release-status-v1.4.md` Gate A：
  *"Gate A is cleared when **A1–A8 are signed and merged**"* → **`v1.4.0` 不能打 tag**。
- `docs/plan/v1.5-plan.md` 开头：
  *"This plan does not start until `v1.4.0` is published.  The first
  executable step is the `v1.4.0` tag, not a code change."*
  且 A1 / A2 排进 `1.5.0` → **A1 / A2 不能开工**。

→ **A1–A4 既不能开工，又是打 tag 的前置条件。** 两句话都出自 owner 自己的
计划，谁也走不到头。

### 矛盾三：下一条版本线

- `v1.4-plan.md` §8 / §11.6：FEC / simulcast *"are carried on the same
  **`1.4.x` line** after the release, not on a new line"*。
- `v1.5-plan.md` §2：R1–R7 排进 **`1.5.0`**。

### 为什么两个校验器都没报

`tools/check_v14_plan_status.py`（26/26 绿）与 `tools/check_v15_plan_status.py`
（17/17 绿）**都只看树，不看文档之间的排期是否自洽**。它们各自证明
「计划对树的断言成立」—— 而死锁根本不在树上，**在文档之间**。
`post-v1.4-gap-inventory.md` 自己就同时写着两套归属：§0 说「以 v1.5 计划 §8
为准排期」，§5.2 / §10（2026-11-28 改的）说「owner 已决定收进 1.4 线」。

## 目标

**让三份文档对同一批工作说同一句话，并且让机器能证明它们说的是同一句话。**

1. **归属一致** —— A1–A8 的编号与归属在三份文档里逐字一致。
2. **死锁解开** —— A1–A8 在 `v1.4.0` 打 tag **之前**落地；R1–R7 在 tag **之后**
   走同一条 `1.4.x` 线。
3. **不再复发** —— 一条跨文档校验器，从**三份文档本身**解析出每个工作项的
   归属，比对它们，并对自己的判定能力有自测。

## Owner 决策（2026-11-29）

两条，都是 owner 拍的，不是本片猜的：

| 问题 | 决策 |
|---|---|
| A1–A8 的归属以哪份文档为准？ | **v1.4 计划权威** —— A1–A8 都是 `1.4.x` 线补充项，Gate A 保持有效，v1.5 计划的 Track A 清空、V1 并入 A5–A8 |
| `v1.4.0` 之后的下一条版本线？ | **`1.4.x`** —— FEC / simulcast 走 `1.4.x` 后续小版本，**不新开 `1.5` 线** |

**第一条**解开死锁：A1–A8 是 tag 前的工作（Gate A 的内容），
R1–R7 是 tag 后的工作（同一条 `1.4.x` 线），两件事不再互相等待。

**第二条**决定 `docs/plan/v1.5-plan.md` 的命运：它作为「v1.5 线计划」不再成立。
本片**不删**它 —— 那份文件里的 R1–R7 的**内容**（FEC / RED / simulcast / SVC
的机制、决策、验收）是有价值且被 gap inventory 引用着的。做法是**改名 + 改归属**：
`v1.5-plan.md` → `v1.4x-loss-layers-plan.md`，文件里 Track A 的四行删掉
（归属还给 A1–A8），Lane V 的 V1 并入 A5–A8，剩下的 R1–R7 与 V2–V4 落在
`1.4.x` 线。

## 范围

- `docs/plan/v1.4-plan.md`（**可写**）
- `docs/plan/v1.5-plan.md` → `docs/plan/v1.4x-loss-layers-plan.md`（**可改名 + 可写**）
- `docs/plan/post-v1.4-gap-inventory.md`（**可写**）
- `docs/plan/release-status-v1.4.md`（**可写**：Gate A 的表述要与 §11.4.1 对齐）
- `tools/check_plan_line_consistency.py`（**新增**：跨文档排期自洽校验器）
- `tools/check_plan_line_consistency_mutation.py`（**新增**：把真实矛盾塞回去，
  证明校验器会红）
- `tools/check_plan_line_acceptance_selftest.py`（**新增**：把真实矛盾塞回去，
  证明验收文件会红）
- `tools/check_v15_plan_status.py`（**可写**：跟着改名）
- `tools/check_v14_plan_status.py`（**可写**：只改文件路径引用）
- `tests/acceptance/v1-plan-line-reconciliation/acceptance.test.cjs`（**新增**）
- `.github/workflows/ci.yml`（**可写**）
- `CONTRIBUTING.md`（**可写**：它引用了 `v1.5-plan.md`）
- `CHANGELOG.md`（**可写**）
- `specs/slices/v1-plan-line-reconciliation.md`（**可写**）

**只读**（不许改）：

- 只读 `src/**` —— 本片**一行代码都不动**。死锁在文档里，代码没错。
- 只读 `docs/adr/**` —— 已签的 ADR 不因排期调整而变。
- 只读 `docs/plan/v1.3-plan.md` / `v1.0-plan.md` / `v1.1-plan.md` / `v1.2-plan.md`
  —— 往前的线已经发布，冻结。

## 设计

### 一、校验器测什么

**不是**「再检查一遍树」—— 那两个 checker 已经做了，而且做得对。
本片测的是**文档之间的排期自洽**。校验器从三份文档里解析出：

1. **每个工作项的归属线**（`1.4.0` / `1.4.x` / `1.5.0` / `1.5.x`）
2. **每个工作项的编号**（A2 是 `AudioPipeline` 还是 `RtcpProcessor`？）
3. **每个工作项的名字**（`VideoPipeline` 等）

然后比对。**归属冲突**和**编号冲突**都必须报红。

### 二、为什么不靠正则 grep 全文

因为**矛盾是「同一个词在两份文档里指不同东西」**，不是「某个词出现了不该出现」。
正则能做的只是「检查某个字符串出现 / 不出现」—— 而这里要做的是**抽取**
（这个编号在每份文档里指谁）和**比对**。

抽取靠**表格行**：三份文档的相关内容都在 markdown 表格里，形状是

```
| A2 | `AudioPipeline` collaborator — … | … | `v1-audio-pipeline-collaborator` | … |
```

所以解析器读 `|` 分隔的表格行，取第一格（编号）与第二格（名字），
对「编号 + 协作类名」建立映射。**抽取不到就报红**（而不是静默跳过）——
一个抽不出项的校验器等于没有校验器。

### 三、自测的形状

照 `check_v15_plan_status.py` 的先例：

- **合成语料**：构造三份互相矛盾的合成文档，**必须**报红；
- **合成语料**：构造三份一致的合成文档，**必须**报绿；
- **真实语料**：当前树必须报绿（改完就绿）；
- **反例**：一份缺项的文档必须报红（证明「抽不到就报红」不是空话）。

**不能只测「永远绿」** —— 那是最容易写、也最没用的守卫。

## 验收标准

### 一、文档一致

1. A1–A8 的**编号 → 协作类名**映射，在 v1.4 计划 §11.4.1 与 gap inventory
   §5.2 里**逐字一致**。
2. gap inventory 的 §0 / §5.2 / §10 **三处**归属表述一致，且都指向
   `v1.4-plan.md` §11.4.1。
3. `v1.5-plan.md` 的文件名与内容都不再声称「下一条线是 `1.5`」。
4. 不再有任何文档说「A1–A8 是 `1.5.0` 内容」。

### 二、死锁解开

5. 没有任何文档同时说「A1–A8 是 `v1.4.0` tag 的前置条件」**和**
   「A1–A8 要等 `v1.4.0` 发布后才开工」。
6. R1–R7 的归属线是 **`1.4.x`**（tag 之后），不是 `1.5.0`。

### 三、校验器

7. `tools/check_plan_line_consistency.py` 存在，对仓库树**跑绿**。
8. 工具**自测**跑绿 —— 合成矛盾语料**必须**报红，合成一致语料**必须**报绿，
   缺项语料**必须**报红。
9. 工具**只读**、确定性、不需要构建、不需要网络。
10. 工具接进 CI。

### 三之二、守卫必须能红

11. `tools/check_plan_line_consistency_mutation.py` 把 **2026-11-28 的真实
    矛盾**（A2/A3 对调 + gap inventory 的反向编号）塞回树的临时拷贝，
    守卫**必须**报红。
12. `tools/check_plan_line_acceptance_selftest.py` 用同一份真实矛盾让
    验收文件**必须**报红（验收文件会绿不算数）。
13. 两个变异测试接进 CI。

### 四、边界

14. `src/**` **不**被修改。
15. `docs/adr/**` **不**被修改。
16. 已发布的往号线（v1.0 / v1.1 / v1.2 / v1.3）**不**被修改。
17. 其它片的验收**仍然绿**。

### 五、文档与契约

18. `CHANGELOG.md` 有对应条目。
19. 本片规格记录实施中的发现。

## 实施记录

### 一、发现：死锁不是「文档写错」，是「两份文档各自都对」

本片开工前先做了一次三文档交叉阅读。结论比预期严重：**没有任何一份文档
单独看是错的**。

- `v1.4-plan.md` §11.4.1 说 A2 = `AudioPipeline` —— 它是权威表，编号自洽。
- 另一份计划说 A2 = `RtcpProcessor` —— 它自己的编号也自洽。
- 两份都说「我的编号以我为准」，而两份**都还活着**。

死锁也是同样形状：`release-status-v1.4.md` 说「Gate A 清了才打 tag」，
另一份计划说「tag 发布了本计划才开工」—— 两句**都是 owner 说的**，
两句**各自都成立**，合起来是零个可执行的下一步。

**这解释了为什么两个 drift detector 都绿。** 它们各自证明「计划对树的断言
成立」—— 而死锁根本不在树上。**它在文档之间。**

### 二、发现：编号撤回没有传导到下游

`v1.4-plan.md` §11.4.1 在 2026-11-26 明写：

> The inventory called A1–A4 "v1.5 candidates" when it was written
> against `cef0a0ab`.  That label is **withdrawn**.

撤回写在了**上游**，而下游那份计划是**第二天**（2026-11-27）写的 ——
它不知道有撤回，于是又按自己的一份编号排了一遍。**撤回是文档级动作，
不是传播机制。** 这是本片要造机器守卫的根本原因：靠人记得传导是必然失效的。

### 三、发现：解析表格比解析散文可靠，但需要显式标记

第一版校验器试图解析三份文档里的**所有** markdown 表格，结果报出 33 条
假阳性（N/D 行、R 行、M4 行都被当成了「排期分配表」）。

修法不是「让正则更聪明」，而是**给排期表加显式标记**：

```html
<!-- plan-table: gate-a -->   <!-- 权威表：v1.4-plan.md §11.4.1 -->
<!-- plan-table: gap-map -->   <!-- 交叉引用表 -->
```

解析器只读被标记的表。**没标记的表不参与检查** —— 这既消掉了假阳性，
也让「哪些表是契约」成为文档里看得见的事实。

### 四、发现：表格的列序在三份文档里不一样

权威表把编号单独放第一格；交叉引用表把编号和散文放一格
（`**A1 — \`v1.4-plan.md\` §11.4.1**`）；gap inventory 的表则把编号放在
**最后一格**（加了一列 `#`）。

第一版解析器只认第一格，于是交叉引用表**抽不出编号**。修法是**扫所有格**
找编号，而不是假定某一列是编号列 —— **表格的列序是文档的自由，排期的
语义不是**。

### 五、发现：范围行（`A5–A8`）必须单独处理

1.4x 计划的表里有一行 `A5–A8`。解析器最初把这一行当成「一个叫 A5–A8
的项目」，然后报「A5 没有名字」。修法：`expand_ids()` 把范围展开成
`{A5, A6, A7, A8}`，范围行**不做逐项校验**（它本来就是跨项的陈述）。

但随后发现**更根本的问题**：那张表把 Gate A 的交叉引用（A1–A4）和
**本计划自己的** V2–V4 混在一起。于是校验器拿 V2 去权威表里找，找不到，
报「unresolved」—— **假阳性**。

最终形态是**两张表**：`gap-map`（只放 Gate A 交叉引用）和另一张
（放 V2–V4）。国密 SRTP 四项**故意不在第二张表里** —— 它们是 A5–A8，
属于 tag **之前**，而这张计划自己的 V2–V4 属于 tag **之后**。表格的
分法本身就是在陈述「谁在前、谁在后」。

### 六、发现：守卫必须能被证明会红

`check_plan_line_consistency.py` 的自测用**合成语料**（人为构造的矛盾
文档）。这是必要的，但不充分 —— 合成语料上的失败只证明「解析器认得
这种矛盾」，不证明「它认得**这次**的矛盾」。

所以补了 `tools/check_plan_line_consistency_mutation.py`：它把 **2026-11-28
那个真实矛盾**（A2/A3 对调 + gap inventory 的反向编号）**原样塞回**树的
一份临时拷贝，然后要求守卫报红。

第一次跑这个变异测试就**红了** —— 但红的原因不是「守卫抓到了矛盾」，
而是「守卫的退出码在非 `--strict` 模式下恒为 0」。变异测试立刻暴露了
这个洞：守卫**抓到了**矛盾却不**失败**。修法：变异测试用 `--strict` 调用。

> 一句话总结这轮发现的教训：**「报告里说 FAIL」和「进程退出码非零」是
> 两件事**，而 CI 只看后者。

### 七、发现：改名会牵动一串引用

`v1.5-plan.md` → `v1.4x-loss-layers-plan.md` 与
`check_v15_plan_status.py` → `check_v14x_plan_status.py` 牵动了：
`ci.yml`（4 处）、`v1.4x` 计划自身的 §10（3 处）、
`check_v14_plan_status.py` 的 docstring（1 处）、`CONTRIBUTING.md`、
`CHANGELOG.md`（历史条目里的引用**保持原样** —— 历史记录说的是当时的事）。

`CHANGELOG.md` 里 2026-11-28 那条已发布条目提到
`tools/check_v15_plan_status.py`，**没有改**：那是当时发生的事，
改它等于改历史。

### 八、校验器最终测什么

三条规则，全部是**跨文档**的：

1. **撞车（collision）** —— 同一个编号在两份文档里指不同的协作类。
2. **死锁（deadlock）** —— tag 要等的工作项被排到了 tag 之后。
3. **双重归属（double ownership）** —— 一个工作项被两份计划各自认领。

外加**抽取失败（parse）** —— 抽不出编号的行报错，而不是静默跳过
（**抽不出项的校验器等于没有校验器**）。

## 归属

**`main`**（v1.4 线的开发与后续小版本都在 `main` 上，`version/v3` 已收敛）。

**前置**：`v1.4-plan.md` §11（owner hold 决策 `05e2bb36`）与
`post-v1.4-gap-inventory.md` 已存在。

**后续**：本片合入后，A1–A8 可以**逐个开片**（每片一个 slice id、一个
`Refs-Slice:` 标记、一个验收套件），Gate A 才有东西可以清。

**并行**：与任何代码片**不**重叠 —— 本片只碰 `docs/plan/` 与 `tools/`。
