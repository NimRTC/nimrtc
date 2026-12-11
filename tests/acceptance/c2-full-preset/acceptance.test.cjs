// 验收测试 —— 切片 c2-full-preset
//
// 本片的实质是**多一条路，不改默认值**。所以验收必须同时证明两件事：
// full preset 真的打开了编解码器，而 CMakeLists 的默认值**没有**被顺手翻转。
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..', '..', '..');

function read(rel) {
  const abs = path.join(ROOT, rel);
  assert.ok(fs.existsSync(abs), `源文件不存在: ${rel}`);
  return fs.readFileSync(abs, 'utf8').replace(/\r\n/g, '\n');
}

const presets = () => JSON.parse(read('CMakePresets.json'));

// ---------------------------------------------------------------------------
// 验收标准 1：full 与 full.msvc 配置 preset 打开了两个编解码器。
// ---------------------------------------------------------------------------
test('full 与 full.msvc 配置 preset 打开 OpenH264 与 dav1d', () => {
  const p = presets();
  for (const name of ['full', 'full.msvc']) {
    const preset = p.configurePresets.find((x) => x.name === name);
    assert.ok(preset, `缺少配置 preset ${name}`);
    const cv = preset.cacheVariables || {};
    assert.equal(cv.NIMRTC_PLUGINS_OPENH264, 'ON',
      `${name} 必须设 NIMRTC_PLUGINS_OPENH264=ON`);
    assert.equal(cv.NIMRTC_PLUGINS_DAV1D, 'ON',
      `${name} 必须设 NIMRTC_PLUGINS_DAV1D=ON`);
  }
});

// ---------------------------------------------------------------------------
// 验收标准 2：对应的 build preset 存在并指向正确的 configure preset。
// ---------------------------------------------------------------------------
test('build preset full 与 full.msvc 指向对应配置', () => {
  const p = presets();
  const pairs = { full: 'full', 'full.msvc': 'full.msvc' };
  for (const [buildName, cfgName] of Object.entries(pairs)) {
    const bp = p.buildPresets.find((x) => x.name === buildName);
    assert.ok(bp, `缺少 build preset ${buildName}`);
    assert.equal(bp.configurePreset, cfgName,
      `build preset ${buildName} 必须指向 ${cfgName}`);
  }
});

// ---------------------------------------------------------------------------
// 验收标准 3：CMakeLists 的默认值仍是 OFF（本片不得顺手翻转）。
// ---------------------------------------------------------------------------
test('CMakeLists.txt 的 OpenH264 与 dav1d option 仍是 OFF', () => {
  const cmake = read('CMakeLists.txt');
  for (const opt of ['NIMRTC_PLUGINS_OPENH264', 'NIMRTC_PLUGINS_DAV1D']) {
    const decl = cmake.split('\n').find((l) => l.includes(`option(${opt}`) ||
      new RegExp(`option\\(\\s*${opt}\\b`).test(l));
    assert.ok(decl, `CMakeLists.txt 里没有 ${opt} 的 option 声明`);
    assert.match(decl, /\bOFF\b\s*\)/, `${opt} 的默认值必须仍是 OFF: ${decl.trim()}`);
  }
});

// ---------------------------------------------------------------------------
// 验收标准 4：README 指向 full preset，并说明默认仍是 OFF。
// ---------------------------------------------------------------------------
test('README 提到 --preset full 且说明默认仍是 OFF', () => {
  const readme = read('README.md');
  assert.match(readme, /--preset full\b/, 'README 必须提到 --preset full');
  const para = readme
    .split('\n\n')
    .find((p) => p.includes('--preset full'));
  assert.ok(para, 'README 里找不到提到 full preset 的段落');
  assert.match(para, /default|默认/i,
    '该段落必须说明默认值仍是 OFF，full 只是变体');
});

// ---------------------------------------------------------------------------
// 验收标准 5：没有遗留 test.todo。
// ---------------------------------------------------------------------------
test('验收文件没有遗留的 test.todo', () => {
  const self = fs.readFileSync(__filename, 'utf8');
  assert.doesNotMatch(self, /test\.todo\s*\(/);
});
