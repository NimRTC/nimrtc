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

（2026-11-27 实施结束，A4b3 落地）

- **初稿的「依赖事实」错误得到实施验证**：三个函数用到的**不是**
  `impl_` 字段（只有 `feed_bwe_from_net_feedback` 用 `impl_->feedback`），
  而是 `NimRTCEngine` 的**成员**（`config_` / `on_error_` / `ice_t_` /
  `bwe_` / `net_feedback_` / `xr_report_` / `scheduler_`）。这些成员
  搬不进 `TransportManager` 的 pimpl，因此按 **A4b2 已验证的「参数传入」
  模式**处理：转发桩把引擎成员按引用传入，`TransportManager` 不持有
  所有权。`unique_ptr` 槽位一律按引用传（插件创建 / 关闭 / `reset` 发生
  在被搬的函数体里，必须能改写引擎的那份）；`ice` 按指针值传（本片不
  重新赋值 `ice_t_`）。
- **`impl_->feedback` 的访问器改写**：被搬代码里 `impl_->feedback` 改为
  `feedback_state()`（A4b1 窄访问器）；在 `TransportManager::Impl` 内部
  仍写作 `impl_->feedback`。
- **插件接口头 include 是允许的、也是必须的**：新签名以
  `plugins::IBwe` / `plugins::INetFeedback` / `plugins::IXrReport` /
  `plugins::IScheduler` / `plugins::IICETransport` 为参数类型，所以
  `transport_manager.hpp` 必须 include 对应的插件接口头。它们是**纯接口**
  （不含具体后端类型），不违反 ADR-025「header 不含具体后端类型」；
  `tools/check_engine_layering.py` 只扫 `#include <nimrtc/<module>/...>`
  具体模块头，插件接口头不在其列。
- **方法统一 `noexcept`**：header 与 `.cpp` 的 `noexcept` 不一致会触发
  MSVC C2382（重定义），三个方法在两侧都必须带 `noexcept`。
- **单测用 recording test doubles 而非真实插件**：fake 直接继承
  `plugins::I*`，以 test-only id（`test_rec_bwe` 等）注册进 process-wide
  `core::PluginRegistry`，避免与内置 `aimd` / `nimrtc_net_feedback` /
  `nimrtc_xr` / `strict_priority` id 冲突；factory 用函数内 `static`
  实例，registry 永不持有悬挂指针。CMake 侧无需新增链接依赖（全部接口
  头可用）。
