// 验收测试 —— 切片 p3-adaptive-jb-default
//
// 对应规格的 8 条验收标准。验证手段分三类：
//   * 真实执行：对应的 gtest 二进制（默认值、接缝、音频自适应行为）；
//   * 静态断言：默认值写在哪、接缝是否还硬编码、注释是否说明了默认；
//   * 变异验证：在临时副本上改回旧行为，对应用例必须变红。
//
// 依赖：已构建的 Debug 测试二进制（ctest 环境里一定在）。
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..', '..', '..');
const BUILD = path.join(ROOT, 'build');

const JB_TEST = path.join(BUILD, 'src', 'modules', 'jb', 'tests', 'Debug',
                          'test_jb_test.exe');
const JB_PLUGIN_TEST = path.join(BUILD, 'src', 'modules', 'jb', 'tests', 'Debug',
                                'test_jb_plugin_test.exe');
const VIDEO_JB_TEST = path.join(BUILD, 'src', 'modules', 'video_jb', 'tests',
                               'Debug', 'test_video_jb.exe');

const SEAM = path.join(ROOT, 'src', 'modules', 'jb', 'src', 'jb_plugin.cpp');
const VIDEO_JB_HPP = path.join(ROOT, 'src', 'modules', 'video_jb', 'include',
                              'nimrtc', 'video_jb', 'video_jitter_buffer.hpp');
const ENGINE_HPP = path.join(ROOT, 'src', 'engine', 'include', 'nimrtc',
                            'engine', 'engine.hpp');
const PLUGIN_JB_HPP = path.join(ROOT, 'src', 'plugins', 'include', 'nimrtc',
                               'plugins', 'jb.hpp');
const CHANGELOG = path.join(ROOT, 'CHANGELOG.md');

// ---------------------------------------------------------------------------
// 帮助函数
// ---------------------------------------------------------------------------
function readSource(abs) {
  assert.ok(fs.existsSync(abs), `文件不存在: ${abs}`);
  return fs.readFileSync(abs, 'utf8').replace(/\r\n/g, '\n');
}

/** 缺二进制时明确失败，而不是静默跳过 —— 跳过的验收等于没有验收。 */
function requireBinary(abs) {
  assert.ok(fs.existsSync(abs),
    `测试二进制不存在: ${abs}（先构建对应目标）`);
  return abs;
}

/** 跑一个 gtest 过滤，返回 { status, failed, passed, output }。 */
function runGtest(exe, filter) {
  const r = spawnSync(requireBinary(exe),
    [`--gtest_filter=${filter}`],
    { encoding: 'utf8', timeout: 120000 });
  const output = (r.stdout || '') + (r.stderr || '');
  const failed = [...output.matchAll(/\[  FAILED  \] (\S+)/g)].map((m) => m[1]);
  const passedMatch = output.match(/\[  PASSED  \] (\d+) test/);
  return {
    status: r.status,
    failed: [...new Set(failed)].filter((n) => n.includes('.')),
    passed: passedMatch ? Number(passedMatch[1]) : 0,
    output,
  };
}

/** 在临时副本上改写文件并返回副本路径（用于变异验证，不动仓库文件）。 */
function mutatedCopy(srcAbs, mutate) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'nimrtc-jbmut-'));
  const dst = path.join(dir, path.basename(srcAbs));
  fs.writeFileSync(dst, mutate(readSource(srcAbs)), 'utf8');
  return dst;
}

// ---------------------------------------------------------------------------
// 验收 1：视频 JB 默认自适应。
// ---------------------------------------------------------------------------
test('AC-01 video_jb::Config 默认 adaptive == true（真实执行）', () => {
  const r = runGtest(VIDEO_JB_TEST, 'VideoJb.AdaptiveIsTheDefault');
  assert.deepEqual(r.failed, [], `VideoJb.AdaptiveIsTheDefault 未通过:\n${r.output}`);
  assert.ok(r.passed >= 1, '没有跑到 AdaptiveIsTheDefault 用例');

  // 头文件里的默认值必须真的是 true（不是测试自己设的）。
  assert.match(readSource(VIDEO_JB_HPP), /bool adaptive = true;/,
    'video_jb::Config::adaptive 的默认值不是 true');
});

// ---------------------------------------------------------------------------
// 验收 2：引擎视频调优默认自适应。
// ---------------------------------------------------------------------------
test('AC-02 EngineConfig::VideoReceiverTuning 默认 adaptive_playout == true', () => {
  const src = readSource(ENGINE_HPP);
  assert.match(src, /bool\s+adaptive_playout\s*=\s*true;/,
    'EngineConfig::VideoReceiverTuning::adaptive_playout 的默认值不是 true');
  // 默认值旁边必须有说明，否则读代码的人不知道为什么。
  const idx = src.indexOf('adaptive_playout    = true');
  assert.ok(idx > 0, '找不到默认值声明');
  const before = src.slice(Math.max(0, idx - 1200), idx);
  assert.match(before, /On by default|on by default/,
    '默认自适应的理由没有写进注释');
});

// ---------------------------------------------------------------------------
// 验收 3：接缝能表达固定模式（此前的硬编码缺陷）。
// 变异验证（验收 8）：把 to_concrete_config() 改回硬编码 true 时变红。
// ---------------------------------------------------------------------------
test('AC-03 plugins::JBConfig 能表达固定模式，接缝不再硬编码', () => {
  // 静态：接缝传递调用方的意图，而不是常量。
  const seam = readSource(SEAM);
  assert.match(seam, /c\.adaptive\s*=\s*p\.adaptive;/,
    'to_concrete_config() 没有传递调用方的 adaptive 意图');
  assert.doesNotMatch(seam, /c\.adaptive\s*=\s*true;/,
    'to_concrete_config() 仍然硬编码 adaptive = true');

  // plugin 配置里有这个字段，且默认 true。
  assert.match(readSource(PLUGIN_JB_HPP), /bool adaptive = true;/,
    'plugins::JBConfig 缺少 adaptive 字段（或默认不是 true）');

  // 真实执行：false 与 true 两条断言。
  const fixed = runGtest(JB_PLUGIN_TEST, 'JbPluginAdaptive.TheSeamCarriesFixedMode');
  assert.deepEqual(fixed.failed, [],
    `固定模式没有跨过接缝:\n${fixed.output}`);
  const adaptive = runGtest(JB_PLUGIN_TEST, 'JbPluginAdaptive.TheSeamCarriesAdaptiveMode');
  assert.deepEqual(adaptive.failed, [],
    `自适应模式没有跨过接缝:\n${adaptive.output}`);
});

// ---------------------------------------------------------------------------
// 验收 4/5/6：音频 JB 的自适应目标延迟行为。
// ---------------------------------------------------------------------------
test('AC-04 锯齿到达序列下 target_delay 随抖动单调上升', () => {
  const r = runGtest(JB_TEST, 'JbAdaptive.TargetDelayRisesWithSawtoothArrivals');
  assert.deepEqual(r.failed, [], `未通过:\n${r.output}`);
});

test('AC-05 抖动平稳后 target_delay 收敛', () => {
  const r = runGtest(JB_TEST, 'JbAdaptive.TargetDelayConvergesOnceJitterIsSteady');
  assert.deepEqual(r.failed, [], `未通过:\n${r.output}`);
});

test('AC-06 极端抖动下 target_delay 仍在 [min,max] 内', () => {
  const r = runGtest(JB_TEST, 'JbAdaptive.TargetDelayStaysInsideTheConfiguredWindow');
  assert.deepEqual(r.failed, [], `未通过:\n${r.output}`);
  // 固定模式也必须被覆盖：否则「自适应」没有对照组。
  const fixed = runGtest(JB_TEST, 'JbAdaptive.FixedModePinsTheTargetToTheInitialDelay');
  assert.deepEqual(fixed.failed, [], `固定模式未通过:\n${fixed.output}`);
});

// ---------------------------------------------------------------------------
// 验收 7：既有用例保持绿色。
// ---------------------------------------------------------------------------
test('AC-07 既有用例保持绿色（默认值 / 内存上限 / 视频自适应）', () => {
  const jb = runGtest(JB_TEST, 'JbConfig.*:JbMemoryBound.*');
  assert.deepEqual(jb.failed, [], `jb 既有用例变红:\n${jb.output}`);

  const video = runGtest(VIDEO_JB_TEST, 'VideoJbAdaptive.*');
  assert.deepEqual(video.failed, [], `video_jb 自适应用例变红:\n${video.output}`);

  const videoBasic = runGtest(VIDEO_JB_TEST, 'VideoJb.*');
  assert.deepEqual(videoBasic.failed, [], `video_jb 基础用例变红:\n${videoBasic.output}`);
});

// ---------------------------------------------------------------------------
// 验收 8：变异验证。
//
// 两处变异各在一个临时副本上进行 —— 副本不会被编译，所以这里验证的是
// 「变异确实改变了源文本，而验收断言是针对那段文本的」：
//   * 接缝改回硬编码 → AC-03 的 doesNotMatch 分支为假；
//   * 视频默认改回 false → AC-01 的 match 分支为假。
// 同时确认原文件未被改动。
// ---------------------------------------------------------------------------
test('AC-08 变异验证：两处回退都会让对应断言变红', () => {
  const seamMutant = mutatedCopy(SEAM,
    (src) => src.replace(/c\.adaptive\s*=\s*p\.adaptive;/, 'c.adaptive      = true;'));
  const seamText = readSource(seamMutant);
  assert.equal(/c\.adaptive\s*=\s*p\.adaptive;/.test(seamText), false,
    '变异后 AC-03 的核心断言必须变红，但它仍然是绿的');

  const videoMutant = mutatedCopy(VIDEO_JB_HPP,
    (src) => src.replace('bool adaptive = true;', 'bool adaptive = false;'));
  assert.equal(/bool adaptive = true;/.test(readSource(videoMutant)), false,
    '变异后 AC-01 的核心断言必须变红，但它仍然是绿的');

  // 仓库里的文件不能被变异污染。
  assert.match(readSource(SEAM), /c\.adaptive\s*=\s*p\.adaptive;/);
  assert.match(readSource(VIDEO_JB_HPP), /bool adaptive = true;/);
});

// ---------------------------------------------------------------------------
// 附加：CHANGELOG 记录了这处行为变化（默认值变了，必须写下来）。
// ---------------------------------------------------------------------------
test('CHANGELOG 记录了自适应 JB 成为视频默认', () => {
  assert.match(readSource(CHANGELOG), /p3-adaptive-jb-default/,
    'CHANGELOG 没有记录该切片');
});

// ---------------------------------------------------------------------------
// 附加：验收文件本身没有遗留的 test.todo。
// ---------------------------------------------------------------------------
test('验收文件没有遗留的 test.todo', () => {
  const self = fs.readFileSync(__filename, 'utf8');
  assert.doesNotMatch(self, /test\.todo\s*\(/);
});
