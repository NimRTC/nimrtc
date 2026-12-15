# Slice: c1b-stats-viewer

## Spec

**计划的 C1 第二半（`docs/plan/v1.4x-base-capabilities-plan.md` §1 C1）。**
`c1-stats-inspector` 已把 `stats_snapshot()` 落成 JSONL；本片补上消费端：
一个零依赖的静态查看页，把 JSONL 渲染成随时间变化的曲线（类比
`chrome://webrtc-internals` 的图表）。

来源：只读 `docs/plan/v1.4x-base-capabilities-plan.md` §1 C1；
字段清单见 `docs/api/stats_field_reference.md`。

## Summary

查看器 = 一个纯函数模块（解析 JSONL → 每字段的序列）+ 一个静态 HTML 页。

## 目标

1. 新增 `examples/stats-dump/viewer/series.mjs`：导出
   `parseJsonl(text)`（逐行解析，返回 `{side, seq, time_us, entries}` 数组）
   与 `toSeries(lines)`（转成 `field -> [{t_us, value}]`，按 seq 排序）。
   纯函数，无 DOM 依赖。
2. 新增 `examples/stats-dump/viewer/index.html`：文件选择器读取 JSONL，
   用 `<canvas>` 为选中字段画折线（时间轴 = time_us），字段列表来自数据。
3. 新增 `examples/stats-dump/viewer/series.test.mjs`：`node --test` 直接跑
   纯函数（用固定的小样本 JSONL，断言解析、排序、未知字段忽略）。
4. 在 `examples/stats-dump/README.md` 增加查看器用法一节。

## 与其它片的边界（本片**不做**）

- **不做** 弱网竞技场（C1 第三半）。
- **不做** 服务器端渲染或打包工具链 —— 页面直接双击打开即可用。
- **不做** 修改 stats-dump 示例的输出格式。

## 范围

- `examples/stats-dump/viewer/series.mjs`（新）
- `examples/stats-dump/viewer/index.html`（新）
- `examples/stats-dump/viewer/series.test.mjs`（新）
- `examples/stats-dump/README.md`
- `tests/acceptance/c1b-stats-viewer/**`

> **只读清单**（分开成条）：
>
> - 只读 `examples/stats-dump/stats-dump.cpp` —— 输出格式不动
> - 只读 `docs/api/stats_field_reference.md` —— 字段清单不改
> - 只读 `src/engine/**` —— 引擎不改

## 设计

`series.mjs` 不碰 DOM，浏览器与 node 都能 import：`index.html` 用
`<script type="module">` 引用它，测试用 `node --test` 引用它。图表用
原生 canvas，一字段一色，悬停显示数值；文件由 `<input type="file">` 读入，
不经过服务器。这样查看器零依赖、离线可用，且核心逻辑可被验收测试覆盖。

## 验收标准

1. `series.mjs` 导出 `parseJsonl` 与 `toSeries`。
   验证方式：验收脚本 import 并断言 typeof function。
2. 固定样本：3 行 JSONL（含两行同字段、一行不同 side）解析出 3 条记录，
   `toSeries` 得到按 seq 升序的字段序列，缺失字段不产生空点。
   验证方式：验收脚本运行断言。
3. 坏行（非 JSON）被跳过而不是抛错，返回的有效行数正确。
   验证方式：验收脚本运行断言。
4. `index.html` 引用 `series.mjs` 且不引用任何外部 CDN。
   验证方式：验收脚本读文件断言。
5. 验收文件没有遗留 `test.todo`。

## Checklists

- [ ] `series.mjs` 纯函数 + 单测
- [ ] `index.html` canvas 查看页
- [ ] `examples/stats-dump/README.md` 查看器用法
- [ ] 验收套件绿

## 归属

**`1.4.x` Track C**（`docs/plan/v1.4x-base-capabilities-plan.md` C1 第二半）。
