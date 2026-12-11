// 验收测试 —— 切片 c4-bwe-depth
//
// 估计器深度的证据面：配置字段缺省关闭、启动探测有单测、插件已注册、
// 工件含三种估计器与明确结论、默认行为不变。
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
// 验收标准 1：配置字段存在且缺省 1.0（关闭）。
// ---------------------------------------------------------------------------
test('BweConfig::startup_probe_factor 存在且缺省为 1.0', () => {
  const hpp = read('src/plugins/include/nimrtc/plugins/bwe.hpp');
  assert.match(hpp, /double startup_probe_factor = 1\.0;/);
});

// ---------------------------------------------------------------------------
// 验收标准 3/4：启动探测的实现与终止条件在源码里可见，且有单测。
// ---------------------------------------------------------------------------
test('启动探测在第一次拥塞信号时终止，且不回升', () => {
  const cpp = read('src/modules/bwe/src/goog_cc_bwe.cpp');
  assert.match(cpp, /startup_done_ = true;/, '拥塞信号必须置位 startup_done_');
  assert.doesNotMatch(cpp, /startup_done_ = false;\s*\/\/[^\n]*restart/,
    '启动阶段不能重启');
  const tests = read('src/modules/bwe/tests/test_bwe.cpp');
  assert.match(tests, /ALossEndsTheStartupPhaseForGood/);
  assert.match(tests, /TheStartupProbeGrowsFasterThanTheOrdinaryProbe/);
});

// ---------------------------------------------------------------------------
// 验收标准 5：插件注册与 bench / 工具接线。
// ---------------------------------------------------------------------------
test('goog-cc-startup 已注册，bench 与工具脚本接受它', () => {
  const plugin = read('src/modules/bwe/src/bwe_plugin.cpp');
  assert.match(plugin, /"goog-cc-startup"/);
  const bench = read('tests/bench/bench_saturation.cpp');
  assert.match(bench, /goog-cc-startup/);
  const tool = read('tools/benchmark_saturation.py');
  assert.match(tool, /goog-cc-startup/);
});

// ---------------------------------------------------------------------------
// 验收标准 6：工件含三种估计器与明确结论。
// ---------------------------------------------------------------------------
test('docs/benchmarks/v1.4x-bwe-depth.md 含三种估计器与明确结论', () => {
  const doc = read('docs/benchmarks/v1.4x-bwe-depth.md');
  for (const name of ['aimd', 'goog-cc', 'goog-cc-startup']) {
    assert.ok(doc.includes(name), `工件必须包含 ${name}`);
  }
  assert.match(doc, /does not lose|不输/,
    '结论必须是明确的「不输于」判断');
});

// ---------------------------------------------------------------------------
// 验收标准 7：默认估计器仍是 aimd。
// ---------------------------------------------------------------------------
test('EngineConfig::bwe_name 的默认值仍是 aimd', () => {
  const hpp = read('src/engine/include/nimrtc/engine/engine.hpp');
  assert.match(hpp, /std::string bwe_name = "aimd";/);
});

// ---------------------------------------------------------------------------
// 验收标准 8：没有遗留 test.todo。
// ---------------------------------------------------------------------------
test('验收文件没有遗留的 test.todo', () => {
  const self = fs.readFileSync(__filename, 'utf8');
  assert.doesNotMatch(self, /test\.todo\s*\(/);
});
