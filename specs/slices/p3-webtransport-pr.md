# Slice: p3-webtransport-pr

## Summary

把**部分可靠（TTL）**在 WebTransport 路径上做完整：按消息的生命周期上限
经引擎 DataChannel API 暴露出来，过期计数可观测，并验收「消息过期但通道仍开着」。

为什么值得做：机器人的控制/感知消息常常「过期即无价值」——
一条 200 ms 前的位姿指令送达还不如丢掉。可靠通道会在拥塞时无限重传把队列撑爆，
而部分可靠让旧消息自然淘汰、新消息继续前进。

## 目标

- 引擎层能按通道配置每消息 TTL，并能读到过期计数。
- 过期语义有验收：消息被丢弃、通道不关闭、后续消息照常送达。

模块：`web_transport`

## 背景：现状与差距

- 已有：`web_transport_data_channel.cpp` 里真实实现了每消息 TTL 与重试预算、
  应用层 ARQ 扫描、过期消息丢弃而通道保持打开，并有 `dropped_messages()` 计数；
  `plugins::DataChannelConfig` 已有 `max_packet_lifetime_ms` / `max_retransmits`；
  可靠性枚举含 `kPartialReliableTTL` / `kPartialReliableCount`。
- 已有测试：`src/modules/web_transport/tests/test_web_transport_dc_capability.cpp`
  的 `WebTransportDataChannelReliability.*` 与 `...Arq.*`。
- 缺口：引擎侧的 TTL 配置没有端到端打通（`engine_control.cpp` 的
  `ControlChannelTransport::kDataChannel` 解析为 `kNone`），过期计数没有从引擎暴露，
  也没有「引擎级」验收。
- 口径说明：**SCTP 数据面自 v1.2.0 起是 stub**（usrsctp 已移除），
  因此本切片只做 WebTransport 路径，不承诺 PR-SCTP over SCTP。
- 只读参考：`src/modules/sctp/include/nimrtc/sctp/sctp_socket_iface.hpp`（`send_partial_reliable` 的接缝形状）。

## 范围

- `src/modules/web_transport/src/web_transport_data_channel.cpp`
- `src/modules/web_transport/include/nimrtc/web_transport/web_transport_data_channel.hpp`
- `src/modules/web_transport/tests/test_web_transport_dc_capability.cpp`
- `src/plugins/include/nimrtc/plugins/datachannel.hpp`
- `src/engine/include/nimrtc/engine/engine.hpp`
- `src/engine/src/engine_control.cpp`
- `tests/CMakeLists.txt`
- `CHANGELOG.md`
- `tests/acceptance/p3-webtransport-pr/**`
- `specs/slices/p3-webtransport-pr.md`

## 前置切片

- v11

## Design

1. **配置面**：引擎按通道接受 `max_packet_lifetime_ms` 与可靠性模式；
   `kPartialReliableTTL` 时 TTL 生效，`kReliableOrdered` 时 TTL 被忽略（文档写清）。
2. **可观测**：引擎统计里暴露每通道 `dropped_messages`（过期丢弃数）
   与 `sent_messages`，字段以 `NIMRTC_API_UNSTABLE` 标注并写进 `engine.hpp`。
3. **语义**：过期判定以「消息入队时刻 + TTL」为准，而非首次发送时刻；
   过期消息**不计入**重传预算消耗之外的任何成功计数。
4. **不改变默认**：默认通道仍为可靠有序；TTL 只在显式配置时生效。
5. **不重写 ARQ**：沿用既有的应用层 ARQ 扫描实现，只补齐配置与计数出口。

## 验收标准

1. **TTL 过期即丢弃**：配置 TTL 后在拥塞/延迟下，超过 TTL 的消息被丢弃。
2. **通道保持打开**：消息过期后通道 `is_open()` 仍为 true。
3. **后续消息照常送达**：过期之后发送的新消息能被对端收到。
4. **计数可观测**：`dropped_messages` 恰等于实际过期条数（不多不少）。
5. **可靠模式忽略 TTL**：`kReliableOrdered` 下即使消息很旧也不被丢弃。
6. **默认不变**：未配置 TTL 时行为与当前一致，既有
   `WebTransportDataChannelReliability.*` / `...Arq.*` 用例全部绿色。
7. **引擎级端到端**：引擎 API 配置 TTL → 通道生效 → 统计可见，一条集成断言。
8. **变异验证**：把过期判定改为「不丢弃」，第 1、4 条必须变红；
   把 TTL 判定用到可靠模式上，第 5 条必须变红。

## 不在范围内

- 重建真实 SCTP 后端 / PR-SCTP over SCTP（usrsctp 已在 v1.2.0 移除）。
- 计数模式（`kPartialReliableCount`）从近似改为精确。

## 目录分级的默认授权（ADR-171）

| 目录 | 默认 |
|---|---|
| `tests/**`、`docs/**` | 可写（driver/工具/文档层） |
| `src/modules/web_transport/**` | 可写（仅限本切片所属模块） |
| `src/engine/**`、`src/plugins/**` | 可写（编排与接缝） |
| `CHANGELOG.md` | 可写 |
