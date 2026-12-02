# Slice: v1-transport-manager-ice

## Summary

**把 ICE 恢复 / 通话状态 / ICE 发送闸 / 入站 demux / SRTP搬进 `TransportManager`。**

A4 拆分序列的第 5 片。A4a（骨架）→ A4b1（门面）→ A4b2（会话/DTLS）→ A4b3（BWE 调度）→ A4b4（节奏码率）→ **本片** → A4b6（tick/守则）。

**本片只搬 16 个函数**（`src/engine/src/engine_transport.cpp` 行 1778–2592，起点行号以本 tree 实测为准）：

| 行 | 成员 | 签名 |
|---|---|---|
| 1778 | `poll_ice_flap_for_rehandshake` | `void NimRTCEngine::poll_ice_flap_for_rehandshake() noexcept` |
| 1849 | `poll_ice_recovery` | `void NimRTCEngine::poll_ice_recovery() noexcept` |
| 1896 | `execute_ice_recovery_restart` | `void NimRTCEngine::execute_ice_recovery_restart(std::int64_t now_us) noexcept` |
| 1943 | `fire_ice_recovery_report` | `void NimRTCEngine::fire_ice_recovery_report(...)` |
| 1980 | `report_ice_recovery_terminal` | `void NimRTCEngine::report_ice_recovery_terminal(...)` |
| 2020 | `ice_recovery_active` | `bool NimRTCEngine::ice_recovery_active() const noexcept` |
| 2026 | `poll_call_state` | `void NimRTCEngine::poll_call_state() noexcept` |
| 2061 | `fail_call_state` | `void NimRTCEngine::fail_call_state(CallFailure failure, ...)` |
| 2072 | `fire_call_state` | `void NimRTCEngine::fire_call_state(CallStateReport report) noexcept` |
| 2096 | `update_ice_send_gate` | `void NimRTCEngine::update_ice_send_gate() noexcept` |
| 2174 | `on_transport_recv` | `void NimRTCEngine::on_transport_recv(const plugins::BufferView& pkt) noexcept` |
| 2298 | `dispatch_media_inbound` | `void NimRTCEngine::dispatch_media_inbound(plugins::BufferView view, ...)` |
| 2334 | `feed_media_inbound` | `void NimRTCEngine::feed_media_inbound(const std::uint8_t* pkt, ...)` |
| 2348 | `drain_dtls` | `int NimRTCEngine::drain_dtls() noexcept` |
| 2436 | `maybe_install_srtp_keys` | `void NimRTCEngine::maybe_install_srtp_keys() noexcept` |
| 2582 | `feed_srtp_inbound` | `uint32_t NimRTCEngine::feed_srtp_inbound(const std::uint8_t* srtp_packet, std::size_t len) noexcept` |

这 16 个函数用到的 `impl_` 字段：**`session_state`、`dtls`、`security`、`srtp`**
—— 除 `session_state` 外全部由 A4b1 的窄访问器取用（`dtls_session()` / `srtp_context()` / `security_state()`）。

## 目标

1. `TransportManager` 拥有这些方法的**真实实现**（不再空实现）。
2. `src/engine/src/engine_transport.cpp` 里这些成员**缩减为转发桩**。
3. **零行为变更** —— 只搬家。

## 范围

- `src/engine/src/transport_manager.hpp`（改：必要时微调方法签名）
- `src/engine/src/transport_manager.cpp`（改：填这些方法的实现）
- `src/engine/src/engine_transport.cpp`（改：这些成员改转发桩）
- 	tests/test_engine_transport_manager.cpp`（改：加断言）
- 	tests/acceptance/v1-transport-manager-ice/acceptance.test.cjs`（新增）
- `CHANGELOG.md`
- `specs/slices/v1-transport-manager-ice.md`

显式**不写**：

- 只读 `src/engine/src/engine_impl.hpp`（状态不搬家，本片不碰）
- 只读 `src/engine/src/engine_session_state.hpp`
- 只读 `src/engine/src/engine.cpp`
- 只读 `tools/check_engine_layering.py`（守则归 A4b6）
- 只读 `src/engine/include/nimrtc/engine/engine.hpp`（公共头）

只读参考：

- 只读 `src/engine/src/engine_transport.cpp` —— **搬移来源**（只看 1778–2592 行）
- 只读 `src/engine/src/engine_security_state.hpp` —— `detail::SecurityState`
- 只读 `src/engine/src/engine_session_state.hpp` —— `detail::SessionState`

- 只读 `src/engine/src/transport_manager.hpp` —— A4a 契约面
- 只读 `src/engine/src/rtcp_processor.hpp` —— 协作类范本

> 若实施中发现必须改公共头（详见 `src/engine/include/nimrtc/engine/engine.hpp`），**停下来**写 ADR。

## 设计

### 一、转发桩形态

```cpp
// src/engine/src/engine_transport.cpp（搬后）
void NimRTCEngine::update_ice_send_gate() noexcept {
    impl_->transport_manager.update_ice_send_gate();
}
```

本片函数最多、耦合最密。**逐个搬、逐个编译**，不要一次全搬完再编译。

`ice_recovery_active` 返回 `bool`、`drain_dtls` 返回 `int`、
`feed_srtp_inbound` 返回 `uint32_t` —— 返回值语义**原样保留**。

`fail_call_state` / `fire_call_state` / `fire_ice_recovery_report` / `report_ice_recovery_terminal`
会**回调引擎**（对外发报告）—— 这是**引擎动作**，按 A3 的戒律（"处理器编排，引擎动作/回调"），
它们留在 `src/engine/src/engine_transport.cpp` 作为引擎侧回调入口，只把**判定逻辑**下沉。

**签名注意**：A4a 起草的 12 个方法签名是**假设**，与真实 27 个成员**对不上**。
本片按真实签名改 `src/engine/src/transport_manager.hpp` 的对应声明 —— 但必须保持 A4a 钉死的四条纪律：
不含具体后端类型（只允许前置声明）、不 include `src/engine/src/engine_impl.hpp`、不命名
`NimRTCEngine::Impl`、不出现 `impl_->`。

若搬移时发现还需要 A4b1 未提供的 `Impl` 字段，**在 §实施发现记录**，
并按 A4b1 的「窄访问器」模式加访问器 —— **不得**为此把 `Impl&` 引进
`src/engine/src/transport_manager.hpp`。

### 二、实施顺序（**强制**）

1. **第一步（填实现）**：只读 `src/engine/src/engine_transport.cpp` 的 1778–2592 行 +
   只读上面列出的只读参考文件。把函数体搬进 `src/engine/src/transport_manager.cpp`，
   `impl_->xxx` → `impl_->transport_manager.xxx()`。
   **编译通过** → commit `refactor(engine): move ICE recovery, call state, inbound demux and SRTP into TransportManager`。
2. **第二步（转发桩）**：把 `src/engine/src/engine_transport.cpp` 的这些成员改成转发桩。
   **编译通过** → commit `refactor(engine): route ICE recovery, call state, inbound demux and SRTP through TransportManager`。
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
10. `specs/slices/v1-transport-manager-ice.md` 在实施结束时补「实施发现」。

## 归属

版本 `v5`。

**前置**：`v1-transport-manager-scaffold`（A4a）、`v1-transport-manager-facade`（A4b1）
、A4b4（`v1-transport-manager-pacing`）

## 实施发现

- **16 个函数里只有 12 个能做成纯转发桩**。`fire_ice_recovery_report` /
  `report_ice_recovery_terminal` / `fail_call_state` / `fire_call_state` 是
  **对外发报告的引擎动作**（A3 戒律「处理器编排，引擎动作/回调」），它们留在
  `src/engine/src/engine_transport.cpp` 作为**引擎侧回调入口**，只把**判定逻辑**
  下沉到 4 个 helper ——
  `build_ice_recovery_report`（报告字段 + N8 路径上下文填充）、
  `begin_terminal_episode`（once-per-episode 门）、
  `try_fail_call_state`（已失败 / 已关闭的去重门）、
  `attach_call_state_context`（N3 / N8 细节附件）。
  搬动体与 4 个回调入口共享这 4 个 helper 的单一实现，两边不会漂移。
- **12 个搬走成员的转发桩带 `std::function` 钩子**（A4b2「参数传入」模式）。
  `poll_ice_recovery` / `execute_ice_recovery_restart` / `poll_call_state` /
  `on_transport_recv` / `drain_dtls` 等需要回调引擎方法（`current_pair()` /
  `report_ice_recovery_terminal` / `refresh_turn_credentials()` /
  `fire_ice_recovery_report` / `fire_call_state` / `is_open()` /
  `is_ice_connected()` / `handle_rtcp` / `handle_rtp` / `fail_call_state` /
  `on_control_bytes`），转发桩以 `[this]{...}` lambda 作为 `std::function`
  参数传入。判据 2 的「函数体 ≤ 3 行」按 §设计一 的语义判定：函数体是且仅是
  一条转发语句（`impl_->transport_manager.<name>(...)`），顶层无控制流 /
  局部变量声明；钩子 lambda 内的 `return` 是参数传入模式的正常内容，不算引擎逻辑。
- **`SessionState&` 全程按参数传**。A4b1 冻结的注入构造只含五个引用
  （`dtls` / `srtp` / `session` / `security` / `feedback`），本片 16 个方法
  读写的 `SessionState`（`last_ice_state` / `ice_recovery` / `call_state` /
  `path_change` / `ice_send_*` / `dtls_is_client` …）由转发桩以
  `impl_->session_state` 作 `SessionState&` 参数带入，
  `transport_manager.hpp` 不新增引用、不命名 `Impl`。
- **公共报告类型带 `NimRTCEngine::` 限定**。`CallStateReport` /
  `IceRecoveryReport` / `CallFailure` / `CallState` 是 `engine.hpp` 里
  `NimRTCEngine` 的嵌套类型，`transport_manager.cpp` 在 `nimrtc::engine::detail`
  命名空间内必须写全限定名（`NimRTCEngine::CallStateReport` 等），不能像
  `engine_transport.cpp` 那样省略前缀。
- **单测用窄注册 `nimrtc::srtp::register_default_plugins()`，不是全量
  `nimrtc::core::register_all_default_plugins()`**。真实 `SrtpContext` 的三个
  用例需要注入 libsrtp 后端；全量注册遍历 `detail::kDefaultRegistrars[]`（含
  `datachannel` 等模块的 registrar），而测试 target 不链 datachannel 模块 →
  LNK2001。窄注册只注册 SRTP 后端（`<nimrtc/srtp/srtp_plugin.hpp>` 声明）。
- **测试栈用 `IceHarness` 夹具**：`FakeDtlsSession`（实现全部 `IDtlsSession`
  纯虚函数）、`ScriptedIce`（`IICETransport` 状态/返回值脚本化）、真实
  `SrtpContext`，按 A4b1 的五个引用构造 `TransportManager`，并显式传
  `SessionState&` —— 与搬移后转发表的签名一致（无参空壳时期不可测）。
- **`engine_impl.hpp` 与公共头 `engine.hpp` 零改动**（判据 6 / 8）。状态不搬家：
  `SessionState` / `SecurityState` 原样留在 `engine_impl.hpp`，本片只动
  `transport_manager.{hpp,cpp}` 与 `engine_transport.cpp` 的转发桩。

### 落地后又被上游改动修正的三处（本节的当前值以 tree 为准）

以下三处是**本片落地之后**、被后续已合入的改动改写的；规格与验收仍按本片
原始契约书写，所以这里记录差异，免得后来者以为 tree 违约了。

1. **`maybe_install_srtp_keys` 的第二个参数叫 `video_codec`，类型是
   `std::shared_ptr<plugins::IVideoEncoder>&`**。本片原始签名用的是
   `std::unique_ptr<plugins::IVideoCodec>&`（组合式 codec seam）。
   拆分 seam（plan B1 / ADR-015 决策 3）之后 `IVideoCodec` 成了废弃的兼容壳，
   引擎持有的也是 `shared_ptr<IVideoEncoder>`，所以参数改成
   `shared_ptr<IVideoEncoder>&`；**名字沿用本片契约的 `video_codec`**，
   免得同一个参数在两层里出现两个名字。
2. **`detail::XrState` 不再存在**。XR / TMMBR 状态已由 A3 的
   `RtcpProcessor` 协作者统一持有（`engine_xr_state.hpp` 被删除，
   `tests/acceptance/v1-rtcp-processor-collaborator` 的判据 6 钉死了这一点）。
   本片原签名里的 `detail::XrState& xr` 因此被一个纯标量取代 ——
   对端 TMMBR 上限按 `std::uint32_t peer_tmmbr_limit_bps` 传入。
   语义不变（还是「读对端上限来夹住我们的估计」），但不再跨 TU 传一个聚合体。
3. **本片写的 §实施发现 曾被 PR #204 的规格重冻结覆盖掉**。PR #204 把
   A4 六片的规格重新冻结成一份干净的模板，`## 实施发现` 一节回落成
   「（实施结束时填写）」。本节按 tree 的实际形态补回，并保留上面这三条差异说明。

