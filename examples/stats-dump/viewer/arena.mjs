// arena.mjs — the pure half of the weaknet arena (slice c1c-weaknet-arena).
//
// No DOM, no imports: arena.html and `node --test` both load this module.
//
// The input is the grid `tools/measure_loss_layers.py --grid-json` writes
// (schema `nimrtc-weaknet-arena/1`): every (loss, jitter) cell measured for
// the three baselines (rtx_only / rtx_fec / rtx_fec_simulcast).
//
//   {"schema":"nimrtc-weaknet-arena/1",
//    "grid":{"loss_pct":[0,2,5,10],"jitter_ms":[0,20,40,100]},
//    "configs":["rtx_only","rtx_fec","rtx_fec_simulcast"],
//    "metrics":["freeze_count",...],
//    "points":[{"loss_pct":0,"jitter_ms":0,"results":{"rtx_only":{...}}}]}

/**
 * Parse and shape-check an arena capture.
 *
 * A malformed point is skipped, not thrown on, for the same reason the
 * stats viewer skips a torn line: one bad cell must not hide the grid.
 *
 * @param {object|string} input the JSON object or its text
 * @returns {{schema:string, grid:{loss_pct:number[], jitter_ms:number[]},
 *            configs:string[], metrics:string[],
 *            points:{loss_pct:number, jitter_ms:number, results:object}[]}}
 */
export function parseArena(input) {
  const doc = typeof input === 'string' ? JSON.parse(input) : input;
  const grid = doc?.grid ?? {};
  const points = [];
  for (const p of Array.isArray(doc?.points) ? doc.points : []) {
    if (typeof p?.loss_pct !== 'number' || typeof p?.jitter_ms !== 'number') continue;
    if (!p.results || typeof p.results !== 'object') continue;
    points.push({ loss_pct: p.loss_pct, jitter_ms: p.jitter_ms, results: p.results });
  }
  return {
    schema: typeof doc?.schema === 'string' ? doc.schema : '',
    grid: {
      loss_pct: Array.isArray(grid.loss_pct) ? [...grid.loss_pct] : [],
      jitter_ms: Array.isArray(grid.jitter_ms) ? [...grid.jitter_ms] : [],
    },
    configs: Array.isArray(doc?.configs) ? [...doc.configs] : [],
    metrics: Array.isArray(doc?.metrics) ? [...doc.metrics] : [],
    points,
  };
}

/**
 * The grid point nearest to a slider position.
 *
 * Ties go to the smaller loss, then the smaller jitter: the sliders snap to
 * a measured cell, and "nearest" has to be a single well-defined answer or
 * two adjacent positions would show different points for the same value.
 *
 * @param {object} arena a {@link parseArena} result
 * @param {number} lossPct
 * @param {number} jitterMs
 * @returns {object|null}
 */
export function nearestPoint(arena, lossPct, jitterMs) {
  let best = null;
  let bestD = Infinity;
  for (const p of arena.points) {
    const dl = p.loss_pct - lossPct;
    const dj = p.jitter_ms - jitterMs;
    // Ordered comparison: a distance dominates, then loss, then jitter.
    const d = Math.abs(dl) + Math.abs(dj) / 1000;
    if (d < bestD) {
      bestD = d;
      best = p;
    } else if (d === bestD && best !== null) {
      if (p.loss_pct < best.loss_pct ||
          (p.loss_pct === best.loss_pct && p.jitter_ms < best.jitter_ms)) {
        best = p;
      }
    }
  }
  return best;
}

/**
 * The three baselines' values at one point, per metric.
 *
 * @param {{results:object}} point
 * @returns {object} metric -> {config: value}
 */
export function overlay(point) {
  const out = {};
  if (!point) return out;
  for (const [config, metrics] of Object.entries(point.results)) {
    for (const [metric, value] of Object.entries(metrics)) {
      if (typeof value !== 'number') continue;
      (out[metric] ??= {})[config] = value;
    }
  }
  return out;
}

/**
 * One metric's series per baseline, ordered by loss then jitter.
 *
 * The ordering is the chart's x axis: every series shares it, so the three
 * baselines are drawn against the same sequence of cells.
 *
 * @param {object} arena
 * @param {string} metric
 * @returns {{configs:string[], xs:{loss_pct:number, jitter_ms:number}[],
 *            series:object}} series[config] = number[]
 */
export function metricSeries(arena, metric) {
  const points = [...arena.points].sort(
    (a, b) => a.loss_pct - b.loss_pct || a.jitter_ms - b.jitter_ms);
  const configs = arena.configs.length > 0
    ? arena.configs
    : [...new Set(points.flatMap((p) => Object.keys(p.results)))];
  const series = {};
  for (const c of configs) series[c] = [];
  for (const p of points) {
    for (const c of configs) {
      const v = p.results?.[c]?.[metric];
      series[c].push(typeof v === 'number' ? v : null);
    }
  }
  return {
    configs,
    xs: points.map((p) => ({ loss_pct: p.loss_pct, jitter_ms: p.jitter_ms })),
    series,
  };
}
