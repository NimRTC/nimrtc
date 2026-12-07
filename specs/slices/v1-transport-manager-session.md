# Slice: v1-transport-manager-session

## Summary

**把 传输策略 / 会话 / DTLS 握手搬进 `TransportManager`。**

A4 拆分序列的第 2 片。A4a（骨架）→ A4b1（门面）→ **本片** → A4b3（BWE 调度）。

**本片只搬 4 个函数**（`src/engine/src/engine_transport.cpp` 行 274–1044，起点行号以本 tree 实测为准）：

| 行 | 成员 | 签名 |
|---|---|---|
| 274 | `init_transport_strategy` | `uint32_t NimRTCEngine::init_transport_strategy() noexcept` |
| 488 | `init_transport_session` | `uint32_t NimRTCEngine::init_transport_session() noexcept` |
| 703 | `init_datachannel_registry` | `uint32_t NimRTCEngine::init_datachannel_registry() noexcept` |
| 942 | `init_dtls_handshake` | `uint32_t NimRTCEngine::init_dtls_handshake() noexcept` |

这 4 个函数用到的 `impl_` 字段：**`session_state`、`session`、`dtls`、`srtp`**
—— 前两个由 A4b1 的窄访问器取用（`transport_session()` / `dtls_session()`）；`session_state` 仍在 `Impl`，需按访问器取用。

## 目标

1. `TransportManager` 拥有这些方法的**真实实现**（不再空实现）。
2. `src/engine/src/engine_transport.cpp` 里这些成员**缩减为转发桩**。
3. **零行为变更** —— 只搬家。

## 范围

- `src/engine/src/transport_manager.hpp`（改：必要时微调方法签名）
- `src/engine/src/transport_manager.cpp`（改：填这些方法的实现）
- `src/engine/src/engine_transport.cpp`（改：这些成员改转发桩）
- 	tests/test_engine_transport_manager.cpp`（改：加断言）
- 	tests/acceptance/v1-transport-manager-session/acceptance.test.cjs`（新增）
- `CHANGELOG.md`
- `specs/slices/v1-transport-manager-session.md`

显式**不写**：

- 只读 `src/engine/src/engine_impl.hpp`（状态不搬家，本片不碰）
- 只读 `src/engine/src/engine_session_state.hpp`
- 只读 `src/engine/src/engine.cpp`
- 只读 `tools/check_engine_layering.py`（守则归 A4b6）
- 只读 `src/engine/include/nimrtc/engine/engine.hpp`（公共头）

只读参考：

- 只读 `src/engine/src/engine_transport.cpp` —— **搬移来源**（只看 274–1044 行）
- 只读 `src/engine/src/engine_session_state.hpp` —— `detail::SessionState` 的字段

- 只读 `src/engine/src/transport_manager.hpp` —— A4a 契约面
- 只读 `src/engine/src/rtcp_processor.hpp` —— 协作类范本

> 若实施中发现必须改公共头（详见 `src/engine/include/nimrtc/engine/engine.hpp`），**停下来**写 ADR。

## 设计

### 一、转发桩形态

```cpp
// src/engine/src/engine_transport.cpp（搬后）
uint32_t NimRTCEngine::init_transport_strategy() noexcept {
    return impl_->transport_manager.init_transport_strategy();
}
```

`init_transport_strategy` / `init_transport_session` / `init_datachannel_registry` /
`init_dtls_handshake` 四个函数的返回值语义**原样保留**（成功 0 / 失败非 0）。

**签名注意**：A4a 起草的 12 个方法签名是**假设**，与真实 27 个成员**对不上**。
本片按真实签名改 `src/engine/src/transport_manager.hpp` 的对应声明 —— 但必须保持 A4a 钉死的四条纪律：
不含具体后端类型（只允许前置声明）、不 include `src/engine/src/engine_impl.hpp`、不命名
`NimRTCEngine::Impl`、不出现 `impl_->`。

若搬移时发现还需要 A4b1 未提供的 `Impl` 字段，**在 §实施发现记录**，
并按 A4b1 的「窄访问器」模式加访问器 —— **不得**为此把 `Impl&` 引进
`src/engine/src/transport_manager.hpp`。

### 二、实施顺序（**强制**）

1. **第一步（填实现）**：只读 `src/engine/src/engine_transport.cpp` 的 274–1044 行 +
   只读上面列出的只读参考文件。把函数体搬进 `src/engine/src/transport_manager.cpp`，
   `impl_->xxx` → `impl_->transport_manager.xxx()`。
   **编译通过** → commit `refactor(engine): move transport session and DTLS setup into TransportManager`。
2. **第二步（转发桩）**：把 `src/engine/src/engine_transport.cpp` 的这些成员改成转发桩。
   **编译通过** → commit `refactor(engine): route transport session and DTLS setup through TransportManager`。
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
10. `specs/slices/v1-transport-manager-session.md` 在实施结束时补「实施发现」。

## 归属

版本 `v5`。

**前置**：`v1-transport-manager-scaffold`（A4a）、`v1-transport-manager-facade`（A4b1）
、`v1-transport-manager-bwe`（A4b2）

## 实施发现

4 个函数已搬进 `TransportManager`，`engine_transport.cpp` 侧只剩转发桩。

### 一、转发桩形态

§设计 一 的形态成立，四个桩都是「一行 `return` + 参数传入」：

```cpp
uint32_t NimRTCEngine::init_transport_strategy() noexcept {
    return impl_->transport_manager.init_transport_strategy(
        impl_->session_state, config_, on_error_);
}
```

四个桩的实际参数（**参数传入**模式，协作类不拥有引擎状态）：

| 桩 | 传给协作类的参数 |
|---|---|
| `init_transport_strategy` | `session_state`, `config_`, `on_error_` |
| `init_transport_session` | `session_state`, `config_`, `on_error_`, `ice_t_`, `on_ice_restart_`, `on_peer_restart_`, 选路回调, 控制字节回调 |
| `init_datachannel_registry` | `session_state`, `config_`, `on_error_`, `resolved_dc_factory_id_` |
| `init_dtls_handshake` | `session_state`, `config_`, `on_error_`, `ice_t_`, 收包回调 |

搬移后 `transport_manager.cpp` 侧这四个方法的实现体长度分别是 7939 / 9829 /
5701 / 5225 字符 —— 都不是空壳，搬移前的标志性逻辑（`CapabilitySelector`、
`set_on_ice_restart` / `resolve_stun_server` / `set_local_port_range`、
`datachannel_backend` / `legacy_direct_factory_id` / `resolve_datachannel`、
`SrtpContext` / `set_callbacks` / `kDtlsOpenFailed`）都还在。

### 二、签名相对 A4a 草案的差异

§设计 一 已经预告了这点（「A4a 起草的 12 个方法签名是**假设**，与真实 27 个
成员对不上」）。实际差异：

- **返回值**从 `void` 改成 `uint32_t` —— 保留搬移前的语义（成功 0 / 失败非 0）。
- **参数**从「只收 `SessionState&`」扩成上表那一列。

### 三、嵌套类型的限定

`init_transport_session` 要传**peer restart 回调**，它的类型是
`NimRTCEngine::EnginePeerRestartCallback`（公共头里的
`std::function<void(const PeerRestartReport&)>`，带 `NIMRTC_API_STABLE`）。
这个类型**嵌套在 `NimRTCEngine` 里**，所以从协作类看它是
`NimRTCEngine::EnginePeerRestartCallback` —— 协作类不是 `NimRTCEngine` 的
嵌套类，用**全限定名**引用它。

这就是**嵌套类型限定**这条纪律的由来：搬移前这些回调是引擎的成员，搬移后
它们要穿过协作类的边界。全限定名引用是唯一不引入 `Impl&` 的做法 ——
§设计 一 明令「不得为此把 `Impl&` 引进 `transport_manager.hpp`」，
本片严格遵守。

`PeerRestartReport` 本身是**结构体**（不是嵌套类型），定义在公共头里，
直接按值出现在回调签名中。

### 四、noexcept 纪律

协作类的所有公开方法都标 `noexcept`（`transport_manager.hpp` 里 29 处
`noexcept`，`.cpp` 里 30 处）。理由是这些方法由引擎的 `noexcept` 成员调用
（`uint32_t NimRTCEngine::init_transport_strategy() noexcept`）——
**`noexcept` 函数里调用可能抛异常的函数会直接 `std::terminate`**，
所以协作类这一侧必须自己兜住。

这条纪律有个真实约束：实现里**不能**让异常逃出去。搬移过来的代码原先在
引擎成员里就已经是 `noexcept` 的，所以搬移没有引入新的抛异常路径 ——
这是「零行为变更」的一部分，验收也按 `noexcept` 关键字在位来判。

