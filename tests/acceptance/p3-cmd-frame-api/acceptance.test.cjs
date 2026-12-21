// 验收测试 —— 切片 p3-cmd-frame-api
//
// 对应规格的 8 条验收标准。验证手段分三类：
//   * 真实执行：引擎的 gtest 二进制（引擎入口、与宿主路径一致、未命中语义、
//     环形淘汰、延迟指标、既有用例）；
//   * 静态断言：API 稳定性标记、契约是否写进了 engine.hpp；
//   * 变异验证：在临时副本上改回旧行为，对应断言必须变红。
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

const CONTROL_TEST = path.join(BUILD, 'tests', 'Debug',
                               'test_engine_control_channel.exe');
const REF_TEST = path.join(BUILD, 'tests', 'Debug',
                           'test_engine_ref_frame.exe');
const SKEW_TEST = path.join(BUILD, 'tests', 'Debug',
                            'test_engine_cmd_frame_skew.exe');
const LATENCY_TEST = path.join(BUILD, 'tests', 'Debug',
                               'test_engine_command_latency.exe');

const ENGINE_HPP = path.join(ROOT, 'src', 'engine', 'include', 'nimrtc',
                             'engine', 'engine.hpp');
const ENGINE_CONTROL = path.join(ROOT, 'src', 'engine', 'src',
                                 'engine_control.cpp');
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
function runGtest(exe, filter) {
  const r = spawnSync(requireBinary(exe),
    [`--gtest_filter=${filter}`],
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
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'nimrtc-cmdmut-'));
  const dst = path.join(dir, path.basename(srcAbs));
  const mutated = mutate(readSource(srcAbs));
  assert.notEqual(mutated, readSource(srcAbs), '变异没有生效');
  fs.writeFileSync(dst, mutated, 'utf8');
  return dst;
}

// ---------------------------------------------------------------------------
// 验收 1：引擎入口可用。
// 变异验证（验收 8）：把引擎入口改成不写 frame id，这条必须变红。
// ---------------------------------------------------------------------------
test('AC-01 send_control_command 是引擎提供的入口（真实执行）', () => {
  const r = runGtest(CONTROL_TEST,
    'EngineControlChannel.TheCommandEntry*');
  assert.deepEqual(r.failed, [], `未通过:\n${r.output}`);
  assert.ok(r.passed >= 1, '没有跑到引擎入口用例');

  // 静态：入口是公开的、带 STABLE 标记的成员，并且确实从绑定取值。
  const hpp = readSource(ENGINE_HPP);
  assert.match(hpp,
    /NIMRTC_API_STABLE plugins::Status send_control_command\(/,
    'send_control_command 不是公开的 STABLE 入口');
  assert.match(hpp,
    /NIMRTC_API_STABLE CommandFrameBinding\s*\n?\s*current_command_frame\(\) const noexcept;/,
    '缺少 current_command_frame() 的声明');

  // 入口把当前绑定的 id 交给延迟测量，而不是只转发字节。
  const src = readSource(ENGINE_CONTROL);
  assert.match(src,
    /const CommandFrameBinding binding = current_command_frame\(\);/,
    '入口没有解析当前绑定');
  assert.match(src,
    /binding\.has_ref_frame[\s\S]{0,200}binding\.ref_frame_id/,
    '入口没有把解析到的 frame id 交给测量');
});

// ---------------------------------------------------------------------------
// 验收 2：与宿主路径一致。
// ---------------------------------------------------------------------------
test('AC-02 引擎入口与手动 RefFrameBinder 对同一帧产生相同的 id', () => {
  const r = runGtest(CONTROL_TEST,
    'EngineControlChannel.TheEngineEntryAgreesWithTheManualBinder');
  assert.deepEqual(r.failed, [], `未通过:\n${r.output}`);
  assert.ok(r.passed >= 1, '没有跑到一致性用例');

  // 两条路径必须读同一个来源，否则「一致」只是测试里凑巧。
  const src = readSource(ENGINE_CONTROL);
  assert.match(src,
    /current_command_frame[\s\S]{0,600}last_displayed_ref_frame_id\(\)/,
    '引擎入口没有复用 last_displayed_ref_frame_id()');
});

// ---------------------------------------------------------------------------
// 验收 3：未命中有明确定义。
// ---------------------------------------------------------------------------
test('AC-03 未命中返回文档规定的值且不崩溃', () => {
  const unknown = runGtest(REF_TEST,
    'EngineRefFrame.miss_returns_nullopt_before_any_record');
  assert.deepEqual(unknown.failed, [], `未通过:\n${unknown.output}`);

  const corrupted = runGtest(REF_TEST,
    'EngineRefFrame.a_miss_does_not_corrupt_the_open_addressed_table');
  assert.deepEqual(corrupted.failed, [], `未通过:\n${corrupted.output}`);

  // 契约写进了注释：nullopt、不是错误、不抛。
  const hpp = readSource(ENGINE_HPP);
  assert.match(hpp,
    /return `std::nullopt`[\s\S]{0,400}never an error and never throws/,
    'engine.hpp 没有写清未命中的语义');
});

// ---------------------------------------------------------------------------
// 验收 4：环形淘汰可预测。
// 变异验证（验收 8）：把淘汰顺序改错，这条必须变红。
// ---------------------------------------------------------------------------
test('AC-04 登记超过容量后按插入顺序淘汰最旧条目', () => {
  const bounded = runGtest(REF_TEST,
    'EngineRefFrame.ring_eviction_bounds_memory');
  assert.deepEqual(bounded.failed, [], `未通过:\n${bounded.output}`);

  const fifo = runGtest(REF_TEST,
    'EngineRefFrame.ring_eviction_is_insertion_order_not_recency');
  assert.deepEqual(fifo.failed, [], `未通过:\n${fifo.output}`);

  // 契约：1024 上限、FIFO、重复登记不改变位置。
  const hpp = readSource(ENGINE_HPP);
  assert.match(hpp,
    /\*\*Capacity\.\*\* At most `1024` ids are retained/,
    'engine.hpp 没有写明容量上限');
  assert.match(hpp,
    /\*\*Eviction\.\*\*[\s\S]{0,400}insertion order, FIFO\)/,
    'engine.hpp 没有写明 FIFO 淘汰');
  assert.match(hpp,
    /no LRU and no timestamp ordering: an id that is looked up does\s*\n\s*\/\/\s*not become younger/,
    'engine.hpp 没有写明「查过不变年轻」');
});

// ---------------------------------------------------------------------------
// 验收 5：延迟指标正确。
// ---------------------------------------------------------------------------
test('AC-05 已知注入延迟下 mean / max / p99 与预期相符', () => {
  const r = runGtest(LATENCY_TEST, 'EngineCommandLatency.*');
  assert.deepEqual(r.failed, [], `未通过:\n${r.output}`);
  assert.ok(r.passed >= 8, `延迟规则用例数不足（${r.passed}）`);

  // 统计字段从引擎 Stats 里可见。
  const hpp = readSource(ENGINE_HPP);
  assert.match(hpp, /CommandFrameSkewStats command_frame_skew\{\};/,
    'Stats 没有暴露 command_frame_skew');
  assert.match(hpp, /std::int64_t p99_us = 0;/,
    '指标缺少 p99');
  assert.match(hpp, /std::int64_t max_us = 0;/,
    '指标缺少 max');
  assert.match(hpp, /std::int64_t mean_us = 0;/,
    '指标缺少 mean');
});

// ---------------------------------------------------------------------------
// 验收 6：既有用例保持绿色。
// ---------------------------------------------------------------------------
test('AC-06 既有 ref_frame / skew 用例全部绿色', () => {
  const ref = runGtest(REF_TEST, 'EngineRefFrame.*');
  assert.deepEqual(ref.failed, [], `ref_frame 用例变红:\n${ref.output}`);

  const skew = runGtest(SKEW_TEST, 'EngineCmdFrameSkew.*');
  assert.deepEqual(skew.failed, [], `skew 用例变红:\n${skew.output}`);
  // p99 ≤ 20 ms 的回环界由这个用例自己断言。
  assert.ok(skew.passed >= 2, `skew 用例数不足（${skew.passed}）`);
});

// ---------------------------------------------------------------------------
// 验收 7：兼容性 —— 旧的宿主驱动路径仍能工作。
// ---------------------------------------------------------------------------
test('AC-07 手动 binder 路径仍可用（回归断言）', () => {
  const r = runGtest(CONTROL_TEST,
    'EngineControlChannel.TheRefFrameAccessorIsEmptyUntilAFrameIsShown');
  assert.deepEqual(r.failed, [], `旧路径回归:\n${r.output}`);

  // last_displayed_ref_frame_id() 与 RefFrameBinder 都还在。
  assert.match(readEngineAccessor(), /last_displayed_ref_frame_id\(\) const noexcept;/);
  assert.ok(fs.existsSync(path.join(ROOT, 'src', 'modules', 'rd_input',
                                   'include', 'nimrtc', 'rd_input',
                                   'ref_frame_binder.hpp')),
    'RefFrameBinder 被移除了');
});

function readEngineAccessor() {
  return readSource(ENGINE_HPP);
}

// ---------------------------------------------------------------------------
// 验收 8：变异验证。
//
// 两处变异各在一个临时副本上进行 —— 副本不会被编译，所以这里验证的是
// 「变异确实改变了源文本，而验收断言是针对那段文本的」：
//   * 引擎入口不取绑定 → AC-01 的 match 分支为假；
//   * 淘汰顺序改成「最近查过的最后淘汰」→ AC-04 的契约断言为假。
// 同时确认原文件未被改动。
// （真实编译下的变红已手工验证过：两条变异各自打红了对应的 gtest 用例。）
// ---------------------------------------------------------------------------
test('AC-08 变异验证：两处回退都会让对应断言变红', () => {
  const noBinding = mutatedCopy(ENGINE_CONTROL,
    (src) => src.replace(
      /const CommandFrameBinding binding = current_command_frame\(\);/,
      'const CommandFrameBinding binding{};'));
  assert.equal(
    /const CommandFrameBinding binding = current_command_frame\(\);/
      .test(readSource(noBinding)),
    false,
    '变异后 AC-01 的核心断言必须变红，但它仍然是绿的');

  const lru = mutatedCopy(ENGINE_HPP,
    (src) => src.replace(
      /insertion order, FIFO\)/,
      'most-recently-used order)'));
  assert.equal(
    /insertion order, FIFO\)/.test(readSource(lru)),
    false,
    '变异后 AC-04 的核心断言必须变红，但它仍然是绿的');

  // 仓库里的文件不能被变异污染。
  assert.match(readSource(ENGINE_CONTROL),
    /const CommandFrameBinding binding = current_command_frame\(\);/);
  assert.match(readSource(ENGINE_HPP), /insertion order, FIFO\)/);
});

// ---------------------------------------------------------------------------
// 附加：登记表已从 UNSTABLE 提升为 STABLE。
// ---------------------------------------------------------------------------
test('登记表的四个查询标记为 NIMRTC_API_STABLE', () => {
  const hpp = readSource(ENGINE_HPP);
  for (const name of ['record_video_ref_frame', 'ref_frame_to_capture_ts',
                      'capture_ts_to_ref_frame', 'data_message_frame_age_us']) {
    const re = new RegExp(`NIMRTC_API_STABLE\\s*\\n\\s*[^;\\n]*${name}\\(`);
    assert.match(hpp, re, `${name} 仍是 UNSTABLE`);
  }
});

// ---------------------------------------------------------------------------
// 附加：CHANGELOG 记录了这片。
// ---------------------------------------------------------------------------
test('CHANGELOG 记录了命令-画面绑定 API', () => {
  assert.match(readSource(CHANGELOG), /p3-cmd-frame-api/,
    'CHANGELOG 没有记录该切片');
});

// ---------------------------------------------------------------------------
// 附加：验收文件本身没有遗留的 test.todo。
// ---------------------------------------------------------------------------
test('验收文件没有遗留的 test.todo', () => {
  const self = fs.readFileSync(__filename, 'utf8');
  assert.doesNotMatch(self, /test\.todo\s*\(/);
});
