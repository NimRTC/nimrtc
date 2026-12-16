// 验收测试 —— 切片 v1-4-3-bwe-default-decision (WP-3)
// 多 profile 工件含三估计器数字与明确决策，决策与 engine.hpp 默认一致。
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

test('决策工件含三估计器与逐 profile 数字', () => {
  const doc = read('docs/benchmarks/v1.4.3-bwe-default-decision.md');
  for (const name of ['aimd', 'goog-cc', 'goog-cc-startup']) {
    assert.ok(doc.includes(name), `工件必须包含 ${name}`);
  }
  assert.match(doc, /p95/i, '工件必须给出 p95 延迟');
});

test('工件含明确决策句', () => {
  const doc = read('docs/benchmarks/v1.4.3-bwe-default-decision.md');
  assert.match(doc, /Decision:|结论[：:]|决策[：:]/, '必须有明确决策句');
  assert.match(doc, /default|默认/, '决策句必须谈默认值');
});

test('决策与 engine.hpp 的 bwe_name 默认一致', () => {
  const doc = read('docs/benchmarks/v1.4.3-bwe-default-decision.md');
  const hpp = read('src/engine/include/nimrtc/engine/engine.hpp');
  const m = hpp.match(/std::string bwe_name = "([^"]+)";/);
  assert.ok(m, '找不到 bwe_name 默认值');
  // 不改默认：工件必须声明不改且默认仍 aimd；改默认则工件须点名新默认值源头。
  if (m[1] === 'aimd') {
    assert.match(doc, /no change|不改|keep/i, '默认仍 aimd 时工件须声明不改');
  } else {
    assert.ok(doc.includes(m[1]), '默认已改时工件须点名新默认值');
  }
});

test('CHANGELOG [Unreleased] 有 BWE 决策条目', () => {
  const cl = read('CHANGELOG.md');
  const unreleased = cl.slice(0, cl.indexOf('## [1.'));
  assert.match(unreleased, /BWE/, 'Unreleased 段须有 BWE 条目');
});

test('验收文件没有遗留的 test.todo', () => {
  const self = fs.readFileSync(__filename, 'utf8');
  assert.doesNotMatch(self, /test\.todo\s*\(/);
});
