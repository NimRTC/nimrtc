# Slice: c1c-weaknet-arena

## Spec

**计划的 C1 第三半（`docs/plan/v1.4x-base-capabilities-plan.md` §1 C1）。**
R7 已经产出 `docs/benchmarks/v1.4x-loss-layers.md`：单一 hostile profile 上
三条基线（RTX-only / RTX+FEC / RTX+FEC+simulcast）并排。本片把它变成
**竞技场**：同一确定性模型上扫一个 丢包 × 抖动的网格，并给一个带滑块的
静态页面把三条基线叠在同一张图上。

来源：只读 `docs/plan/v1.4x-base-capabilities-plan.md` §1 C1、
`docs/benchmarks/v1.4x-loss-layers.md`（R7 的已提交工件）。

## Summary

网格测量（`tools/measure_loss_layers.py` 新增参数）+ 竞技场页面
（`examples/stats-dump/viewer/arena.mjs` / `arena.html`）+ 一份已提交的
网格捕获 JSON。

## 目标

1. `tools/measure_loss_layers.py` 新增 `--loss PCT` / `--jitter MS`
   覆盖参数（缺省值不变，R7 工件仍可复现）与 `--grid-json PATH`：
   对 丢包 ∈ {0, 2, 5, 10}% × 抖动 ∈ {0, 20, 40, 100} ms 的每个点跑一轮
   种子化模型，写出 `nimrtc-weaknet-arena/1` schema 的 JSON。
2. 新增 `examples/stats-dump/viewer/arena.mjs`：纯函数
   `parseArena(json)`、`nearestPoint(arena, lossPct, jitterMs)`、
   `overlay(point)`（返回三条基线 × 每指标的数值）与
   `metricSeries(arena, metric)`（按 loss 再 jitter 排序的每条基线序列）。
3. 新增 `examples/stats-dump/viewer/arena.html`：两个滑块（丢包 / 抖动，
   吸附到网格点）+ canvas 叠加三条基线的 `freeze_count` 与
   `p95_latency_ms`；JSON 由文件选择器读入，零外部依赖。
4. 新增 `examples/stats-dump/viewer/arena.test.mjs`（`node --test`）：固定
   小样本 JSON，断言解析、最近点吸附、序列排序。
5. 提交 `docs/benchmarks/v1.4x-weaknet-arena.json`（网格捕获）。

## 与其它片的边界（本片**不做**）

- **不做** 修改 R7 的工件或它的判定（`docs/benchmarks/v1.4x-loss-layers.md`）。
- **不做** 真实双机演练（那是只读 `specs/slices/v3-weaknet-verdict.md` 的范围）。
- **不做** 修改只读 `examples/stats-dump/viewer/series.mjs`（统计查看器）。

> **只读清单**（分开成条）：
>
> - 只读 `docs/plan/v1.4x-base-capabilities-plan.md` —— 计划不改
> - 只读 `docs/benchmarks/v1.4x-loss-layers.md` —— R7 工件不改
> - 只读 `tools/test_measure_loss_layers.py` —— R7 自测不改
> - 只读 `examples/stats-dump/viewer/series.mjs` —— 统计查看器不改

## 范围

- `tools/measure_loss_layers.py`
- `examples/stats-dump/viewer/arena.mjs`（新）
- `examples/stats-dump/viewer/arena.html`（新）
- `examples/stats-dump/viewer/arena.test.mjs`（新）
- `docs/benchmarks/v1.4x-weaknet-arena.json`（新，网格捕获）
- `tests/acceptance/c1c-weaknet-arena/**`

## 设计

竞技场不重新发明测量：它复用 R7 的确定性模型，只是把「一个 profile」
变成「一个网格」，并把结果交给一个纯函数模块渲染。页面与统计查看器
同一路数（文件选择器 + canvas + 无外部依赖），`arena.mjs` 不碰 DOM，
所以浏览器与 `node --test` 都能跑。滑块只在网格点上取值，避免插值出
模型没有测过的数字。

## 验收标准

1. `tools/measure_loss_layers.py` 定义 `--loss`、`--jitter` 与
   `--grid-json` 三个参数，且缺省值不改变 R7 的行为。
   验证方式：验收脚本读源码断言参数定义，并跑 `--no-write` 确认仍输出工件。
2. `arena.mjs` 导出 `parseArena`、`nearestPoint`、`overlay`、`metricSeries`。
   验证方式：验收脚本 import 并断言 typeof function。
3. 固定小样本：`nearestPoint` 对滑块值吸附到最近的网格点（并列时取较小
   的丢包、再取较小的抖动），`metricSeries` 的序列按 loss 再 jitter 升序。
   验证方式：验收脚本运行断言。
4. `arena.html` 引用 `arena.mjs` 且不引用任何外部 CDN。
   验证方式：验收脚本读文件断言。
5. 提交的 `docs/benchmarks/v1.4x-weaknet-arena.json` 是
   `nimrtc-weaknet-arena/1` schema，含 16 个网格点、三条基线与五个指标。
   验证方式：验收脚本解析 JSON 断言。
6. 验收文件没有遗留 `test.todo`。

## Checklists

- [ ] 测量脚本的覆盖参数与网格导出
- [ ] `arena.mjs` 纯函数 + 单测
- [ ] `arena.html` 滑块叠加页
- [ ] 网格捕获 JSON 已提交
- [ ] 验收套件绿

## 归属

**`1.4.x` Track C**（`docs/plan/v1.4x-base-capabilities-plan.md` C1 第三半）。
