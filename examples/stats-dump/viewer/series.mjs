// series.mjs — the pure half of the stats viewer (slice c1b-stats-viewer).
//
// No DOM, no imports: the browser page and `node --test` both load this
// module, so the parsing and the chart data are the same code in both.
//
// Input is the JSONL that `stats-dump` writes (one snapshot per line):
//
//   {"side":"offerer","seq":3,"time_us":123456,"entries":{"video_frames_sent":0,...}}

/**
 * Parse JSONL text into snapshots.
 *
 * A malformed line is skipped, not thrown on: a dump is a long stream and
 * one torn last line (the file was read mid-write) must not hide the rest.
 *
 * @param {string} text
 * @returns {{side:string, seq:number, time_us:number, entries:Object<string,number>}[]}
 */
export function parseJsonl(text) {
  const out = [];
  for (const raw of text.split('\n')) {
    const line = raw.trim();
    if (line.length === 0) continue;
    let rec;
    try {
      rec = JSON.parse(line);
    } catch {
      continue;
    }
    if (typeof rec.seq !== 'number' || typeof rec.time_us !== 'number') continue;
    out.push({
      side: typeof rec.side === 'string' ? rec.side : '',
      seq: rec.seq,
      time_us: rec.time_us,
      entries: rec.entries && typeof rec.entries === 'object' ? rec.entries : {},
    });
  }
  return out;
}

/**
 * Turn snapshots into per-field series.
 *
 * @param {{seq:number, time_us:number, entries:Object<string,number>}[]} lines
 * @returns {Object<string, {t_us:number, value:number}[]>}
 *   field name -> points, ordered by seq.  A field missing from a snapshot
 *   produces no point there (a gap, not a zero: the entry may simply not be
 *   registered in that session, and a zero line would lie).
 */
export function toSeries(lines) {
  const sorted = [...lines].sort((a, b) => a.seq - b.seq);
  /** @type {Object<string, {t_us:number, value:number}[]>} */
  const out = {};
  for (const line of sorted) {
    for (const [field, value] of Object.entries(line.entries)) {
      if (typeof value !== 'number') continue;
      (out[field] ??= []).push({ t_us: line.time_us, value });
    }
  }
  return out;
}

/**
 * The field names present in the data, sorted for a stable UI list.
 * @param {Object<string, unknown>} series
 * @returns {string[]}
 */
export function fieldNames(series) {
  return Object.keys(series).sort();
}
