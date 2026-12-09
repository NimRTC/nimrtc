# 版本分支 v1 / v2 / v5 的合并裁决（2026-12-08）

**状态**：✅ 已裁决 — **不合并**（内容已在 main；分支只作追溯锚点）
**日期**：2026-12-08
**相关**：`docs/plan/handoff-v1-v5-version-branches.md`、ADR-056（版本分支 = 追溯锚点，
ADR 文本在 zelto 仓 `D:\MyOpen\Zelto\docs\adr-056-version-level-branches.md`）、

## 一句话结论

`origin/version/v1`、`v2`、`v5` 的**产物代码早已通过 PR #91 / #102 以 squash 方式合入 `main`**；
剩下的只是**分支的原始 commit 链**（squash 重写了 main 的历史，所以分支 tip 不在 main 的祖先链上）。
按 ADR-056，版本分支 + tag 是**不可变的追溯锚点**，**不 rebase、不合并**。
因此本次「处理冲突」的正确动作是：**不产生合并 commit**，改为核对内容等价性。

## 裁决依据

### 1. 这三个分支的内容已经在 main 里

| 分支 | tip 日期 | 相对 main 领先的 commit | 分支独有文件（main 没有） |
|---|---|---|---|
| `version/v1` | 2026-11-14 | 77 | 283 |
| `version/v2` | 2026-11-14 | 82（**含 v1 全部**，`v1` 是 `v2` 的祖先） | 283 |
| `version/v5` | 2026-11-18 | 2 | 7 |

对 `v1`/`v2` 的 283 个「分支独有文件」逐个核对：

- **269 个** = `src/third_party/usrsctp/**` — 已被 **PR #80**（`refactor(sctp): remove the
  vendored usrsctp stack`，plan E7）**刻意删除**。删除理由（该 PR 正文）是「SCTP 数据面
  v1.2.0 就已从公开 selector 退役，`usrsctp` factory 在生产中早已不可达，剩下的只是
  每个平台都要付的构建死重」。**v1/v2 分支诞生于这次删除之前**，所以它们「有」这些文件。
- **8 个** = `src/engine/src/engine_rtcp_xr.{cpp,hpp}`、`video_sync_controller.{cpp,hpp}`
  → main 已有等价物：`src/modules/rtp/rtcp_xr.hpp` + `src/plugins/include/nimrtc/plugins/xr_report.hpp`
  （XR 走插件 seam）、`src/modules/video_sync/`（独立模块 + `src/plugins/video_sync.hpp`）。
- **2 个** = `src/modules/sctp/.../usrsctp_*.{hpp,cpp}` + `tests/test_sctp_usrsctp.cpp`
  → 同 PR #80 删除，理由同上。
- **2 个** = `tools/fix_cmake.py`、`tools/read_lines.py` → 硬编码绝对路径
  （`/Users/wufengzhang/NimRTC/...`）的一次性调试脚本，无移植价值，且违反根目录整洁规则。

### 2. 剩下的差异文件全部是 main 的**严格超集**

对 `v1`/`v2` 的 5 个切片签收提交逐个做「反向 apply」探测（把分支的补丁反向打进 main，
看是否还能干净应用）：

| 分支提交 | main 缺的文件 | 判定 |
|---|---|---|
| `5c2c55b3 feat(v1-game-source)` | 0 | main 超集（`capture_name` / `windows-wgc` / `avfoundation` 已在 main 改写形式存在） |
| `6f8c1071 feat(v1-video-processing)` | 0 | main 超集（`kDefaultSourceWidth/Height/Fps` 已在 main） |
| `dc2a6f67 feat(v2-input-binder)` | 0 | main 超集（`src/modules/rd_input/` 含 `ref_frame_binder` / `safety_filter` 等 7 个头 + 测试） |
| `56bfbdf3 feat(v2-ai-decision)` | 0 | main 超集（`ai_decision.hpp` 的「与 game source 的隐式契约」注释已在 main） |
| `b1e13a32 feat(v2-qoe-feed)` | 0 | main 超集（`src/modules/rd_qoe/` 目录结构完全相同，`qoe_metrics.hpp` **逐字节相同**） |
| `18138705 fix(remote-desktop)` | 0 | main 超集（`[rd_viewer] latency_ms p50=…` 输出已在 main） |

「分支独有行」逐行比对结果：所有差异文件里，v2 独有的**非注释代码行**在 main 都有等价物
（多为措辞改写，如 `cfg.video_capture_name` vs `cfg.video_capture_name = opts_.capture_name…`）。

### 3. `version/v5` 已被 main 完全覆盖

`v5` 只有 2 个 commit（`a387536c` + `d5981c3d`），逐文件比对：

- `specs/slices/v5-writeset-acceptance.md` → **与 main 逐字节相同**
- `tests/acceptance/v1-video-processing`、`v2-ai-decision`、`v4-ai-teammate`、`v4-voice-agent`
  → **与 main 逐字节相同**
- `tests/acceptance/v5-writeset-acceptance/acceptance.test.cjs` → main **更多**
  （main 多了 `writeset-ownership.cjs` 归属索引、`sliceBoundaryCommit` 签收边界阶梯、
  `isAggregateCommit` 汇总提交识别 —— 见 ADR-076 / ADR-085）
- `tests/acceptance/v5-writeset-acceptance/writeset-boundary.cjs` → main **更多**
  （main 有 v5 没有的 `sliceIdsWithSpecs` 三源并集、`sliceAncestors`、
  子模块 gitlink 豁免、归属过滤）

### 4. 直接合并会产生 159 个冲突，且大部分是「倒退」

在隔离 worktree（`build/_wt_v2`，基于 `origin/main`）实测 `git merge origin/version/v2 --no-commit`：
**159 个冲突文件**。逐类拆解：
- **架构回退**：src/modules/nvcodec/hw_composite_codec.hpp → main 已按 ADR-025 迁到
- **架构回退**：`src/modules/nvcodec/hw_composite_codec.hpp` → main 已按 ADR-025 迁到
`src/plugins/include/nimrtc/plugins/hw_composite_codec.hpp`（`hw_composite_codec` 这一部分已并入 `src/plugins`）。合并会把已完成的「模块 → 插件 seam」重构**撤回**。
  （`src/modules/nvcodec/` 目录本身仍在 main 里，19 个文件；消失的只是 `hw_composite_codec`。）
- **已删除的能力复活**：`src/engine/src/engine_rtcp_xr.cpp`、`video_sync_controller.cpp`
  → 会在 main 的 `src/modules/rtp/` + `src/modules/video_sync/` 之上**再加一层重复实现**。
- **死重复活**：整个 `src/third_party/usrsctp/`（269 文件，~5.5 MB）+ `nimrtc_vendor_usrsctp` target。
- **159 个冲突里绝大多数是「add/add」**（两边各自新增同一文件）——因为 squash 进 main 时
  重写了历史，git 失去了「同源」的线索，只能把文件判成互相新增。

## 为什么**不**合并（而不是「解决冲突后合并」）

1. **ADR-056**：版本分支 + tag `v1`…`v5` 是**不可变追溯锚点**。合并进 main 会产生
   「main 的祖先链里出现了被 squash 过的分支链」的混合历史，破坏锚点语义。
2. **内容已在 main**（见上）：合并不带来任何**新功能**，只会带来**重复实现 + 死重 + 架构回退**。
3. **无 rebase 原则**：`docs/plan/handoff-v1-v5-version-branches.md` 明确记录
   「**决定：不 rebase**」并已据此推送了 5 个分支。合并是比 rebase 更强的历史改写。
4. **`main` 受保护**：GitHub 分支规则 `GH013` 要求一切改动走 PR（15/15 status checks）。
   为「合一个已被 squash 进来的旧分支」而开 PR，会把 159 个冲突变成一次高风险、低收益的评审。

## 残留项（已确认可丢弃）

| 项 | 处置 |
|---|---|
| `origin/version/v1`, `v2`, `v5` | **保留在远端**，作为追溯锚点不动 |
| `src/third_party/usrsctp/**` + `nimrtc_vendor_usrsctp` | 不恢复（PR #80 的刻意删除） |
| `src/modules/sctp/usrsctp_*` + `tests/test_sctp_usrsctp.cpp` | 不恢复（同上） |
| `tools/fix_cmake.py`, `tools/read_lines.py` | 不恢复（硬编码个人路径的调试脚本） |
| `src/engine/src/engine_rtcp_xr.*`, `video_sync_controller.*` | 不恢复（main 有插件 seam / 独立模块的等价物） |

## 复核方法（可重跑）

```bash
# 1) v5 与 main 的逐文件字节比较
git diff --name-only origin/version/v5 origin/main \
  -- specs/slices/v5-writeset-acceptance.md \
     tests/acceptance/v5-writeset-acceptance/

# 2) v1/v2 与 main 的文件集差异（应只剩 usrsctp + 4 个已退役的实现）
git diff --name-status origin/version/v2 origin/main | grep '^D'

# 3) 确认 usrsctp 删除是有据可依的决策
git show f2b22d73 --stat
```

## 相关

- `docs/plan/handoff-v1-v5-version-branches.md` —— 推送 5 个版本分支的原始执行记录（含「不 rebase」决定）
- docs/adr-056-version-level-branches.md（zelto 仓 D:\MyOpen\Zelto\docs\）—— 版本分支/tag 作为追溯锚点
- `docs/adr/ADR-025-sdp-rtp-not-pluggable.md` —— 引擎层级的例外清单（`hw_composite_codec` 迁到 `plugins` 的依据）
- `docs/adr/ADR-076-writeset-slice-boundary.md`、`ADR-085-writeset-session-isolation.md` —— v5 写集判据（main 已远超 v5）
