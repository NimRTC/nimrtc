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
//
// 首次交付时仓库里没有任何 wasm preset。之后 emsdk 装好、spike 实测通过，
// wasm preset 才随 CI leg 一起落地（spec 已同批修订）。所以这条现在断言：
// 若存在名为 wasm 的 preset，它必须指向已提交的工具链文件，而不是装饰。
// ---------------------------------------------------------------------------
test('CMakePresets.json 的 wasm preset（若有）指向已提交的工具链文件', () => {
  const presets = JSON.parse(read(path.join(ROOT, 'CMakePresets.json')));
  const wasm = presets.configurePresets.find((p) => p.name === 'wasm');
  if (!wasm) return; // 没有 preset 也算过：不加配置不了的 preset
  assert.ok(wasm.toolchainFile, 'wasm preset 必须声明 toolchainFile');
  const toolchain = wasm.toolchainFile.replace('${sourceDir}', ROOT).replace(/\//g, path.sep);
  assert.ok(fs.existsSync(toolchain), `工具链文件不存在: ${toolchain}`);
});

// ---------------------------------------------------------------------------
// 验收标准 5：没有遗留 test.todo。
// ---------------------------------------------------------------------------
test('验收文件没有遗留的 test.todo', () => {
  const self = fs.readFileSync(__filename, 'utf8');
  assert.doesNotMatch(self, /test\.todo\s*\(/);
});
