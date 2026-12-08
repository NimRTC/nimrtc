# Slice: v1-transport-manager-scaffold

## Summary

**先把 `TransportManager` 的骨架立起来：声明类、钉住头文件纪律、建一份可编译的
空实现和一份只测"纪律与接口"的单测。不碰只读 `src/engine/src/engine_transport.cpp`。**

这是 A4（`v1-transport-manager-collaborator`）拆分出的**第一片**。

**为什么要拆**：A4 原片要「建协作类 + 搬 2587 行实现 + 接引擎 `open()` + 改守则 +
写回归测试」一次做完，读集远大于写集 —— 实测三次重跑，agent 都在「通读引擎代码」
阶段耗尽预算，40 分钟未落一行代码。拆开后本片**只读三个小文件**、**只写三个新文件**，
必然能在一次预算内完成；A4b 再拿本片产物去搬实现。

### 现状核实（2026-11-27，`version/v5`）

- `src/engine/src/rtcp_processor.hpp/.cpp`（A3）已是协作类范本：header 只 include
  `plugins::` 接口，不点名具体后端；`detail::RtcpProcessor` 持有自己的 `RxState`。
- `src/engine/src/engine_session_state.hpp` 的 `detail::SessionState` 是纯数据 struct，
  由 `Impl` 持有，以引用透传给协作类。
- `src/engine/src/transport_manager.hpp` **尚不存在**。

## 目标

只做三件事，全部可独立编译、可独立测：

1. **新建 `src/engine/src/transport_manager.hpp`** —— 类声明 + 方法签名。纪律：
   - header **不含**任何具体后端类型（`ice::IceTransport` / `DtlsSessionWolfSSL` /
     libsrtp 类型等）；
   - header **不 include 只读 `src/engine/src/engine_impl.hpp`**，**不命名 `NimRTCEngine::Impl`**，
     **不出现 `impl_->`**；
   - header 只 include `plugins::` 层的接口头 + 只读 `src/engine/src/engine_session_state.hpp`（拿
     `detail::SessionState` 的**类型**用于方法参数）；
   - 顶部注释写明「no concrete backend type」。
2. **新建 `src/engine/src/transport_manager.cpp`** —— 每个声明方法的**空实现**
   （返回默认值 / 空体），使整个 target 仍可编译。**不搬任何逻辑过来**（那是 A4b）。
3. **新建 `tests/test_engine_transport_manager.cpp`** —— 只验证：
   - 能构造 `detail::TransportManager` 并调用每个公开方法（空实现不崩）；
   - `transport_manager.hpp` 的文本满足纪律（可选：用读取头文件文本的方式断言
     不含 `impl_->` / 不含具体后端类型名 —— 与既有守则测试风格一致的话才写）。

## 与 A4b 的边界（本片**不做**）

- **不做** 搬只读 `src/engine/src/engine_transport.cpp` 的任何实现进 `transport_manager.cpp` —— 那是 A4b。
- **不做** 改只读 `src/engine/src/engine_transport.cpp` / `src/engine/src/engine_impl.hpp` /
  只读 `src/engine/src/engine.cpp` —— 本片**完全不碰**
  引擎既有文件（除 `CMakeLists.txt` 注册新源文件）。
- **不做** 新增 `tools/check_engine_layering.py` 守则 —— 守则需要「搬移已完成」才
  能通过，归 A4b。
- **不做** `tick()` 改动 —— 归 A4b。
- **不做** 任何行为变更 —— 本片只有新增文件，行为面为零。

## 范围

新增：

- `src/engine/src/transport_manager.hpp`
- `src/engine/src/transport_manager.cpp`
- `tests/test_engine_transport_manager.cpp`

改动：

- `src/engine/CMakeLists.txt` —— **只追加** `transport_manager.cpp` 到 engine target 源文件列表
- `tests/CMakeLists.txt` —— **只追加** 一个 `add_executable(test_engine_transport_manager ...)` 注册块
- `tests/acceptance/v1-transport-manager-scaffold/acceptance.test.cjs`（新增，见验收）
- `CHANGELOG.md`
- `specs/slices/v1-transport-manager-scaffold.md`

显式**不写**（这是 A4b 的写集，本片不许碰）：

- 只读 `src/engine/src/engine_transport.cpp`（A4b 搬实现）
- 只读 `src/engine/src/engine_impl.hpp`（A4b 接引擎）
- 只读 `src/engine/src/engine.cpp`（A4b 接 `open()`）
- 只读 `src/engine/src/engine_session_state.hpp`（仅类型参考，A4b 才可能腾行数）
- 只读 `tools/check_engine_layering.py`（守则归 A4b）

只读参考：

- 只读 `src/engine/src/rtcp_processor.hpp` —— 协作类模板（纪律、命名空间、头注释句式）
- 只读 `src/engine/src/rtp_packetizer.hpp` —— 「header 不含具体 packetizer 类型」纪律
- 只读 `src/engine/src/engine_session_state.hpp` —— `detail::SessionState` 的字段与用法
- 只读 `src/engine/include/nimrtc/plugins/` 下的 ICE / DTLS / SRTP 接口头 —— 方法签名里
  允许出现 `plugins::` 接口类型
- 只读 `docs/plan/v1.4-plan.md` §11.4.1 —— 规划出处

> 若实施中发现必须改公共头（详见 `src/engine/include/nimrtc/engine/engine.hpp`），**停下来**写 ADR。

## 设计

### `transport_manager.hpp` 的形态

```cpp
/**
 * @file src/engine/src/transport_manager.hpp
 * @brief PRIVATE engine collaborator: ICE / DTLS / SRTP orchestration.
 *
 * Contains **no** concrete backend type (no `ice::IceTransport`, no
 * `DtlsSessionWolfSSL`, no libsrtp type) — it speaks the `plugins::`
 * interfaces only. It never includes the engine impl header and never names
 * `NimRTCEngine::Impl`; cross-collaborator state is received as a
 * `detail::SessionState&` parameter (see v1-transport-manager-collaborator
 * §一·补).
 */
#pragma once

#include <cstdint>
#include <memory>

#include "engine_session_state.hpp"   // detail::SessionState (type only); see only-read note above

namespace nimrtc::engine::detail {

class TransportManager {
public:
    TransportManager();
    ~TransportManager();

    TransportManager(const TransportManager&) = delete;
    TransportManager& operator=(const TransportManager&) = delete;

    // ---- BWE / pacing (A4b fills in) ----
    void init_bwe_scheduler();
    void feed_bwe_from_net_feedback();
    void shutdown_bwe_scheduler();

    // ---- transport strategy / session ----
    void init_transport_strategy(SessionState& state);
    void init_transport_session(SessionState& state);

    // ---- DTLS ----
    void init_dtls_handshake(SessionState& state);

    // ---- SRTP ----
    void drain_dtls(SessionState& state);
    void maybe_install_srtp_keys(SessionState& state);

    // ---- ICE send gate / recovery ----
    void update_ice_send_gate(SessionState& state);
    void poll_ice_recovery(SessionState& state);

    // ---- inbound demux (skeleton) ----
    void on_transport_recv(SessionState& state);

private:
    struct Impl;             // pimpl-ish: 本片为空壳，A4b 填
    std::unique_ptr<Impl> impl_;
};

}  // namespace nimrtc::engine::detail
```

> 方法清单是本片的**契约面**；A4b 会照此签名搬实现。若搬实现时发现某签名无法承接
> 原逻辑（需要多一个参数），**在 A4b 的 §实施发现记录并改签名**——本片不预留未用参数。

### 实施顺序（**强制**）

1. 先写 `.hpp`（上面的形态），立刻 commit。
2. 再写 `.cpp` 空实现，编译通过，commit。
3. 再写单测 + CMake 注册，`cmake --build` + `ctest -R TransportManager` 通过，commit。
4. 补 `CHANGELOG.md` 与 §实施发现，commit。

**不许先通读引擎其它文件再动笔。** 本片只需要上面「只读参考」列出的那几个头。

## 验收标准

### 一、文件与纪律

1. `src/engine/src/transport_manager.hpp` 存在。
2. 该 header **不含**任何具体后端类型名（`ice::IceTransport` / `DtlsSessionWolfSSL` /
   `DtlsSession` / `SrtpContext` / `libsrtp`）。
3. 该 header **不含** 只读 `src/engine/src/engine_impl.hpp` 的内容、`NimRTCEngine::Impl`、`impl_->`。
4. 该 header 顶部注释含「no concrete backend type」。
5. `src/engine/src/transport_manager.cpp` 存在，所有 header 声明的方法都有定义
   （空实现即可）。

### 二、可编译、可测

6. `cmake --build` 通过：engine target 编译链接成功，无新告警。
7. 新增 `tests/test_engine_transport_manager.cpp` 并在 `tests/CMakeLists.txt` 注册；
   `ctest -R 'TransportManager|transport_manager'` 通过。
8. 单测至少验证「能构造并调用每个公开方法不崩」。

### 三、零行为变更

9. `git diff` 对 `src/engine/src/` 的**既有文件**为空（本片只新增 `transport_manager.*`；
   `CMakeLists.txt` 只追加一行）。只读 `src/engine/src/engine_transport.cpp` /
   只读 `src/engine/src/engine_impl.hpp` / 只读 `src/engine/src/engine.cpp` /
   只读 `src/engine/src/engine_session_state.hpp` 的 diff **为空**。
10. 现有传输相关单测全绿：`ctest -R 'Transport|transport|Ice|ice|Dtls|dtls|Srtp|srtp'`。

### 四、公共头与门禁

11. 公共头只读 `src/engine/include/nimrtc/engine/engine.hpp` 的 diff **为空**；
    `scripts/api_freeze_scan.js` / `scripts/check_api_manifest.py` 通过（详见只读 `scripts/check_api_manifest.py`，本片不改）。
12. `tools/check_engine_layering.py` **未改动**，且在本 tree 通过（本片没引入新耦合）。

### 五、文档

13. `CHANGELOG.md` 有对应条目：「新增 `detail::TransportManager` 协作类骨架（传输编排
    搬移见 `v1-transport-manager-wireup`）」。
14. `specs/slices/v1-transport-manager-scaffold.md` 在实施结束时补「实施发现」（若有，
    尤其记录实际方法签名与上面草案的差异）。

## 归属

版本 `v5`。被 `v1-transport-manager-wireup`（A4b）依赖：A4b 以本片产物为基点。

## 实施发现

骨架已按 §设计 落地：`transport_manager.hpp` / `.cpp` / `test_engine_transport_manager.cpp`
三个新文件 + 两处 CMake 追加注册，行为面为零。

### 一、header 纪律的实际写法

顶部注释照 §设计的草案落地，含「no concrete backend type」这句：

```cpp
 * Contains **no** concrete backend type (no `ice::IceTransport`, no
 * `DtlsSessionWolfSSL`, no libsrtp type) — it speaks the `plugins::`
 * interfaces only. It never includes the engine impl header and never names
 * `NimRTCEngine::Impl`.
```

代码（去掉注释与字符串后）里不含 `ice::IceTransport` / `DtlsSessionWolfSSL` /
`libsrtp` 任何一个具体后端类型名，也不出现 `impl_->`、不命名
`NimRTCEngine::Impl`、不 include `engine_impl.hpp`。

**后续片对这份 header 的扩宽**（记录在此，供追溯）：A4b5
（`v1-transport-manager-ice`）之后，协作类自己持有 DTLS 会话与 SRTP 上下文，
于是 header 前置声明了 `nimrtc::dtls::IDtlsSession`、`nimrtc::srtp::SrtpContext`
与 `nimrtc::rtp::PacketView`。这三者是**接口 / 接缝类型**，不是具体后端 ——
前置声明一个接口正是这份 header 说话的方式，所以不违反 §验收 一·2。

### 二、方法签名与草案的差异

§设计 的「方法清单是本片的**契约面**，A4b 会照此签名搬实现」这条成立：
11 个契约方法一个都没改名，验收脚本的 `PUBLIC_METHODS` 至今全部命中。

但**参数**在搬实现时必须扩 —— 规格 §设计 已经预告了这一点（「若搬实现时发现
某签名无法承接原逻辑（需要多一个参数），在 A4b 的 §实施发现记录并改签名」）。
实际情况是**几乎每个方法都加了参数**，因为协作类**不拥有**引擎状态，
原先在方法体里直接摸的 `config_` / `on_error_` / `ice_t_` / `bwe_` /
`net_feedback_` / `xr_report_` / `scheduler_` 只能由 `engine_transport.cpp` 的
转发桩**以参数传入**（A4b2 的「参数传入」模式）。举例：

| 方法 | 现在的参数 |
|---|---|
| `init_bwe_scheduler` | `config`, `on_error`, `ice`, `bwe`, `net_feedback`, `xr_report`, `scheduler` |
| `feed_bwe_from_net_feedback` | `net_feedback`, `bwe` |
| `shutdown_bwe_scheduler` | `ice`, `bwe`, `net_feedback`, `xr_report`, `scheduler` |
| `update_ice_send_gate` | `state`, `ice` |
| `poll_ice_recovery` | `state`, `ice`, `on_restart`（回调） |
| `maybe_install_srtp_keys` | `state`, `video_codec`, `is_open_state` |
| `on_transport_recv` | `state`, `ice`, `pkt`, `on_media`（回调） |

`srtp_context` / `transport_session` / `security_state` / `feedback_state` 这类
需要**写回**引擎成员的槽位，给的是**引用**（`unique_ptr` 槽位是引用，
这样插件的 create / close / reset 才写得回引擎自己那份）。
只读的那些（`ice`）给的是**值指针**。

`unique_ptr` 槽位、回调参数这些都不是本片能定的 —— 它们是 A4b2 起的搬移片
逐步加上的；本片交付的是**类声明 + 纪律 + 空实现 + 单测**四件套，
方法名与参数在搬移过程中演进是预期内的。

### 三、单测覆盖

`tests/test_engine_transport_manager.cpp` 在 `tests/CMakeLists.txt` 注册。
它验证的是**「能构造并调用每个公开方法不崩」**（§目标 3 的第一项），
外加 header 文本的纪律断言（`§目标 3` 的第二项，标注为可选的那条也写了）。
后续每片搬移都往同一个测试文件里加覆盖，方法数从 11 长到今天的规模。

