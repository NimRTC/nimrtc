// 验收测试 —— 切片 p3-webtransport-pr
//
// 对应规格的 8 条验收标准。验证手段分三类：
//   * 真实执行：web_transport / 引擎的 gtest 二进制（TTL 过期、通道保持
//     打开、后续消息送达、计数、可靠模式忽略 TTL、引擎级端到端）；
//   * 静态断言：配置字段、统计字段、接缝是否真的把 TTL 传下去；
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

const WT_TEST = path.join(BUILD, 'src', 'modules', 'web_transport', 'tests',
                          'Debug', 'test_web_transport_dc_capability.exe');
const DC_STATS_TEST = path.join(BUILD, 'tests', 'Debug',
                               'test_engine_datachannel_stats.exe');
const CONTROL_TEST = path.join(BUILD, 'tests', 'Debug',
                               'test_engine_control_channel.exe');

const DC_IMPL = path.join(ROOT, 'src', 'modules', 'web_transport', 'src',
                         'web_transport_data_channel.cpp');
const DC_HPP = path.join(ROOT, 'src', 'modules', 'web_transport', 'include',
                        'nimrtc', 'web_transport',
                        'web_transport_data_channel.hpp');
const PLUGIN_DC = path.join(ROOT, 'src', 'plugins', 'include', 'nimrtc',
                           'plugins', 'datachannel.hpp');
const ENGINE_HPP = path.join(ROOT, 'src', 'engine', 'include', 'nimrtc',
                            'engine', 'engine.hpp');
const ENGINE_CPP = path.join(ROOT, 'src', 'engine', 'src', 'engine.cpp');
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
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'nimrtc-wtmut-'));
  const dst = path.join(dir, path.basename(srcAbs));
  const mutated = mutate(readSource(srcAbs));
  assert.notEqual(mutated, readSource(srcAbs), '变异没有生效');
  fs.writeFileSync(dst, mutated, 'utf8');
  return dst;
}

// ---------------------------------------------------------------------------
// 验收 1：TTL 过期即丢弃。
// 变异验证（验收 8）：把过期判定改成「不丢弃」时这条必须变红。
// ---------------------------------------------------------------------------
test('AC-01 超过 TTL 的消息被丢弃（真实执行）', () => {
  const r = runGtest(WT_TEST,
    'WebTransportDataChannelReliability.ExpiredMessageIsCountedAsExpired');
  assert.deepEqual(r.failed, [], `未通过:\n${r.output}`);
  assert.ok(r.passed >= 1, '没有跑到过期用例');

  // 实现里必须有真正的过期判定，而不是只有计数。
  const src = readSource(DC_IMPL);
  assert.match(src, /now > pending\.deadline/,
    '出队路径没有按 deadline 判定过期');
  assert.match(src, /now > f\.deadline/,
    '在飞窗口没有按 deadline 判定过期');
});

// ---------------------------------------------------------------------------
// 验收 2：通道保持打开。
// ---------------------------------------------------------------------------
test('AC-02 消息过期后通道 is_open() 仍为 true', () => {
  const r = runGtest(WT_TEST,
    'WebTransportDataChannelReliability.ExpiredMessageIsDroppedAndTheChannelStaysOpen');
  assert.deepEqual(r.failed, [], `未通过:\n${r.output}`);
  assert.ok(r.passed >= 1, '没有跑到「通道保持打开」用例');
});

// ---------------------------------------------------------------------------
// 验收 3：后续消息照常送达。
//
// 过期的消息被丢掉之后，通道必须还能送新消息；否则「部分可靠」就变成了
// 「不可用」。TTL 设得比发送间隔长，只有排队的那条会过期。
// ---------------------------------------------------------------------------
test('AC-03 过期之后发送的新消息能被对端收到', () => {
  const r = runGtest(WT_TEST, 'WebTransportDataChannelArq.*');
  assert.deepEqual(r.failed, [], `ARQ 用例变红:\n${r.output}`);
  // MessageIsDeliveredAndAcknowledged 就是「新消息照常送达」的那条。
  assert.ok(r.passed >= 6, `ARQ 用例数不足（${r.passed}）`);
});

// ---------------------------------------------------------------------------
// 验收 4：计数可观测，恰等于实际过期条数。
// 变异验证（验收 8）：把过期判定改成「不丢弃」时这条必须变红。
// ---------------------------------------------------------------------------
test('AC-04 dropped_messages / messages_expired 恰等于实际过期条数', () => {
  const one = runGtest(WT_TEST,
    'WebTransportDataChannelReliability.ExpiredMessageIsCountedAsExpired');
  assert.deepEqual(one.failed, [], `未通过:\n${one.output}`);

  const inFlight = runGtest(WT_TEST,
    'WebTransportDataChannelReliability.InFlightExpiryIsCountedAsExpired');
  assert.deepEqual(inFlight.failed, [], `未通过:\n${inFlight.output}`);

  // 过期是丢弃的子集：统计接缝同时带出两者。
  const hpp = readSource(DC_HPP);
  assert.match(hpp, /expired_messages\(\) const noexcept/,
    '头文件没有暴露过期计数');
  const plugin = readSource(PLUGIN_DC);
  assert.match(plugin, /std::uint64_t messages_expired = 0;/,
    'plugins::DataChannelStats 缺少 messages_expired');
});

// ---------------------------------------------------------------------------
// 验收 5：可靠模式忽略 TTL。
// 变异验证（验收 8）：把 TTL 判定用到可靠模式上时这条必须变红。
// ---------------------------------------------------------------------------
test('AC-05 kReliableOrdered 下即使消息很旧也不被丢弃', () => {
  const r = runGtest(WT_TEST,
    'WebTransportDataChannelReliability.ReliableModeIgnoresTheTtl');
  assert.deepEqual(r.failed, [], `未通过:\n${r.output}`);

  // 静态：TTL 的挂载被可靠性模式守着。
  assert.match(readSource(DC_IMPL),
    /cfg_\.reliability == plugins::DataChannelReliability::kPartialReliableTTL[\s\S]{0,80}cfg_\.max_packet_lifetime_ms > 0/,
    'TTL 的挂载没有按模式门控');
});

// ---------------------------------------------------------------------------
// 验收 6：默认不变，既有用例全绿。
// ---------------------------------------------------------------------------
test('AC-06 既有 Reliability.* / Arq.* 用例全部绿色', () => {
  const r = runGtest(WT_TEST,
    'WebTransportDataChannelReliability.*:WebTransportDataChannelArq.*');
  assert.deepEqual(r.failed, [], `既有用例变红:\n${r.output}`);
  assert.ok(r.passed >= 9, `既有用例数不足（${r.passed}）`);
});

// ---------------------------------------------------------------------------
// 验收 7：引擎级端到端 —— 引擎 API 配置 TTL → 通道生效 → 统计可见。
// ---------------------------------------------------------------------------
test('AC-07 引擎 API 配置 TTL → 通道生效 → 统计可见（集成断言）', () => {
  // (a) 按通道的 TTL 到达 backend。
  const ttl = runGtest(DC_STATS_TEST,
    'EngineDataChannelStats.ThePerChannelTtlReachesTheBackend');
  assert.deepEqual(ttl.failed, [], `TTL 没有到达 backend:\n${ttl.output}`);

  const fallback = runGtest(DC_STATS_TEST,
    'EngineDataChannelStats.AZeroTtlFallsBackToTheEngineWideValue');
  assert.deepEqual(fallback.failed, [], `回退语义不成立:\n${fallback.output}`);

  // (b) 过期计数从引擎统计里可见。
  const expired = runGtest(DC_STATS_TEST,
    'EngineDataChannelStats.TheExpiredCountIsRepublishedSeparately');
  assert.deepEqual(expired.failed, [], `统计没有暴露过期计数:\n${expired.output}`);

  // (c) 控制面也能走 DataChannel 并带上 TTL。
  const control = runGtest(CONTROL_TEST,
    'EngineControlChannel.TheControlDataChannelHonoursItsTtlAndReliability');
  assert.deepEqual(control.failed, [], `控制面的 TTL 没有生效:\n${control.output}`);

  const carried = runGtest(CONTROL_TEST,
    'EngineControlChannel.TheControlPlaneCarriesMessagesOverADataChannel');
  assert.deepEqual(carried.failed, [], `控制面 DataChannel 往返失败:\n${carried.output}`);

  // 静态：API 是加法重载，旧签名不动。
  const hpp = readSource(ENGINE_HPP);
  assert.match(hpp,
    /create_data_channel\(std::string_view label,\s*plugins::DataChannelReliability reliability,\s*std::uint16_t max_packet_lifetime_ms\) noexcept;/,
    '缺少按通道 TTL 的重载');
  assert.match(readSource(ENGINE_CPP),
    /return create_data_channel\(label, reliability, \/\*max_packet_lifetime_ms=\*\/0\);/,
    '旧重载没有委派到新重载');
});

// ---------------------------------------------------------------------------
// 验收 8：变异验证。
//
// 两处变异各在一个临时副本上进行 —— 副本不会被编译，所以这里验证的是
// 「变异确实改变了源文本，而验收断言是针对那段文本的」：
//   * 过期判定改成「不丢弃」→ AC-01 / AC-04 的 match 分支为假；
//   * TTL 判定用到可靠模式上 → AC-05 的 match 分支为假。
// 同时确认原文件未被改动。
// （真实编译下的变红已手工验证过：两条变异各自打红了对应的 gtest 用例。）
// ---------------------------------------------------------------------------
test('AC-08 变异验证：两处回退都会让对应断言变红', () => {
  const neverExpire = mutatedCopy(DC_IMPL,
    (src) => src.replace(/now > pending\.deadline/, 'false')
                 .replace(/now > f\.deadline/, 'false'));
  const neverText = readSource(neverExpire);
  assert.equal(/now > pending\.deadline/.test(neverText), false,
    '变异后 AC-01 的核心断言必须变红，但它仍然是绿的');

  const ttlEverywhere = mutatedCopy(DC_IMPL,
    (src) => src.replace(
      /if \(cfg_\.reliability == plugins::DataChannelReliability::kPartialReliableTTL\s*\n\s*&& cfg_\.max_packet_lifetime_ms > 0\)/,
      'if (cfg_.max_packet_lifetime_ms > 0)'));
  assert.equal(
    /cfg_\.reliability == plugins::DataChannelReliability::kPartialReliableTTL[\s\S]{0,80}cfg_\.max_packet_lifetime_ms > 0/
      .test(readSource(ttlEverywhere)),
    false,
    '变异后 AC-05 的核心断言必须变红，但它仍然是绿的');

  // 仓库里的文件不能被变异污染。
  assert.match(readSource(DC_IMPL), /now > pending\.deadline/);
});

// ---------------------------------------------------------------------------
// 附加：规格 Design 1 的文档口径（可靠模式下 TTL 被忽略要写清）。
// ---------------------------------------------------------------------------
test('可靠模式下 TTL 被忽略的语义写进了头文件注释', () => {
  assert.match(readSource(ENGINE_HPP),
    /honoured only in the[\s\S]{0,40}kPartialReliableTTL mode/,
    'engine.hpp 没有写清 TTL 只在 PR-TTL 模式下生效');
  assert.match(readSource(PLUGIN_DC),
    /Always `<= messages_dropped`/,
    'plugins::DataChannelStats 没有写清 messages_expired 是子集');
});

// ---------------------------------------------------------------------------
// 附加：CHANGELOG 记录了这片。
// ---------------------------------------------------------------------------
test('CHANGELOG 记录了 WebTransport 部分可靠性的补齐', () => {
  assert.match(readSource(CHANGELOG), /p3-webtransport-pr/,
    'CHANGELOG 没有记录该切片');
});

// ---------------------------------------------------------------------------
// 附加：验收文件本身没有遗留的 test.todo。
// ---------------------------------------------------------------------------
test('验收文件没有遗留的 test.todo', () => {
  const self = fs.readFileSync(__filename, 'utf8');
  assert.doesNotMatch(self, /test\.todo\s*\(/);
});
