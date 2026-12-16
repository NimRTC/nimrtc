// 验收测试 —— 切片 v1-4-3-wasm-interactive-demo (WP-1)
// getUserMedia 媒体桥、WebTransport 通道、无头往返检查、页面诚实声明。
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

test('media-bridge 调用 getUserMedia 且桥接音频与视频轨道', () => {
  const js = read('examples/wasm-demo/www/media-bridge.js');
  assert.match(js, /getUserMedia/);
  assert.match(js, /audio/);
  assert.match(js, /video/);
});

test('桥接走既有 WebTransport 会话接口', () => {
  const js = read('examples/wasm-demo/www/media-bridge.js');
  assert.match(js, /WebTransport|webTransport|WT/i);
});

test('无头往返检查进 wasm CI 腿或 README 写明手动命令', () => {
  const ciPath = path.join(ROOT, '.github/workflows/ci.yml');
  const ci = fs.readFileSync(ciPath, 'utf8').replace(/\r\n/g, '\n');
  const readme = read('examples/wasm-demo/README.md');
  const inCi = /wasm_wt_client_e2e|wasm.*demo|interactive/i.test(ci);
  const inReadme = /headless|getUserMedia/i.test(readme);
  assert.ok(inCi || inReadme, 'CI 或 README 必须给出无头往返检查的落点');
});

test('页面明说不支持浏览器原始 UDP ICE', () => {
  const html = read('examples/wasm-demo/www/index.html');
  assert.match(html, /no raw UDP|无原始 UDP|no UDP/i);
});

test('验收文件没有遗留的 test.todo', () => {
  const self = fs.readFileSync(__filename, 'utf8');
  assert.doesNotMatch(self, /test\.todo\s*\(/);
});
