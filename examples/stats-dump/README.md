# stats-dump

The producer half of **C1** (`docs/plan/v1.4x-base-capabilities-plan.md` §1):
it turns the engine's named stats view (`stats_snapshot()`, v1.2 Track S)
into a replayable **JSONL** stream.

Nothing new is measured here.  The engine already declares its statistics in a
registry, and `stats_snapshot()` reads them as (group, name, value) entries with
a monotonic sequence number and timestamp.  What was missing was a consumer:
this example writes one snapshot of the offerer every 200 ms, one JSON object
per line:

```json
{"side":"offerer","seq":3,"time_us":123456,"entries":{"video_frames_sent":0,"video_packets_sent":0,...}}
```

Entries are keyed by name (a non-empty group is written as `group/name`), so a
viewer needs no knowledge of the field order or of the engine.  The full field
set is `docs/api/stats_field_reference.md`.

## Usage

```bash
# from a configured build tree
./build/examples/Debug/stats-dump.exe            # 3 seconds, build/stats-dump.jsonl
./build/examples/Debug/stats-dump.exe 5 out.jsonl
```

| Argument | Meaning | Default |
|---|---|---|
| 1st | seconds to run | `3` |
| 2nd | output path | `build/stats-dump.jsonl` |

On exit it prints `[stats-dump] lines=<N> path=<file>`.

## Why only the offerer

Each engine's snapshot carries its **own** registry sequence.  Interleaving
two engines in one file would produce two independent, alternating sequences
and a `seq` that is not strictly increasing.  The file therefore carries one
side; the `side` field names it, so a second file (or a later multi-engine
dump) stays unambiguous.

## Acknowledgements

`nimrtc_stage_runtime()` stages the msquic DLL and the Chrome-friendly DTLS
certificate next to the binary, the same as the other engine examples.

## Viewer

`viewer/index.html` renders a dump as time-series charts (the
`chrome://webrtc-internals` idea, one file).  It is a static page with no
dependencies: open it in a browser, pick a `.jsonl` file, tick the fields.

The parsing and the chart data live in `viewer/series.mjs` (pure, no DOM), so
they run under node too:

```bash
node --test examples/stats-dump/viewer/series.test.mjs
```

