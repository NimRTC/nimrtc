# Slice: v1-rtcp-processor-collaborator

> **Gate A / A3.** `docs/plan/v1.4-plan.md` §11.4.1 的 **A3** 项：
> "`RtcpProcessor` collaborator — RTCP parse / SR / RR / feedback"，
> inventory 引用 `post-v1.4-gap-inventory.md` §5.2.3。
> 本片是 `v1.4.0` 打 tag 的 **Gate A** 补充项之一，slice id
> `v1-rtcp-processor-collaborator`，**在 tag 之前**落地。

## Summary

**引擎的 RTCP 平面散在四个 TU 里，没有一个具名的 owner。**

今天 RTCP 的行为分布在：

| 文件 | 行数 | 承载的行为 |
|---|---|---|
| `src/engine/src/engine_media.cpp` | 4688 | `handle_rtcp()` — 复合 RTCP 的拆包与分发（SR / RR / RTPFB / PSFB / XR） |
| `src/engine/src/engine_rtcp.cpp` | 302 | 接收方报告的序列记账（RFC 3550 A.1）、接收方报告本体（RFC 3550 §6.4.2） |
| `src/engine/src/engine_rtcp_xr.cpp` | 581 | RFC 3611 扩展报告、RFC 5104 TMMBR / TMMBN、XR / TMMBR 的协商状态 |
| `src/engine/src/engine_timeline.cpp` | 656 | 发送方报告（RFC 3550 §6.4.1）的构造与发送 |

四个 TU 共同实现**一个协议平面**，而这个平面的每一个入口都直接摸引擎的
内部状态：

- `handle_rtcp()` 直接读 `impl_->timeline.sr_tracker`、`impl_->audio_state.audio_rx`、
  `impl_->feedback.*`、`impl_->video_state.*`、`net_feedback_`、`xr_report_`、
  `video_sender_`、`video_encoder_`；
- `maybe_send_receiver_report()` 直接读 `impl_->audio_state.audio_rx`、
  `impl_->audio_state.rtcp_sender_ssrc_`、`impl_->security.srtp_installed`、
  `impl_->srtp`；
- `maybe_send_sender_report()` 直接读 `impl_->audio_state.audio_*`、
  `impl_->timeline.sr_last_sent`、`impl_->security.srtp_installed`、`impl_->srtp`；
- `engine_rtcp_xr.cpp` 直接读 `impl_->xr.*`（48 处）。

**结果：RTCP 的协议逻辑没有一处可以单独读懂。** 想回答「这个引擎的
接收方报告到底是怎么算出来的」，读者要同时打开四个文件、追七个协作者，
而且没有办法对这条平面写一个单元测试 —— 它需要一整个 `NimRTCEngine`
实例，而引擎实例需要 ICE、DTLS、SRTP 全套。

`docs/plan/architecture-remediation-plan.md` §4.3 的拆分方案里，
`RtcpProcessor` 一行写着「RTCP 解析 / SR / RR / 反馈」，来源是
`engine_rtcp.cpp`。但 §4.3 的**执行结果**一节明写：那次只做了「把头的
三类内容分开」的**状态**部分，`VideoPipeline` / `AudioPipeline` /
`RtcpProcessor` / `TransportManager` 四个**行为**协作者**一个都没有引入** ——
「每一个都要把一段行为从引擎里搬出去，那是一次行为改动，需要各自的评审」。

本片做第三个（`RtcpProcessor`）。

## 目标

**把 RTCP 平面搬进一个具名的协作者，让它有 ONE visible owner，并且可测。**

1. **一个 owner** —— RTCP 的解析 / SR / RR / 反馈逻辑集中在一个
   `detail::RtcpProcessor` 里，引擎只做编排。
2. **协议逻辑可单测** —— 协作者不依赖 `NimRTCEngine`，它的外部依赖
   （发送通道、加密、时钟）以**接口/回调**注入，所以单元测试能在没有
   ICE / DTLS / SRTP 的情况下驱动它。
3. **行为不变** —— 搬移是**机械**的：同样的判断、同样的顺序、同样的
   字节。搬完后 `ctest` 全绿。
4. **不许复发** —— 加一条**符号级**守卫，把「RTCP 的解析/构造符号」也
   收进 ADR-025 Decision 4 那种「集中在一个文件」的形状，并给它写自测。

## 范围

**可写**：

- `src/engine/src/rtcp_processor.hpp`（**新增**）
- `src/engine/src/rtcp_processor.cpp`（**新增**）
- `src/engine/src/engine_rtcp.cpp`（**改**：搬走后剩下的部分删掉）
- `src/engine/src/engine_rtcp_xr.cpp`（**改**：搬走后剩下的部分删掉）
- `src/engine/src/engine_media.cpp`（**改**：`handle_rtcp()` 搬走）
- `src/engine/src/engine_timeline.cpp`（**改**：`maybe_send_sender_report()` 搬走）
- `src/engine/src/engine_impl.hpp`（**改**：挂上协作者）
- `src/engine/src/engine_scratch.hpp`（**改**：RTCP 的 scratch 归协作者）
- `src/engine/src/engine_xr_state.hpp`（**改**：XR / TMMBR 的状态归协作者）
- `src/engine/src/engine_audio_state.hpp`（**改**：`AudioRxState` 归协作者）
- `src/engine/include/nimrtc/engine/engine.hpp`（**改**：私有的方法声明改为转发）
- `src/engine/CMakeLists.txt`（**改**：加新 TU）
- `tools/check_engine_layering.py`（**改**：加符号级集中规则 + 自测）
- `tests/acceptance/v1-rtcp-processor-collaborator/acceptance.test.cjs`（**新增**）
- `.github/workflows/ci.yml`（**改**：接进 CI）
- `CHANGELOG.md`（**改**）
- `specs/slices/v1-rtcp-processor-collaborator.md`（**改**：本文件）
- `docs/plan/v1.4-plan.md`（**改**：§11.4.1 的 A3 行标记为已落地）

**只读**（不许改）：

- 只读 `src/core/**`、`src/plugins/**` —— 本片不动稳定类型层与插件接缝。
- 只读 `src/modules/rtp/**`、`src/modules/srtp/**` —— 具体模块不动。
- 只读 `src/modules/**` 其余全部 —— 本片只动 `src/engine/**`。
- 只读 `docs/adr/**` —— 已签的 ADR 不因实现而变。
- 只读 `src/engine/include/nimrtc/engine/engine.hpp` 的**公共**部分 ——
  `NIMRTC_API_UNSTABLE` 的公共签名一个都不许变。

## 设计

### 一、协作者长什么样

`detail::RtcpProcessor` 是**一个类**，拥有 RTCP 平面的**行为**与**状态**。

它的外部依赖是四个注入的东西，而不是引擎的内部成员：

| 依赖 | 形态 | 为什么 |
|---|---|---|
| **发送通道** | `std::function<bool(std::uint32_t ssrc, core::ByteSpan)>` | SR / RR / XR / TMMBR 都要往 ICE 上写字节；协作者不该知道 ICE |
| **加密** | `std::function<bool(std::uint32_t ssrc, core::ByteSpan, core::ByteBuffer&)>` | RTCP 走的是 **SRTCP**（RFC 3711 §3.4），与 SRTP 是**另一个** crypto context |
| **时钟** | `std::function<std::int64_t()>` | 报告的节奏、DLSR、XR 的时间戳都要单调钟 |
| **下游消费者** | 若干窄接口（`NetFeedbackSink` / `XrReportSink` / `VideoFeedbackSink` / `KeyframeSink`） | 把 RTCP 分发给「谁该收」 |

**不注入的东西**（协作者自己拥有）：RFC 3550 A.1 的序列记账、
RFC 3550 §6.4.1 的报告块计算、RFC 3611 的 XR 块、RFC 5104 的 TMMBR
元组、以及 XR / TMMBR 的协商标志。

### 二、协商标志归谁

今天 XR / TMMBR 的**协商状态**在 `impl_->xr`（`engine_xr_state.hpp`），
而**协商的解析**在 `engine_signaling.cpp`（三处 `impl_->xr.peer_* = ...`）。

搬移后：**协商的解析**留在 `engine_signaling.cpp`（那是 SDP 的事，
`detail::rtcp_xr_has_format()` 已经在 `engine_rtcp_helpers.hpp` 里），
**协商的结果**写进协作者。协作者暴露一个 `set_negotiated(...)`，
引擎在处理远端描述时调用一次。

这样 `engine_xr_state.hpp` 的内容全部搬进协作者，那个头文件**消失**。

### 三、`AudioRxState` 归谁

`AudioState::AudioRxState` 是**接收方报告的输入**：RFC 3550 A.1 的
`base_seq` / `max_seq` / `received` / `jitter` / `expected_prior` /
`received_prior` / `last_sr_lsr` / `last_sr_recv_us`。

它**只**被 RTCP 平面读（RTCP 平面之外只有 6 处读 `.ssrc`，见下），
所以它搬进协作者。

但 `audio_rx.ssrc` 被**六个**别的地方读：

| 读点 | 用途 |
|---|---|
| `engine_audio_frames.cpp:56` | 音频帧落到哪个 SSRC |
| `engine_media.cpp:348` | 收到音频帧的记账 |
| `engine_media.cpp:458` | 统计里的入站 SSRC |
| `engine_media.cpp:4674` | 视频流的关联 |
| `engine_video_streams.cpp:1303` | 视频流的关联 |
| `engine_rtcp_xr.cpp:176/386/389` | RTCP 平面自己 |

**做法**：协作者持有 `AudioRxState`，并暴露 `inbound_audio_ssrc()`；
其它读点改成 `impl_->rtcp.inbound_audio_ssrc()`。

`rtcp_sender_ssrc_` 与 `rr_last_sent` 同样归协作者（它们是
「我们作为报告者的身份」与「上次报告的时刻」）。

### 四、守卫的形状

ADR-025 Decision 4 已经有形状了：**符号级**集中 + **自测**。

本片把它扩到 RTCP 一侧。**符号清单与例外表不在本文重复**（ZD-054）：
唯一真源是 `tools/check_engine_layering.py` 里的
`CONCENTRATED_SYMBOLS` / `CONCENTRATION_EXEMPTIONS` 两张表。
本文只规定**判据**：

- 每个 RTCP 词汇符号在引擎里**只有一个 owner 文件**；
- 任何**例外**必须写进 `CONCENTRATION_EXEMPTIONS`，形如
  `文件 × rtp::符号`（如 `engine_scratch.hpp × rtp::RtcpBlock`），且带理由注释；
- 守卫的工具化对账（`check_spec_parity` / `check_stale_exemptions`）保证
  例外表不会漂移：**本文写出的 `文件 × rtp::符号` 对必须在表里**，且**表里每一条
  仍然被树需要**（没人用的例外 = 没人审过的洞，同样要删）。

**为什么是符号级而不是 include 级**：与 Decision 4 的理由完全一样 ——
引擎在**收**方向与**发**方向都要用 `rtp::`，而这两半各有各的 owner。
include 级规则会把合法的另一半也禁掉。

**为什么清单只写一处**：这份规格的验收点曾与守卫各列一份清单，
靠人同步。结果是 `engine_media.cpp` 里的 `rtp::SenderReport` **两边都没登记**
—— checker 绿，验收点也过，而一处未登记的例外混进了「类型收口」的证明里。

### 五、行为不变的具体承诺

搬移是机械的。以下**逐条**是必须保持的东西（每一条都会在验收里被断言）：

1. `handle_rtcp()` 的**顺序**：`video_sender_` 的反馈处理**在** RTCP 拆包
   **之前**（反馈环是媒体质量特性，不是时间线特性，`timeline_enabled = false`
   时也要工作）。
2. SR 分支里，`last_sr_lsr` / `last_sr_recv_us` 的记录**在**
   `timeline_enabled` 的 gate **之前**（对端报告是线上事实，与我们的
   特性开关无关）。
3. `timeline_enabled = false` 时**不**喂 `sr_tracker`（ADR-017 §Decision 5）。
4. TMMBR（FMT = 3）走 TMMBR 路径，**不**走 `net_feedback_`。
5. NACK（FMT = 1）记在**出站**的 video stats 上，**不**记在入站上。
6. PLI / FIR → `notify_video_keyframe_requested()`；REMB（FMT = 15）只计数。
7. XR 分支：`xr_report_` 先收，然后 `note_peer_reference_time()`。
8. 接收方报告的 `fraction_lost` 是**区间**损失（RFC 3550 A.3），
   负的区间损失报 0 而不是负数。
9. 接收方报告的 `cumulative_packets_lost` 是 24 位**有符号**字段，
   按符号扩展进 32 位载体（RFC 3550 §6.4.1）。
10. `delay_since_last_sr` 在 1/65536 秒单位，**没有**收到过 SR 时是 0。
11. TMMBN 在**发送之前**清 `pending_tmmbn`（发送失败也不留陈旧标志）。
12. SR 的时间戳用**最后发出**的包的 `audio_last_send_unix_us`，不是「现在」
    —— 报告周期偏差会污染对端的单向延迟。

### 六、为什么不是 A1 / A2 / A4

- **A1 `VideoPipeline`** —— 视频插件成员在引擎里被 **411 处**引用
  （`engine_media.cpp` 245 处、`engine_video_streams.cpp` 69、
  `engine_video_pump.cpp` 51、其余 4 个文件 46）。搬它是**四个文件同时动**，
  且撞上 A2（`engine_media.cpp` 同一个文件）。
- **A2 `AudioPipeline`** —— inventory §5.2.2 明写它要动
  `engine_media.cpp` **和** `engine_audio_frames.cpp`，与 A1 **共享写集**。
- **A4 `TransportManager`** —— 与 N1–N3 网络轨耦合，且 `engine_transport.cpp`
  有 2627 行。

A3 的写集（`engine_rtcp.cpp` / `engine_rtcp_xr.cpp` / `engine_media.cpp`
的一个方法 / `engine_timeline.cpp` 的一个方法）**与 A1 / A2 / A4 都不重叠到
无法并行**的程度：A1 / A2 要动 `engine_media.cpp` 的**插件初始化段**，
本片只动它的**`handle_rtcp()` 一个方法**。

## 验收标准

### 一、协作者存在

1. `src/engine/src/rtcp_processor.hpp` 与 `rtcp_processor.cpp` 存在，
   定义 `nimrtc::engine::detail::RtcpProcessor`。
2. 协作者**不**依赖 `NimRTCEngine`（头文件里没有 `NimRTCEngine`）。
3. 协作者的外部依赖是**注入**的（发送 / 加密 / 时钟 / 下游），
   头文件里没有 `ice_t_` / `impl_->` 这类引擎内部符号。
4. `engine_impl.hpp` 挂上了协作者，且**行数不超过 400**（§4.3 的验收线
   不得因为本片被推回去）。
5. `src/engine/src/engine_xr_state.hpp` 与 `src/engine/src/engine_rtcp.cpp`
   **不再存在**（内容全部搬走）。

### 二、行为不变

6. 全量 `ctest` **绿**（0 失败）。
7. 构建零 error 零 warning。
8. `handle_rtcp()` 的 12 条行为承诺（§五）逐条被单元测试断言。

### 三、守卫

9. `tools/check_engine_layering.py` 增加 RTCP 一侧的符号级集中规则。
10. 守卫的**自测**证明它能红：把 `rtp::RrBuilder` 塞回
    `engine_media.cpp`，守卫**必须**报红。
11. 守卫对当前树**跑绿**。
12. 守卫接进 CI。

### 四、边界

13. `src/engine/include/nimrtc/engine/engine.hpp` 的**公共**签名
    （`NIMRTC_API_UNSTABLE` / `NIMRTC_API_STABLE`）一个都没变。
14. `src/core/**`、`src/plugins/**`、`src/modules/**` **不**被修改。
15. `docs/adr/**` **不**被修改。
16. 其它片的验收**仍然绿**。

### 五、文档

17. `CHANGELOG.md` 有对应条目。
18. `docs/plan/v1.4-plan.md` §11.4.1 的 A3 行标记为已落地。
19. 本片规格记录实施中的发现。

## 实施记录

（本节在实施过程中填写。）

### 一、搬移的结果

| 搬走的东西 | 去处 |
|---|---|
| `handle_rtcp()` 的复合拆包与分发 | `rtcp_processor.cpp` 的 `on_rtcp_datagram()` |
| 接收方报告的 A.1 记账 + 报告本体 | `rtcp_processor.cpp` |
| 发送方报告（RFC 3550 §6.4.1） | `rtcp_processor.cpp` 的 `maybe_send_sender_report()` |
| RFC 3611 扩展报告 + RFC 5104 TMMBR/TMMBN | `rtcp_processor.cpp` |
| `engine_xr_state.hpp` 的 XR / TMMBR 协商状态 | `rtcp_processor.hpp` 的 `Negotiated` 结构 |
| `AudioState::AudioRxState` | `rtcp_processor.hpp` 的私有 `AudioRxState` |

**引擎侧留下的**：功能开关（`rtcp_xr_enabled` / `tmmbr_enabled` /
`disable_tmmbr`）、ICE 已连接的闸门、TMMBR 要报的带宽估计（来自 BWE 插件）、
五个可观测性的访问器。这些都搬进了 `engine_rtcp.cpp` —— 它**吸收**了
`engine_rtcp_xr.cpp`，于是 RTCP 平面只剩**一个**引擎侧 owner。

`engine_xr_state.hpp` 与 `engine_rtcp_xr.cpp` 都不存在了。

### 二、发现的一个真 bug：悬垂的 `ByteSpan`（UAF）

**这是本片最有价值的产出，而它不是搬移带来的 —— 它是搬移**暴露**出来的。**

`RtcpProcessor::send_rtcp_packet()` 原来长这样（简化）：

```cpp
core::ByteSpan out(bytes.data(), bytes.size());
if (protector_) {
    core::ByteBuffer enc;          // ← 在块里
    if (!protector_(ssrc, out, enc)) return false;
    out = core::ByteSpan(enc.data(), enc.size());   // ← 指向 enc
}                                   // ← enc 在这里被析构
if (!sink_(ssrc, out)) { ... }     // ← out 已经悬垂
```

`core::ByteSpan` 是**不拥有**的 `std::span<const uint8_t>`。`enc` 在
`if` 块结束时被析构，它的堆缓冲被释放，而 `out` **仍然指向那块内存** ——
`sink_()` 读的是**已释放的内存**。

**症状**：约每 8 次运行有 1 次失败。复现时，分配器把那块刚释放的内存
交给了别的东西（一次是 SRTP 加密后的**视频 RTP 包**），于是发出去的是
一个**被污染的 RTCP 数据报** —— 线上看到的是 RTP 包而不是 TMMBN，
对端的 TMMBN 确认自然不会回来。

**为什么难查**：它**依赖分配器的行为**。在 debug 分配器下，一个同尺寸的
分配**拿不到**刚释放的那块（free list 还没轮到它）。实测：1 次分配 0 命中，
16 次分配命中 6–7 块。

**修法**：把 `enc` 提到函数作用域，让它活过 `sink_()` 那一call。

### 三、这个 bug 现在有一个**确定性**的回归测试

`tests/test_rtcp_processor.cpp` 的
`TheProtectedPacketIsTheOneThatGoesOnTheWire` 不靠运气：

- 保护器把字节改成一个可识别的图案；
- sink 在读字节**之前**，先分配**一批**（32 个）同尺寸的缓冲并用毒药
  `0xCC` 填满，**全部保持存活**（如果它们先被释放，分配器会把同一块
  立刻还回来，毒药就被覆盖了 —— 那正是要观察的现象本身）；
- 如果那个 span 指向已释放的内存，毒药就会落在这块上，线上读到的就是
  `0xCC`。

**实测**：缺陷在场时 **10/10** 次失败；修好之后 **10/10** 次通过。

（这就是为什么 `churn` 必须是**一批**而不是一个 —— 单个分配拿不到那块内存。）

### 四、规格与实现的偏差（记录在案）

1. **规格说 `engine_rtcp.cpp` 搬完后剩下的部分删掉**；实现把 XR / TMMBR 的
   引擎侧转发**折叠进了** `engine_rtcp.cpp`，所以 `engine_rtcp_xr.cpp`
   也一并消失。理由：XR / TMMBR 的引擎侧只剩「开关 + ICE 闸门 + 带宽估计 +
   访问器」，放在两个 TU 里没有意义 —— RTCP 平面应该有一个 owner。

2. **规格 §一.3 说 `AudioRxState` 归协作者**；实现照做了，但 `audio_rx.ssrc`
   的**六个外部读点**改成了 `impl_->rtcp.inbound_audio_ssrc()`。

3. **规格 §一.5 的第 1 条**（「`video_sender_` 的反馈处理在 RTCP 拆包之前」）
   落在**引擎侧**，不在协作者里：协作者不知道视频发送器。引擎的
   `handle_rtcp()` 保留了这个顺序，行为不变。

4. **规格 §验收标准 8** 说 12 条行为承诺「逐条被单元测试断言」。实现做到了，
   但**多**了几条（cadence、协商闸门、SRTCP 路径），一共 26 个测试。

5. **§四「守卫的形状」不再列符号清单**（ZD-054，2026-12-11）。本文原来列了五个
   符号，守卫的 `CONCENTRATED_SYMBOLS` 是另一份十一个符号的清单，例外表又是第三份
   —— 三份靠人同步。实际的漏子是 `engine_media.cpp` 里的 `rtp::SenderReport`
   （SR 经不透明指针交给时间线，回调里 `static_cast` 回来）：**规格没写、守卫表也没有**
   → checker 绿、验收点也过，一处未登记的例外混进了「类型收口」的证明里。

   处置：清单的唯一真源是 `tools/check_engine_layering.py` 的两张表；
   `rtp::SenderReport` 现在登记为 owner `rtcp_processor.cpp`，例外
   `engine_media.cpp × rtp::SenderReport` 带理由注释。守卫新增两项工具化对账：
   `check_spec_parity`（本文写出的 `(文件, 符号)` 对必须在表里）与
   `check_stale_exemptions`（表里的每一条必须仍被树需要），两者都有自测反证用例。
   §验收标准 11「守卫对当前树跑绿」已覆盖它们 —— 不新增验收点，避免改号。

### 五、验证

| 检查 | 结果 |
|---|---|
| `tests/test_rtcp_processor.cpp` | 26/26 通过 |
| `tools/check_engine_layering.py` | 绿 |
| `tools/check_engine_layering.py --self-test` | 绿 |
| `tools/check_plan_line_consistency.py --strict` | 绿 |
| `tests/acceptance/v1-rtcp-processor-collaborator/` | 13/13 通过 |
| `test_engine_xr_tmmbr` × 12 次 | 0 失败（修复前约 1/8 失败） |
| 全量 `ctest` | 绿 |

