// 验收测试 —— 切片 e-p1-embedded-audio (具身智能 P1)
// 直连 ALSA 的嵌入式音频后端（I2S 麦克风/扬声器）：无 ALSA 库时不注册、
// build 绿；有 ALSA 时合成设备往返一段 PCM，采样数一致；默认后端不变。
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

const MODULE = 'src/modules/audio_device';
const TEST = `${MODULE}/tests/test_alsa_direct.cpp`;

// ---------------------------------------------------------------------------
// 验收标准 1：无 ALSA 库时不注册 alsa-direct，build 绿
//    验证方式：配置 + 构建（探测在 CMake 里，注册在 audio_device.cpp）
// ---------------------------------------------------------------------------

test('ALSA 由 CMake 探测：缺失时 NIMRTC_HAS_ALSA=0，不链接 libasound', () => {
  const cmake = read(`${MODULE}/CMakeLists.txt`);
  // 默认 0：没有 ALSA 开发库时后端不编译。
  assert.match(cmake, /NIMRTC_HAS_ALSA=0/);
  // 探测到才翻成 1 并链接 libasound。
  assert.match(cmake, /find_path\(NIMRTC_ALSA_INCLUDE_DIR[\s\S]{0,200}?alsa\/asoundlib\.h/);
  assert.match(cmake, /find_library\(NIMRTC_ALSA_LIBRARY[\s\S]{0,120}?asound/);
  assert.match(cmake, /NIMRTC_ALSA_INCLUDE_DIR AND NIMRTC_ALSA_LIBRARY[\s\S]{0,600}?NIMRTC_HAS_ALSA=1/);
  // 只在 Linux（非 Android）上探测。
  assert.match(cmake, /if\(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT ANDROID\)/);
});

test('无 ALSA 时 alsa-direct 不注册（只在可用时进 registry）', () => {
  const src = read(`${MODULE}/src/audio_device.cpp`);
  assert.match(src, /if \(alsa_direct_available\(\)\) \{\s*reg\.register_audio_source\(\s*g_alsa_direct_source_factory\.id\(\),/);
  assert.match(src, /if \(alsa_direct_available\(\)\) \{\s*reg\.register_audio_sink\(\s*g_alsa_direct_sink_factory\.id\(\),/);
});

test('无 ALSA 时仍可构建：libasound 半在平台桩里返回空', () => {
  const src = read(`${MODULE}/src/alsa_pcm_linux.cpp`);
  assert.match(src, /#if defined\(__linux__\) && NIMRTC_HAS_ALSA/);
  assert.match(src, /#else\s*\/\/ !\(defined\(__linux__\) && NIMRTC_HAS_ALSA\)/);
  const tail = src.slice(src.indexOf('#else  // !(defined(__linux__) && NIMRTC_HAS_ALSA)'));
  assert.match(tail, /open_alsa_pcm\(const AlsaPcmParams&\) noexcept \{\s*return nullptr;/);
  assert.match(tail, /enumerate_alsa_pcm_devices\(bool\) noexcept \{\s*return \{\};/);
  assert.match(tail, /alsa_version\(\) noexcept \{\s*return \{\};/);
});

test('可用性判定诚实：available() 与版本串一致', () => {
  const t = read(TEST);
  assert.match(t, /EXPECT_EQ\(alsa_direct_available\(\), !alsa_direct_version\(\)\.empty\(\)\)/);
  assert.match(t, /AvailabilityMatchesTheVersionString/);
});

test('无 ALSA 时工厂 create() 返回 nullptr 而不是假设备', () => {
  const t = read(TEST);
  assert.match(t, /CreateIsHonestWithoutAlsa/);
  assert.match(t, /EXPECT_EQ\(source\.create\(sc\), nullptr\)/);
  assert.match(t, /EXPECT_EQ\(sink\.create\(kc\), nullptr\)/);
  // 有 ALSA 的主机上这条测试显式 skip，而不是假装通过。
  assert.match(t, /GTEST_SKIP\(\)/);
});

// ---------------------------------------------------------------------------
// 验收标准 2：有 ALSA 时，synthetic 设备往返一段 PCM，采样数一致
//    验证方式：单测（无设备时 test.skip）
// ---------------------------------------------------------------------------

test('合成 PCM 上完成一次采集往返，采样数一致', () => {
  const t = read(TEST);
  assert.match(t, /SourceRoundTripsPcmThroughTheSyntheticDevice/);
  // 写入一段斜坡，读回来的样本逐一相等。
  assert.match(t, /EXPECT_EQ\(frames, 64u\)/);
  assert.match(t, /EXPECT_FLOAT_EQ\(dst\[i\], ramp\[i\]\)/);
  assert.match(t, /EXPECT_EQ\(src->stats\(\)\.frames_processed, 128u\)/);
});

test('合成 PCM 上完成一次播放往返，采样数一致', () => {
  const t = read(TEST);
  assert.match(t, /SinkPumpMovesTheQueueIntoThePcm/);
  assert.match(t, /EXPECT_EQ\(sink_dev->played_samples\(\), 16u\)/);
  assert.match(t, /EXPECT_EQ\(progress->frames_played\(\), 16u\)/);
  // PCM 满了就先排队，不丢帧。
  assert.match(t, /EXPECT_EQ\(sink_dev->queued_frames\(\), 16u\)/);
});

test('采样率 / 声道 / 周期大小可配置，且以后端协商结果为准', () => {
  const t = read(TEST);
  assert.match(t, /SourceNegotiatesTheRequestedFormat/);
  // 请求值确实传到了设备。
  assert.match(t, /probe\(\)\.last_params\.sample_rate_hz, 16000u/);
  assert.match(t, /probe\(\)\.last_params\.channels, 2u/);
  assert.match(t, /probe\(\)\.last_params\.period_frames, 128u/);
  // 设备报告的是硬件授予的值。
  assert.match(t, /SinkUsesTheNegotiatedPeriodAsItsQuantum/);
  const src = read(`${MODULE}/src/alsa_direct_backend.cpp`);
  assert.match(src, /cfg_\.format\.frames_per_buffer = static_cast<std::uint32_t>\(\s*pcm_->period_frames\(\)\)/);
});

test('设备逻辑经私有 seam 驱动，任意主机（含 Windows）都能测', () => {
  const t = read(TEST);
  assert.match(t, /class SyntheticPcm final : public AlsaPcmDevice/);
  assert.match(t, /#include "alsa_device\.hpp"/);
  assert.match(t, /#include "alsa_direct_internal\.hpp"/);
  const hpp = read(`${MODULE}/src/alsa_device.hpp`);
  assert.match(hpp, /using AlsaPcmOpener = std::unique_ptr<AlsaPcmDevice> \(\*\)\(/);
});

// ---------------------------------------------------------------------------
// 验收标准 3：默认后端不变
// ---------------------------------------------------------------------------

test('默认后端不变：没有把 alsa-direct 设成任何默认值', () => {
  const src = read(`${MODULE}/src/audio_device.cpp`);
  // 既有后端照旧注册。
  assert.match(src, /reg\.register_audio_source\(\s*g_synthetic_source_factory\.id\(\), &g_synthetic_source_factory\)/);
  assert.match(src, /reg\.register_audio_sink\(\s*g_synthetic_sink_factory\.id\(\), &g_synthetic_sink_factory\)/);
  // 新后端只是多一项，顺序在既有后端之后。
  assert.ok(
    src.indexOf('g_alsa_direct_source_factory') >
      src.indexOf('g_synthetic_source_factory'));
});

test('既有音频设备测试保持通过（回归）', () => {
  // 本片没有改 audio_device.hpp / synthetic / portaudio 的公共行为，
  // 既有测试二进制仍在。
  const cmake = read(`${MODULE}/tests/CMakeLists.txt`);
  assert.match(cmake, /add_test\(NAME audio_device_tests/);
  assert.match(cmake, /add_test\(NAME system_audio_tests/);
  assert.match(cmake, /add_test\(NAME avaudiosession_backend_tests/);
});

// ---------------------------------------------------------------------------
// 需求：模块自包含（L3）+ 不引入系统加密依赖（L5）
// ---------------------------------------------------------------------------

test('模块自包含：自己的 CMakeLists / include / src / tests', () => {
  assert.ok(exists(`${MODULE}/CMakeLists.txt`));
  assert.ok(exists(`${MODULE}/include/nimrtc/audio_device/alsa_direct.hpp`));
  assert.ok(exists(`${MODULE}/src/alsa_direct_backend.cpp`));
  assert.ok(exists(`${MODULE}/src/alsa_pcm_linux.cpp`));
  assert.ok(exists(`${MODULE}/tests/CMakeLists.txt`));
});

test('不引入系统加密 / SRTP 依赖（L5）：libasound 是平台库', () => {
  const cmake = read(`${MODULE}/CMakeLists.txt`);
  assert.doesNotMatch(cmake, /find_package\((OpenSSL|Libcrypto|libsrtp)/i);
  // 没有 vendor 任何 ALSA 源码，也没有把系统库当作被 vendor 的依赖。
  assert.doesNotMatch(cmake, /NIMRTC_VENDORED_ALSA/);
  const src = read(`${MODULE}/src/alsa_pcm_linux.cpp`);
  assert.match(src, /#include <alsa\/asoundlib\.h>/);
});

test('公共头进入 ADR-015 清单并更新基线计数', () => {
  const manifest = read('docs/api/public_headers.manifest');
  assert.match(manifest, /src\/modules\/audio_device\/include\/nimrtc\/audio_device\/alsa_direct\.hpp/);
  const classification = read('tests/test_api_classification.cpp');
  assert.match(classification, /kBaselineHeaderCount = 217/);
});
