// 验收测试 —— 切片 c1b-stats-viewer
//
// 查看器分两半：纯函数（series.mjs，可被 node 直接测）与静态页
// （index.html，只能静态断言）。两类都验。
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { pathToFileURL } = require('node:url');

const ROOT = path.resolve(__dirname, '..', '..', '..');
const VIEWER = path.join(ROOT, 'examples', 'stats-dump', 'viewer');

async function loadSeries() {
  return import(pathToFileURL(path.join(VIEWER, 'series.mjs')).href);
}

// ---------------------------------------------------------------------------
// 验收标准 1：series.mjs 导出 parseJsonl 与 toSeries。
// ---------------------------------------------------------------------------
test('series.mjs 导出 parseJsonl 与 toSeries', async () => {
  const m = await loadSeries();
  assert.equal(typeof m.parseJsonl, 'function');
  assert.equal(typeof m.toSeries, 'function');
});

// ---------------------------------------------------------------------------
// 验收标准 2 + 3：固定样本解析、排序、缺字段留空、坏行跳过。
// ---------------------------------------------------------------------------
const SAMPLE = [
  '{"side":"offerer","seq":1,"time_us":100,"entries":{"a":1,"b":10}}',
  '{"side":"offerer","seq":2,"time_us":200,"entries":{"a":3}}',
  '{"side":"answerer","seq":2,"time_us":200,"entries":{"a":7}}',
  'broken line',
  '{"side":"offerer","seq":3,"time_us":300,"entries":{"b":5}}',
].join('\n');

test('样本：坏行被跳过，有效记录全部保留', async () => {
  const { parseJsonl } = await loadSeries();
  const lines = parseJsonl(SAMPLE);
  assert.equal(lines.length, 4);
});

test('样本：字段序列按 seq 升序，缺字段不产生空点', async () => {
  const { parseJsonl, toSeries } = await loadSeries();
  const series = toSeries(parseJsonl(SAMPLE));
  assert.deepEqual(series.a.map((p) => p.value), [1, 3, 7]);
  assert.deepEqual(series.b.map((p) => p.value), [10, 5]);
});

// ---------------------------------------------------------------------------
// 验收标准 4：index.html 引用 series.mjs，且不依赖外部 CDN。
// ---------------------------------------------------------------------------
test('index.html 引用 series.mjs 且没有外部资源', () => {
  const html = fs.readFileSync(path.join(VIEWER, 'index.html'), 'utf8');
  assert.match(html, /from\s+'\.\/series\.mjs'/);
  assert.doesNotMatch(html, /https?:\/\//,
    '查看器不得引用任何外部 CDN / 远程资源（离线可用是本片的设计）');
});

// ---------------------------------------------------------------------------
// 验收标准 5：没有遗留 test.todo。
// ---------------------------------------------------------------------------
test('验收文件没有遗留的 test.todo', () => {
  const self = fs.readFileSync(__filename, 'utf8');
  assert.doesNotMatch(self, /test\.todo\s*\(/);
});
