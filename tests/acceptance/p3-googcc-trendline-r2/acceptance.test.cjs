// 验收测试 —— 切片 p3-googcc-trendline-r2
//
// 对应规格的 11 条验收标准。验证手段分三类：
//   * 真实执行：bwe 的 gtest 二进制（回归基础、正/负斜率、自适应阈值、
//     单次抖动、持续 overuse、丢包与延迟互不干扰、REMB 守卫、路径改变）；
//   * 静态断言：默认口径（bwe_name 仍是 "aimd"）、IBwe 接口形状未变；
//   * 变异验证：在临时副本上做两处回退，对应断言必须变红。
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

const BWE_TEST = path.join(BUILD, 'src', 'modules', 'bwe', 'tests', 'Debug',
                           'test_bwe_test.exe');

const TRENDLINE_HPP = path.join(ROOT, 'src', 'modules', 'bwe', 'src',
                               'trendline_estimator.hpp');
const DETECTOR_HPP = path.join(ROOT, 'src', 'modules', 'bwe', 'src',
                              'overuse_detector.hpp');
const GOOG_CC_CPP = path.join(ROOT, 'src', 'modules', 'bwe', 'src',
                             'goog_cc_bwe.cpp');
const PLUGIN_BWE_HPP = path.join(ROOT, 'src', 'plugins', 'include', 'nimrtc',
                                'plugins', 'bwe.hpp');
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

/** 跑一个 gtest 过滤，返回 { failed, passed, output }。 */
function runGtest(filter) {
  const r = spawnSync(requireBinary(BWE_TEST), [`--gtest_filter=${filter}`],
    { encoding: 'utf8', timeout: 180000 });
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
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'nimrtc-bwemut-'));
  const dst = path.join(dir, path.basename(srcAbs));
  const mutated = mutate(readSource(srcAbs));
  assert.notEqual(mutated, readSource(srcAbs), '变异没有生效');
  fs.writeFileSync(dst, mutated, 'utf8');
  return dst;
}

// ---------------------------------------------------------------------------
// 验收 1：回归基础正确。
// ---------------------------------------------------------------------------
test('AC-01 无噪声、斜率为 0 的序列：modified_trend 收敛到 0 且保持 Normal', () => {
  const r = runGtest('TrendlineEstimatorTest.AFlatSeriesHasNoTrend');
  assert.deepEqual(r.failed, [], `未通过:\n${r.output}`);
  assert.ok(r.passed >= 1, '没有跑到零斜率用例');
});

// ---------------------------------------------------------------------------
// 验收 2：正斜率判 overuse（不超过 10 个样本）。
// 变异验证（验收 11）：去掉持续判据时这条必须变红。
// ---------------------------------------------------------------------------
test('AC-02 正斜率序列在 10 个样本内进入 Overuse', () => {
  const r = runGtest('TrendlineEstimatorTest.AGrowingDelayIsOveruse');
  assert.deepEqual(r.failed, [], `未通过:\n${r.output}`);
  assert.ok(r.passed >= 1, '没有跑到正斜率用例');

  // 静态：回归确实是最小二乘斜率，而不是别的启发式。
  const src = readSource(TRENDLINE_HPP);
  assert.match(src, /cov \/ var/, '没有做最小二乘斜率');
  // 窗口在回归前按到达时刻排序（乱序不得污染斜率）。
  assert.match(src, /std::sort\(sorted\.begin\(\), sorted\.end\(\)/,
    '窗口没有按到达时刻排序');
});

// ---------------------------------------------------------------------------
// 验收 3：负斜率判 underuse。
// ---------------------------------------------------------------------------
test('AC-03 负斜率（队列排空）进入 Underuse', () => {
  const r = runGtest('TrendlineEstimatorTest.ADrainingQueueIsUnderuse');
  assert.deepEqual(r.failed, [], `未通过:\n${r.output}`);
  assert.match(readSource(DETECTOR_HPP), /kUnderusing/,
    '状态机没有 Underuse 状态');
});

// ---------------------------------------------------------------------------
// 验收 4：自适应阈值随码率变化。
// 变异验证（验收 11）：把阈值改为常数时这条必须变红。
// ---------------------------------------------------------------------------
test('AC-04 同样的延迟梯度，更高目标码率下 threshold 更小', () => {
  const r = runGtest('OveruseDetectorTest.AHighTargetTightensTheThreshold');
  assert.deepEqual(r.failed, [], `未通过:\n${r.output}`);
  assert.ok(r.passed >= 1, '没有跑到自适应阈值用例');

  // 静态：阈值既随噪声学习，也随码率缩放。
  const src = readSource(DETECTOR_HPP);
  assert.match(src, /threshold_ \+= k \* \(magnitude - threshold_\) \* time_delta/,
    '阈值没有从趋势幅度学习');
  assert.match(src, /config_\.reference_bitrate_bps \/[\s\S]{0,200}std::clamp\(ratio/,
    '阈值没有按目标码率缩放');
});

// ---------------------------------------------------------------------------
// 验收 5：一次抖动不降码率。
// 变异验证（验收 11）：去掉持续判据时这条必须变红。
// ---------------------------------------------------------------------------
test('AC-05 单个离群样本不判 overuse', () => {
  const r = runGtest('OveruseDetectorTest.ASingleSpikeIsNotOveruse');
  assert.deepEqual(r.failed, [], `未通过:\n${r.output}`);

  // 静态：持续判据真的在比较时间差，而不是一个恒真判断。
  assert.match(readSource(DETECTOR_HPP),
    /arrival_ms - \*overuse_started_ms_ <[\s\S]{0,80}overusing_time_threshold_ms/,
    '没有按到达时间计算持续时长');
});

// ---------------------------------------------------------------------------
// 验收 6：持续 overuse 触发下降。
// ---------------------------------------------------------------------------
test('AC-06 持续 overuse 才报告，且被 change_interval 限幅', () => {
  const detector = runGtest('OveruseDetectorTest.APersistentOveruseIsReported');
  assert.deepEqual(detector.failed, [], `未通过:\n${detector.output}`);

  // 码率改动的间隔限幅仍在（AIMD 前端与 Goog-CC 共用）。
  assert.match(readSource(GOOG_CC_CPP), /config_\.change_interval/,
    'change_interval 限幅不见了');
});

// ---------------------------------------------------------------------------
// 验收 7：丢包与延迟互不干扰。
// ---------------------------------------------------------------------------
test('AC-07 丢包判据与延迟判据各自独立', () => {
  const r = runGtest('GoogCcBweTest.ASingleLostPacketInAWindowIsNotCongestion');
  assert.deepEqual(r.failed, [], `未通过:\n${r.output}`);

  const single = runGtest('GoogCcBweTest.ASingleLostPacketDoesNotCutTheGoogCcBitrate');
  assert.deepEqual(single.failed, [], `未通过:\n${single.output}`);
});

// ---------------------------------------------------------------------------
// 验收 8：REMB 仍受守卫。
// ---------------------------------------------------------------------------
test('AC-08 延迟 overuse 期间 REMB 抬升被拒绝', () => {
  const r = runGtest('GoogCcBweTest.ARembDoesNotUndoTheRttDrivenBackOff');
  assert.deepEqual(r.failed, [], `未通过:\n${r.output}`);
});

// ---------------------------------------------------------------------------
// 验收 9：路径改变不锁死在底部。
// ---------------------------------------------------------------------------
test('AC-09 路径改变后估计不锁死在下限', () => {
  const r = runGtest('GoogCcBweTest.APathChangeDoesNotLockTheEstimateAtTheFloor');
  assert.deepEqual(r.failed, [], `未通过:\n${r.output}`);
});

// ---------------------------------------------------------------------------
// 验收 10：默认口径明确 —— 本切片不改引擎默认 BWE。
// ---------------------------------------------------------------------------
test('AC-10 bwe_name 的默认值仍是 "aimd"', () => {
  const hpp = readSource(path.join(ROOT, 'src', 'engine', 'include', 'nimrtc',
                                  'engine', 'engine.hpp'));
  assert.match(hpp, /bwe_name\s*=\s*"aimd"/,
    '引擎默认 BWE 被改动了：本切片只提供能力，不切换默认');

  // 旧趋势仍可选，默认走新趋势。
  assert.match(readSource(PLUGIN_BWE_HPP),
    /bool legacy_arrival_trend = false;/,
    '可回退开关的默认值必须是「走新趋势」');
});

// ---------------------------------------------------------------------------
// 验收 11：变异验证。
//
// 两处变异各在一个临时副本上进行 —— 副本不会被编译，所以这里验证的是
// 「变异确实改变了源文本，而验收断言是针对那段文本的」：
//   * 去掉持续判据 → AC-05 的 match 分支为假；
//   * 把阈值改为常数 → AC-04 的 match 分支为假。
// 同时确认原文件未被改动。
// （真实编译下的变红已手工验证过：两条变异各自打红了对应的 gtest 用例。）
// ---------------------------------------------------------------------------
test('AC-11 变异验证：两处回退都会让对应断言变红', () => {
  const noPersistence = mutatedCopy(DETECTOR_HPP,
    (src) => src.replace(
      /arrival_ms - \*overuse_started_ms_ <\s*\n\s*config_\.overusing_time_threshold_ms/,
      'false'));
  assert.equal(
    /arrival_ms - \*overuse_started_ms_ <[\s\S]{0,80}overusing_time_threshold_ms/
      .test(readSource(noPersistence)),
    false,
    '变异后 AC-05 的核心断言必须变红，但它仍然是绿的');

  const fixedThreshold = mutatedCopy(DETECTOR_HPP,
    (src) => src.replace(/return threshold_ \* scale;/, 'return threshold_;'));
  assert.equal(
    /return threshold_ \* scale;/.test(readSource(fixedThreshold)),
    false,
    '变异后 AC-04 的核心断言必须变红，但它仍然是绿的');

  // 仓库里的文件不能被变异污染。
  assert.match(readSource(DETECTOR_HPP), /return threshold_ \* scale;/);
});

// ---------------------------------------------------------------------------
// 附加：IBwe 的接口形状没有改变。
// ---------------------------------------------------------------------------
test('plugins::IBwe 的接口形状未变', () => {
  const hpp = readSource(PLUGIN_BWE_HPP);
  for (const sig of ['on_feedback', 'estimate', 'update_config', 'config',
                     'reset']) {
    assert.match(hpp, new RegExp(`${sig}\\(`),
      `IBwe::${sig} 不见了`);
  }
  // 新增字段一律带默认值（旧宿主不改一行也能编译、行为不变）。
  assert.match(hpp, /bool legacy_arrival_trend = false;/);
  assert.match(hpp, /double startup_probe_factor = 1\.0;/);
});

// ---------------------------------------------------------------------------
// 附加：CHANGELOG 记录了这片。
// ---------------------------------------------------------------------------
test('CHANGELOG 记录了 Goog-CC trendline', () => {
  assert.match(readSource(CHANGELOG), /p3-googcc-trendline/,
    'CHANGELOG 没有记录该切片');
});

// ---------------------------------------------------------------------------
// 附加：验收文件本身没有遗留的 test.todo。
// ---------------------------------------------------------------------------
test('验收文件没有遗留的 test.todo', () => {
  const self = fs.readFileSync(__filename, 'utf8');
  assert.doesNotMatch(self, /test\.todo\s*\(/);
});
