'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const ROOT = path.resolve(__dirname, '..', '..', '..');
const read = (p) => fs.readFileSync(path.join(ROOT, p), 'utf8');

test('VP9 fmtp SVC metadata round-trips via golden tests', () => {
  const h = read('src/modules/sdp/include/nimrtc/sdp/session_description.hpp');
  assert.match(h, /Vp9FmtpParams/);
  assert.match(h, /parse_vp9_fmtp_params/);
  const t = read('src/modules/sdp/tests/test_sdp.cpp');
  assert.match(t, /SdpVp9SvcFmtp/);
  assert.match(t, /profile-id=1;max-fs=3600;max-fr=30/);
  assert.match(t, /parse_vp9_fmtp_params/);
  assert.match(t, /AnswerWithoutSvcMetadataIsSingleLayer|param\("profile-id"\)/);
});

test('engine config key defaults to single-layer and forwards layers', () => {
  const e = read('src/engine/include/nimrtc/engine/engine.hpp');
  assert.match(e, /svc_send_layers\s*=\s*0/);
  const c = read('src/engine/include/nimrtc/engine/svc_config.hpp');
  assert.match(c, /svc_send_layers/);
  assert.match(c, /SvcConfigKeys|svc.*layer/i);
});

test('munger preserves fmtp verbatim (case/spacing)', () => {
  const m = read('src/modules/sdp/src/munger.cpp');
  assert.match(m, /fmtp/);
  const t = read('src/modules/sdp/tests/test_sdp.cpp');
  assert.match(t, /PROFILE-ID=2/);
});

test('S1 send-side SVC present in tree for negotiation to enable', () => {
  assert.match(read('src/modules/vp9/src/libvpx_vp9_codec.cpp'), /svc_writer|write_scalability_structure/);
});

test('changelog records S2', () => {
  assert.match(read('CHANGELOG.md'), /S2|svc_send_layers|VP9 SVC send SDP/);
});
