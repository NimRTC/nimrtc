# Hardware codec evidence on the Ada host, recorded

> **What this is.** The hardware-encode evidence record (v1.3 plan Q7)
> produced by `tools/run_hardware_job.py` on the Ada GPU host, plus the
> surrounding hardware test sweep that was run on the same machine on the
> same day.  The `.jsonl` beside this page is the machine-readable form
> (verbatim output of the job); the prose is what a reader needs in order
> to judge the record rather than trust it.

| | |
|---|---|
| **Collected** | 2026-12-17, 21:41 (+08:00) — `timestamp_utc` in the record is `2026-12-17T13:41:18Z` |
| **Host** | `DESKTOP-HSRUK6P`, Windows 11 专业版 |
| **GPU** | NVIDIA GeForce RTX 4060 Ti, 16 GB — **Ada**, compute capability 8.9 |
| **Driver** | 610.88 (display driver 32.0.16.1088) |
| **CPU** | 12th Gen Intel Core i7-12700K |
| **Toolchain** | VS2022 Community, CMake 3.30.0-rc4 on PATH (the job's build tree was configured by `E:\cmake-3.31.9`), Ninja |
| **Tree** | `E:\nimrtc`, `git_commit b78342730bf37b728abb4f8c1c9272f43c83532c`, `git_ref main`, **`git_dirty: false`** |

## The recorded run

`python tools/run_hardware_job.py --work E:\nimrtc --build-dir E:\nimrtc\build\hwjob`
exits **0**.  It configures a fresh build tree, builds `hw-e2e` and the two
engine hardware tests, runs the harness with `--require-hardware`, and
archives the record.

```
run_hardware_e2e: PASS (archived to build\hardware\windows-2026-12-17.jsonl)
  encoder=nvenc hw=True frames=3 rtp=3 decoded=3 mae=0.001 r=1.0
  driver=610.88 gpu=NVIDIA GeForce RTX 4060 Ti, 610.88
```

`--require-hardware` makes a host with no hardware encoder **fail** the run
rather than skip it, so this is a measurement, not a skip.

From the record itself (`nimrtc-hw-e2e/1`, status `pass`):

| Field | Value |
|---|---|
| `encoder_backend` / `decoder_backend` | `nvenc` / `nvenc` |
| `encoder_is_hardware` / `decoder_is_hardware` | `true` / `true` |
| `width x height` | 1920 x 1080 |
| `frames_encoded` / `frames_reassembled` / `frames_decoded` | 3 / 3 / 3 |
| `rtp_packets` | 3 |
| `luma_mae` / `luma_pearson` | 0.001 / 1.0 |
| `encode_errors` / `decode_errors` | 0 / 0 |

## The hardware test sweep on the same host

Beyond the recorded job, every hardware-related ctest target was built and
run in `E:\nimrtc\build` (Release/Ninja), using the tree's own
`ctest.exe` from `E:\cmake-3.31.9-windows-x86_64`:

```
100% tests passed, 0 tests failed out of 35
```

The 35 include `test_nvcodec_roundtrip` (all 13 `HwRoundTrip.*` cases,
AV1 included), `test_nvcodec_zero_copy`, `test_engine_video_hw_loopback`,
`test_engine_video_hw_h265`, `test_engine_video_zero_copy`,
`test_engine_capture_zero_copy`, `test_nvenc_probe`, `test_d3d11_renderer`,
`test_hw_plugin_seam`, the four `test_hw_backends` suites, and the OpenH264
software series.

## What this closes, and what it does not

**Closed:** the X-10 item in `docs/plan/remote-desktop-plan.md` (AV1 NVENC
round trip on Ada or newer).  Measuring it also found and fixed a real
bug: the driver accepts `NV_ENC_CONFIG_AV1::outputAnnexBFormat = 1` but
does not honour it, so the emitted stream was unparseable and NVDEC
rejected it.  The fix is in `src/modules/nvcodec/src/av1_obu_framing.hpp`.

**Not measurable here:** the VA-API / QSV HEVC round trip (X-9) needs an
Intel or AMD HEVC-capable GPU on native Linux; this host is NVIDIA on
Windows.  The AMF, QSV, MediaCodec and VideoToolbox backends likewise need
hardware this host does not have.

## Caveat on the toolchain

`ctest` must be the one that configured the tree.  Running
`C:\Program Files\CMake` (3.30) against a tree configured by 3.31.9 fails
with `Policy "CMP0174" is not known to this version of CMake` before any
test runs.
