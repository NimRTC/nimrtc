// 验收测试 —— 切片 c8-mediacodec
//
// 本片把 MediaCodec 从恒 false 的桩变成真实实现。验收必须同时证明三件事：
// 入口符号存在、Android 分支真的调用 AMediaCodec、非 Android 分支诚实返回空。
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

// ---------------------------------------------------------------------------
// 验收标准 1：入口符号存在。
// ---------------------------------------------------------------------------
test('mediacodec_encoder.cpp 定义了三个入口符号', () => {
  const src = read('src/modules/h264/src/mediacodec_encoder.cpp');
  assert.match(src, /bool\s+mediacodec_h264_available\s*\(\s*\)\s*noexcept/,
    '缺少 mediacodec_h264_available');
  assert.match(src, /make_mediacodec_h264_encoder\s*\(/,
    '缺少 make_mediacodec_h264_encoder');
  assert.match(src, /make_mediacodec_h264_decoder\s*\(/,
    '缺少 make_mediacodec_h264_decoder');
});

// ---------------------------------------------------------------------------
// 验收标准 2：Android 分支真的用 AMediaCodec；非 Android 分支返回空。
// ---------------------------------------------------------------------------
test('Android 分支调用 AMediaCodec，非 Android 分支诚实返回空', () => {
  const src = read('src/modules/h264/src/mediacodec_encoder.cpp');
  assert.match(src, /AMediaCodec_createEncoderByType/, 'Android 分支必须创建编码器');
  assert.match(src, /AMediaCodec_configure/, 'Android 分支必须配置编码器');
  assert.match(src, /AMediaCodec_createDecoderByType/, 'Android 分支必须创建解码器');
  // 非 Android 桩：available 返回 false，工厂返回 nullptr。
  assert.match(src, /mediacodec_h264_available\(\)\s*noexcept\s*\{\s*return\s+false\s*;/,
    '非 Android 的 available() 必须返回 false');
  assert.match(src, /return\s+nullptr\s*;/, '非 Android 的工厂必须返回 nullptr');
});

// ---------------------------------------------------------------------------
// 验收标准 3：hw_backends.cpp 的 MediaCodec 行不再是恒 false 的桩。
// ---------------------------------------------------------------------------
test('hw_backends.cpp 的 MediaCodec 行调用 mediacodec_h264_available()', () => {
  const src = read('src/modules/h264/src/hw_backends.cpp');
  assert.match(src, /mediacodec_h264_available\s*\(\s*\)/,
    'MediaCodec 行必须探测真实后端');
  assert.doesNotMatch(src, /NOT IMPLEMENTED/,
    'MediaCodec 行不应再自称 NOT IMPLEMENTED');
});

// ---------------------------------------------------------------------------
// 验收标准 4：Android 链接 mediandk。
// ---------------------------------------------------------------------------
test('CMakeLists 在 Android 上链接 mediandk', () => {
  const cmake = read('src/modules/h264/CMakeLists.txt');
  assert.match(cmake, /mediacodec_encoder\.cpp/, '必须编译 mediacodec_encoder.cpp');
  const line = cmake.split('\n').find((l) => l.includes('mediandk'));
  assert.ok(line, 'Android 上必须链接 mediandk');
  assert.match(cmake, /ANDROID/, 'mediandk 的链接必须在 Android 判断之内');
});

// ---------------------------------------------------------------------------
// 验收标准 5：没有遗留 test.todo。
// ---------------------------------------------------------------------------
test('验收文件没有遗留的 test.todo', () => {
  const self = fs.readFileSync(__filename, 'utf8');
  assert.doesNotMatch(self, /test\.todo\s*\(/);
});
