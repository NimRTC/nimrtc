# Slice: c1-stats-inspector

## Spec

**计划的 C1（`docs/plan/v1.4x-base-capabilities-plan.md` §1）。**
引擎的观测面已经齐全（`Stats` 156 字段、`stats_snapshot()` / `stats_delta_since()`，
v1.2 Track S），但没有消费端：没有把快照落成可回放的序列，也没有把序列画成
随时间变化的视图。本片补上第一半：**把 `stats_snapshot()` 落成 JSONL**，
并提供一个最小示例二进制，让后续的查看器与弱网竞技场有稳定的输入格式。

来源：只读 `docs/plan/v1.4x-base-capabilities-plan.md` §1 C1；
`docs/api/stats_field_reference.md`（字段清单由 `tools/dump_stats_fields.py` 生成）。

## Summary

`stats-dump` 示例：跑一段双引擎 loopback 会话，按固定间隔把命名的 stats 快照
写成 JSONL（一行一个快照），并附一个最小的字段校验。

## 目标

1. 新增 `examples/stats-dump/`：两个引擎在 127.0.0.1 上完成 SDP/ICE 握手并收发
   合成媒体（复用 `loopback-p2p` 的写法），每 200ms 调一次 `stats_snapshot()`，
   以 JSONL 逐行写到指定文件（默认 `build/stats-dump.jsonl`）。
2. 每行 JSON 至少包含：`snapshot_time_us`、`snapshot_seq`，以及
   `video_frames_sent` / `video_packets_sent` / `video_bytes_sent` /
   `video_frames_received` / `video_nack_seqs_queued` / `video_rtx_packets_sent` /
   `video_feedback_rx_nack` 七个字段（按名字键）。
3. 示例退出时打印 `[stats-dump] lines=<N> path=<file>`，供验收解析。

## 与其它片的边界（本片**不做**）

- **不做**查看器页面（C1 的第二半，下一片）。
- **不做**弱网竞技场（C1 的第三半）。
- **不做**任何 `Stats` 字段的新增或改名 —— 引擎观测面不动。

> **只读清单**（分开成条）：
>
> - 只读 `src/engine/**` —— 引擎不改
> - 只读 `docs/api/stats_field_reference.md` —— 清单不改
> - 只读 `tools/dump_stats_fields.py` —— 只参考它读字段的方式，不改
> - 只读 `examples/loopback-p2p/**` —— 只借鉴写法，不改
> - 只读 `CMakePresets.json` —— 本片不新增 preset

## 范围

- `examples/stats-dump/stats-dump.cpp`（新）
- `examples/stats-dump/CMakeLists.txt`（新）
- `examples/stats-dump/README.md`（新）
- `examples/CMakeLists.txt`（如存在，注册子目录）
- `tests/acceptance/c1-stats-inspector/**`（验收脚本）

## 设计

示例与 `loopback-p2p` 同形：`EngineConfig` 两个引擎、offer/answer 交换、
双端 tick 到 ICE connected，然后主循环里每 200ms 调 `stats_snapshot()`。
快照是「按名字键」的视图（v1.2 S1），所以序列化就是遍历名字/值对写一行
JSON 对象，不需要知道 `Stats` 的字段顺序。验收脚本运行示例（短时长），
断言 JSONL 行数 ≥ 2、`snapshot_seq` 递增、七个必需字段存在且为数值。

## 验收标准

1. 示例可构建并运行，退出码 0，输出含 `[stats-dump] lines=`。
   验证方式：验收脚本构建并运行示例。
2. 生成的 JSONL 至少 2 行，每行是合法 JSON 对象，`snapshot_seq` 严格递增。
   验证方式：验收脚本逐行解析。
3. 每行包含 §目标 第 2 条的七个字段，且值为数值。
   验证方式：验收脚本逐行断言。
4. 输出路径可通过命令行参数指定，默认 `build/stats-dump.jsonl`。
   验证方式：验收脚本传自定义路径并断言文件存在。

## Checklists

- [ ] `examples/stats-dump/` 示例 + CMake
- [ ] `examples/stats-dump/README.md` 说明用法与输出格式
- [ ] 验收套件绿

## 归属

**`1.4.x` Track C**（`docs/plan/v1.4x-base-capabilities-plan.md` C1 第一半）。
