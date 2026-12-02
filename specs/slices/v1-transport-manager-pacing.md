# Slice: v1-transport-manager-pacing

## Summary

**把 节奏控制 / 码率分配搬进 `TransportManager`。**

A4 拆分序列的第 4 片。A4a（骨架）→ A4b1（门面）→ A4b2（会话/DTLS）→ A4b3（BWE 调度）→ **本片** → A4b5（ICE/入站/SRTP）。

**本片只搬 3 个函数**（`src/engine/src/engine_transport.cpp`，行号以本 tree 实测为准）：

| 成员 | 签名 |
|---|---|
| `update_pacing_rates` | `void NimRTCEngine::update_pacing_rates() noexcept` |
| `feed_video_measured_bitrate` | `void NimRTCEngine::feed_video_measured_bitrate() noexcept` |
| `compute_video_stream_shares` | `void NimRTCEngine::compute_video_stream_shares(std::uint32_t estimate) noexcept` |

## 依赖事实（本片修正了初稿的一处错误）

初稿称「这 3 个函数用到的 `impl_` 字段只有 `xr`、`feedback`、`video_state`」——
**不完整**。实测这 3 个函数还用了 `NimRTCEngine` 的**成员**（不在 `Impl` 里）：

| 引擎成员 | 类型 | 用到它的函数 |
|---|---|---|
| `config_` | `EngineConfig` | `update_pacing_rates` / `compute_video_stream_shares` |
| `scheduler_` | `std::unique_ptr<plugins::IScheduler>` | `update_pacing_rates` |
| `bwe_` | `std::unique_ptr<plugins::IBwe>` | `update_pacing_rates` |
| `audio_bitrate_current_bps_` | `int` | `update_pacing_rates` |
| `video_bitrate_controller_` | `std::unique_ptr<plugins::IVideoBitrateController>` | `feed_video_measured_bitrate` |
| `video_codec_` | `std::unique_ptr<plugins::IVideoCodec>` | `compute_video_stream_shares` |
| `resolve_audio_bitrate_ceiling()` | 引擎私有方法（读 `config_`） | `compute_video_stream_shares` |

`impl_` 侧：`xr`（`detail::XrState`）、`feedback`（`detail::FeedbackState`）、
`video_state`（`detail::VideoState`）。

> **A3 之后的修订（2026-11-30 起生效）**：本节所说的 `xr`（`detail::XrState`）
> **已经不存在** —— A3（`v1-rtcp-processor-collaborator`，PR #201）把 XR / TMMBR
> 状态整体搬进了 RTCP 平面协作者 `RtcpProcessor`，`src/engine/src/engine_xr_state.hpp`
> 被删除。本片的节奏逻辑只需要 `XrState` 里的**一个**字段
> （`peer_tmmbr_limit_bps`），所以这个接缝在 A3 之后收窄成了一个**纯标量**
> `std::uint32_t peer_tmmbr_limit_bps`。下文凡出现 `detail::XrState& xr`，
> 一律按这个标量理解。详见 §实施发现。

**裁决（owner 已定）**：`xr` / `video_state` **不搬**，留在 `Impl`。
但初稿说的「通过 A4b1 的访问器模式加可写引用访问器」是**错的**——
`TransportManager` 的 pimpl 只持有 `dtls` / `srtp` / `session` / `security` / `feedback`
五个引用，加 `xr` / `video_state` 就要改 A4b1 已冻结的构造契约。

**本片采用的方案（与 A4b2 / A4b3 一致）**：**引擎成员一律按参数传入**。

- `xr` / `video_state` 里的相关部分**按参数传入**，
  **不改** `TransportManager` 的注入构造（A4b1 已冻结五个引用）。
  （A3 之后 `xr` 的那一个字段是一个**纯标量** `peer_tmmbr_limit_bps`。）
- 但**不是**把整个 `detail::VideoState&` 传进去 ——
  `VideoState` 经 `src/engine/src/video_stats_bridge.hpp` 牵出 `NIMRTC_HAS_VIDEO_STATS` 条件编译，
  两个 TU 布局不同（ADR-080 的 ODR 病灶）。
  改为传**收窄后的字段**：`detail::VideoStreamSet&` +
  `video_bytes_sent` + `detail::RateWindow&`
  （这三个类型**都已核查：无条件编译**）。
- 其余引擎成员（`config_` / `scheduler_` / `bwe_` / `audio_bitrate_current_bps_` /
  `video_bitrate_controller_` / `video_codec_`）**按参数传入**。

> **关于 `resolve_audio_bitrate_ceiling()`**：它只读 `config_`
> （`config_.audio_bitrate_bps` 与 `config_.pcm_channels`），
> 逻辑 4 行。**不搬它** —— 在 `TransportManager` 侧按同样的规则内联重算，
> 或把它拆成一个自由函数由两边共用（**推荐后者**：单一实现，杜绝两边漂移）。
> 自由函数放在 `src/engine/src/engine_audio_bitrate_ceiling.hpp`，
> 该文件**在本片写集内**（见 §范围）。

## 目标

1. `TransportManager` 拥有这 3 个方法的**真实实现**（不再空实现）。
2. `src/engine/src/engine_transport.cpp` 里这 3 个成员**缩减为转发桩**。
3. **零行为变更** —— 只搬家。

## 范围

- `src/engine/src/transport_manager.hpp`（改：改这 3 个方法的签名 + 撤掉 `src/engine/src/engine_video_state.hpp` 的 include + 加无条件编译的 state 头 + 加插件接口 include）
- `src/engine/src/transport_manager.cpp`（改：填这 3 个方法的实现）
- `src/engine/src/engine_transport.cpp`（改：3 个成员改转发桩）
- `src/engine/src/engine_audio_bitrate_ceiling.hpp`（新增：音频码率上限的自由函数）
- `src/engine/src/engine_audio_bitrate_ceiling.cpp`（新增：它的实现）
- `src/engine/CMakeLists.txt`（改：**只追加** `engine_audio_bitrate_ceiling.cpp` 一行到 engine target 的源文件列表；**并**把 `NIMRTC_HAS_VIDEO_STATS=1` 由 `PRIVATE` 改 `PUBLIC`）
- `tests/test_engine_transport_manager.cpp`（改：加断言）
- `tests/acceptance/v1-transport-manager-pacing/acceptance.test.cjs`（新增）
- `CHANGELOG.md`
- `specs/slices/v1-transport-manager-pacing.md`
- `docs/adr/ADR-080-cross-tu-layout-consistency.md`（新增：本片的契约变更提案）

显式**不写**：

- 只读 `src/engine/src/engine_impl.hpp`（状态不搬家，本片不碰）
- 只读 `src/engine/src/engine_session_state.hpp`
- 只读 `src/engine/src/engine.cpp`
- 只读 `tools/check_engine_layering.py`（守则归 A4b6）
- 只读 `src/engine/include/nimrtc/engine/engine.hpp`（公共头）

只读参考：

- 只读 `src/engine/src/engine_transport.cpp` —— **搬移来源**（只看这 3 个函数体）
- 只读 `src/engine/src/rtcp_processor.hpp` —— **A3 之后** XR / TMMBR 状态的 owner
  （`RtcpProcessor::peer_tmmbr_limit_bps()`；原 `engine_xr_state.hpp` 已被 A3 删除）
- 只读 `src/engine/src/engine_video_state.hpp` —— `detail::VideoState` 的字段来源（**只读字段，不整类型传参**）
- 只读 `src/engine/src/engine_feedback_state.hpp` —— `detail::FeedbackState`
- 只读 `src/engine/src/video_stream_set.hpp` —— `detail::VideoStreamSet`（无条件编译）
- 只读 `src/engine/src/engine_rate_window.hpp` —— `detail::RateWindow`（无条件编译）
- 只读 `src/engine/src/video_stats_bridge.hpp` —— `NIMRTC_HAS_VIDEO_STATS` 条件编译的来源（ADR-080 的病灶，**只读不改**）
- 只读 `src/engine/src/bandwidth_allocation.hpp` —— 分配规则
- 只读 `src/engine/src/transport_manager.hpp` —— A4a 契约面 + A4b2 / A4b3 的参数模式
- 只读 `src/engine/src/rtcp_processor.hpp` —— 协作类范本
- 只读 `src/plugins/include/nimrtc/plugins/bwe.hpp` —— `plugins::IBwe` 插件接口
- 只读 `src/plugins/include/nimrtc/plugins/scheduler.hpp` —— `plugins::IScheduler` 插件接口
- 只读 `src/plugins/include/nimrtc/plugins/video_codec.hpp` —— `plugins::IVideoCodec` 插件接口
- 只读 `src/plugins/include/nimrtc/plugins/video_bitrate_controller.hpp` —— `plugins::IVideoBitrateController` 插件接口

> 若实施中发现必须改公共头（详见 `src/engine/include/nimrtc/engine/engine.hpp`），**停下来**写 ADR。

> **include 的纪律（ADR-080）**：`src/engine/src/transport_manager.hpp` include 的
> **每一个头都必须无条件编译** —— 直接 include 与传递依赖**都要核**。
> 已知反例：`src/engine/src/engine_video_state.hpp`（牵出
> `NIMRTC_HAS_VIDEO_STATS`）→ **不得** include。

## 设计

### 一、转发桩形态

```cpp
// src/engine/src/engine_transport.cpp（搬后）
// A3 之后：peer TMMBR 限速从 RTCP 平面协作者读出（标量），不再是 impl_->xr。
void NimRTCEngine::update_pacing_rates() noexcept {
    impl_->transport_manager.update_pacing_rates(
        config_, scheduler_, bwe_, audio_bitrate_current_bps_,
        impl_->rtcp.peer_tmmbr_limit_bps());
}

void NimRTCEngine::feed_video_measured_bitrate() noexcept {
    impl_->transport_manager.feed_video_measured_bitrate(
        video_bitrate_controller_,
        impl_->video_state.video_streams,
        impl_->video_state.video_bytes_sent,
        impl_->video_state.video_rate_window);
}

void NimRTCEngine::compute_video_stream_shares(std::uint32_t estimate) noexcept {
    impl_->transport_manager.compute_video_stream_shares(
        estimate, config_, video_codec_, impl_->rtcp.peer_tmmbr_limit_bps(),
        impl_->video_state.video_streams);
}
```

### 二、`TransportManager` 侧签名（ADR-080：收窄到无条件编译的类型）

```cpp
// src/engine/src/transport_manager.hpp
// 需要 include 上面「只读参考」里列出的插件接口头
// （bwe / scheduler / video_codec / video_bitrate_controller）
// 与 src/engine/src/video_stream_set.hpp、
// src/engine/src/engine_rate_window.hpp
// —— 插件接口是纯接口；这两个 state 头**都没有条件编译**。

// A3 之后：XR / TMMBR 状态在 RtcpProcessor 里，本接缝只收它需要的
// 那**一个**字段（纯标量），不再跨 TU 传整个状态对象。
void update_pacing_rates(
    const EngineConfig& config,
    std::unique_ptr<plugins::IScheduler>& scheduler,
    std::unique_ptr<plugins::IBwe>& bwe,
    int audio_bitrate_current_bps,
    std::uint32_t peer_tmmbr_limit_bps) noexcept;

void feed_video_measured_bitrate(
    std::unique_ptr<plugins::IVideoBitrateController>& controller,
    detail::VideoStreamSet& video_streams,
    std::uint64_t& video_bytes_sent,
    detail::RateWindow& video_rate_window) noexcept;

void compute_video_stream_shares(
    std::uint32_t estimate,
    const EngineConfig& config,
    std::unique_ptr<plugins::IVideoCodec>& video_codec,
    std::uint32_t peer_tmmbr_limit_bps,
    detail::VideoStreamSet& video_streams) noexcept;
```

**要点**：

- `unique_ptr` 一律按**引用**传入。
- `audio_bitrate_current_bps` 按**值**传入（只读）。
- `video_bytes_sent` 按**引用**传入（`observe()` 会写内部状态，
  但计数器本身被读；**若实现需要写它就用引用**）。
- `xr` / `video_streams` / `video_rate_window` 走**参数传入**，
  **不碰 `src/engine/src/engine_impl.hpp`** 的注入构造契约（A4b1 已冻结）。
- **不得** include `src/engine/src/engine_video_state.hpp` ——
  它经 `src/engine/src/video_stats_bridge.hpp` 牵出 `NIMRTC_HAS_VIDEO_STATS` 条件编译，
  而 `nimrtc_engine` 定义该宏、测试目标**不定义** →
  两个 TU 的 `VideoState` 布局不同 → ODR 违规 → 跨 TU 传 `VideoState&` 崩溃
  （ADR-080 的病灶）。
- `detail::VideoStreamSet`（`src/engine/src/video_stream_set.hpp`）与
  `detail::RateWindow`（`src/engine/src/engine_rate_window.hpp`）
  **已逐个核查：无条件编译** —— include 的每个头都要核，
  包括传递依赖。
- **同时**：`src/engine/CMakeLists.txt` 里
  `NIMRTC_HAS_VIDEO_STATS=1` 由 `PRIVATE` 改 `PUBLIC` ——
  让所有消费者 TU 看到一致的布局（兜底，ADR-080 决策一）。
- **插件接口头是允许的**：`plugins::IBwe` / `IScheduler` / `IVideoCodec` /
  `IVideoBitrateController` 都是纯接口，不含具体后端类型，
  不违反 ADR-025「不含具体后端类型」。

**不得**为此把 `Impl&` 或 `NimRTCEngine&` 引进 `src/engine/src/transport_manager.hpp`。

### 三、`resolve_audio_bitrate_ceiling()` 的处理

原实现在 `src/engine/src/engine_media.cpp`（引擎私有方法）。
本片把它抽成自由函数：

```cpp
// src/engine/src/engine_audio_bitrate_ceiling.hpp
namespace nimrtc::engine::detail {
// 音频码率上限：config.audio_bitrate_bps，或按声道数的默认值。
int resolve_audio_bitrate_ceiling(const EngineConfig& config) noexcept;
}  // namespace nimrtc::engine::detail
```

- 原来在 `src/engine/src/engine_media.cpp` 的 `NimRTCEngine::resolve_audio_bitrate_ceiling()` 改为转发到它。
- `TransportManager::compute_video_stream_shares` 也调它。
- **单一实现**，两边不会漂移。

> 若 `src/engine/src/engine_media.cpp` 不在本片写集内导致无法改，
> 则**新文件里的自由函数是唯一实现**，`src/engine/src/engine_media.cpp` 里的旧方法
> 保留但改为转发 —— 那需要把 `src/engine/src/engine_media.cpp` 加进写集。
> **先按「加进写集」处理**：本片写集应包含 `src/engine/src/engine_media.cpp`。

**`src/engine/CMakeLists.txt` 必须在写集里** —— 它的 `add_library(nimrtc_engine STATIC ...)`
是**显式源文件列表**（无 glob），新文件不注册就永不编译，链接期
`detail::resolve_audio_bitrate_ceiling` 未定义。
**先例**：A4a 加 `transport_manager.cpp` 时，正是把 `src/engine/CMakeLists.txt`
写进自己的写集并只追加一行。
**只追加** `engine_audio_bitrate_ceiling.cpp` 一行，不许改别的行。

### 四、实施顺序（**强制**）

1. **第一步（填实现）**：只读上面列出的只读参考文件，把 3 个函数体搬进
   `src/engine/src/transport_manager.cpp`，按上面的签名把引擎成员改成参数。
   **编译通过** → commit `refactor(engine): move pacing and bitrate allocation into TransportManager`。
2. **第二步（转发桩）**：把 `src/engine/src/engine_transport.cpp` 的 3 个成员改成转发桩。
   **编译通过** → commit `refactor(engine): route pacing and bitrate allocation through TransportManager`。
3. **第三步（测试与收尾）**：补单测 + acceptance + `CHANGELOG.md` + §实施发现 → commit。

**不许先通读引擎其它文件再动笔。** 本片只需要上面列出的只读文件。

## 验收标准

### 一、搬运正确

1. `src/engine/src/transport_manager.cpp` 含这 3 个方法的**完整实现**（不再是空实现）。
2. `src/engine/src/engine_transport.cpp` 的这 3 个成员**函数体 ≤ 3 行**（转发桩）。
3. `src/engine/src/transport_manager.hpp` **不含** `impl_->`、`NimRTCEngine::Impl`、
   `src/engine/src/engine_impl.hpp`，也不含新的具体后端类型（只允许插件接口与 state 类型）。
4. **`src/engine/src/transport_manager.hpp` 不含 `src/engine/src/engine_video_state.hpp`**，
   且 include 的**每一个头都无条件编译**（直接与传递依赖都要核）——
   ADR-080 的 ODR 病灶。
5. `TransportManager` 的这 3 个方法**不收** `detail::VideoState&`
   （收窄为 `VideoStreamSet&` + `video_bytes_sent` + `RateWindow&`）。
6. `src/engine/CMakeLists.txt` 里 `NIMRTC_HAS_VIDEO_STATS=1` 是 **PUBLIC**
   （不是 PRIVATE）—— ADR-080 决策一。
7. **无调试代码残留** —— 不得有 `fprintf` / `std::cout` 之类往 stderr 喷的探针
   （首轮实现留下了 `[dbg-tm]` / `[dbg]` 标记的调试输出，重跑时必须清掉）。

### 二、行为不变

8. 全部单测全绿（`ctest` 全量）。
9. `src/engine/src/engine_transport.cpp` 的 diff **只有**这 3 个函数体的替换
   与必要的 include 调整；**无控制流改动**。
10. `src/engine/src/engine_impl.hpp` 的 diff **为空**（本片不碰）。

### 三、门禁与文档

11. `tools/check_engine_layering.py` **未改动**，且在本 tree 上**通过**。
12. 公共头只读 `src/engine/include/nimrtc/engine/engine.hpp` 的 diff **为空**。
13. `CHANGELOG.md` 有对应条目。
14. `specs/slices/v1-transport-manager-pacing.md` 在实施结束时补「实施发现」。

## 归属

版本 `v5`。

**前置**：`v1-transport-manager-scaffold`（A4a）、`v1-transport-manager-facade`（A4b1）、
`v1-transport-manager-session`（A4b2）、`v1-transport-manager-bwe`（A4b3）。

## 实施发现

### 一、依赖事实的修正

初稿称「这 3 个函数用到的 `impl_` 字段只有 `xr` / `feedback` / `video_state`」——
**不完整**。实测它们还用了 `NimRTCEngine` 的**成员**（不在 `Impl` 里）：
`config_` / `scheduler_` / `bwe_` / `audio_bitrate_current_bps_` /
`video_bitrate_controller_` / `video_codec_` / `resolve_audio_bitrate_ceiling()`。

**裁决**：引擎成员**一律按参数传入**（与 A4b2 / A4b3 一致），
**不加**可写引用访问器 —— A4b1 已冻结 `TransportManager` 的五个注入引用
（`dtls` / `srtp` / `session` / `security` / `feedback`），加 `xr` / `video_state`
就要改那条已冻结的构造契约。

### 二、ADR-080 的收窄方案（`VideoState` → 无条件编译的字段）

`detail::VideoState` 经 `src/engine/src/video_stats_bridge.hpp` 牵出
`NIMRTC_HAS_VIDEO_STATS` 条件编译 → 两个 TU 布局不同 → 跨 TU 传 `VideoState&`
是 ODR 违规（ADR-080 的病灶）。所以本片的 `TransportManager` 契约面**不** include
`engine_video_state.hpp`，改收**收窄后的字段**：
`detail::VideoStreamSet&` + `video_bytes_sent` + `detail::RateWindow&`
（这三个类型已逐个核查**无条件编译**，含传递依赖）。
配套地，`src/engine/CMakeLists.txt` 的 `NIMRTC_HAS_VIDEO_STATS=1` 由 `PRIVATE`
改 `PUBLIC`（兜底）。

### 三、`resolve_audio_bitrate_ceiling()` 抽成自由函数

原实现在 `src/engine/src/engine_media.cpp`（引擎私有方法）。本片把它抽成
自由函数 `src/engine/src/engine_audio_bitrate_ceiling.{hpp,cpp}`，
由引擎侧与 `TransportManager` 侧**共用单一实现**，杜绝两边漂移。

### 四、A3 取代了 `detail::XrState&` 这个接缝（2026-11-30）

本片的初稿把 peer TMMBR 限速的接缝写成 `detail::XrState& xr`。
**A3**（`v1-rtcp-processor-collaborator`，PR #201，2026-11-30）把 XR / TMMBR
状态整体搬进了 RTCP 平面协作者 `RtcpProcessor`，并**删除**了
`src/engine/src/engine_xr_state.hpp`。实测本片的节奏逻辑**只需要** `XrState`
里的**一个**字段（`peer_tmmbr_limit_bps` —— 原 commit `0ab0124b` 的
`transport_manager.cpp` 里对 `xr.` 的唯一一处访问）。

所以 A3 之后这个接缝收窄成**纯标量**：

```cpp
void update_pacing_rates(..., std::uint32_t peer_tmmbr_limit_bps) noexcept;
void compute_video_stream_shares(..., std::uint32_t peer_tmmbr_limit_bps,
                                 detail::VideoStreamSet& video_streams) noexcept;
```

引擎侧转发桩相应地从 `impl_->rtcp.peer_tmmbr_limit_bps()` 取值。

**为什么不把 `XrState` 恢复成一个独立 owner**：那会把同一个协议的 XR / TMMBR
状态劈成两个 owner —— 正是 A3 要消除的缺陷；而 A3 的验收套件
（`tests/acceptance/v1-rtcp-processor-collaborator`，**在 CI 里跑**）判据 6
断言 `src/engine/src/engine_xr_state.hpp` **不存在**。
本片的验收断言因此跟着实现走（`NARROWED_PARAMS` 认标量，不认 `XrState&`）。

### 五、调试代码残留的清理

首轮实现留下的 `[dbg-tm]` / `[dbg]` 标记与 `fprintf` 探针（`transport_manager.cpp`
9 处 + 测试文件 5 处）已全部清掉 —— 调试代码进版本库就是噪声，而且每次跑都往
stderr 喷探针。
