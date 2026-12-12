// 验收测试 —— 切片 c6-mobile-platform
//
// 本片的完成标准是「决策材料齐备」：范围写清楚，决策不冒充已定，OHOS 划在外。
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
// 验收标准 1：范围表覆盖 iOS 与 Android。
// ---------------------------------------------------------------------------
test('mobile-platform.md 含 iOS 与 Android 两列的范围表', () => {
  const doc = read(DOC);
  assert.match(doc, /\|\s*Area\s*\|\s*iOS\s*\|\s*Android\s*\|/,
    '范围表必须有 iOS 与 Android 两列');
  assert.match(doc, /MediaCodec/);
  assert.match(doc, /VideoToolbox/);
});

// ---------------------------------------------------------------------------
// 验收标准 2：owner 决策已给出（Yes），且写明先做 Android。
// ---------------------------------------------------------------------------
test('mobile-platform.md 的 owner 决策是 Yes，且先做 Android', () => {
  const doc = read(DOC);
  assert.match(doc, /## The owner decision/);
  assert.match(doc, /\*\*Yes\*\*/, 'owner 已决定：移动端是产品目标');
  assert.doesNotMatch(doc, /\*\*Pending\*\*/, '决策不再是待定');
  assert.match(doc, /Android/, '文档必须写明先做 Android');
  assert.match(doc, /macOS|Mac/, '文档必须写明 iOS 需要 macOS');
});

// ---------------------------------------------------------------------------
// 验收标准 3：OHOS 划在本决策之外。
// ---------------------------------------------------------------------------
test('mobile-platform.md 明确 OHOS 不在本决策内', () => {
  const doc = read(DOC);
  assert.match(doc, /OHOS is \*\*not\*\* an item here|OHOS[\s\S]{0,200}not[\s\S]{0,60}part of/,
    '必须说明 OHOS 是独立轨道');
});

// ---------------------------------------------------------------------------
// 验收标准 4：移动端 preset 的**决策状态**。
//
// 本片交付时（决策为 Pending）这里断言的是「仓库没有移动端 preset」。
// 那条断言在 C7（`android-arm64`）落地的那一刻就已经不成立了，并且此后
// 一直是缺的 —— 一条永远为假的断言不会保护什么，只会让套件常年发红。
// 决策既已给出（C6-1 = Yes），这里改锁决策的**后果**：C7 的 Android preset
// 必须在，且 C9 的 iOS preset 与任何将来的移动端 preset 都要走同一条命名
// 约定（`android-*` / `ios-*`），这样 `ctest` 与 CI 的 grep 才有一致的锚点。
// 改动与本片 spec 的「验收标准 4」一起提交。
// ---------------------------------------------------------------------------
test('移动端 preset 遵循 android-* / ios-* 命名', () => {
  const presets = JSON.parse(read(path.join(ROOT, 'CMakePresets.json')));
  const names = presets.configurePresets.map((p) => p.name.toLowerCase());
  assert.ok(names.includes('android-arm64'),
    'C7 已落地，android-arm64 必须在（决策 Yes 的第一个后果）');
  for (const n of names) {
    if (!n.startsWith('android') && !n.startsWith('ios')) continue;
    assert.match(n, /^(android|ios)-[a-z0-9_]+$/,
      `移动端 preset 必须写成 <platform>-<abi>: ${n}`);
  }
});

// ---------------------------------------------------------------------------
// 验收标准 5：没有遗留 test.todo。
// ---------------------------------------------------------------------------
test('验收文件没有遗留的 test.todo', () => {
  const self = fs.readFileSync(__filename, 'utf8');
  assert.doesNotMatch(self, /test\.todo\s*\(/);
});
