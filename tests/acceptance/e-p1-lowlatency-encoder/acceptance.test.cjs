// 验收测试 —— 切片 e-p1-lowlatency-encoder (具身智能 P1)
// 低延迟编码参数面：无 B 帧、切片模式、丢帧策略、关键帧最短间隔。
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

// ---------------------------------------------------------------------------
// 需求 1：参数结构体新增四个字段，默认值保持现有行为
// ---------------------------------------------------------------------------

test('VideoEncoderParams 新增四个低延迟字段，默认值即旧行为', () => {
  const h = read('src/plugins/include/nimrtc/plugins/video_codec.hpp');
  assert.match(h, /std::uint32_t max_b_frames = 0;/);
  assert.match(h, /VideoSliceMode slice_mode = VideoSliceMode::kAuto;/);
  assert.match(h, /VideoDropFramePolicy drop_frame_policy = VideoDropFramePolicy::kNone;/);
  assert.match(h, /std::uint32_t min_keyframe_interval_ms = 0;/);
});

test('max_b_frames 的注释写明 0 = 无 B 帧', () => {
  const h = read('src/plugins/include/nimrtc/plugins/video_codec.hpp');
  const at = h.indexOf('std::uint32_t max_b_frames = 0;');
  assert.ok(at > 0, 'max_b_frames 字段不存在');
  // 字段声明之前的那段注释里写明了 0 的含义。
  const comment = h.slice(Math.max(0, at - 2500), at);
  assert.match(comment, /Zero \(the default\) means \*\*no B-frames\*\*/);
});

// ---------------------------------------------------------------------------
// 需求 2：不支持时要么文档化忽略，要么 kErrUnsupported —— 不得静默改语义
// ---------------------------------------------------------------------------

test('不支持的工具要么被拒绝要么被记录，不会静默通过', () => {
  const src = read('src/modules/video_bitrate_control/src/low_latency.cpp');
  // 分类：不安全的必须拒绝，安全的可忽略。
  assert.match(src, /low_latency_tool_ignore_is_safe/);
  // 结果里带 mask，调用方能看见发生了什么。
  assert.match(src, /r\.ignored_mask \|= bit;/);
  assert.match(src, /r\.rejected_mask \|= bit;/);
  assert.match(src, /refused = true;/);
  assert.match(src, /r\.status = refused \? plugins::kErrUnsupported : plugins::kOk;/);
});

test('B 帧与丢帧策略属于「不可忽略」，切片与关键帧下限属于「可忽略」', () => {
  const src = read('src/modules/video_bitrate_control/src/low_latency.cpp');
  const fn = src.slice(src.indexOf('bool low_latency_tool_ignore_is_safe'));
  const body = fn.slice(0, fn.indexOf('\n}\n'));
  // 前两个 case 落在 return false 之前。
  const falseAt = body.indexOf('return false;');
  const trueAt = body.indexOf('return true;');
  assert.ok(falseAt > 0 && trueAt > falseAt, '分类顺序不对');
  assert.match(body.slice(0, falseAt), /kNoBFrames[\s\S]*kDropFramePolicy/);
  assert.match(body.slice(falseAt, trueAt), /kSliceMode[\s\S]*kKeyframeFloor/);
});

test('strict 模式把安全忽略升级为拒绝', () => {
  const src = read('src/modules/video_bitrate_control/src/low_latency.cpp');
  assert.match(src, /low_latency_tool_ignore_is_safe\(tool\) && !profile\.strict/);
});

// ---------------------------------------------------------------------------
// 需求 3：默认值下现有编码器测试不变
// ---------------------------------------------------------------------------

test('新增字段都是增量式，且不改变任何现有字段的默认值', () => {
  const h = read('src/plugins/include/nimrtc/plugins/video_codec.hpp');
  // 现有字段的默认值仍然在。
  assert.match(h, /std::uint32_t width = 0;/);
  assert.match(h, /std::uint32_t keyframe_interval = 60;/);
  assert.match(h, /std::uint8_t qp = 255;/);
  // 新字段插在 roi 之后，不重排既有字段。
  const roiAt = h.indexOf('std::optional<VideoRegion> roi;');
  const bAt = h.indexOf('std::uint32_t max_b_frames = 0;');
  assert.ok(roiAt > 0 && bAt > roiAt, '新字段应位于 roi 之后');
});

test('回归单测覆盖默认值', () => {
  const t = read('src/modules/video_bitrate_control/tests/test_low_latency.cpp');
  assert.match(t, /APlainParameterSetIsNoReorderNoDropAutoSlice/);
  assert.match(t, /EXPECT_EQ\(p\.max_b_frames, 0u\);/);
  assert.match(t, /EXPECT_EQ\(p\.slice_mode, VideoSliceMode::kAuto\);/);
  assert.match(t, /EXPECT_EQ\(p\.drop_frame_policy, VideoDropFramePolicy::kNone\);/);
});

// ---------------------------------------------------------------------------
// 验收标准 2 / 3：参数透传 + stub 编码器
// ---------------------------------------------------------------------------

test('参数透传：profile 的四个值真的进了参数集', () => {
  const t = read('src/modules/video_bitrate_control/tests/test_low_latency.cpp');
  assert.match(t, /TheTeleopProfileAsksForTheLowestLatencyShape/);
  assert.match(t, /ApplyLeavesTheUnrelatedFieldsAlone/);
  assert.match(t, /AFullBackendAppliesEveryRequestedTool/);
});

test('stub 编码器断言不支持时的行为', () => {
  const t = read('src/modules/video_bitrate_control/tests/test_low_latency.cpp');
  assert.match(t, /class StubEncoder/);
  assert.match(t, /ASliceUnsupportedBackendSaysSoInsteadOfPretending/);
  assert.match(t, /AnUnsafeUnsupportedToolIsRefusedByTheEncoder/);
  assert.match(t, /EXPECT_EQ\(enc\.set_params\(p\), plugins::kErrUnsupported\)/);
});

test('模块自包含：策略在 video_bitrate_control 里有 include/src/tests', () => {
  assert.ok(fs.existsSync(path.join(
    ROOT, 'src/modules/video_bitrate_control/include/nimrtc/video_bitrate_control/low_latency.hpp')));
  assert.ok(fs.existsSync(path.join(
    ROOT, 'src/modules/video_bitrate_control/src/low_latency.cpp')));
  assert.ok(fs.existsSync(path.join(
    ROOT, 'src/modules/video_bitrate_control/tests/test_low_latency.cpp')));
});
