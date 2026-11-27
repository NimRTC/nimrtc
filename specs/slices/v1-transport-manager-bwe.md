# Slice: v1-transport-manager-bwe

## Summary

**把 BWE（带宽估计）调度相关实现搬进 `TransportManager`。**

A4 拆分序列的第 2 片。A4a（骨架）→ **本片** → A4b1（状态）→ A4b3（会话/DTLS）→
A4b4（节奏码率）→ A4b5（ICE/入站/SRTP）→ A4b6（tick/守则）。

**本片只搬 3 个函数**（`src/engine/src/engine_transport.cpp` 行 14–273，起点行号以本 tree 实测为准）：

| 行 | 成员 | 签名 |
|---|---|---|
| 14 | `init_bwe_scheduler` | `void NimRTCEngine::init_bwe_scheduler() noexcept` |
| 147 | `feed_bwe_from_net_feedback` | `void NimRTCEngine::feed_bwe_from_net_feedback() noexcept` |
| 227 | `shutdown_bwe_scheduler` | `void NimRTCEngine::shutdown_bwe_scheduler() noexcept` |

这 3 个函数用到的 `impl_` 字段只有 **`feedback`**（`detail::FeedbackState`）——
它在 A4b1 已搬进 `TransportManager` 的 pimpl。

## 目标

1. `TransportManager` 拥有这 3 个方法的**真实实现**（不再空实现）。
2. `src/engine/src/engine_transport.cpp` 里这 3 个成员**缩减为转发桩**。
3. **零行为变更** —— 只搬家。

## 范围

- `src/engine/src/transport_manager.hpp`（改：必要时微调 3 个方法签名）
- `src/engine/src/transport_manager.cpp`（改：填这 3 个方法的实现）
- `src/engine/src/engine_transport.cpp`（改：3 个成员改转发桩）
- `tests/test_engine_transport_manager.cpp`（改：加断言）
- `tests/acceptance/v1-transport-manager-bwe/acceptance.test.cjs`（新增）
- `CHANGELOG.md`
- `specs/slices/v1-transport-manager-bwe.md`

显式**不写**：

- 只读 `src/engine/src/engine_impl.hpp`（状态已在 A4b1 搬走，本片不再碰）
- 只读 `src/engine/src/engine_session_state.hpp`
- 只读 `src/engine/src/engine.cpp`
- 只读 `tools/check_engine_layering.py`（守则归 A4b6）
- 只读 `src/engine/include/nimrtc/engine/engine.hpp`（公共头）

只读参考：

- 只读 `src/engine/src/engine_transport.cpp` —— **搬移来源**（只看 14–273 行）
- 只读 `src/engine/src/engine_feedback_state.hpp` —— `detail::FeedbackState` 的字段
- 只读 `src/engine/src/transport_manager.hpp` —— A4a 契约面
- 只读 `src/engine/src/rtcp_processor.hpp` —— 协作类范本

> 若实施中发现必须改公共头（详见 `src/engine/include/nimrtc/engine/engine.hpp`），**停下来**写 ADR。

## 设计

### 一、转发桩形态

```cpp
// src/engine/src/engine_transport.cpp（搬后）
void NimRTCEngine::init_bwe_scheduler() noexcept {
    impl_->transport_manager.init_bwe_scheduler();
}
```

`TransportManager` 侧的实现需要 `impl_->feedback` 的访问器
（A4b1 已提供 `feedback_state()`）。

**签名注意**：A4a 起草的 `init_bwe_scheduler()` / `feed_bwe_from_net_feedback()` /
`shutdown_bwe_scheduler()` **不带 `SessionState&` 参数**（因为这三个函数只碰 `feedback`）。
若搬移后发现还需要别的 `Impl` 字段（`impl_->` 里除 `feedback` 外的引用），
**在 §实施发现记录**，并按 A4b1 的「可写引用访问器」模式加访问器 ——
**不得**为此把 `Impl&` 引进 `src/engine/src/transport_manager.hpp`。

### 二、实施顺序（**强制**）

1. **第一步（填实现）**：只读 `src/engine/src/engine_transport.cpp` 的 14–273 行 +
   只读 `src/engine/src/engine_feedback_state.hpp` + 只读 `src/engine/src/transport_manager.hpp`。
   把 3 个函数体搬进 `src/engine/src/transport_manager.cpp`，
   `impl_->feedback` → `impl_->feedback_state()`（在 `TransportManager::Impl` 内部则是 `impl_->feedback`）。
   **编译通过** → commit `refactor(engine): move BWE scheduler into TransportManager`。
2. **第二步（转发桩）**：把 `src/engine/src/engine_transport.cpp` 的 3 个成员改成转发桩。
   **编译通过** → commit `refactor(engine): route BWE scheduler through TransportManager`。
3. **第三步（测试与收尾）**：补单测 + acceptance + `CHANGELOG.md` + §实施发现 → commit。

**不许先通读引擎其它文件再动笔。** 本片只需要上面列出的三个只读文件。

## 验收标准

### 一、搬运正确

1. `src/engine/src/transport_manager.cpp` 含这 3 个方法的**完整实现**（不再是空实现）。
2. `src/engine/src/engine_transport.cpp` 的这 3 个成员**函数体 ≤ 3 行**（转发桩）。
3. `src/engine/src/transport_manager.hpp` **不含** `impl_->`、`NimRTCEngine::Impl`、
   `src/engine/src/engine_impl.hpp`，也不含新的具体后端类型。

### 二、行为不变

4. 全部单测全绿（`ctest` 全量）。
5. `src/engine/src/engine_transport.cpp` 的 diff **只有**这 3 个函数体的替换
   与必要的 include 调整；**无控制流改动**。
6. `src/engine/src/engine_impl.hpp` 的 diff **为空**（本片不碰）。

### 三、门禁与文档

7. `tools/check_engine_layering.py` **未改动**，且在本 tree 上**通过**。
8. 公共头只读 `src/engine/include/nimrtc/engine/engine.hpp` 的 diff **为空**。
9. `CHANGELOG.md` 有对应条目。
10. `specs/slices/v1-transport-manager-bwe.md` 在实施结束时补「实施发现」。

## 归属

版本 `v5`。

**前置**：`v1-transport-manager-scaffold`（A4a）、`v1-transport-manager-state`（A4b1）。

## 实施发现

（实施结束时填写）
