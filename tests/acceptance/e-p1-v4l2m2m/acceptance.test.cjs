// 验收测试 —— 切片 e-p1-v4l2m2m (具身智能 P1)
// V4L2 Memory-to-Memory 硬件编解码后端：无设备时优雅降级，有设备时能往返。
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

function exists(rel) {
  return fs.existsSync(path.join(ROOT, rel));
}

// ---------------------------------------------------------------------------
// 验收标准 1：无 /dev/video* M2M 设备时，工厂仍注册但 open() 返回 kErrUnsupported
// ---------------------------------------------------------------------------

test('无 M2M 设备时 open() 返回 kErrUnsupported（而不是崩溃）', () => {
  const src = read('src/modules/video_codec_v4l2m2m/src/v4l2_codec.cpp');
  // open() 在没有设备时显式返回 kErrUnsupported。
  assert.match(src, /if \(!device_\)[\s\S]{0,400}?kErrUnsupported/);
  // 设备探测失败时返回 nullptr，而不是抛异常。
  const dev = read('src/modules/video_codec_v4l2m2m/src/v4l2m2m_linux.cpp');
  assert.match(dev, /return nullptr;/);
});

test('工厂在无设备时仍然注册（id 为 v4l2m2m）', () => {
  const src = read('src/modules/video_codec_v4l2m2m/src/v4l2_codec.cpp');
  assert.match(src, /register_video_encoder/);
  assert.match(src, /register_video_decoder/);
  assert.match(src, /std::string_view id\(\) const noexcept override \{ return "v4l2m2m"; \}/);
});

test('单元测试在 synthetic 设备上断言无设备路径', () => {
  const t = read('src/modules/video_codec_v4l2m2m/tests/test_v4l2m2m.cpp');
  assert.match(t, /no_device_opener/);
  assert.match(t, /EXPECT_EQ\(enc->open\(\), plugins::kErrUnsupported\)/);
  assert.match(t, /EXPECT_EQ\(dec->open\(\), plugins::kErrUnsupported\)/);
  // 并且 encode / decode 在未 open 时报 kErrNotReady，而不是空指针解引用。
  assert.match(t, /plugins::kErrNotReady/);
  assert.match(t, /class SyntheticDevice/);
});

// ---------------------------------------------------------------------------
// 验收标准 2：支持时，一次 H.264 编码往返产出可解码码流
//    验证方式：单测（有设备时跑，无设备时 test.skip 并说明原因）
// ---------------------------------------------------------------------------

test('有设备时往返测试存在、无设备时跳过并说明原因', () => {
  const t = read('src/modules/video_codec_v4l2m2m/tests/test_v4l2m2m.cpp');
  // 真机往返用例：用公共工厂打开，设备不存在时显式 skip 并给出原因。
  assert.match(t, /GTEST_SKIP\(\)|test\.skip|SUCCEED\(\)\s*<<\s*"skip/);
  assert.match(t, /reason|原因|no M2M|无 M2M/i);
  // 期望的码流形态：Annex B 起始码。
  assert.match(t, /kAnnexBStartCode/);
});

test('编码路径在 synthetic 设备上完成一次往返', () => {
  const t = read('src/modules/video_codec_v4l2m2m/tests/test_v4l2m2m.cpp');
  assert.match(t, /encoder_round_trips_a_frame_through_the_device/);
  assert.match(t, /ASSERT_EQ\(enc->encode\(make_i420_frame\(64, 48\), out\.data\(\), out\.size\(\), ef\),\s*plugins::kOk\)/);
  // 送给设备的是紧凑 I420，而不是带 stride 的源缓冲。
  assert.match(t, /probe\(\)\.last_input_size/);
});

test('解码路径把 NV12 输出拆成 I420 平面', () => {
  const t = read('src/modules/video_codec_v4l2m2m/tests/test_v4l2m2m.cpp');
  assert.match(t, /decoder_splits_the_nv12_output_into_i420_planes/);
  // 真实 SoC 大多输出 NV12，解码器必须做拆分。
  const src = read('src/modules/video_codec_v4l2m2m/src/v4l2_codec.cpp');
  assert.match(src, /nv12_to_i420/);
});

// ---------------------------------------------------------------------------
// 验收标准 3：NIMRTC_MODULE_VIDEO_CODEC_V4L2M2M=OFF 时 build 不受影响
// ---------------------------------------------------------------------------

test('模块由 NIMRTC_MODULE_VIDEO_CODEC_V4L2M2M 守卫，默认 OFF', () => {
  const root = read('CMakeLists.txt');
  assert.match(root, /option\(NIMRTC_MODULE_VIDEO_CODEC_V4L2M2M/);
  // 默认 OFF：与其它硬件后端一致。
  assert.match(root, /NIMRTC_MODULE_VIDEO_CODEC_V4L2M2M[\s\S]{0,300}?OFF\)/);

  const mods = read('src/modules/CMakeLists.txt');
  assert.match(mods, /if\(NIMRTC_MODULE_VIDEO_CODEC_V4L2M2M/);
  assert.match(mods, /add_subdirectory\(video_codec_v4l2m2m\)/);
});

// ---------------------------------------------------------------------------
// 需求：模块自包含（L3）+ 不引入系统加密依赖（L5）
// ---------------------------------------------------------------------------

test('模块自包含：自己的 CMakeLists / include / src / tests', () => {
  assert.ok(exists('src/modules/video_codec_v4l2m2m/CMakeLists.txt'));
  assert.ok(exists('src/modules/video_codec_v4l2m2m/include/nimrtc/v4l2m2m/v4l2m2m_codec.hpp'));
  assert.ok(exists('src/modules/video_codec_v4l2m2m/src/v4l2_codec.cpp'));
  assert.ok(exists('src/modules/video_codec_v4l2m2m/tests/CMakeLists.txt'));
});

test('不引入系统加密 / SRTP 依赖（L5）：只用内核头文件', () => {
  const cmake = read('src/modules/video_codec_v4l2m2m/CMakeLists.txt');
  // 不链接任何系统 crypto / dtls / srtp 库。
  assert.doesNotMatch(cmake, /find_package\((OpenSSL|Libcrypto|libsrtp)/i);
  assert.doesNotMatch(cmake, /target_link_libraries\([^)]*\b(crypto|ssl|srtp)\b/);
  // V4L2 来自 libc 的内核头文件。
  const src = read('src/modules/video_codec_v4l2m2m/src/v4l2m2m_linux.cpp');
  assert.match(src, /#include <linux\/videodev2\.h>/);
});

test('非 Linux 主机上仍可编译：opener 返回 nullptr 的桩存在', () => {
  const src = read('src/modules/video_codec_v4l2m2m/src/v4l2m2m_linux.cpp');
  assert.match(src, /#if defined\(__linux__\)/);
  assert.match(src, /#else\s*\/\/ !defined\(__linux__\)/);
  // 桩里 opener 返回 nullptr，enumerate 返回空。
  const tail = src.slice(src.indexOf('#else  // !defined(__linux__)'));
  assert.match(tail, /open_m2m_device[\s\S]{0,200}?return nullptr;/);
});
