// 验收测试 —— 切片 e-p0-wire-priority (具身智能 P0, DC-2 缺口)
// teleop 的控制面与媒体面走同一传输栈；饱和链路下控制 p99 在预算内。
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { spawnSync } = require('node:child_process');

const ROOT = path.resolve(__dirname, '..', '..', '..');

function read(rel) {
  const abs = path.join(ROOT, rel);
  assert.ok(fs.existsSync(abs), `文件不存在: ${rel}`);
  return fs.readFileSync(abs, 'utf8').replace(/\r\n/g, '\n');
}

// JSON with // comments (the profile format).
function readJsonc(rel) {
  const text = read(rel).replace(/^\s*\/\/.*$/gm, '');
  return JSON.parse(text);
}

test('teleop 的 control.stack 与 media.stack 相同（同为 raw-udp-arq）', () => {
  const profile = readJsonc('profiles/teleop.json');
  const t = profile.transport;
  assert.equal(t.media.stack, t.control.stack);
  assert.equal(t.control.stack, 'raw-udp-arq');
  assert.equal(t.control.enabled, true);
  // 控制预算必须比媒体更紧：控制是迟滞最敏感的一路。
  assert.ok(t.control.max_p99_ms <= t.media.max_p99_ms);
});

test('teleop 策略映射到 §5.3 Rule 2（两平面同一栈）', () => {
  const header = read('src/modules/transport/include/nimrtc/transport/transport_strategy.hpp');
  const teleop = header.slice(header.indexOf('kStrategyTeleopUltraLowLatency'),
                               header.indexOf('kStrategyAgentGateway'));
  assert.match(teleop, /needs_browser_interop\s*=\s*false/);
  assert.match(teleop, /needs_high_freq_control\s*=\s*true/);

  // 规则表：Rule 2 让媒体与控制都是 raw-udp-arq。
  const selector = read('src/modules/transport/src/transport_selector.cpp');
  const rule2 = selector.slice(selector.indexOf('} else if (req.needs_high_freq_control) {'),
                               selector.indexOf('} else if (req.prefer_quic) {'));
  assert.match(rule2, /media_id\s*=\s*"raw-udp-arq"/);
  assert.match(rule2, /control_id\s*=\s*"raw-udp-arq"/);
});

test('已提交的饱和基准证据：控制 p99 在 50 ms 预算内', () => {
  const doc = JSON.parse(read('docs/benchmarks/control_saturation_windows_x86_64.json'));
  const budget = doc.profile.control_max_p99_ms;
  assert.equal(budget, 50);
  for (const scenario of doc.scenarios) {
    const s = scenario.summary;
    assert.ok(s.control_p99_ms < budget,
      `${scenario.name}: p99 ${s.control_p99_ms} ms 超过预算 ${budget} ms`);
    assert.equal(s.control_messages_dropped, 0, `${scenario.name}: 控制消息被丢弃`);
    assert.equal(s.control_messages_received, s.control_messages_sent);
  }
  // 饱和必须是真的：媒体链路确实丢包。
  const saturated = doc.scenarios.find((s) => s.name === 'saturated');
  assert.ok(saturated.summary.media_dropped_datagrams > 0);
  assert.equal(saturated.summary.five_tuples_distinct, true);
});

test('文档说明线级优先的前提与限制', () => {
  const doc = read('docs/profiles.md');
  assert.match(doc, /same transport stack as media/);
  assert.match(doc, /independence/, '必须说明跨平面是独立性而非抢占');
  assert.match(doc, /sctp.*loopback|cannot provide cross-plane priority/);
});

test('本机实测（可选）：饱和链路下控制 p99 ≤ 50 ms', (t) => {
  const binary = [
    'build/tests/bench_control_saturation.exe',
    'build/tests/Debug/bench_control_saturation.exe',
    'build/tests/bench_control_saturation',
  ].map((p) => path.join(ROOT, p)).find((p) => fs.existsSync(p));
  if (!binary) {
    // 不假装通过：本机没有基准二进制，实测这一项就是未做。
    t.skip('bench_control_saturation 未构建，实测跳过（已提交证据见上一条）');
    return;
  }
  const run = spawnSync(binary, [
    '--capacity-bps', '500000', '--freq-hz', '200', '--max-p99-ms', '50',
    '--duration-s', '10', '--width', '1280', '--height', '720', '--fps', '30',
  ], { encoding: 'utf8', timeout: 120000 });
  const lines = (run.stdout || '').trim().split('\n');
  const jsonLine = [...lines].reverse().find((l) => l.trim().startsWith('{'));
  assert.ok(jsonLine, `基准没有输出 JSON: ${run.stderr}`);
  const summary = JSON.parse(jsonLine).summary;
  assert.ok(summary.control_p99_ms < 50,
    `p99 ${summary.control_p99_ms} ms 超过 50 ms 预算`);
  assert.equal(summary.control_messages_dropped, 0);
});
