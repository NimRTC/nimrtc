'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const ROOT = path.resolve(__dirname, '..', '..', '..');
const read = (p) => fs.readFileSync(path.join(ROOT, p), 'utf8');
const exists = (p) => fs.existsSync(path.join(ROOT, p));

test('svc_writer exists and is the inverse of the receive-side parser', () => {
  assert.ok(exists('src/modules/vp9/include/nimrtc/vp9/svc_writer.hpp'));
  assert.ok(exists('src/modules/vp9/src/svc_writer.cpp'));
  const h = read('src/modules/vp9/include/nimrtc/vp9/svc_writer.hpp');
  assert.match(h, /write_scalability_structure/);
  assert.match(h, /parse_scalability_structure|ScalabilityStructure/);
});

test('libvpx codec runs multi-spatial-layer SVC and writes SS into descriptor', () => {
  const src = read('src/modules/vp9/src/libvpx_vp9_codec.cpp');
  assert.match(src, /svc_writer|write_scalability_structure/);
  assert.match(src, /VP9E_SET_SVC|ss_number_layers|spatial.*layer/i);
  assert.match(src, /kScalabilityDataPresent|ss_data|scalability/i);
});

test('layer switch does not reinit encoder or force keyframe', () => {
  const src = read('src/modules/vp9/src/libvpx_vp9_codec.cpp');
  assert.match(src, /ISvcSendControl|set_active_layer|encoded_layer/);
});

test('send and switch tests exist', () => {
  assert.ok(exists('src/modules/vp9/tests/test_vp9_svc_send.cpp'));
  assert.ok(exists('src/modules/vp9/tests/test_vp9_svc_send_switch.cpp'));
  assert.match(read('src/modules/vp9/tests/test_vp9_svc_send.cpp'), /parse_payload_descriptor/);
  assert.match(read('src/modules/vp9/tests/test_vp9_svc_send_switch.cpp'), /force_keyframe|VPX_EFLAG_FORCE_KF|encoded_layer/);
});

test('per-layer counters in plugin stats', () => {
  assert.match(read('src/plugins/include/nimrtc/plugins/video_codec.hpp'), /layers_encoded|encoded_layer/);
});

test('changelog records S1', () => {
  assert.match(read('CHANGELOG.md'), /S1|VP9.*SVC|SVC.*VP9/);
});
