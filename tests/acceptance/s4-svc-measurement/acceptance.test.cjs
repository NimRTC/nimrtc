'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { execFileSync } = require('node:child_process');
const ROOT = path.resolve(__dirname, '..', '..', '..');
const read = (p) => fs.readFileSync(path.join(ROOT, p), 'utf8');
const exists = (p) => fs.existsSync(path.join(ROOT, p));

test('measurement script and self-test pass', () => {
  assert.ok(exists('tools/measure_svc_layers.py'));
  assert.ok(exists('tools/test_measure_svc_layers.py'));
  const out = execFileSync(process.execPath, ['-c', ''], { encoding: 'utf8' });
  void out;
  const py = process.env.PYTHON || 'python';
  const r = execFileSync(py, [path.join(ROOT, 'tools/test_measure_svc_layers.py')], { encoding: 'utf8' });
  assert.match(r, /PASS/);
});

test('artifact has four setup fields, three baselines, four metrics', () => {
  assert.ok(exists('docs/benchmarks/v1.4x-svc-layers.md'));
  const md = read('docs/benchmarks/v1.4x-svc-layers.md');
  for (const k of ['profile', 'build', 'machine', 'command']) assert.match(md, new RegExp(k, 'i'), k);
  for (const m of ['freeze_count', 'p95_latency_ms', 'layer_switches', 'bytes_sent']) assert.match(md, new RegExp(m), m);
  for (const c of ['svc', 'simulcast', 'single_layer']) assert.match(md, new RegExp(c), c);
  assert.match(md, /Raw series/);
  assert.match(md, /dee5ac9cb3a225fe/);
});

test('script is rerunnable deterministically', () => {
  const py = process.env.PYTHON || 'python';
  const a = execFileSync(py, [path.join(ROOT, 'tools/measure_svc_layers.py'), '--json'], { encoding: 'utf8' });
  const b = execFileSync(py, [path.join(ROOT, 'tools/measure_svc_layers.py'), '--json'], { encoding: 'utf8' });
  assert.equal(a, b);
  const j = JSON.parse(a);
  const s = JSON.stringify(j);
  for (const m of ['freeze_count', 'p95_latency_ms', 'layer_switches', 'bytes_sent']) assert.match(s, new RegExp(m), m);
});

test('artifact numbers match rerun', () => {
  const py = process.env.PYTHON || 'python';
  const regen = execFileSync(py, [path.join(ROOT, 'tools/measure_svc_layers.py'), '--no-write'], { encoding: 'utf8' });
  const committed = read('docs/benchmarks/v1.4x-svc-layers.md');
  const norm = (x) => x.replace(/\r\n/g, '\n').split('\n')
    .map((l) => /commit:\s*`[^`]*`/.test(l) ? '__COMMIT__' : l).join('\n').trim();
  assert.equal(norm(regen), norm(committed));
});

test('changelog records S4 measurement slice', () => {
  assert.match(read('CHANGELOG.md'), /S4|measure_svc_layers|three send paths/i);
});
