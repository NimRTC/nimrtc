# ADR-080：跨编译单元的布局必须一致 —— 条件编译宏的定义要传染给消费者

**状态**：已决（2026-11-27）· 待落地
**日期**：2026-11-27
**相关**：ADR-025（引擎分层不变量）、ADR-076（写集与切片边界）、
C1（状态只在文件里）、`tools/check_engine_layering.py`

**背景来源**：`v1-transport-manager-pacing`（A4b4）首轮实现的 ODR 违规。

## 背景

### 病灶

A4b4 要把 `update_pacing_rates` / `feed_video_measured_bitrate` /
`compute_video_stream_shares` 搬进 `TransportManager`。

这三个函数用到 `impl_->video_state`（`detail::VideoState`）。
按 A4b2 已验证的「参数传入」模式，`VideoState&` 由转发桩传入 ——
所以 `src/engine/src/transport_manager.hpp` 必须能看见 `detail::VideoState` 这个类型，
于是它 include 了 `src/engine/src/engine_video_state.hpp`。

那条 include 链牵出了条件编译：

```
src/engine/src/engine_video_state.hpp
  └─ #include "video_stats_bridge.hpp"
        └─ class VideoStatsBridge {
             std::unique_ptr<video_stats::IVideoStatsSink> rx_;   ← 类型只在宏下存在
             std::unique_ptr<video_stats::IVideoStatsSink> tx_;
           }
```

`video_stats::IVideoStatsSink` 这个类型**只在 `NIMRTC_HAS_VIDEO_STATS` 定义时才存在**：

```cpp
// src/engine/src/video_stats_bridge.hpp
#ifdef NIMRTC_HAS_VIDEO_STATS
#include <nimrtc/video_stats/video_stats.hpp>
#endif
```

### 两个编译单元的布局不一样

| 目标 | `NIMRTC_HAS_VIDEO_STATS` | `VideoState` 的布局 |
|---|---|---|
| `nimrtc_engine`（`src/engine/CMakeLists.txt:425`） | `=1`，**PRIVATE** | **A** |
| `test_engine_transport_manager`（`tests/CMakeLists.txt`） | **未定义** | **B** |

`VideoState` 里含 `VideoStatsBridge video_stats` 成员。
宏开 → 成员是 2 个 `unique_ptr`（16 字节）；宏关 → 成员是 2 个空指针占位。

**两个 TU 都 include `transport_manager.hpp`，但它们看到的 `VideoState` 大小不同**
→ **ODR 违规**（One Definition Rule）。

### 崩溃的形态

测试 TU 构造一个 `VideoState`，按**布局 B** 偏移填字段；
库 TU 按**布局 A** 偏移读字段 → 偏移错位 → 读到垃圾：

```
[dbg-tm] F1 controller=0x... streams=18446743772582688735 sizeof=...
```

`18446743772582688735` = `0xFFFFFFFFFFFFFF3F` —— 一个 8 字节指针的垃圾值被读成了 `size_t`。
随后 `for (auto& stream : video_state.video_streams.streams)` 迭代一个垃圾大小的 vector → 崩溃。

**症状伪装**：崩在 `feed_video_measured_bitrate` 里，看起来像「搬移写错了」；
实际上搬移是对的，**错的是把一个布局不稳定的类型引进了协作类的契约面**。

### 责任在规格，不在实现

agent 的实现完全按规格走。规格说「`TransportManager` 需要 `VideoState`」，
规格还说「`engine_video_state.hpp` 在只读参考里」——
**规格没提这个头受条件编译影响**，于是没人能预见到跨 TU 的布局不一致。

规格初稿的缺陷是：把「这个类型在一个 TU 里能用」当成了「这个类型在任何 TU 里都能用」。

## 决策

### 决策一：宏的定义必须**传染**给消费者（`PRIVATE` → `PUBLIC`）

`src/engine/CMakeLists.txt`：

```cmake
- target_compile_definitions(nimrtc_engine PRIVATE NIMRTC_HAS_VIDEO_STATS=1)
+ target_compile_definitions(nimrtc_engine PUBLIC NIMRTC_HAS_VIDEO_STATS=1)
```

**为什么是 `PUBLIC` 而不是「给每个测试目标补一行」**：

给测试目标补 `NIMRTC_HAS_VIDEO_STATS=1` 也能让布局一致，但那是**逐个补**——
下一个新测试目标忘了补，同样的崩溃再来一次，且**症状指向完全错误的地方**。
`PUBLIC` 是**一次性**把契约说清楚：**凡是用 `nimrtc_engine` 的 TU，
看到的头布局都一样**。

这与 ADR-025 的精神一致：引擎对外暴露的契约面，其定义条件必须是**声明过**的，
而不是「碰巧在某个目标里开着」。

### 决策二：`TransportManager` 不收整个 `VideoState&`，收窄接口

即使有了决策一，**协作类的契约面仍不该依赖一个受条件编译影响的聚合体**。
理由是决策一只能保证「当前这些宏」的一致性；下一个宏、下一个条件编译的成员进来，
同样的坑会重演。

所以 `TransportManager` 的方法签名改成收**它真正需要的东西**：

```cpp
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

**关键**：`detail::VideoStreamSet`（`src/engine/src/video_stream_set.hpp`）与
`detail::RateWindow`（`src/engine/src/engine_rate_window.hpp`）
**都没有条件编译** —— 已逐个核查（`video_stream_set.hpp` 5 个 `nimrtc/` include、
0 处条件编译；`engine_rate_window.hpp` 0 个 include、0 处条件编译）。
所以收窄后的接口**在两个 TU 里布局必然一致**。

`detail::XrState`（`src/engine/src/engine_xr_state.hpp`）同样无条件编译。

**代价**：签名更长（`feed_video_measured_bitrate` 收 4 个参数而不是 2 个）。
**收益**：协作类的契约面不再牵连任何条件编译的类型。

### 决策三：`transport_manager.hpp` **不** include `engine_video_state.hpp`

它只需要 `video_stream_set.hpp` / `engine_xr_state.hpp` / `engine_rate_window.hpp`
这三个**无条件编译**的头。

`engine_video_state.hpp` 仍然被 `engine_impl.hpp` include（那是引擎自己的事），
但**协作类的契约面不再看见它**。

### 决策四：两个决策**都做**，不是二选一

- 只有决策一：治不了下一个条件编译的头进来。症状会复发，且每次都指向错的方向。
- 只有决策二：当前这三个函数能过，但 `transport_manager.hpp` 仍然 include
  `engine_video_state.hpp`（决策三要撤掉它），一旦撤掉，
  `engine_impl.hpp` 里的 `transport_manager{...}` 构造与
  `impl_->video_state.video_streams` 的引用就落在**不同 TU 的不同布局**上 ——
  决策二本身已经避免了这个（收窄接口不跨 TU 传 `VideoState`），
  但决策一仍是**必要的**：别的头（比如 `engine.hpp`）也可能有条件编译，
  `PUBLIC` 传染是**兜底**。

## 被否决的方案

1. **只给测试目标补 `NIMRTC_HAS_VIDEO_STATS=1`**：
   逐个补 = 下一个新目标忘了补就复发。症状指向错方向，排查成本高。
2. **给 `VideoState` 加 `static_assert(sizeof(...))` 到两个 TU**：
   能让违规**当场暴露**（比崩溃早），但不能**修**它。
   作为**补充**有价值，但不是替代品。
3. **把 `VideoStatsBridge` 从 `VideoState` 里拆出去（独立状态头）**：
   治本，但要动 `engine_impl.hpp`（400 行预算）与 `engine_video_state.hpp`，
   且 `VideoStatsBridge` 是引擎的**统计**关注点，与 `TransportManager` 无关 ——
   拆它是因为**别的**原因，不是为了修这个 bug。本 ADR 不顺手做。
4. **让 `TransportManager` 收 `Impl&`**：
   那正是 A4b1 已经排除掉的耦合（`Impl` 含全部状态）。
   为了两个字段把 `Impl` 引进契约面，是用更大的耦合换更小的签名。

## 影响面

| 文件 | 改动 |
|---|---|
| `src/engine/CMakeLists.txt` | `NIMRTC_HAS_VIDEO_STATS` 由 `PRIVATE` 改 `PUBLIC` |
| `src/engine/src/transport_manager.hpp` | 3 个方法签名改窄；撤掉 `engine_video_state.hpp` 的 include；加 `video_stream_set.hpp` / `engine_rate_window.hpp` |
| `src/engine/src/engine_transport.cpp` | 转发桩按新签名传参 |
| `tests/test_engine_transport_manager.cpp` | 断言按新签名调整 |

**不涉及**：`src/engine/include/nimrtc/engine/engine.hpp`（公共头不动）、
`src/engine/src/engine_impl.hpp`（本片仍不改构造契约 —— 收窄接口是参数传入，
不需要新增注入引用）。

## 验收标准

1. `src/engine/CMakeLists.txt` 里 `NIMRTC_HAS_VIDEO_STATS=1` 是 **PUBLIC**；
2. `src/engine/src/transport_manager.hpp` **不含** `engine_video_state.hpp`；
3. `src/engine/src/transport_manager.hpp` include 的每一个头都**无条件编译**
   —— 这一点要**逐个核**（包括传递依赖），不能只看直接 include；
4. `TransportManager` 的 3 个方法**不再收** `detail::VideoState&`；
5. `test_engine_transport_manager` 全绿，且**不再**出现
   `streams=18446743772582688735` 这类垃圾值；
6. `tools/check_engine_layering.py` 通过（收窄后 include 变少，不会更差）；
7. 公共头 `src/engine/include/nimrtc/engine/engine.hpp` 的 diff **为空**。

## 修订（A3 之后，2026-11-30）

**本 ADR 的决策一、决策二、决策三、决策四全部仍然成立** —— 它们治的是
「条件编译宏的布局传染」，那个病灶与 XR / TMMBR 状态归谁管无关。

但**决策二里那段示例签名**已被 A3（`v1-rtcp-processor-collaborator`，
PR #201，2026-11-30）取代，因为 `detail::XrState` **这个类型本身不存在了**：

| 决策二原文 | A3 之后 |
|---|---|
| `detail::XrState& xr`（`update_pacing_rates`） | `std::uint32_t peer_tmmbr_limit_bps` |
| `detail::XrState& xr`（`compute_video_stream_shares`） | `std::uint32_t peer_tmmbr_limit_bps` |

**原因**：A3 把 XR / TMMBR 状态整体搬进了 RTCP 平面协作者 `RtcpProcessor`，
并删除了 `src/engine/src/engine_xr_state.hpp`。实测节奏逻辑**只需要**
`XrState` 里的**一个**字段（`peer_tmmbr_limit_bps`），所以这个接缝
**收窄成了一个纯标量** —— 这与本 ADR 决策二的**方向一致**（契约面只收它
真正需要的东西，不牵连跨 TU 的状态对象），只是比初稿更窄。

**决策三也相应收窄**：`transport_manager.hpp` 不再需要 `engine_xr_state.hpp`，
只需 `video_stream_set.hpp` / `engine_rate_window.hpp` 两个无条件编译的头。

**为什么不把 `XrState` 恢复成一个独立 owner**：那会把同一个协议的 XR / TMMBR
状态劈成两个 owner —— 正是 A3 要消除的缺陷；而 A3 的验收套件
（`tests/acceptance/v1-rtcp-processor-collaborator`，**在 CI 里跑**）判据 6
断言 `src/engine/src/engine_xr_state.hpp` **不存在**。

详见 `specs/slices/v1-transport-manager-pacing.md` §实施发现。

## 遗留

**A4b4 worktree 里留着调试代码**（`[dbg-tm]` / `[dbg]` 标记的 `fprintf`，
`transport_manager.cpp` 9 行 + 测试文件 5 处）——
重跑前必须清掉。调试代码进了版本库就是**噪声**，而且每次跑都往 stderr 喷。
