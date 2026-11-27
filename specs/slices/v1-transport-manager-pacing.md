# Slice: v1-transport-manager-pacing

## Summary

**把 节奏控制 / 码率分配搬进 `TransportManager`。**

A4 拆分序列的第 4 片。A4a（骨架）→ A4b1（门面）→ A4b2（会话/DTLS）→ A4b3（BWE 调度）→ **本片** → A4b5（ICE/入站/SRTP）。

**本片只搬 3 个函数**（`src/engine/src/engine_transport.cpp` 行 1459–1777，起点行号以本 tree 实测为准）：

| 行 | 成员 | 签名 |
|---|---|---|
| 1459 | `update_pacing_rates` | `void NimRTCEngine::update_pacing_rates() noexcept` |
| 1623 | `feed_video_measured_bitrate` | `void NimRTCEngine::feed_video_measured_bitrate() noexcept` |
| 1663 | `compute_video_stream_shares` | `void NimRTCEngine::compute_video_stream_shares(...)` |

这 3 个函数用到的 `impl_` 字段：**`xr`、`feedback`、`video_state`**
—— `feedback` 由 A4b1 的访问器取用；**`xr` 与 `video_state` 仍在 `Impl`** —— 本片若需搬它们，会牵连媒体平面。

**裁决（owner 已定）**：`xr` / `video_state` **不搬**，留在 `Impl`，通过 A4b1 的访问器模式
在 `src/engine/src/transport_manager.hpp` 里加**可写引用访问器**取用。若发现这两个状态与媒体平面双向读写、
无法单向透传 —— **不要自创第四种耦合方式**，记录并停下问 owner。

## 目标

1. `TransportManager` 拥有这些方法的**真实实现**（不再空实现）。
2. `src/engine/src/engine_transport.cpp` 里这些成员**缩减为转发桩**。
3. **零行为变更** —— 只搬家。

## 范围

- `src/engine/src/transport_manager.hpp`（改：必要时微调方法签名）
- `src/engine/src/transport_manager.cpp`（改：填这些方法的实现）
- `src/engine/src/engine_transport.cpp`（改：这些成员改转发桩）
- 	tests/test_engine_transport_manager.cpp`（改：加断言）
- 	tests/acceptance/v1-transport-manager-pacing/acceptance.test.cjs`（新增）
- `CHANGELOG.md`
- `specs/slices/v1-transport-manager-pacing.md`

显式**不写**：

- 只读 `src/engine/src/engine_impl.hpp`（状态不搬家，本片不碰）
- 只读 `src/engine/src/engine_session_state.hpp`
- 只读 `src/engine/src/engine.cpp`
- 只读 `tools/check_engine_layering.py`（守则归 A4b6）
- 只读 `src/engine/include/nimrtc/engine/engine.hpp`（公共头）

只读参考：

- 只读 `src/engine/src/engine_transport.cpp` —— **搬移来源**（只看 1459–1777 行）
- 只读 `src/engine/src/engine_xr_state.hpp` —— `detail::XrState`
- 只读 `src/engine/src/engine_video_state.hpp` —— `detail::VideoState`
- 只读 `src/engine/src/engine_feedback_state.hpp` —— `detail::FeedbackState`

- 只读 `src/engine/src/transport_manager.hpp` —— A4a 契约面
- 只读 `src/engine/src/rtcp_processor.hpp` —— 协作类范本

> 若实施中发现必须改公共头（详见 `src/engine/include/nimrtc/engine/engine.hpp`），**停下来**写 ADR。

## 设计

### 一、转发桩形态

```cpp
// src/engine/src/engine_transport.cpp（搬后）
void NimRTCEngine::update_pacing_rates() noexcept {
    impl_->transport_manager.update_pacing_rates();
}
```

`compute_video_stream_shares` 有多行签名与返回值，需原样保留其语义。

**签名注意**：A4a 起草的 12 个方法签名是**假设**，与真实 27 个成员**对不上**。
本片按真实签名改 `src/engine/src/transport_manager.hpp` 的对应声明 —— 但必须保持 A4a 钉死的四条纪律：
不含具体后端类型（只允许前置声明）、不 include `src/engine/src/engine_impl.hpp`、不命名
`NimRTCEngine::Impl`、不出现 `impl_->`。

若搬移时发现还需要 A4b1 未提供的 `Impl` 字段，**在 §实施发现记录**，
并按 A4b1 的「窄访问器」模式加访问器 —— **不得**为此把 `Impl&` 引进
`src/engine/src/transport_manager.hpp`。

### 二、实施顺序（**强制**）

1. **第一步（填实现）**：只读 `src/engine/src/engine_transport.cpp` 的 1459–1777 行 +
   只读上面列出的只读参考文件。把函数体搬进 `src/engine/src/transport_manager.cpp`，
   `impl_->xxx` → `impl_->transport_manager.xxx()`。
   **编译通过** → commit `refactor(engine): move pacing and bitrate allocation into TransportManager`。
2. **第二步（转发桩）**：把 `src/engine/src/engine_transport.cpp` 的这些成员改成转发桩。
   **编译通过** → commit `refactor(engine): route pacing and bitrate allocation through TransportManager`。
3. **第三步（测试与收尾）**：补单测 + acceptance + `CHANGELOG.md` + §实施发现 → commit。

**不许先通读引擎其它文件再动笔。** 本片只需要上面列出的只读文件。

## 验收标准

### 一、搬运正确

1. `src/engine/src/transport_manager.cpp` 含这些方法的**完整实现**（不再是空实现）。
2. `src/engine/src/engine_transport.cpp` 的这些成员**函数体 ≤ 3 行**（转发桩）。
3. `src/engine/src/transport_manager.hpp` **不含** `impl_->`、`NimRTCEngine::Impl`、
   `src/engine/src/engine_impl.hpp`，也不含新的具体后端类型（只允许前置声明）。

### 二、行为不变

4. 全部单测全绿（`ctest` 全量）。
5. `src/engine/src/engine_transport.cpp` 的 diff **只有**这些函数体的替换
   与必要的 include 调整；**无控制流改动**。
6. `src/engine/src/engine_impl.hpp` 的 diff **为空**（本片不碰）。

### 三、门禁与文档

7. `tools/check_engine_layering.py` **未改动**，且在本 tree 上**通过**。
8. 公共头只读 `src/engine/include/nimrtc/engine/engine.hpp` 的 diff **为空**。
9. `CHANGELOG.md` 有对应条目。
10. `specs/slices/v1-transport-manager-pacing.md` 在实施结束时补「实施发现」。

## 归属

版本 `v5`。

**前置**：`v1-transport-manager-scaffold`（A4a）、`v1-transport-manager-facade`（A4b1）
、A4b3（`v1-transport-manager-session`）

## 实施发现

（实施结束时填写）
