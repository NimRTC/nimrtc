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

**裁决（owner 已定）**：`xr` / `video_state` **不搬**，留在 `Impl`。
但初稿说的「通过 A4b1 的访问器模式加可写引用访问器」是**错的**——
`TransportManager` 的 pimpl 只持有 `dtls` / `srtp` / `session` / `security` / `feedback`
五个引用，加 `xr` / `video_state` 就要改 A4b1 已冻结的构造契约。

**本片采用的方案（与 A4b2 / A4b3 一致）**：**引擎成员一律按参数传入**。

- `xr` / `video_state` 里的相关部分**按参数传入**，
  **不改** `TransportManager` 的注入构造（A4b1 已冻结五个引用）。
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
- 只读 `src/engine/src/engine_xr_state.hpp` —— `detail::XrState`（无条件编译）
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
void NimRTCEngine::update_pacing_rates() noexcept {
    impl_->transport_manager.update_pacing_rates(
        config_, scheduler_, bwe_, audio_bitrate_current_bps_, impl_->xr);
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
        estimate, config_, video_codec_, impl_->xr,
        impl_->video_state.video_streams);
}
```

### 二、`TransportManager` 侧签名（ADR-080：收窄到无条件编译的类型）

```cpp
// src/engine/src/transport_manager.hpp
// 需要 include 上面「只读参考」里列出的插件接口头
// （bwe / scheduler / video_codec / video_bitrate_controller）
// 与 src/engine/src/engine_xr_state.hpp、src/engine/src/video_stream_set.hpp、
// src/engine/src/engine_rate_window.hpp
// —— 插件接口是纯接口；这三个 state 头**都没有条件编译**。

void update_pacing_rates(
    const EngineConfig& config,
    std::unique_ptr<plugins::IScheduler>& scheduler,
    std::unique_ptr<plugins::IBwe>& bwe,
    int audio_bitrate_current_bps,
    detail::XrState& xr) noexcept;

void feed_video_measured_bitrate(
    std::unique_ptr<plugins::IVideoBitrateController>& controller,
    detail::VideoStreamSet& video_streams,
    std::uint64_t& video_bytes_sent,
    detail::RateWindow& video_rate_window) noexcept;

void compute_video_stream_shares(
    std::uint32_t estimate,
    const EngineConfig& config,
    std::unique_ptr<plugins::IVideoCodec>& video_codec,
    detail::XrState& xr,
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

（实施结束时填写）

- **初稿的「只用 `xr` / `feedback` / `video_state`」确实不完整**。实测这 3 个函数
  还用了 7 个 `NimRTCEngine` 成员（`config_` / `scheduler_` / `bwe_` /
  `audio_bitrate_current_bps_` / `video_bitrate_controller_` / `video_codec_` /
  私有方法 `resolve_audio_bitrate_ceiling()`）。按 A4b2 / A4b3 已验证的
  「参数传入」模式全部由转发桩带入，`TransportManager` 的注入构造契约
  （A4b1 冻结的五个引用）一行未改。
- **`xr` / `video_state` 不搬，但「加可写引用访问器」的初稿方案被推翻**。
  可写访问器方案需要给 `TransportManager` 的 pimpl 加 `xr` / `video_state`
  引用，会改 A4b1 冻结的构造契约。改为 `xr` / `video_state` 的**相关字段**
  按参数传入（`detail::XrState&` / `VideoStreamSet&` + `video_bytes_sent` +
  `RateWindow&`）。
- **ADR-080：`VideoState` 不能整类型跨 TU 传**。`engine_video_state.hpp` 经
  `video_stats_bridge.hpp` 牵出 `NIMRTC_HAS_VIDEO_STATS` 条件编译，而
  `nimrtc_engine` 定义该宏、测试目标不定义 → 两个 TU 的 `VideoState` 布局不同
  → 跨 TU 传 `VideoState&` 是 ODR 违规（首轮实现就在
  `feed_video_measured_bitrate` 崩出 `streams=18446743772582688735` 垃圾值）。
  方案：方法签名收窄为**无条件编译**的 `VideoStreamSet&` / `video_bytes_sent` /
  `RateWindow&`（三个类型已逐个核查无条件编译），`transport_manager.hpp` 撤掉
  `engine_video_state.hpp` 的 include；`NIMRTC_HAS_VIDEO_STATS=1` 由 `PRIVATE`
  改 `PUBLIC`（ADR-080 决策一，兜底传染给所有消费者 TU）。详见
  `docs/adr/ADR-080-cross-tu-layout-consistency.md`。
- **`resolve_audio_bitrate_ceiling()` 抽成自由函数**。它在 `engine_media.cpp`
  只读 `config_.audio_bitrate_bps` / `config_.pcm_channels`（逻辑 4 行），
  抽到 `engine_audio_bitrate_ceiling.hpp/.cpp` 的
  `detail::resolve_audio_bitrate_ceiling(const EngineConfig&)`；
  `engine_media.cpp` 的旧方法转发到它，`TransportManager::compute_video_stream_shares`
  直接调它 —— 单一实现，两边不会漂移。新 `.cpp` 已注册进
  `src/engine/CMakeLists.txt` 的显式源文件列表（只追加一行）。
- **转发桩「函数体 ≤ 3 行」按规格 §一 示例的语义判定**。`feed_video_measured_bitrate`
  带 4 个参数，规范示例本身就把参数列成多行，物理行数 > 3。判定为：函数体是
  且仅是一条转发语句（`impl_->transport_manager.<name>(...)`），不含任何
  `if` / `for` / `return` / 局部变量声明。
- **首轮实现留下的 `[dbg-tm]` / `[dbg]` 标记调试代码已清掉**（`transport_manager.cpp`
  9 行 + 测试文件 5 处 `fprintf` 探针），重跑前无残留（判据 7）。
- **单测在测试栈里构造收窄后的字段**（`VideoStreamSet` / `RateWindow` /
  `video_bytes_sent`），不再需要构造整个 `VideoState` —— ADR-080 收窄也顺带
  让测试栈变轻（测试栈本不该背引擎的统计聚合体）。
