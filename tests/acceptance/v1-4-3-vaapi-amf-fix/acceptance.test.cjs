// 验收测试 —— 切片 v1-4-3-vaapi-amf-fix (WP-0)
// VA-API 恢复强制 IDR、AMF kErrTryAgain、FIFO 有界、发布预检锁定 tag 基线。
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

test('VA-API 恢复后强制 IDR 并计数 recoveries', () => {
  const cpp = read('src/modules/h265/src/vaapi_h265_encoder.cpp');
  assert.match(cpp, /force_idr_next_ = true;/);
  assert.match(cpp, /\+\+stats_\.recoveries;/);
});

test('AMF 无包返回 kErrTryAgain，引擎两路径透传，try_again 计数', () => {
  const amf = read('src/modules/h265/src/amf_h265_encoder.cpp');
  assert.match(amf, /return plugins::kErrTryAgain;/);
  assert.match(amf, /\+\+stats_\.try_again;/);
  const base = read('src/plugins/include/nimrtc/plugins/base.hpp');
  assert.match(base, /kErrTryAgain\s*=\s*0x1009/);
  const vc = read('src/plugins/include/nimrtc/plugins/video_codec.hpp');
  assert.match(vc, /std::uint64_t try_again = 0;/);
  assert.match(vc, /std::uint64_t recoveries = 0;/);
  const vp = read('src/engine/src/video_pipeline.cpp');
  assert.match(vp, /enc_rc == plugins::kErrTryAgain/);
  const vs = read('src/engine/src/engine_video_streams.cpp');
  assert.match(vs, /enc_rc == plugins::kErrTryAgain/);
});

test('pending_infos_ 有界 kMaxPendingInfos = 120', () => {
  const amf = read('src/modules/h265/src/amf_h265_encoder.cpp');
  assert.match(amf, /kMaxPendingInfos = 120/);
  assert.match(amf, /pending_infos_\.size\(\) > kMaxPendingInfos/);
});

test('发布预检打印服务器 tag 并固定同步基线', () => {
  const sh = read('scripts/check-release-freeze.sh');
  assert.match(sh, /git ls-remote --tags origin/);
  assert.match(sh, /git fetch origin --prune --force --tags/);
});

test('验收文件没有遗留的 test.todo', () => {
  const self = fs.readFileSync(__filename, 'utf8');
  assert.doesNotMatch(self, /test\.todo\s*\(/);
});
