'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const ROOT = path.resolve(__dirname, '..', '..', '..');
const read = (p) => fs.readFileSync(path.join(ROOT, p), 'utf8');

test('toolchain is host-agnostic: it probes OHOS_SDK_NATIVE, not Linux-only paths', () => {
  const tc = read('cmake/toolchains/ohos-aarch64.cmake');
  assert.match(tc, /OHOS_SDK_NATIVE/,
    'toolchain must accept the SDK native/ directory');
  assert.match(tc, /\$ENV\{OHOS_SDK_NATIVE\}/,
    'toolchain must read the environment variable');
  assert.match(tc, /aarch64-linux-ohos/,
    'the OHOS target triple must be used when the SDK is present');
  // The compiler names must include the plain clang/clang++ that the SDK
  // ships on every host (Windows has clang.exe, same name).
  assert.match(tc, /find_program\(_ohos_cc\s+NAMES clang/);
  assert.match(tc, /find_program\(_ohos_cxx\s+NAMES clang\+\+/);
});

test('presets pin clang so the OHOS preset does not fall back to MSVC', () => {
  const presets = JSON.parse(read('CMakePresets.json'));
  for (const name of ['debug.ohos-arm64', 'release.ohos-arm64']) {
    const p = presets.configurePresets.find((x) => x.name === name);
    assert.ok(p, `${name} preset must exist`);
    assert.equal(p.cacheVariables.CMAKE_C_COMPILER, 'clang');
    assert.equal(p.cacheVariables.CMAKE_CXX_COMPILER, 'clang++');
    assert.equal(p.cacheVariables.CMAKE_SYSTEM_NAME, 'OHOS');
  }
});

test('build script builds the engine first, then the smoke executable', () => {
  for (const p of ['scripts/build_ohos.sh', 'scripts/build_ohos.ps1']) {
    const sh = read(p);
    const buildIdx = sh.indexOf('--target nimrtc_engine');
    const linkIdx = sh.indexOf('engine_smoke.cpp');
    assert.ok(buildIdx > 0, `${p} must build the engine`);
    assert.ok(linkIdx > buildIdx, `${p}: smoke link must come after the engine build`);
    assert.match(sh, /OHOS_SDK_NATIVE/);
  }
});

test('smoke covers registry, lifecycle and threads', () => {
  const src = read('tests/ohos/engine_smoke.cpp');
  assert.match(src, /register_all_default_plugins/);
  assert.match(src, /engine\.open\(\)/);
  assert.match(src, /engine\.close\(\)/);
  assert.match(src, /std::thread/);
  // The pthread_cancel stub is deliberate and documented.
  assert.match(src, /pthread_cancel/);
});

test('the guide records the Windows SDK layout and how to run', () => {
  const guide = read('docs/guides/building-on-openharmony-windows.md');
  assert.match(guide, /OHOS_SDK_NATIVE/);
  assert.match(guide, /hdc/);
  assert.match(guide, /libnimrtc_engine\.a/);
});
