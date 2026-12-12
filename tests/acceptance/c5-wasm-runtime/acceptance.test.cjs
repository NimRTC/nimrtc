// 验收测试 —— 切片 c5-wasm-runtime
//
// 本片是可研：后端决策被记录、阻塞被如实写明、且没有留下配置不了的 preset。
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..', '..', '..');
const DOC = path.join(ROOT, 'docs', 'plan', 'wasm-runtime.md');

function read(abs) {
  assert.ok(fs.existsSync(abs), `文件不存在: ${abs}`);
  return fs.readFileSync(abs, 'utf8').replace(/\r\n/g, '\n');
}

// ---------------------------------------------------------------------------
// 验收标准 1：两个后端决策被记录。
// ---------------------------------------------------------------------------
test('wasm-runtime.md 记录 wolfSSL 与 libjuice 后端决策', () => {
  const doc = read(DOC);
  assert.match(doc, /wolfSSL/);
  assert.match(doc, /libjuice/);
  assert.match(doc, /## The two seam decisions/);
});

// ---------------------------------------------------------------------------
// 验收标准 2：第一个演示目标是「一页两引擎」。
// ---------------------------------------------------------------------------
test('wasm-runtime.md 明确第一个演示目标是一页两引擎', () => {
  const doc = read(DOC);
  assert.match(doc, /two engines in one page/i);
});

// ---------------------------------------------------------------------------
// 验收标准 3：阻塞被如实记录。
// ---------------------------------------------------------------------------
test('wasm-runtime.md 记录 wasm 构建的阻塞', () => {
  const doc = read(DOC);
  assert.match(doc, /emscripten/i);
  // The spike ran with emsdk installed, so the record is now the
  // engine-level blocker; a host without emcc still counts.
  assert.match(doc, /msquic|blocking|emcc is not on/i);
});

// ---------------------------------------------------------------------------
// 验收标准 4：没有留下配置不了的 wasm preset。
// ---------------------------------------------------------------------------
test('CMakePresets.json 没有名为 wasm 的 configure preset', () => {
  const presets = JSON.parse(read(path.join(ROOT, 'CMakePresets.json')));
  const names = presets.configurePresets.map((p) => p.name);
  assert.ok(!names.includes('wasm'),
    'wasm preset 只有在有 emcc 的主机上验证过才能加');
});

// ---------------------------------------------------------------------------
// 验收标准 5：没有遗留 test.todo。
// ---------------------------------------------------------------------------
test('验收文件没有遗留的 test.todo', () => {
  const self = fs.readFileSync(__filename, 'utf8');
  assert.doesNotMatch(self, /test\.todo\s*\(/);
});
