// 验收测试 —— 切片 v1-4-3-rd-m2-closeout (WP-4)
// AEC 证据对账、input-to-photon 量测工具与工件、CHANGELOG 条目。
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..', '..', '..');

function read(rel) {
  const abs = path.join(ROOT, rel);
  assert.ok(fs.existsSync(abs), `文件不存在: ${rel}`);
  return fs.readFileSync(abs, 'utf8').replace(/\r\n/g, '\n');
}

test('远程桌面计划 AEC 条目链证据路径且证据文件存在', () => {
  const plan = read('docs/plan/remote-desktop-plan.md');
  assert.match(plan, /aec-erle-results\.md/, '计划须链 ERLE 证据');
  assert.ok(fs.existsSync(path.join(ROOT, 'docs/interop/aec-erle-results.md')),
    '证据文件 docs/interop/aec-erle-results.md 必须存在');
  assert.match(plan, /linux-apm \/ real 3A/, '计划须点名量测 CI 腿');
});

test('量测工具落盘且走 loopback 与 timeline', () => {
  const py = read('tools/measure_input_to_photon.py');
  assert.match(py, /loopback/i);
  assert.match(py, /timeline|Timeline/);
});

test('量测工件含百分位数字与量测/模型标注', () => {
  const doc = read('docs/benchmarks/v1.4.3-input-to-photon.md');
  assert.match(doc, /p95|percentile/i);
  assert.match(doc, /measured|量测/i);
  assert.match(doc, /model|模型/i);
});

test('CHANGELOG [Unreleased] 有本片条目', () => {
  const cl = read('CHANGELOG.md');
  const unreleased = cl.slice(0, cl.indexOf('## [1.'));
  assert.match(unreleased, /input-to-photon|AEC/i, 'Unreleased 段须有本片条目');
});

test('验收文件没有遗留的 test.todo', () => {
  const self = fs.readFileSync(__filename, 'utf8');
  assert.doesNotMatch(self, /test\.todo\s*\(/);
});
