# 追溯链状态记录 —— `r6-svc-receive-vp9` 的 `spec.hash_mismatch` 与 `boundary.hash_mismatch`

> 本文件是**修订记录**，不是规格。
> 已签字的规格 `specs/slices/r6-svc-receive-vp9.md` **保持现状不动** ——
> 它的 `frozenHash` 是签字时的证据锚点。本文件记录的是：
> 规格在签字**之后**被改了什么、为什么改、以及为什么不把它改回去。

## 一、现象

`zelto drift r6-svc-receive-vp9` 报两个 error：

    [spec.hash_mismatch]     规格文件自冻结以来被改过
                             当前 sha256:ddcf3fe1… ≠ 冻结 sha256:d76dc197…
    [boundary.hash_mismatch] 冻结边界被改过（写集 / gateCommands / 验收测试）

规格哈希的来源可核对：签字时冻结的字节就是提交 `3e8ef3b8`
（`feat(r6-svc-receive-vp9): slice approved`）里那一份 ——

    git show 3e8ef3b8:specs/slices/r6-svc-receive-vp9.md | sha256sum
    → d76dc19776bda029145d7c6b922fe9a45ba1c977019cee01debf48d2429b81a2  ← 与记录一致

## 二、根因：那一份规格里有 7 个 U+FFFD

签字时冻结的那份规格里，有**七个 U+FFFD REPLACEMENT CHARACTER**。
它们不是排版噪声，是**字符被截断后剩下的残骸** ——
一个多字节字符被解码器切掉一半，原字节已经不可恢复。

实测（对冻结字节）：

    FFFD count: 7

三个受损的句子（此处**不复制**受损字节 —— 复制即再写一遍 U+FFFD，
`tools/fix_gbk_mojibake.py --check` 会把这份记录自己也判成红）：

1. 「接收端**只解到**所请求的层为止（不□解全部层 —— 那是浪费）」——
   「不要解全部层」丢了一个字；
2. 「`svc_max_layer`（请求的最高层，默认 0 = 只解基□）」——
   「只解基层」丢了一个字；
3. 「选层 = 请求层的**依赖闭包**（祖先必解，更高不□□□）」——
   「更高不解析」丢了三个字节。

三个中文词各丢字：
「不**要**解全部层」「只解基**层**」「更高不**解析**」。

## 三、为什么规格被改了

提交 `2357e966`（`docs(zelto): index the four open defects and repair the R6 spec text`）
修好了这三处。

但**修复必须写进修复脚本**，不能靠人手改一次就完 ——
否则下一次有人从 GBK 环境里再写一遍同样的字，损坏会重新长出来。
`tools/fix_lost_characters.py` 的 `REPAIRS` 表里现在有这三行：

```python
"specs/slices/r6-svc-receive-vp9.md": [
    ("（不\ufffd\ufffd解全部层".encode("utf-8"), "（不要解全部层".encode("utf-8")),
    ("只解基\ufffd\ufffd）".encode("utf-8"),     "只解基层）".encode("utf-8")),
    ("更高不\ufffd\ufffd\ufffd）".encode("utf-8"), "更高不解析）".encode("utf-8")),
],
```

`tools/fix_lost_characters.py --check` 是 CI 门禁：
**规格里只要还有一个 U+FFFD，门禁就是红的。**
所以「把规格改回冻结时的字节」这条路是**堵死的** ——
那七个 U+FFFD 一回来，CI 立刻失败。

## 四、为什么不把它改回去（这是本记录的核心）

把规格还原成 `d76dc197…`，可以消掉 `spec.hash_mismatch`，
让 `zelto drift` 的这一个 error 变绿。**代价是：**

- 规格正文重新带上三个缺字的句子 —— 「只解基□」「更高不□□□」；
- CI 门禁 `tools/fix_lost_characters.py --check` 变红；
- 而且 `tools/fix_gbk_mojibake.py --check` 那一类编码守卫也会跟着红。

**两件事只能选一件：让追溯锚点对上，或者让规格可读。**
这里选了规格可读，理由是：

1. **frozenHash 的作用是「检出规格被改过」，不是「保证规格永远不变」。**
   一条**内容正确**的规格被修好，报一个 hash mismatch，
   是这个锚点在**如实工作** —— 它说的就是「这份规格在你签字之后动过」。
   隐藏这个事实才是滥用。

2. **签字覆盖的是「签字那一刻的规格」，而签字那一刻的规格是有缺陷的。**
   被签字的那份里有三个缺字句子。若把它当成不可动的圣物，
   就是在保护一个已知错误。

3. **改回去是一个假绿。**
   `zelto drift` 变绿了，但规格是坏的 —— 驾驶舱显示「一切正常」，
   而树上躺着一个 CI 门禁红的文件。**这是本项目最不该出现的那种状态**：
   工具说绿，事实说红。

## 五、`boundary.hash_mismatch` 的来源（与上面是两回事）

边界摘要（ADR-092）覆盖三样东西：写集、切片级 gateCommands、
**验收目录下的文件内容**。这里变的是第三样：

- V5（`ec408e65`）把配置键下沉到归属头后，
  `tests/acceptance/v1-4x-r6-svc/acceptance.test.cjs` 必须改
  （判据要改到归属头断言，见
  `specs/slices/amendments/v1.4x-track-r-config-key-relocation.amendment.md`）；
- 验收脚本改了 → 边界摘要变了 → `boundary.hash_mismatch`。

**这是预期行为**，不是缺陷：验收判据是冻结边界的一部分，
判据被改了就必须重新走一遍签字链。
四片（R1 / R2 / R4 / R6）都因此需要重新签字。

## 六、要真正消掉这两个 error，需要走的那条路

zelto 已经准备好了这条路（本仓库以前走过，
见 `specs/slices/v1-gm-srtp-profile.md` 与 ADR-082 的记录）：

    zelto sign r6-svc-receive-vp9 --revise --comment "规格的编码损坏已修复；判据随 V5 改到归属头"
    zelto freeze r6-svc-receive-vp9 --refreeze
    zelto gate r6-svc-receive-vp9
    zelto sign r6-svc-receive-vp9 --approve

事件流里会留下完整的一段：`sign.revised` → `spec.frozen` →
`gate.result` → `sign.approved` —— 不是事后补写的一段说明。

**这一步需要人的签字**，不能由工具代劳（ADR-094：拒绝和批准都是人的决定）。

## 七、当前状态与本次提交的关系

| 项 | 状态 |
|---|---|
| `spec.frozenHash` | **故意保持漂移**（`d76dc197…` → `ddcf3fe1…`） |
| 规格正文 | 已修复，三个中文词完整 |
| `tools/fix_lost_characters.py --check` | **绿**（本次提交后实测） |
| `spec.boundaryHash` | 因 V5 改判据而漂移，**待重新签字链消化** |
| 切片状态 | `completed`（签字已完成）；重签是**追加**动作，不是回退 |

**这份记录不替代重新签字链。** 它记录的是「为什么现在有两个 error」，
让读驾驶舱的人不必把这个状态误读成「有人偷偷改了规格」。

## 八、相关提交

| 提交 | 内容 |
|---|---|
| `3e8ef3b8` | `feat(r6-svc-receive-vp9): slice approved` —— 签字时的字节（含 7 个 U+FFFD） |
| `2357e966` | `docs(zelto): index the four open defects and repair the R6 spec text` —— 修复三处缺字 |
| `b880e3aa` | `fix(tools): give the lost-character detector a self-test` —— 守卫自身的自检 |
| `ec408e65` | `refactor(engine): sink the per-feature config keys into owner headers` —— V5，判据随它改 |
