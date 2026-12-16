# Slice: e-p0-wire-priority

## 目的
让 `teleop` 的控制通道与媒体通道走在同一传输栈上，控制命令在链路饱和时
能真正抢占视频，而不是只在同一 `Scheduler` 实例内有效（DC-2 的已知缺口）。

## 现状核实（写规格时的树状态，main @ db4f5ae）

- **已在**：`profiles/teleop.json` 的 `transport.strategy` 已是
  `teleop-ultra-low-latency`（控制 200 Hz、p99 ≤ 50 ms、`raw-udp-arq`）；
  只读 `src/modules/sched/include/nimrtc/sched/sched.hpp` 的 Scope note
  已书面承认默认 `web_transport` 后端下媒体与数据是两条独立连接，线级不抢占。
- **缺**：① 没有测试证明「视频饱和时控制 p99 达标」；
  ② 默认后端（`web_transport`）下 teleop 的控制栈选择没有明确判据。

## 范围
要改的：
- `profiles/teleop.json`
- `docs/profiles.md`
- `tests/acceptance/e-p0-wire-priority/**`

只读参考：
- 只读 `src/modules/sched/include/nimrtc/sched/sched.hpp` § Scope note
- 只读 `docs/plan/transport-strategies.md` §2.2

## 需求
1. `teleop` profile 的控制通道固定走与媒体相同的传输栈（`raw-udp-arq`），有注释说明理由；
2. 一条可重复的验收：视频流打满链路时，控制消息 p99 延迟 ≤ 50 ms；
3. 若某后端做不到线级抢占，文档必须明说，并列在 profile 注释里。

## 验收标准
1. `profiles/teleop.json` 的 `control.stack` 与 `media.stack` 相同；
   验证方式：验收脚本读 JSON 断言。
2. 饱和链路下控制 p99 ≤ 50 ms；验证方式：验收脚本跑本地回环 + 限速，统计 p99。
3. `docs/profiles.md` 的 teleop 行说明了线级优先级的前提与限制；
   验证方式：验收脚本读文档断言关键词。

## 风险
1. 本地回环测不出真实线级抢占；应对：验收用 netem/限速模拟饱和，并在文档声明这是模拟。
