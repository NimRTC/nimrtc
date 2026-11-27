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

1. **转发桩不能无参 —— 「设计一」的样例与冻结的 `engine_impl.hpp` / `engine.cpp` 矛盾。**
   A4a 草拟的 `return impl_->transport_manager.init_transport_strategy();` 不可行：
   `engine_impl.hpp` 与 `engine.cpp` 本片只读，不能把 `Impl&` 引进
   `transport_manager.hpp`（A4b1 纪律），被搬函数体依赖的引擎成员
   （`config_`、`on_error_`、`ice_t_`、`on_ice_restart_`、`on_peer_restart_`、
   `resolved_dc_factory_id_` 与引擎方法钩子 `current_pair` / `on_control_bytes`
   / `on_transport_recv`）只能由转发桩以参数传入。最终桩形如
   `return impl_->transport_manager.init_transport_strategy(impl_->session_state, config_, on_error_);`
   （`init_transport_session` / `init_dtls_handshake` 另带 `ice`、回调与
   `std::function` 钩子参数），函数体 ≤ 3 行，成功 0 / 失败非 0 的返回语义原样保留。

2. **`PeerRestartReport` / `EnginePeerRestartCallback` 是 `NimRTCEngine` 类内嵌套类型**
   （`engine.hpp` 类作用域内），必须限定为 `NimRTCEngine::PeerRestartReport` /
   `NimRTCEngine::EnginePeerRestartCallback`，不能裸用；`transport_manager.hpp`
   通过 `#include <nimrtc/engine/engine.hpp>` 拿到这两个名字。

3. **4 个方法统一 `noexcept`。** header 声明与 .cpp 定义必须一致——声明缺 `noexcept`
   而定义带会触发 MSVC C2382（redefinition; different exception specification）。

4. **`engine_transport.cpp` 的 include 调整（判据 5 允许的「必要 include 调整」）：**
   `engine_connectivity_profile.hpp` 只被 `init_dtls_handshake` / 旧 `init_transport_session`
   使用，随搬移代码一起移入 `transport_manager.cpp`，从 `engine_transport.cpp` 删除。

5. **`transport_manager.cpp` 新增一个 include。** `core/registry.hpp` 只前置声明
   `nimrtc::web_transport::IWebTransportSessionFactory`，而搬移代码在 `wtf->id()` 处
   需要完整类型；新增 `#include <nimrtc/web_transport/web_transport_session_factory.hpp>`
   （`web_transport` 在 ADR-025 L4 例外清单内）。

6. **lambda 捕获纪律。** 引用引擎长命对象的（`state` / `on_error` / `on_ice_restart`
   / `on_peer_restart`）按引用捕获，保持回调晚绑定（宿主可在 `open()` 之后调
   `set_on_ice_restart()`）；`std::function` 钩子（`current_pair` / `on_control_bytes`
   / `on_transport_recv`，其目标持有引擎 `this`）按值捕获。

7. **成功路径测试的 datachannel 链接发现。** `core::register_all_default_plugins()`
   会拉取 `src/core/src/pal_default_registrars.cpp` 里引用**全部**模块注册器的表对象，
   而 datachannel 模块不在 test_engine_transport_manager 的链接线上 → LNK2001。
   shell 成功路径只注册 `nimrtc::transport::register_default_plugins()`（transport
   已随引擎 PRIVATE 链接传递），并以 `config.srtp_backend_name = ""` 跳过 SRTP
   解析步骤；DataChannel 步骤经 `web_transport` 后端分支覆盖（未注册时软警告、rc=0）。
