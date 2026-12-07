# Slice: v1-transport-manager-collaborator

> **本片已被拆分为两片，本文件是后半片（A4b / wireup）。**
> 前半片 `v1-transport-manager-scaffold`（A4a）已建好 `transport_manager.hpp/.cpp` 骨架
> 与纪律、可编译可测；**本片在此骨架上搬实现、接引擎、加守则**。
> 拆片原因：原单片要「建类 + 搬 2587 行 + 接 `open()` + 改守则 + 写回归」一次做完，
> 读集远大于写集，实测三次重跑都卡在「通读引擎」阶段、40 分钟未落一行代码。

## Summary

**把 ICE / DTLS / SRTP / 传输调度 的编排搬进已存在的 `TransportManager`（A4a 建好的骨架），
让 `engine_transport.cpp` 不再是一锅 2587 行的"传输全部"。**

v1.4 补充项 A4（`docs/plan/v1.4-plan.md` §11.4.1；`docs/plan/post-v1.4-gap-inventory.md`
§5.2.4）。架构整改计划 §4.3（D1 — engine split）与 ADR-025 Decision 4 的目标形态：
`engine_impl.hpp` < 400 行，状态与行为按关注点分入具名协作者。`RtpPacketizer`（§5.1）
与 `RtcpProcessor`（A3）已落地；`VideoPipeline`（A1）/ `AudioPipeline`（A2）/
`TransportManager`（A4a + 本片）是剩余三个。

**前置**：`v1-transport-manager-scaffold` 已交付 `src/engine/src/transport_manager.hpp`
（类声明 + 方法签名 + 纪律）与 `.cpp`（空实现）。本片**不重写 header 契约面**，
只在其上填实现；若搬实现发现签名需调整，在 §实施发现记录。

### 现状核实（写规格时的树状态，2026-11-27，`version/v5` @ `54263683`）

`src/engine/src/engine_transport.cpp` 共 **2587 行**，含 24 个 `NimRTCEngine::`
成员定义：

| 区段 | 成员 | 行数 |
|---|---|---|
| BWE / 调度 | `init_bwe_scheduler` / `feed_bwe_from_net_feedback` / `shutdown_bwe_scheduler` | 14–273 |
| 传输策略 / 会话 | `init_transport_strategy` / `init_transport_session` / `init_datachannel_registry` | 274–941 |
| DTLS | `init_dtls_handshake` | 942–1044 |
| **tick（引擎主循环）** | `tick` | 1045–1458 |
| 节奏 / 码率分配 | `update_pacing_rates` / `feed_video_measured_bitrate` / `compute_video_stream_shares` | 1459–1777 |
| ICE 恢复 | `poll_ice_flap_for_rehandshake` / `poll_ice_recovery` / `execute_ice_recovery_restart` / `fire_ice_recovery_report` / `report_ice_recovery_terminal` / `ice_recovery_active` | 1778–2025 |
| 通话状态 | `poll_call_state` / `fail_call_state` / `fire_call_state` | 2026–2095 |
| ICE 发送闸 | `update_ice_send_gate` | 2096–2173 |
| 入站 | `on_transport_recv` / `dispatch_media_inbound` / `feed_media_inbound` | 2174–2347 |
| DTLS 排空 / SRTP | `drain_dtls` / `maybe_install_srtp_keys` / `feed_srtp_inbound` | 2348–2587 |

`engine_impl.hpp` 现 **400 行**（`tools/check_engine_layering.py` 的
`STATE_HEADER_MAX_LINES = 400`），**余量为零**（A3 合入后恰好顶满）。
`detail::SessionState session_state`（`engine_session_state.hpp`）已经把
**会话模型 / DTLS 角色 / ICE flap / DataChannel / 传输策略 id** 的状态挪了出去；
但 **`TransportSession` 栈本身仍在 `Impl`**（`engine_session_state.hpp` 头注释明说：
"the transport *stack* itself ... stays in `Impl`: it is the engine's own
composition, not a peer-negotiated state."）。

### 为什么是缺口而不是重构洁癖

`engine_transport.cpp` 是 `src/engine/src/` 下**最大的单文件之一**（2587 行）。
读"如何协商 ICE"的人要穿过 BWE、datachannel、tick、pacing、call-state；
改 DTLS 的人要在一个同时管着 SRTP、节奏、ICE 恢复的文件里定位。
A3 已证明这种"关注点混在一处"值得拆，且拆完行为不变、可回归。

## 目标

**`TransportManager` 成为引擎内 ICE / DTLS / SRTP / 传输调度编排的唯一具名归属；
`NimRTCEngine::tick()` 仍是引擎主循环，只把各步骤委托给它。**

照 A3 的戒律式划分：**处理器编排，引擎动作 / 回调**。

1. **填充 A4a 已建的 `src/engine/src/transport_manager.cpp`**（与必要时微调 `.hpp`）：
   - 承载：BWE 调度器生命周期与反馈喂入、传输策略解析与 `TransportSession`
     持有、DTLS 握手驱动、SRTP 密钥安装、ICE 发送闸、ICE 恢复状态机、
     节奏与码率分配、入站 demux 的分发骨架。
   - header 纪律（A4a 已钉住，本片**不得破坏**）：不含具体后端类型、
     不 include `engine_impl.hpp`、不命名 `Impl`、不出现 `impl_->`。
2. `NimRTCEngine::tick()` **保留在 `engine_transport.cpp`**（它是引擎总调度，
   触达媒体平面与回调），但每一步缩减为「调 `impl_->transport_manager.xxx()`」。
   `tick()` 的函数体行数应显著下降（见判据）。
3. `engine_transport.cpp` 的其余成员：函数体缩减为转发桩，或整体迁入
   `transport_manager.cpp`（二选一，按最小 diff 决定，并在 §实施发现记录）。
4. **`engine_impl.hpp` 行数预算**：A3 已把它顶到 400。本片新增
   `TransportManager transport_manager;`（一行）+ 一个 include（一行），
   **必须先把行数腾出来**。做法（任选，§实施发现记录实际选择）：
   - 把仍在 `Impl` 的 `TransportSession` 栈成员连同其 include 迁入
     `engine_session_state.hpp` 的 `detail::SessionState`（该头注释本来就把它
     列为"engine's own composition"，迁入属自然归属）；
   - 或删去 `engine_impl.hpp` 中因 `session_state` / `transport_manager` 而
     重复的 include。
   无论哪种，判据要求 `engine_impl.hpp` **≤ 400 行**。

### 与其它片的边界（本片**不做**）

- **不做** `VideoPipeline`（A1）/ `AudioPipeline`（A2）—— 它们改只读 `src/engine/src/engine_media.cpp`。
- **不做** RTCP 行为 —— 已由 A3（`RtcpProcessor`）收口；本片只碰 RTCP 在
  `engine_transport.cpp` 里的**收发调用点**（如有），不搬 RTCP 逻辑。
- **不做** 任何传输行为变更 —— 本片是**纯搬移 + 收口**。ICE / DTLS / SRTP / BWE
  / pacing / call-state 的所有 wire 行为、时序、计数语义**保持不变**。
  「搬移后行为等价」是本片唯一的正确性判据。
- **不做** 公共头只读 `src/engine/include/nimrtc/engine/engine.hpp` 的任何改动 —— 若发现必须改，**停下来**写 ADR。
- **不做** 引入新依赖 —— 照 `RtpPacketizer` / `RtcpProcessor` 的先例。

## 范围

- `src/engine/src/transport_manager.hpp`（新增）
- `src/engine/src/transport_manager.cpp`（新增）
- `src/engine/src/engine_transport.cpp`
- `src/engine/src/engine_impl.hpp`
- `src/engine/src/engine_session_state.hpp`（仅在需要腾 `engine_impl.hpp` 行数时）
- `src/engine/CMakeLists.txt`
- `tools/check_engine_layering.py`
- `tests/test_engine_transport_manager.cpp`（新增）
- `tests/CMakeLists.txt`
- `tests/acceptance/v1-transport-manager-collaborator/acceptance.test.cjs`（新增）
- `CHANGELOG.md`
- `specs/slices/v1-transport-manager-collaborator.md`

写集边界：

- `tests/CMakeLists.txt` —— 只允许**追加**一个 `add_executable(test_engine_transport_manager ...)`
  注册块，不得触碰其它已有 target。
- `tools/check_engine_layering.py` —— 新增 `TransportManager` 守则（见 §三）。
- `engine_session_state.hpp` —— 只在腾 `engine_impl.hpp` 空间时改，且只做**搬入**，
  不改 `SessionState` 已有字段的语义。

只读参考（本片不改）：

- 只读 `src/engine/src/rtcp_processor.hpp` —— 协作类模板（纪律、命名空间、头注释句式）。
- 只读 `src/engine/src/engine_session_state.hpp` —— 状态外置的范式（`detail::SessionState`）。
- 只读 `src/engine/src/rtp_packetizer.hpp` —— 协作类「no `rtp::` type in the header」纪律。
- 只读 `src/engine/include/nimrtc/engine/engine.hpp` —— 公共头，受 `NIMRTC_API_STABLE` 冻结。
- 只读 `docs/plan/v1.4-plan.md` §11.4.1 / §11.4.4 —— 规划出处与并行规则。
- 只读 `docs/plan/post-v1.4-gap-inventory.md` §5.2.4 —— 规划出处。
- 只读 `tools/check_engine_layering.py` —— 现有守则（本片只新增，不改已有规则）。
- 只读 `scripts/api_freeze_scan.js` / `scripts/check_api_manifest.py` —— 公共面门禁。

> 若实施中发现必须改公共头（详见 `src/engine/include/nimrtc/engine/engine.hpp`），**停下来**写 ADR。

## 设计

### 一、遵守 A4a 已定的 header 契约（**不重写**）

`src/engine/src/transport_manager.hpp` 由 A4a 建立，其纪律已由其验收锁定：
不含具体后端类型、不 include `engine_impl.hpp`、不命名 `NimRTCEngine::Impl`、不出现 `impl_->`。
本片**保持这四条**；只允许为搬实现而在 `.cpp` 里增补私有成员 / helper，
若确需改 header 签名，改完仍须满足上面四条 + A4a 的单测仍绿，并在 §实施发现记录差异。

### 一·补、与 `Impl` / `SessionState` 的关系（**实施照此定，不要再纠结**）

这是本片唯一的架构决策点，规格在此钉死，避免在 `TransportManager` 是否该知道
`Impl` / `impl_->` 上反复推敲（owner 2026-11-27 裁决）：

1. **`transport_manager.hpp` 绝不 include `engine_impl.hpp`，绝不命名 `NimRTCEngine::Impl`，
   绝不在头里出现 `impl_->`。** 与只读 `src/engine/src/rtcp_processor.hpp`（A3）同一纪律。这是硬约束：
   `engine_impl.hpp` 会 include `transport_manager.hpp`，反向 include 即构成循环。

2. **`TransportManager` 是普通 free-standing 类，不持有 `Impl&`。** 它**持有自己的
   传输行为状态**（BWE 调度器指针、pacing 状态、ICE 恢复计时器等，
   即原 `engine_transport.cpp` 里那些散落成员），照 `RtcpProcessor::RxState` 的范式。

3. **需要跨协作类共享、且原本就在 `detail::SessionState` 里的状态（会话模型、
   DTLS 角色、ICE flap / 恢复的判定标志、`CallStateMachine` 等），
   由 `TransportManager` 通过方法参数 `detail::SessionState&` 接收**，
   即只读 `src/engine/src/engine_session_state.hpp` 里的结构体**作为引用传入** `TransportManager` 的
   每个需要它的方法：
   ```cpp
   // engine_transport.cpp 里的转发桩
   void NimRTCEngine::update_ice_send_gate() noexcept {
       impl_->transport_manager.update_ice_send_gate(impl_->session_state);
   }
   ```
   `TransportManager` 的 header 只 `#include "engine_session_state.hpp"`
   （拿 `detail::SessionState` 的**类型**），不把它存成成员、更不碰 `Impl`。
   —— 一句话：**行为进 `TransportManager`，跨片状态以 `SessionState&` 透传。**
   这样 A1 / A2（后续片）也能用同一套 `SessionState`，不各自重造。

4. **`TransportSession` 栈（原 `Impl::session`）** 是本片要腾行数的对象：
   把它移进 `detail::SessionState`（`engine_session_state.hpp` 的头注释本就把它
   归为「engine's own composition」），或移进 `TransportManager` 的内部状态。
   二选一，§实施发现记录选择。

> 若实施中发现上述三条仍无法同时满足判据（例如某成员被媒体平面与传输平面
> 双向读写，无法单向透传），**不要自创第四种耦合方式** —— 在 §实施发现里
> 记录该成员、停下等 owner 裁决；不得为了跑通而让 `transport_manager.hpp`
> 反向 include `engine_impl.hpp`。

### 一·补二、实施顺序（**强制，按步走，不许先通读全树再动笔**）

本片体量决定了「先读全 → 再写」必然超预算（原单片三次重跑都因此卡死）。
**按下列顺序，每步读完所读即写、写完即 commit：**

1. **第一步（搬 BWE / 调度一段）**：只读 `src/engine/src/engine_transport.cpp` 的
   BWE 区段（约 14–273 行），搬进 `transport_manager.cpp`，`engine_transport.cpp`
   对应成员改转发桩。**编译 + commit。** 不要先读别的区段。
2. **第二步（传输策略 / 会话）**：读 274–941，搬完编译 + commit。
3. **第三步（DTLS + SRTP + ICE 闸/恢复 + 通话状态 + 入站）**：按区段逐块搬，
   每块编译 + commit。
4. **第四步（接入引擎）**：读 `src/engine/src/engine.cpp` 的 `open()` 序列 +
   `engine_impl.hpp` 成员区，加 `TransportManager transport_manager;` + include，
   必要时腾行数。编译 + commit。
5. **第五步（守则）**：读 `tools/check_engine_layering.py`，加 `TransportManager` 守则 +
   公共头前向声明窄豁免。守则通过 + commit。
6. **第六步（测试与收尾）**：`tick()` 瘦身、回归测试、`CHANGELOG.md`、§实施发现。
   全绿 + commit。

**硬性要求**：每步结束时 slice 分支上有一次 commit。若某一步读完发现与前面设计冲突，
在 §实施发现记录并继续按**已定的三条纪律**（不碰 `Impl`、状态以 `SessionState&` 透传、
头文件不 include `engine_impl.hpp`）处理 —— **不得回头重读前一步的整棵树**。

### 二、`tick()` 的形态

`tick()` 留在 `engine_transport.cpp`，体变为：

```cpp
int NimRTCEngine::tick() noexcept {
    if (!is_open()) return 0;
    impl_->transport_manager.update_send_gate();
    impl_->transport_manager.poll_web_transport();   // 若 WebTransport 归它
    impl_->transport_manager.evaluate_net_feedback();
    impl_->transport_manager.feed_bwe();
    impl_->transport_manager.push_bwe_to_scheduler();
    // ... 媒体平面仍由引擎驱动
}
```

**具体拆几个方法、边界在哪，由实施决定并在 §实施发现记录**；判据只要求
`tick()` 体行数显著低于起点、且 `engine_transport.cpp` 中**不再有具体的 ICE/DTLS/SRTP
后端类型名**（守则判定）。

### 三、守则（`tools/check_engine_layering.py` 新增）

在 RTCP 守则之后加一条 `TransportManager` 守则：

> `ice::IceTransport`、`DtlsSessionWolfSSL`、`DtlsSession`、`SrtpContext` 等具体传输
> 后端类型，只允许在 `src/engine/src/transport_manager.cpp` 里被命名；
> `engine_transport.cpp` 只允许通过对 `plugins::` 接口的调用与 `TransportManager`
> 的委托来使用它们。

前提：搬移后 `engine_transport.cpp` 不再直接点名这些具体类型。若守则报残留，
说明搬移不完整。

## 验收标准

### 一、协作类存在且纪律正确

0. **前置（A4a 已交付）**：`src/engine/src/transport_manager.hpp` / `.cpp` 来自
   `v1-transport-manager-scaffold`；本片在其上填充实现。
1. `src/engine/src/transport_manager.hpp` **仍不含**具体后端类型名
   （`ice::IceTransport` / `DtlsSessionWolfSSL` / libsrtp 类型），且仍不含
   `engine_impl.hpp` / `NimRTCEngine::Impl` / `impl_->`。
2. `src/engine/src/transport_manager.cpp` 是**唯一**命名上述具体传输后端
   类型的文件（`engine_transport.cpp` 中不再有）。
3. `transport_manager.hpp` 顶部注释包含「no concrete backend type」声明。

### 二、行为不变（回归）

4. 现有传输相关单测全绿：`ctest -R 'Transport|transport|Ice|ice|Dtls|dtls|Srtp|srtp'`。
5. **新增** `tests/test_engine_transport_manager.cpp`，至少覆盖：
   - ICE 发送闸在不发数据时的开 / 关判定（喂入 simulated consent 状态）；
   - pacing 速率在给定 BWE 估计下的分摊计算（金值表或边界断言）；
   - `TransportManager` 的生命周期方法不崩（构造 / 析构顺序）。
   该测试在 `tests/CMakeLists.txt` 注册为可构建 target（照 `test_engine_rtcp_processor`
   块写法，链接 `nimrtc::core + nimrtc::plugins + GTest::gtest_main` 等必要 target）。

### 三、守则与预算

6. `tools/check_engine_layering.py` 新增 `TransportManager` 守则，且在本次 tree 上**通过**。
7. `engine_impl.hpp` 行数 **≤ 400**。
8. `engine_transport.cpp` 行数**显著下降**（起点 2587 行），且 `tick()` 函数体
   行数显著低于起点（具体阈值由实施在 §实施发现用实测值记录，判据以
   "transport 编排已委托、文件不再是传输全部"为准）。

### 四、公共头未动

9. 公共头 `src/engine/include/nimrtc/engine/engine.hpp` 的 diff **为空**。
10. `scripts/api_freeze_scan.js` / `scripts/check_api_manifest.py` 通过（不改公共头即应自动通过）。

### 五、文档

11. `CHANGELOG.md` 有对应条目：「ICE / DTLS / SRTP 编排收进 `TransportManager` 协作类，行为不变」。
12. `specs/slices/v1-transport-manager-collaborator.md` 在实施结束时补「实施发现」。

## 归属

**`version/v5`**（v5 定位在 2026-11-27 由 owner 扩为「引擎协作类拆分 + 国密 SRTP」）。

**前置**：`v1-rtcp-processor-collaborator`（A3）已合入 `version/v5`（`54263683`），
`engine_impl.hpp` 已是 A3 之后的 400 行状态。

**并行关系**：本片写集与 A5（`v1-gm-srtp-suite`，写集仅只读 `src/modules/srtp/include/nimrtc/srtp/srtp.hpp`）**完全不相交**，
二者可并行（详见 `docs/plan/v1.4-plan.md` §11.4.4）。与 A1（VideoPipeline）/ A2（AudioPipeline）
**不相交**（它们改只读 `src/engine/src/engine_media.cpp`），理论上也可并行——但 A1/A2 同样要回收
`engine_impl.hpp` 行数，三片同时改 `engine_impl.hpp` 会撞车。**若 A1/A2 与 A4
同时在跑，`engine_impl.hpp` 的写必须串行**（由门禁的写集冲突检测兜底降级）。

**依赖**：本片以 `v1-transport-manager-scaffold`（A4a）为基。A4a 已把「建类 + 纪律 +
空实现 + 单测」做完，本片只剩「搬 2587 行实现 + 接引擎 + 守则 + 回归」。
搬实现仍按 §一·补二 的六步逐段走、每段编译 + commit，避免再次「先读全后写」超预算。
若某段搬移受阻（例如某成员被媒体平面双向读写、无法单向透传），按 §一·补 的处理
（记录 + 停下问 owner），**不得反向 include `engine_impl.hpp`**。

## 实施发现

> **本片已被拆分，从未按本规格交付。** 本节按 tree 的实际形态记录它最终
> 变成了什么，以及本规格里哪些判断被后续规格推翻。

### 一、本片的归宿

本规格（`v1-transport-manager-collaborator`）在 `af0014ec` 被拆成
**A4a 骨架片**（`v1-transport-manager-scaffold`）与 **A4b 接线片**；
`4223ee2c` 又把 A4b 再拆成 6 片（`state` / `bwe` / `session` / `pacing` /
`ice` / `tick`），`cd670b44` 最后把 `state` 重做成 **facade 片**
（`v1-transport-manager-facade`）。

**本规格从未被实现过**：`versions/plan-1795166129234.json` 里没有
`v1-transport-manager-collaborator` 这个 id，树下也没有对应的 acceptance
套件。`docs/plan/v1.4-plan.md` 记录了这件事：A4「原本是一件、后来变成七片」，
`v1-transport-manager-state` 那一半随本片一起被放弃。

### 二、本规格里被推翻的判断

**「搬 2587 行实现」这个前提是错的。** 规格 §现状核实 把
`engine_transport.cpp` 的 2587 行当成整体搬移对象，但实测那 2587 行里
**大部分是状态而非行为**（`engine_impl.hpp` 的 400 行 `Impl`）。
把状态搬进 `TransportManager` 的 pimpl 需要一次改 **9 个 TU**
（`engine.cpp` / `engine_control.cpp` / `engine_media.cpp` /
`engine_signaling.cpp` / `engine_dtmf.cpp` / `engine_rtcp_xr.cpp` /
`engine_timeline.cpp` / `engine_transport_stats.cpp` /
`engine_video_streams.cpp`），且其中两个属于**媒体平面**（A1/A2 的地盘）——
写集只授权了 `engine_transport.cpp`，撞上写集守卫后**没有合法的扩写集
途径**。这就是拆分的第一动因。

**「状态搬进协作者」被换成「注入引用」。** A4b1（facade）最终采用
**状态留在 `Impl` 不动、`TransportManager` 只做门面**的方案：5 个成员
（`dtls` / `srtp` / `session` / `security` / `feedback`）以**引用**注入，
协作者只提供窄访问器。这既满足 ADR-025 的「共享状态按引用传递」，
也让后续 6 片每片只碰 2 个文件。

### 三、最终落到 tree 上的形态

| 项 | 起点（`54263683`，本规格写规格时） | 终点（当前 tree） |
|---|---|---|
| `engine_transport.cpp` | 2587 行 | **1134 行** |
| `transport_manager.cpp` | 44 行（A4a 骨架） | **2086 行** |
| `engine_impl.hpp` | 400 行（余量为零） | **389 行** |
| `tick()` 体行数 | 406 行 | **284 行** |
| `TransportManager` 命名具体后端类型 | — | **唯一**（`transport_manager.cpp`） |

`tick()` 的瘦身在 A4b6（`v1-transport-manager-tick`）交付，细节见该片的
§实施发现。

### 四、守则的落地

规格 §三 计划的「`TransportManager` 守则」最终落在
`tools/check_engine_layering.py` 的 `TRANSPORT_CONCENTRATED_SYMBOLS` 上，
语义与本规格写的一致：具体传输后端类型（`ice::IceTransport` /
`DtlsSessionWolfSSL` / `DtlsSession` / `SrtpContext`）只允许在
`transport_manager.cpp` 里被命名。守则本身是 A4b6 引入的，不是本片。

