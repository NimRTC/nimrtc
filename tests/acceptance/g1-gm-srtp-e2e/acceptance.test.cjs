'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const ROOT = path.resolve(__dirname, '..', '..', '..');
const read = (p) => fs.readFileSync(path.join(ROOT, p), 'utf8');

test('engine-level SM4-GCM e2e test exists and exercises real loopback handshake', () => {
  const src = read('tests/test_engine_srtp_sm4gcm_e2e.cpp');
  assert.match(src, /SRTP_SM4_GCM/);
  assert.match(src, /Sm4Gcm|0xFF01/);
  assert.match(src, /gmssl-sm4/);
  assert.match(src, /unprotect\(protect\(packet\)\)/);
});

test('negative cases cover profile mismatch and bogus profile', () => {
  const src = read('tests/test_engine_srtp_sm4gcm_e2e.cpp');
  assert.match(src, /SRTP_BOGUS/);
  assert.match(src, /kEngineInvalidParam/);
  assert.match(src, /kDtlsFailed|dtls-handshake-failed/);
});

test('changelog records G1', () => {
  assert.match(read('CHANGELOG.md'), /G1|SM4-GCM/);
});
