// 验收测试 —— 切片 c6b-mobile-decision
//
// 本片记录 owner 决策：移动端要做，先做 Android；iOS 需要 macOS。
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..', '..', '..');
const DOC = path.join(ROOT, 'docs', 'plan', 'mobile-platform.md');

function read(abs) {
  assert.ok(fs.existsSync(abs), `文件不存在: ${abs}`);
  return fs.readFileSync(abs, 'utf8').replace(/\r\n/g, '\n');
}

// ---------------------------------------------------------------------------
// 验收标准 1：决策是 Yes。
// ---------------------------------------------------------------------------
test('mobile-platform.md 的 owner 决策是 Yes', () => {
  const doc = read(DOC);
  assert.match(doc, /## The owner decision/);
  assert.match(doc, /\*\*Yes\*\*/);
  assert.doesNotMatch(doc, /\*\*Pending\*\*/);
});

// ---------------------------------------------------------------------------
// 验收标准 2：先 Android，iOS 需要 macOS。
// ---------------------------------------------------------------------------
test('mobile-platform.md 写明先做 Android、iOS 需要 macOS', () => {
  const doc = read(DOC);
  assert.match(doc, /Android/);
  assert.match(doc, /macOS|Mac/);
});

// ---------------------------------------------------------------------------
// 验收标准 3：OHOS 仍划在决策之外。
// ---------------------------------------------------------------------------
test('mobile-platform.md 明确 OHOS 不在本决策内', () => {
  const doc = read(DOC);
  assert.match(doc, /OHOS is \*\*not\*\* an item here|OHOS[\s\S]{0,200}not[\s\S]{0,60}part of/);
});

// ---------------------------------------------------------------------------
// 验收标准 4：没有新增移动端 preset。
// ---------------------------------------------------------------------------
test('CMakePresets.json 没有 ios / android 配置 preset', () => {
  const presets = JSON.parse(read(path.join(ROOT, 'CMakePresets.json')));
  const names = presets.configurePresets.map((p) => p.name.toLowerCase());
  for (const bad of ['ios', 'android']) {
    assert.ok(!names.some((n) => n.startsWith(bad)),
      `实施是后续切片，不应出现 ${bad} preset`);
  }
});

// ---------------------------------------------------------------------------
// 验收标准 5：没有遗留 test.todo。
// ---------------------------------------------------------------------------
test('验收文件没有遗留的 test.todo', () => {
  const self = fs.readFileSync(__filename, 'utf8');
  assert.doesNotMatch(self, /test\.todo\s*\(/);
});
