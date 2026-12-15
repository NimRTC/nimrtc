// arena.test.mjs — unit tests for the weaknet arena's pure half.
// Run with: node --test examples/stats-dump/viewer/arena.test.mjs
import { test } from 'node:test';
import assert from 'node:assert/strict';

import { parseArena, nearestPoint, overlay, metricSeries } from './arena.mjs';

const CAPTURE = {
  schema: 'nimrtc-weaknet-arena/1',
  grid: { loss_pct: [0, 5], jitter_ms: [0, 40] },
  configs: ['rtx_only', 'rtx_fec'],
  metrics: ['freeze_count', 'p95_latency_ms'],
  points: [
    { loss_pct: 5, jitter_ms: 40,
      results: { rtx_only: { freeze_count: 276, p95_latency_ms: 212 }, rtx_fec: { freeze_count: 36, p95_latency_ms: 142 } } },
    { loss_pct: 0, jitter_ms: 0,
      results: { rtx_only: { freeze_count: 0, p95_latency_ms: 5 }, rtx_fec: { freeze_count: 0, p95_latency_ms: 6 } } },
    { loss_pct: 0, jitter_ms: 40,
      results: { rtx_only: { freeze_count: 1, p95_latency_ms: 40 }, rtx_fec: { freeze_count: 1, p95_latency_ms: 41 } } },
  ],
};

test('parseArena keeps the grid and every valid point', () => {
  const arena = parseArena(CAPTURE);
  assert.equal(arena.schema, 'nimrtc-weaknet-arena/1');
  assert.deepEqual(arena.grid.loss_pct, [0, 5]);
  assert.equal(arena.points.length, 3);
});

test('parseArena skips a malformed point instead of throwing', () => {
  const arena = parseArena({
    ...CAPTURE,
    points: [...CAPTURE.points, { loss_pct: 'x', jitter_ms: 1, results: {} }],
  });
  assert.equal(arena.points.length, 3);
});

test('nearestPoint snaps to the closest cell and breaks ties low', () => {
  const arena = parseArena(CAPTURE);
  assert.deepEqual(
    (({ loss_pct, jitter_ms }) => ({ loss_pct, jitter_ms }))(
      nearestPoint(arena, 4.9, 39)),
    { loss_pct: 5, jitter_ms: 40 });
  // Exactly between two loss values: the smaller loss wins.
  assert.equal(nearestPoint(arena, 2.5, 0).loss_pct, 0);
});

test('overlay gives every baseline per metric at one point', () => {
  const arena = parseArena(CAPTURE);
  const o = overlay(nearestPoint(arena, 5, 40));
  assert.equal(o.freeze_count.rtx_only, 276);
  assert.equal(o.freeze_count.rtx_fec, 36);
});

test('metricSeries orders by loss then jitter and keeps all baselines', () => {
  const arena = parseArena(CAPTURE);
  const s = metricSeries(arena, 'freeze_count');
  assert.deepEqual(s.xs.map((x) => x.loss_pct), [0, 0, 5]);
  assert.deepEqual(s.xs.map((x) => x.jitter_ms), [0, 40, 40]);
  assert.deepEqual(s.series.rtx_only, [0, 1, 276]);
  assert.deepEqual(s.series.rtx_fec, [0, 1, 36]);
});

test('metricSeries reports a missing metric as null, not zero', () => {
  const arena = parseArena(CAPTURE);
  const s = metricSeries(arena, 'not_a_metric');
  assert.deepEqual(s.series.rtx_only, [null, null, null]);
});
