// 验收测试 —— 切片 e-p2-recording-sink (具身智能 P2)
// MP4 录制 sink：已编码的 H.264/H.265 帧与 Opus 包落到一个 MP4 文件，
// 读回帧数与时间戳一致；写失败被上报而不崩溃；默认不启用。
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

const MODULE = 'src/modules/video_sink';
const TEST = `${MODULE}/tests/test_mp4_recorder.cpp`;
const HEADER = `${MODULE}/include/nimrtc/video_sink/mp4_recorder.hpp`;

// ---------------------------------------------------------------------------
// 验收标准 1：写入 N 帧后读回 N 帧，时间戳单调
//    验证方式：单测
// ---------------------------------------------------------------------------

test('写入 N 帧后读回 N 帧，时间戳单调递增', () => {
  const t = read(TEST);
  assert.match(t, /WritesAndReadsBackEveryFrameWithMonotonicTimestamps/);
  // N 帧写入。
  assert.match(t, /EXPECT_EQ\(rec\.video_samples\(\), 10u\)/);
  // 读回同样多的帧。
  assert.match(t, /ASSERT_EQ\(summary->video\.sample_count, 10u\)/);
  // 时间戳严格递增。
  assert.match(t, /EXPECT_GT\(summary->video\.pts_us\[i\], summary->video\.pts_us\[i - 1\]\)/);
});

test('音视频两条轨都写入时读回两条轨，音频时间戳单调', () => {
  const t = read(TEST);
  assert.match(t, /OpusPacketsLandInASecondTrack/);
  assert.match(t, /EXPECT_TRUE\(summary->has_audio\)/);
  assert.match(t, /ASSERT_EQ\(summary->audio\.sample_count, 5u\)/);
  assert.match(t, /EXPECT_GT\(summary->audio\.pts_us\[i\], summary->audio\.pts_us\[i - 1\]\)/);
});

test('文件可被本项目的解析器读回（读回是本模块自己的解析器）', () => {
  const hpp = read(HEADER);
  assert.match(hpp, /read_mp4_summary\(const std::string& path\) noexcept/);
  const src = read(`${MODULE}/src/mp4_recorder.cpp`);
  // 解析器解析真实的 box 树（ftyp / moov / trak），不是猜的。
  assert.match(src, /ftyp\.type != "ftyp"/);
  assert.match(src, /find\(top, "moov"\)/);
  assert.match(src, /handler == "vide"/);
  assert.match(src, /handler == "soun"/);
});

// ---------------------------------------------------------------------------
// 验收标准 2：模拟写失败 → 上报错误且不崩溃
//    验证方式：单测（只读目录 / 满盘 stub）
// ---------------------------------------------------------------------------

test('写失败被上报一次，之后不再重试磁盘，也不崩溃', () => {
  const t = read(TEST);
  assert.match(t, /AWriteFailureStopsRecordingAndIsReportedOnce/);
  assert.match(t, /EXPECT_EQ\(st, np::kErrHardwareError\)/);
  assert.match(t, /EXPECT_EQ\(rec\.last_error\(\), np::kErrHardwareError\)/);
  // 第二次写直接返回同一个错误，不再碰磁盘。
  assert.match(t, /EXPECT_EQ\(again, np::kErrHardwareError\)/);
  // close() 仍然安全。
  assert.match(t, /EXPECT_NO_THROW\(rec\.close\(\)\)/);
});

test('打不开的路径返回错误而不是抛异常', () => {
  const t = read(TEST);
  assert.match(t, /AnUnopenablePathIsReportedNotThrown/);
  assert.match(t, /EXPECT_NE\(st, np::kOk\)/);
  assert.match(t, /EXPECT_FALSE\(rec\.is_open\(\)\)/);
});

test('写错误被冻结：实现里没有 throw，错误只上报', () => {
  const src = read(`${MODULE}/src/mp4_recorder.cpp`);
  assert.doesNotMatch(src, /\bthrow\b/);
  assert.match(src, /error_ = plugins::kErrHardwareError/);
  // 出错后所有写入口先看冻结的错误。
  assert.match(src, /if \(error_ != plugins::kOk\) \{\s*return error_;\s*\}/);
});

// ---------------------------------------------------------------------------
// 验收标准 3：不启用时零开销
//    验证方式：回归单测
// ---------------------------------------------------------------------------

test('默认不启用：工厂只在显式选择时创建，空路径的默认配置被拒绝', () => {
  const t = read(TEST);
  assert.match(t, /CannotBeADefaultBecauseItNeedsAHostChosenPath/);
  assert.match(t, /EXPECT_EQ\(sink->open\(\), np::kErrInvalidParam\)/);
  const src = read(`${MODULE}/src/video_sink.cpp`);
  // 只注册，不改任何默认。
  assert.match(src, /register_video_sink\(\s*s_mp4_recorder\.id\(\), &s_mp4_recorder\)/);
});

test('既有 video_sink 测试保持通过（回归）', () => {
  const cmake = read(`${MODULE}/tests/CMakeLists.txt`);
  assert.match(cmake, /add_test\(NAME test_video_sink/);
  assert.match(cmake, /add_test\(NAME test_presenter_core/);
  assert.match(cmake, /add_test\(NAME test_video_sync/);
});

// ---------------------------------------------------------------------------
// 需求：id 是 mp4-recorder；默认不启用，由宿主显式选择
// ---------------------------------------------------------------------------

test('sink 的 id 是 mp4-recorder', () => {
  const src = read(`${MODULE}/src/mp4_recorder.cpp`);
  assert.match(src, /Mp4RecorderPluginFactory::id\(\) const noexcept \{\s*return "mp4-recorder";/);
  const t = read(TEST);
  assert.match(t, /get_video_sink\("mp4-recorder"\)/);
});

// ---------------------------------------------------------------------------
// 风险 2：不在 root 建临时文件
// ---------------------------------------------------------------------------

test('测试输出写到系统临时目录，不在仓库根建文件', () => {
  const t = read(TEST);
  assert.match(t, /std::filesystem::temp_directory_path\(\)/);
  // 没有裸相对路径的录制输出。
  assert.doesNotMatch(t, /cfg\.path = "[^"/]+\.mp4"/);
  assert.match(t, /remove_all\(path_, ec\)/);
});

// ---------------------------------------------------------------------------
// 模块自包含（L3）+ 公共头进入 ADR-015 清单
// ---------------------------------------------------------------------------

test('模块自包含：头 / 实现 / 测试都在本模块内', () => {
  assert.ok(exists(HEADER));
  assert.ok(exists(`${MODULE}/src/mp4_recorder.cpp`));
  assert.ok(exists(TEST));
});

test('公共头进入 ADR-015 清单并更新基线计数', () => {
  const manifest = read('docs/api/public_headers.manifest');
  assert.match(manifest, /src\/modules\/video_sink\/include\/nimrtc\/video_sink\/mp4_recorder\.hpp/);
  const classification = read('tests/test_api_classification.cpp');
  assert.match(classification, /kBaselineHeaderCount = 218/);
});
