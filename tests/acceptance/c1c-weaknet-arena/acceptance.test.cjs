// 验收测试 —— 切片 c1c-weaknet-arena
//
// 竞技场 = 网格测量（python，已提交的 JSON 捕获）+ 纯函数渲染层
// （arena.mjs，可被 node 直接测）+ 静态页（arena.html，只能静态断言）。
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { pathToFileURL } = require('node:url');

const ROOT = path.resolve(__dirname, '..', '..', '..');
const VIEWER = path.join(ROOT, 'examples', 'stats-dump', 'viewer');
const CAPTURE = path.join(ROOT, 'docs', 'benchmarks', 'v1.4x-weaknet-arena.json');

async function loadArena() {
  return import(pathToFileURL(path.join(VIEWER, 'arena.mjs')).href);
}

// ---------------------------------------------------------------------------
// 验收标准 1：测量脚本的覆盖参数与网格导出（静态检查 + 缺省行为不变）。
// ---------------------------------------------------------------------------
test('measure_loss_layers.py 定义了 --loss / --jitter / --grid-json', () => {
  const src = fs.readFileSync(path.join(ROOT, 'tools', 'measure_loss_layers.py'), 'utf8');
  assert.match(src, /"--loss"/);
  assert.match(src, /"--jitter"/);
  assert.match(src, /"--grid-json"/);
  // The overrides default to None: an invocation without them measures the
  // committed hostile profile exactly as R7 did.
  assert.match(src, /"--loss", type=float, default=None/);
  assert.match(src, /"--jitter", type=float, default=None/);
});

// ---------------------------------------------------------------------------
// 验收标准 2：arena.mjs 导出四个纯函数。
// ---------------------------------------------------------------------------
test('arena.mjs 导出 parseArena / nearestPoint / overlay / metricSeries', async () => {
  const m = await loadArena();
  for (const fn of ['parseArena', 'nearestPoint', 'overlay', 'metricSeries']) {
    assert.equal(typeof m[fn], 'function', `${fn} 必须是函数`);
  }
});

// ---------------------------------------------------------------------------
// 验收标准 3：固定样本的吸附与排序。
// ---------------------------------------------------------------------------
const SAMPLE = {
  schema: 'nimrtc-weaknet-arena/1',
  grid: { loss_pct: [0, 5], jitter_ms: [0, 40] },
  configs: ['rtx_only', 'rtx_fec'],
  metrics: ['freeze_count'],
  points: [
    { loss_pct: 5, jitter_ms: 40, results: { rtx_only: { freeze_count: 276 }, rtx_fec: { freeze_count: 36 } } },
    { loss_pct: 0, jitter_ms: 0, results: { rtx_only: { freeze_count: 0 }, rtx_fec: { freeze_count: 0 } } },
    { loss_pct: 0, jitter_ms: 40, results: { rtx_only: { freeze_count: 1 }, rtx_fec: { freeze_count: 1 } } },
  ],
};

test('样本：nearestPoint 吸附到最近网格点，并列取较小的丢包', async () => {
  const { parseArena, nearestPoint } = await loadArena();
  const arena = parseArena(SAMPLE);
  const p = nearestPoint(arena, 4.9, 39);
  assert.equal(p.loss_pct, 5);
  assert.equal(p.jitter_ms, 40);
  // (0,0) and (0,40) are equidistant in loss; jitter decides, then low.
  assert.equal(nearestPoint(arena, 0, 20).jitter_ms, 0);
});

test('样本：metricSeries 按 loss 再 jitter 升序，并保留每条基线', async () => {
  const { parseArena, metricSeries } = await loadArena();
  const s = metricSeries(parseArena(SAMPLE), 'freeze_count');
  assert.deepEqual(s.xs.map((x) => x.loss_pct), [0, 0, 5]);
  assert.deepEqual(s.xs.map((x) => x.jitter_ms), [0, 40, 40]);
  assert.deepEqual(s.series.rtx_only, [0, 1, 276]);
  assert.deepEqual(s.series.rtx_fec, [0, 1, 36]);
});

// ---------------------------------------------------------------------------
// 验收标准 4：arena.html 引用 arena.mjs 且没有外部资源。
// ---------------------------------------------------------------------------
test('arena.html 引用 arena.mjs 且没有外部 CDN', () => {
  const html = fs.readFileSync(path.join(VIEWER, 'arena.html'), 'utf8');
  assert.match(html, /from\s+'\.\/arena\.mjs'/);
  assert.doesNotMatch(html, /https?:\/\//,
    '竞技场页面必须离线可用，不引用远程资源');
});

// ---------------------------------------------------------------------------
// 验收标准 5：已提交的网格捕获。
// ---------------------------------------------------------------------------
test('docs/benchmarks/v1.4x-weaknet-arena.json 是完整的网格捕获', () => {
  const doc = JSON.parse(fs.readFileSync(CAPTURE, 'utf8'));
  assert.equal(doc.schema, 'nimrtc-weaknet-arena/1');
  assert.equal(doc.points.length, 16, '4 个丢包档 × 4 个抖动档');
  assert.deepEqual(doc.configs, ['rtx_only', 'rtx_fec', 'rtx_fec_simulcast']);
  assert.equal(doc.metrics.length, 5);
  for (const p of doc.points) {
    for (const c of doc.configs) {
      assert.ok(p.results[c], `网格点 ${p.loss_pct}/${p.jitter_ms} 缺少 ${c}`);
      for (const m of doc.metrics) {
        assert.equal(typeof p.results[c][m], 'number',
          `网格点 ${p.loss_pct}/${p.jitter_ms} 的 ${c}.${m} 不是数字`);
      }
    }
  }
});

// ---------------------------------------------------------------------------
// 验收标准 6：没有遗留 test.todo。
// ---------------------------------------------------------------------------
test('验收文件没有遗留的 test.todo', () => {
  const self = fs.readFileSync(__filename, 'utf8');
  assert.doesNotMatch(self, /test\.todo\s*\(/);
});
