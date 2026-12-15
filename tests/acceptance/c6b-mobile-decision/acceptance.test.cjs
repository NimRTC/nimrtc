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
// 验收标准 4：本片没有新增移动端 preset。
//
// The decision slice itself added no preset.  C7 (Android) and C9 (iOS)
// later landed `android-arm64` and `ios-arm64`, so the original "no such
// preset may exist" form became a lie the moment the implementation
// arrived — C9's spec §只读清单 explicitly hands this assertion to those
// slices to update against the facts.  What is still worth locking is the
// invariant the decision slice actually cared about: each preset is
// *owned* by the slice that introduced it, i.e. it is declared in that
// slice's spec too.  A preset nobody's spec claims is the real smell.
// ---------------------------------------------------------------------------
test('移动端 preset 只由声明它的切片提供（C7 / C9）', () => {
  const presets = JSON.parse(read(path.join(ROOT, 'CMakePresets.json')));
  const names = presets.configurePresets.map((p) => p.name.toLowerCase());

  // c6b picks no winner and adds nothing: the decision alone leaves the
  // tree unchanged.
  const owners = { android: 'c7-android-enablement.md', ios: 'c9-mobile-runtime.md' };
  for (const [bad, specFile] of Object.entries(owners)) {
    const present = names.some((n) => n.startsWith(bad));
    const spec = read(path.join(ROOT, 'specs', 'slices', specFile));
    const claimed = spec.toLowerCase().includes(`${bad}-arm64`);
    // Both directions matter: a preset whose owning spec does not claim it
    // is unowned drift in the build config.
    assert.equal(present, claimed,
      `${bad}-arm64 preset 与 ${specFile} 的声明必须一致（present=${present}, claimed=${claimed}）`);
  }
});

// ---------------------------------------------------------------------------
// 验收标准 5：没有遗留 test.todo。
// ---------------------------------------------------------------------------
test('验收文件没有遗留的 test.todo', () => {
  const self = fs.readFileSync(__filename, 'utf8');
  assert.doesNotMatch(self, /test\.todo\s*\(/);
});
