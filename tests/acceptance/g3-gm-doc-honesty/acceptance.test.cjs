'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const ROOT = path.resolve(__dirname, '..', '..', '..');
const read = (p) => fs.readFileSync(path.join(ROOT, p), 'utf8');

test('engine_config states SM4-GCM is NimRTC-to-NimRTC only', () => {
  const doc = read('docs/api/engine_config.md');
  assert.match(doc, /SRTP_SM4_GCM/);
  assert.match(doc, /NimRTC\s*(↔|->|→|to)\s*NimRTC|NimRTC-to-NimRTC|NimRTC peers only/i);
  assert.match(doc, /does[^.]*not[^.]*interoperate with wolfSSL, Chrome or\s+Firefox|不[^。]*wolfSSL[^。]*Chrome[^。]*Firefox/i);
});

test('engine_config requires opt-in flag', () => {
  assert.match(read('docs/api/engine_config.md'), /NIMRTC_ENABLE_SRTP_SM4_GCM=ON/);
});

test('changelog aligns with doc honesty', () => {
  const cl = read('CHANGELOG.md');
  assert.match(cl, /SRTP_SM4_GCM|SM4-GCM/);
});
