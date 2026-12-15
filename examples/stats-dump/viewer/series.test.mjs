// series.test.mjs — unit tests for the viewer's pure half.
// Run with: node --test examples/stats-dump/viewer/series.test.mjs
import { test } from 'node:test';
import assert from 'node:assert/strict';

import { parseJsonl, toSeries, fieldNames } from './series.mjs';

const SAMPLE = [
  '{"side":"offerer","seq":1,"time_us":100,"entries":{"a":1,"b":10}}',
  '{"side":"offerer","seq":2,"time_us":200,"entries":{"a":3}}',
  'not json at all',
  '{"side":"offerer","seq":3,"time_us":300,"entries":{"b":5}}',
].join('\n');

test('parseJsonl skips a malformed line instead of throwing', () => {
  const lines = parseJsonl(SAMPLE);
  assert.equal(lines.length, 3);
  assert.deepEqual(lines.map((l) => l.seq), [1, 2, 3]);
});

test('toSeries orders points by seq and leaves gaps for missing fields', () => {
  const series = toSeries(parseJsonl(SAMPLE));
  assert.deepEqual(series.a, [
    { t_us: 100, value: 1 },
    { t_us: 200, value: 3 },
  ]);
  // `b` is absent from seq 2: two points, not three with a fake zero.
  assert.deepEqual(series.b, [
    { t_us: 100, value: 10 },
    { t_us: 300, value: 5 },
  ]);
});

test('toSeries sorts unsorted input by seq', () => {
  const shuffled = parseJsonl(
    [
      '{"seq":9,"time_us":900,"entries":{"x":9}}',
      '{"seq":4,"time_us":400,"entries":{"x":4}}',
    ].join('\n'),
  );
  assert.deepEqual(toSeries(shuffled).x.map((p) => p.value), [4, 9]);
});

test('fieldNames is sorted and covers every field', () => {
  assert.deepEqual(fieldNames(toSeries(parseJsonl(SAMPLE))), ['a', 'b']);
});
