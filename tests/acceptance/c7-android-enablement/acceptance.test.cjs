// 验收测试 —— 切片 c7-android-enablement
//
// 本片把 Android 落地：preset、构建开关、AAudio 后端的诚实桩、CI 腿。
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..', '..', '..');

function read(abs) {
  assert.ok(fs.existsSync(abs), `文件不存在: ${abs}`);
  return fs.readFileSync(abs, 'utf8').replace(/\r\n/g, '\n');
}

// ---------------------------------------------------------------------------
// 验收标准 1：存在 android-arm64 配置 preset，指向 NDK 工具链。
// ---------------------------------------------------------------------------
test('CMakePresets.json 有 android-arm64 配置 preset', () => {
  const presets = JSON.parse(read(path.join(ROOT, 'CMakePresets.json')));
  const cfg = presets.configurePresets.find((p) => p.name === 'android-arm64');
  assert.ok(cfg, 'android-arm64 configure preset 必须存在');
  assert.match(cfg.toolchainFile, /android\.toolchain\.cmake/);
  assert.equal(cfg.cacheVariables.ANDROID_ABI, 'arm64-v8a');
});

// ---------------------------------------------------------------------------
// 验收标准 2：WebTransport 是可关的构建开关（默认 ON）。
// ---------------------------------------------------------------------------
test('NIMRTC_MODULE_WEB_TRANSPORT 是默认 ON 的选项', () => {
  const top = read(path.join(ROOT, 'CMakeLists.txt'));
  assert.match(top, /option\(NIMRTC_MODULE_WEB_TRANSPORT "[^"]*"\s+ON\)/);
  const modules = read(path.join(ROOT, 'src', 'modules', 'CMakeLists.txt'));
  assert.match(modules, /if\(NIMRTC_MODULE_WEB_TRANSPORT\)[\s\S]{0,120}add_subdirectory\(web_transport\)/);
});

// ---------------------------------------------------------------------------
// 验收标准 3：AAudio 后端在非 Android 上是诚实的 nullptr。
// ---------------------------------------------------------------------------
test('AAudio 后端在非 Android 上返回 nullptr', () => {
  const src = read(path.join(ROOT, 'src', 'modules', 'audio_device', 'src', 'aaudio_backend.cpp'));
  assert.match(src, /#if defined\(__ANDROID__\)/);
  assert.match(src, /return nullptr;/);
});

// ---------------------------------------------------------------------------
// 验收标准 4：CI 有 Android 腿。
// ---------------------------------------------------------------------------
test('ci.yml 有 android-arm64 作业', () => {
  const ci = read(path.join(ROOT, '.github', 'workflows', 'ci.yml'));
  assert.match(ci, /^ {2}android-arm64:/m);
  assert.match(ci, /cmake --preset android-arm64/);
});

// ---------------------------------------------------------------------------
// 验收标准 5：媒体（CMakePresets.json）也带上了这个 preset。
// ---------------------------------------------------------------------------
test('CMakePresets.json 的 android preset 关掉 WebTransport 与 APM', () => {
  const presets = JSON.parse(read(path.join(ROOT, 'CMakePresets.json')));
  const cfg = presets.configurePresets.find((p) => p.name === 'android-arm64');
  assert.ok(cfg);
  assert.equal(cfg.cacheVariables.NIMRTC_MODULE_WEB_TRANSPORT, 'OFF');
  assert.equal(cfg.cacheVariables.NIMRTC_VENDORED_WEBRTC_APM, 'OFF');
});

// ---------------------------------------------------------------------------
// 验收标准 6：没有遗留 test.todo。
// ---------------------------------------------------------------------------
test('验收文件没有遗留的 test.todo', () => {
  const self = fs.readFileSync(__filename, 'utf8');
  assert.doesNotMatch(self, /test\.todo\s*\(/);
});
