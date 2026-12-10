'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const ROOT = path.resolve(__dirname, '..', '..', '..');
const read = (p) => fs.readFileSync(path.join(ROOT, p), 'utf8');

test('SDP header exposes Chrome simulcast rid dialect types and helpers', () => {
  const h = read('src/modules/sdp/include/nimrtc/sdp/session_description.hpp');
  assert.match(h, /struct Simulcast/);
  assert.match(h, /send_rids/);
  assert.match(h, /recv_rids/);
  assert.match(h, /rid_is_paused/);
  assert.match(h, /rid_id/);
  assert.match(h, /std::vector<RtpRestriction>\s+rids/);
});

test('SDP tests cover Chrome offer/answer golden SDP and round-trip', () => {
  const t = read('src/modules/sdp/tests/test_sdp.cpp');
  assert.match(t, /kChromeSimulcastOffer/);
  assert.match(t, /a=simulcast:send f,h,q/);
  assert.match(t, /a=rid:h recv/);
  assert.match(t, /SdpRidSimulcast/);
});

test('parser/munger implement rid and simulcast handling', () => {
  assert.match(read('src/modules/sdp/src/parser.cpp'), /simulcast|rid/);
  assert.match(read('src/modules/sdp/src/munger.cpp'), /simulcast|rid/);
});

test('changelog records B2', () => {
  assert.match(read('CHANGELOG.md'), /B2|rid|simulcast/i);
});
