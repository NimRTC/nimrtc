# Slice: v1-transport-manager-bwe

## Summary

**把 BWE（带宽估计）调度相关实现搬进 `TransportManager`。**

A4 拆分序列的第 3 片。A4a（骨架）→ A4b1（门面）→ A4b2（会话/DTLS）→ **本片** → A4b4（节奏码率）。

**本片只搬 3 个函数**（`src/engine/src/engine_transport.cpp`，行号以本 tree 实测为准）：

| 成员 | 签名 |
|---|---|
| `init_bwe_scheduler` | `void NimRTCEngine::init_bwe_scheduler() noexcept` |
| `feed_bwe_from_net_feedback` | `void NimRTCEngine::feed_bwe_from_net_feedback() noexcept` |
| `shutdown_bwe_scheduler` | `void NimRTCEngine::shutdown_bwe_scheduler() noexcept` |

## 依赖事实（本片修正了初稿的一处错误）

初稿称「这 3 个函数用到的 `impl_` 字段只有 `feedback`」——**实测不成立**。
这三个函数用的是 `NimRTCEngine` 的**成员**（不在 `Impl` 里）：

| 引擎成员 | 类型 | 用到它的函数 |
|---|---|---|
| `config_` | `EngineConfig` | `init_bwe_scheduler` |
| `on_error_` | `EngineErrorCallback` | `init_bwe_scheduler` |
| `ice_t_` | `plugins::IICETransport*` | `init_bwe_scheduler` / `shutdown_bwe_scheduler` |
| `bwe_` | `std::unique_ptr<plugins::IBwe>` | 全部 3 个 |
| `net_feedback_` | `std::unique_ptr<plugins::INetFeedback>` | `init_bwe_scheduler` / `feed_bwe_from_net_feedback` / `shutdown_bwe_scheduler` |
| `xr_report_` | `std::unique_ptr<plugins::IXrReport>` | `init_bwe_scheduler` / `shutdown_bwe_scheduler` |
| `scheduler_` | `std::unique_ptr<plugins::IScheduler>` | `init_bwe_scheduler` / `shutdown_bwe_scheduler` |

外加 `impl_->feedback`（`detail::FeedbackState`）—— 只有 `feed_bwe_from_net_feedback` 用它，
A4b1 已提供窄访问器 `feedback_state()`。

**结论**：这些是 `NimRTCEngine` 的成员，搬不进 `TransportManager` 的 pimpl。
按 **A4b2 已验证的「参数传入」模式**处理 —— 引擎成员由转发桩按引用传入，
`TransportManager` 不持有它们的所有权。

## 目标

1. `TransportManager` 拥有这 3 个方法的**真实实现**（不再空实现）。
2. `src/engine/src/engine_transport.cpp` 里这 3 个成员**缩减为转发桩**。
3. **零行为变更** —— 只搬家。

## 范围

- `src/engine/src/transport_manager.hpp`（改：改这 3 个方法的签名 + 加插件接口 include）
- `src/engine/src/transport_manager.cpp`（改：填这 3 个方法的实现）
- `src/engine/src/engine_transport.cpp`（改：3 个成员改转发桩）
- `tests/test_engine_transport_manager.cpp`（改：加断言）
- `tests/acceptance/v1-transport-manager-bwe/acceptance.test.cjs`（新增）
- `CHANGELOG.md`
- `specs/slices/v1-transport-manager-bwe.md`

显式**不写**：

- 只读 `src/engine/src/engine_impl.hpp`（状态不搬家，本片不碰）
- 只读 `src/engine/src/engine_feedback_state.hpp`
- 只读 `src/engine/src/engine.cpp`
- 只读 `tools/check_engine_layering.py`（守则归 A4b6）
- 只读 `src/engine/include/nimrtc/engine/engine.hpp`（公共头）

只读参考：

- 只读 `src/engine/src/engine_transport.cpp` —— **搬移来源**（只看这 3 个函数体）
- 只读 `src/engine/src/engine_feedback_state.hpp` —— `detail::FeedbackState` 的字段
- 只读 `src/engine/src/transport_manager.hpp` —— A4a 契约面 + A4b2 的参数模式
- 只读 `src/engine/src/rtcp_processor.hpp` —— 协作类范本
- 只读 `src/plugins/include/nimrtc/plugins/bwe.hpp` —— `plugins::IBwe` 插件接口
- 只读 `src/plugins/include/nimrtc/plugins/scheduler.hpp` —— `plugins::IScheduler` 插件接口
- 只读 `src/plugins/include/nimrtc/plugins/net_feedback.hpp` —— `plugins::INetFeedback` 插件接口
- 只读 `src/plugins/include/nimrtc/plugins/xr_report.hpp` —— `plugins::IXrReport` 插件接口
- 只读 `src/plugins/include/nimrtc/plugins/transport.hpp` —— `plugins::IICETransport` 插件接口

> 若实施中发现必须改公共头（详见 `src/engine/include/nimrtc/engine/engine.hpp`），**停下来**写 ADR。

## 设计

### 一、转发桩形态

```cpp
// src/engine/src/engine_transport.cpp（搬后）
void NimRTCEngine::init_bwe_scheduler() noexcept {
    impl_->transport_manager.init_bwe_scheduler(
        config_, on_error_, ice_t_, bwe_, net_feedback_, xr_report_, scheduler_);
}
```

### 二、`TransportManager` 侧签名（A4b2 模式的延续）

```cpp
// src/engine/src/transport_manager.hpp
// 需要 include 上面「只读参考」里列出的四个插件接口头
// （bwe / scheduler / net_feedback / xr_report）与 transport 插件接口头
// —— 它们是纯接口，不含具体后端类型。

void init_bwe_scheduler(
    const EngineConfig& config,
    const EngineErrorCallback& on_error,
    plugins::IICETransport* ice,
    std::unique_ptr<plugins::IBwe>& bwe,
    std::unique_ptr<plugins::INetFeedback>& net_feedback,
    std::unique_ptr<plugins::IXrReport>& xr_report,
    std::unique_ptr<plugins::IScheduler>& scheduler) noexcept;

void feed_bwe_from_net_feedback(
    std::unique_ptr<plugins::INetFeedback>& net_feedback,
    std::unique_ptr<plugins::IBwe>& bwe) noexcept;

void shutdown_bwe_scheduler(
    plugins::IICETransport* ice,
    std::unique_ptr<plugins::IBwe>& bwe,
    std::unique_ptr<plugins::INetFeedback>& net_feedback,
    std::unique_ptr<plugins::IXrReport>& xr_report,
    std::unique_ptr<plugins::IScheduler>& scheduler) noexcept;
```

**要点**：

- `unique_ptr` 一律按**引用**传入（`std::unique_ptr<plugins::IBwe>&`）——
  插件的创建 / 关闭 / `reset` 都发生在被搬走的函数体里，必须能改写引擎的那份。
- `ice` 按**指针值**传入（`plugins::IICETransport*`）：
  `init_bwe_scheduler` 只读它（`set_bwe` / `set_scheduler`），
  `shutdown_bwe_scheduler` 也只读它。引擎的 `ice_t_` 在本片不重新赋值。
- `config` 按 `const EngineConfig&` 传入（A4b2 同款）。
- `on_error` 按 `const EngineErrorCallback&` 传入（A4b2 同款）。
- `feed_bwe_from_net_feedback` 只碰 `impl_->feedback`（走 `feedback_state()` 访问器）
  与 `net_feedback_` / `bwe_` —— 它不需要 `config` / `on_error` / `ice`。
- **插件接口头是允许的**：`plugins::IBwe` 等是纯接口，
  不含具体后端类型，不违反 ADR-025「不含具体后端类型」。

**不得**为此把 `Impl&` 或 `NimRTCEngine&` 引进 `src/engine/src/transport_manager.hpp`。

### 三、实施顺序（**强制**）

1. **第一步（填实现）**：只读上面列出的只读参考文件，把 3 个函数体搬进
   `src/engine/src/transport_manager.cpp`，按上面的签名把引擎成员改成参数。
   `impl_->feedback` → `feedback_state()`（在 `TransportManager::Impl` 内部则是 `impl_->feedback`）。
   **编译通过** → commit `refactor(engine): move BWE scheduler into TransportManager`。
2. **第二步（转发桩）**：把 `src/engine/src/engine_transport.cpp` 的 3 个成员改成转发桩，
   按上面的参数顺序传。**编译通过** → commit `refactor(engine): route BWE scheduler through TransportManager`。
3. **第三步（测试与收尾）**：补单测 + acceptance + `CHANGELOG.md` + §实施发现 → commit。

**不许先通读引擎其它文件再动笔。** 本片只需要上面列出的只读文件。

## 验收标准

### 一、搬运正确

1. `src/engine/src/transport_manager.cpp` 含这 3 个方法的**完整实现**（不再是空实现）。
2. `src/engine/src/engine_transport.cpp` 的这 3 个成员**函数体 ≤ 3 行**（转发桩）。
3. `src/engine/src/transport_manager.hpp` **不含** `impl_->`、`NimRTCEngine::Impl`、
   `src/engine/src/engine_impl.hpp`，也不含新的具体后端类型（只允许插件接口与前置声明）。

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

**前置**：`v1-transport-manager-scaffold`（A4a）、`v1-transport-manager-facade`（A4b1）、
`v1-transport-manager-session`（A4b2）。

## 实施发现

3 个函数已搬进 `TransportManager`，`engine_transport.cpp` 侧只剩转发桩。

### 一、初稿的依赖事实修正（规格 §依赖事实 那一节的结论）

初稿称「这 3 个函数用到的 `impl_` 字段只有 `feedback`」——**实测不成立**，
规格正文里那张表（`config_` / `on_error_` / `ice_t_` / `bwe_` /
`net_feedback_` / `xr_report_` / `scheduler_`）才是对的。

关键在于：**这些是 `NimRTCEngine` 的成员，不在 `Impl` 里**。`Impl` 装的是
引擎**自己**的状态（传输会话、DTLS/SRTP 句柄、安全状态、反馈状态），
而 BWE 这套是引擎对象上的成员。`TransportManager` 的 pimpl 装不下它们 ——
它没有引擎对象的引用，也不该有。

结论：按 A4b2 已验证的**参数传入**模式处理 —— 引擎成员由转发桩**带参**
传进来，`TransportManager` 不持有它们的所有权。

### 二、转发桩带参

三个桩的实际形态：

```cpp
void NimRTCEngine::init_bwe_scheduler() noexcept {
    // FEC state 的生命周期在 `engine_fec_state.hpp`（引擎自己的状态，
    // 不归协作者），所以这个桩仍是一条转发 + 一行委派。
    detail::init_engine_fec_state(fec_, config_, fec_profile_enabled());
    impl_->transport_manager.init_bwe_scheduler(
        config_, on_error_, ice_t_, bwe_, net_feedback_, xr_report_, scheduler_);
}

void NimRTCEngine::feed_bwe_from_net_feedback() noexcept {
    impl_->transport_manager.feed_bwe_from_net_feedback(net_feedback_, bwe_);
}

void NimRTCEngine::shutdown_bwe_scheduler() noexcept {
    detail::shutdown_engine_fec_state(fec_);
    impl_->transport_manager.shutdown_bwe_scheduler(
        ice_t_, bwe_, net_feedback_, xr_report_, scheduler_);
}
```

**A4a 草拟的无参桩（`init_bwe_scheduler()`）搬不动** —— 无参就拿不到
`config_` / `ice_t_` / 那些 `unique_ptr` 插件槽位。所以桩必须带参，
这与 A4b2 的会话片是同一个模式。

两类槽位的传法不同，理由是**谁能改写它**：

- `std::unique_ptr<plugins::IX>&` —— **按引用**传。插件的创建 / 关闭 /
  `reset` 都发生在被搬走的函数体里，必须能改写引擎自己那份。
- `plugins::IICETransport* ice` —— **按指针值**传。`init_bwe_scheduler` 与
  `shutdown_bwe_scheduler` 都只读它（`set_bwe` / `set_scheduler`），
  引擎的 `ice_t_` 在本片不重新赋值。
- `const EngineConfig&` / `const EngineErrorCallback&` —— 按 const 引用传。

`feed_bwe_from_net_feedback` 只碰 `feedback`（走 A4b1 的 `feedback_state()`
窄访问器）与 `net_feedback_` / `bwe_`，所以它不需要 `config` / `on_error` /
`ice` —— 签名比另外两个窄。

### 三、插件接口头的 include 是许可的

`transport_manager.hpp` 里 include 了这些插件接口头：

```cpp
#include <nimrtc/plugins/bwe.hpp>             // plugins::IBwe
#include <nimrtc/plugins/ice_transport.hpp>   // plugins::IICETransport
#include <nimrtc/plugins/net_feedback.hpp>    // plugins::INetFeedback
#include <nimrtc/plugins/scheduler.hpp>       // plugins::IScheduler
#include <nimrtc/plugins/xr_report.hpp>       // plugins::IXrReport
```

这些是**纯接口**头 —— 它们只声明抽象基类，不含任何具体后端类型，
所以**不违反 ADR-025**「header 不含具体后端类型」。这跟
`ice::IceTransport` / `DtlsSessionWolfSSL` / libsrtp 那类具体后端是两回事：
具体后端连**前置声明**都不许出现在 header 里，接口头则随便 include。

这条界线值得写下来，因为它是本片唯一一处「include 了模块的头」——
守则 `tools/check_engine_layering.py` 的 `ALWAYS_ALLOWED` 里含 `plugins`，
正是为了让这批纯接口头合法。

### 四、noexcept 纪律

三个方法在 header 与 `.cpp` 两侧都统一标了 `noexcept`。

**两侧必须一致**：MSVC 对「声明与定义不一致」的 `noexcept` 报
**C2382**（`'x' : overriding function is noexcept` 系列的同类诊断）——
声明带 `noexcept` 而定义不带（或反过来），编译就断。所以这不是风格偏好，
是**编译期硬约束**。

标 `noexcept` 的理由是这些方法由引擎的 `noexcept` 成员调用：
`noexcept` 函数里调用可能抛异常的函数会直接 `std::terminate`，
所以协作类这一侧必须自己兜住，不让异常逃出去。

