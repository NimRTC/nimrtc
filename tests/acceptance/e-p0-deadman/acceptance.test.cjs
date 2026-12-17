// 验收测试 —— 切片 e-p0-deadman (具身智能 P0, plan G6)
// teleop 默认打开 dead-man 心跳看门狗；超时只触发一次；心跳恢复后计入 recovery。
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

test('EngineConfig 暴露 dead-man 配置，默认关闭', () => {
  const hpp = read('src/engine/include/nimrtc/engine/engine.hpp');
  assert.match(hpp, /bool deadman_enabled = false;/);
  assert.match(hpp, /std::uint32_t deadman_timeout_ms = 0;/);
  assert.match(hpp, /struct DeadmanReport/);
  assert.match(hpp, /using NIMRTC_API_STABLE DeadmanCallback/);
  assert.match(hpp, /void set_on_deadman\(DeadmanCallback cb\)/);
  assert.match(hpp, /DeadmanStats deadman_stats\(\) const noexcept;/);
  assert.match(hpp, /bool deadman_tripped\(\) const noexcept;/);
});

test('判定入口有启用守卫与激活守卫（无控制通道不判定）', () => {
  const cpp = read('src/engine/src/engine_control.cpp');
  const body = cpp.slice(cpp.indexOf('void NimRTCEngine::poll_deadman()'));
  assert.ok(body.length > 0, 'poll_deadman 未实现');
  // The rule is the pure judge in the collaborator header; the method
  // passes the two guards into it.
  assert.match(body, /judge_deadman\(/);
  const judge = read('src/engine/src/engine_deadman_state.hpp');
  assert.match(judge, /if \(!enabled \|\| !channel_active\) return DeadmanTransition::kNone;/);
});

test('超时只触发一次，心跳恢复后可再次触发', () => {
  const judge = read('src/engine/src/engine_deadman_state.hpp');
  // 一次性守卫：已触发则不重复触发。
  assert.match(judge, /if \(expired && !s\.tripped\)/);
  // 恢复：只在已触发且收到更新的心跳时。
  assert.match(judge, /if \(!expired && s\.tripped && last_heartbeat\.has_value\(\) &&/);
});

test('判定在每个 tick 的 drain 尾部执行', () => {
  const cpp = read('src/engine/src/engine_control.cpp');
  const body = cpp.slice(cpp.indexOf('void NimRTCEngine::drain_control_messages()'),
                         cpp.indexOf('// The dead-man watchdog (plan G6, embodied-AI P0)'));
  assert.match(body, /poll_deadman\(\);/);
});

test('teleop profile 打开 dead-man，其它 profile 不变', () => {
  const json = read('profiles/teleop.json');
  assert.match(json, /"deadman"\s*:\s*\{/);
  assert.match(json, /"enabled"\s*:\s*true/);
  assert.match(json, /"timeout_ms"\s*:\s*500/);

  const profiles = read('src/modules/assembly/include/nimrtc/assembly/profiles.hpp');
  const teleop = profiles.slice(profiles.indexOf('kProfileTeleop'),
                                profiles.indexOf('kProfileRelay'));
  assert.match(teleop, /\.deadman_enabled\s*=\s*true/);
  assert.match(teleop, /\.deadman_timeout_ms\s*=\s*500/);
});

test('assembly 桥接把 dead-man 传到 EngineConfig', () => {
  const bridge = read('src/modules/assembly/include/nimrtc/assembly/engine_bridge.hpp');
  assert.match(bridge, /cfg\.deadman_enabled\s*=\s*profile\.deadman_enabled;/);
  assert.match(bridge, /cfg\.deadman_timeout_ms\s*=\s*profile\.deadman_timeout_ms;/);
});

test('文档说明 teleop 默认打开、超时值与限制', () => {
  const doc = read('docs/profiles.md');
  assert.match(doc, /dead-man watchdog is \*\*on\*\* for teleop/);
  assert.match(doc, /timeout_ms = 500/);
  assert.match(doc, /skipped while the control channel is inactive/);
});

test('验收文件没有遗留的 test.todo', () => {
  const self = fs.readFileSync(__filename, 'utf8');
  assert.doesNotMatch(self, /test\.todo\s*\(/);
});
