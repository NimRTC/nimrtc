// 验收测试 —— 切片 e-p0-cmd-frame-skew (具身智能 P0, plan G5+E9)
// 命令携带 ref_frame，接收端能回放对应画面，并测出命令时刻与帧时刻的偏差。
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

test('引擎 API 已提供 ref_frame 解析与偏差查询', () => {
  const hpp = read('src/engine/include/nimrtc/engine/engine.hpp');
  assert.match(hpp, /ref_frame_to_capture_ts\(/);
  assert.match(hpp, /data_message_frame_age_us\(/);
  assert.match(hpp, /displayed_frame_for_ref_frame\(/);
  assert.match(hpp, /last_displayed_ref_frame_id\(\)/);
  assert.match(hpp, /bool\s+has_ref_frame/);
});

test('回环测试：100 条命令全部解析到已知帧，p99 不超过 20 ms 阈值', () => {
  const test_src = read('tests/test_engine_cmd_frame_skew.cpp');
  // 100 条命令。
  assert.match(test_src, /kCommands = 100/);
  // 每条命令断言解析成功（has_ref_frame 为真）。
  assert.match(test_src, /EXPECT_TRUE\(info\.has_ref_frame\)/);
  // 偏差 p99 有阈值断言。
  assert.match(test_src, /kLoopbackMaxP99Us = 20'000/);
  assert.match(test_src, /EXPECT_LE\(p99, kLoopbackMaxP99Us\)/);
  // 阈值只代表回环，文档写在文件注释里。
  assert.match(test_src, /loopback regression bound/);
});

test('未知 ref_frame 返回 has_ref_frame == false 而不是崩溃', () => {
  const test_src = read('tests/test_engine_cmd_frame_skew.cpp');
  const body = test_src.slice(test_src.indexOf('unknown_ref_frame_is_reported_not_a_crash'));
  assert.match(body, /EXPECT_FALSE\(engine\.ref_frame_to_capture_ts\(kUnknownId\)/);
  assert.match(body, /EXPECT_FALSE\(engine\.data_message_frame_age_us\(kUnknownId\)/);
  assert.match(body, /EXPECT_FALSE\(displayed\.has_value\(\)\)/);
});

test('测试已在 ctest 中登记', () => {
  const cmake = read('tests/CMakeLists.txt');
  assert.match(cmake, /nimrtc_add_engine_test\(test_engine_cmd_frame_skew test_engine_cmd_frame_skew\.cpp\)/);
});
