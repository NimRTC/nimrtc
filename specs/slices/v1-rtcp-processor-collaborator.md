# Slice: v1-rtcp-processor-collaborator

## Summary

**把 RTCP 的全部行为收进一个具名协作类 `RtcpProcessor`，让 `engine_media.cpp`
不再既管音视频又管 RTCP。**

v1.4 补充项 A3（`docs/plan/v1.4-plan.md` §11.4.1；`docs/plan/post-v1.4-gap-inventory.md`
§5.2.3）。架构整改计划 §4.3（D1 — engine split）与 ADR-025 Decision 4 的目标形态是：
`engine_impl.hpp` < 400 行，状态与行为都按关注点分入具名协作者。`RtpPacketizer`
已落地（§5.1 更新），其余四个协作类仍未开始。

### 现状核实（写规格时的树状态，2026-11-26，`version/v3` @ `686f9128`）

清单把 A3 标为「`engine_rtcp.cpp`」一个文件，**这不完整**。实测：

| 位置 | 内容 | 行为行数 |
|---|---|---|
| `src/engine/src/engine_rtcp.cpp` | RR 生成 + inbound 序列 / jitter 计数 | 266 |
| `src/engine/src/engine_rtcp_xr.cpp` | XR 生成 / TMMBR 收发 / `send_rtcp_packet` | 500 |
| `src/engine/src/engine_media.cpp` `handle_rtcp()` | 入站 RTCP 解复用与分发 | ~243（L2782–3024） |
| `src/engine/src/engine_media.cpp` `queue_video_feedback*` / `flush_video_feedback` | 反馈发送 | ~160（L3178–3338） |
| `src/engine/src/engine_transport.cpp` | RTCP 收发 / SRTCP 保护的调用点 | 散落 |

`src/engine/src/engine_rtcp_helpers.hpp`（SDP 侧 `a=rtcp-fb` / `a=rtcp-xr` 解析）**已经存在**，
是纯函数 header，**不属于本片迁移范围**——它已经按关注点分出去了。

`engine_impl.hpp` 当前 **370 行**（`tools/check_engine_layering.py` 的
`STATE_HEADER_MAX_LINES = 400`，余量 30 行）。

### 为什么是缺口而不是重构洁癖

`handle_rtcp()` 是 `engine_media.cpp`（4178 行）里**最长的一个函数**，却与音视频
媒体平面无关——它做的是 RTCP 报文解析与分发。把它留在 `engine_media.cpp`，
任何读「音视频发送路径」的人都要穿过 240 行 RTCP 解码；任何改 RTCP 的人都要
在一个 4178 行的文件里定位。这是**关注点混在一处**，不是风格问题。

## 目标

**`RtcpProcessor` 成为引擎内 RTCP 行为的唯一具名归属，引擎类只保留回调入口。**

三件事：

1. 新建 `src/engine/src/rtcp_processor.hpp` / `rtcp_processor.cpp`：
   - header **不含任何 `rtp::` 类型**（与 `src/engine/src/rtp_packetizer.hpp` 同一纪律，
     见其「no `rtp::` type in the header」声明）；
   - 承载：RR 生成所需的序列 / jitter 状态与计数、RR 报文构建、入站 RTCP 块
     分发、反馈发送的排队与冲刷、SR 处理；
   - 具体 `rtp::RrBuilder` / `rtp::demux_rtcp` 只在 `rtcp_processor.cpp` 里命名。
2. `engine_media.cpp` 的 `handle_rtcp()` / `queue_video_feedback*` /
   `flush_video_feedback` / `note_inbound_audio_packet` / `maybe_send_receiver_report`
   这些**引擎成员函数保留签名**（它们是 `NimRTCEngine` 的私有方法或
   回调入口），但函数体缩减为「把 `view` / 参数转交给 `impl_->rtcp_processor`」。
   —— 或者，若 `RtcpProcessor` 需要直接持有音频 Rx 状态的一部分，则该状态的
   **访问器**留在引擎、状态的**计算**在处理器。
3. `engine_rtcp.cpp` / `engine_rtcp_xr.cpp` 的内容按关注点迁入
   `rtcp_processor.cpp`（RR / SR / XR / TMMBR / 反馈），原文件删除或缩减为
   只有引擎转发桩（**二选一，实施时按最小 diff 决定，并在 §实施发现里记录**）。

### 与其它片的边界（本片**不做**）

- **不做** `VideoPipeline` / `AudioPipeline`（A1 / A2）—— 这两个后续切片会
  再改 `engine_media.cpp`，本片只负责把 RTCP 从里面**移出去**，为它们腾空间。
- **不做** `TransportManager`（A4）—— 本片只碰 `engine_transport.cpp` 中
  *RTCP 收发*的调用点，ICE / DTLS / SRTP 编排不动。
- **不做** 任何 RTCP 行为变更 —— 本片是**纯搬移 + 收口**。所有 wire 格式、
  cadence（1 s RR 周期）、计数语义、SRTCP 保护路径**保持不变**。
  「搬移后行为等价」是本片唯一的正确性判据。
- **不做** 改 `src/engine/src/engine_rtcp_helpers.hpp` —— 它已经是纯函数 header，无迁移价值。
- **不做** 引入新依赖 —— `RtpPacketizer` 的先例表明协作类不需要多一个依赖。

## 范围

- `src/engine/src/rtcp_processor.hpp`
- `src/engine/src/rtcp_processor.cpp`
- `src/engine/src/engine_rtcp.cpp`
- `src/engine/src/engine_rtcp_xr.cpp`
- `src/engine/src/engine_media.cpp`
- `src/engine/src/engine_transport.cpp`
- `src/engine/src/engine_impl.hpp`
- `src/engine/CMakeLists.txt`
- `tools/check_engine_layering.py`
- `tests/test_engine_rtcp_processor.cpp`
- `tests/CMakeLists.txt`
- `tests/acceptance/v1-rtcp-processor-collaborator/acceptance.test.cjs`
- `CHANGELOG.md`
- `specs/slices/v1-rtcp-processor-collaborator.md`

上述写集里几个需要说明的边界：

- `tests/CMakeLists.txt` —— 只允许**追加**一个 `add_executable(test_engine_rtcp_processor ...)` 注册块（见判据 5），不得触碰其它已有 target。
- `tools/check_engine_layering.py` —— 新增 RTCP 守则（见 §三与判据 7）。
- `tests/test_engine_rtcp_processor.cpp` / `src/engine/src/rtcp_processor.hpp` / `src/engine/src/rtcp_processor.cpp` / `tests/acceptance/v1-rtcp-processor-collaborator/acceptance.test.cjs` 为新增文件。

只读参考（本片不改）：

- 只读 `src/engine/src/rtp_packetizer.hpp` —— 协作类模板，照它的纪律写 `rtcp_processor.hpp`。
- 只读 `src/engine/src/engine_feedback_guard.cpp` —— 仅被测试 target 编译链接，不修改。
- 只读 `src/engine/src/engine_rtcp_helpers.hpp` —— 纯函数 header，不迁移。
- 只读 `src/engine/src/engine_scratch.hpp` —— `rtcp_blocks_scratch` 字段经守则窄豁免处理，不删字段、不改文件。
- 只读 `engine_scratch.hpp` —— 同上文件的裸名引用（守则/判据用）。
- 只读 `nimrtc/rtp/rtcp.hpp` —— RTCP wire 类型公共头，只 include。
- 只读 `src/engine/include/nimrtc/engine/engine.hpp` —— 公共头，受 `NIMRTC_API_STABLE` 冻结。
- 只读 `scripts/api_freeze_scan.js` —— 公共头冻结校验脚本。
- 只读 `scripts/check_api_manifest.py` —— 公共头清单校验脚本。
- 只读 `tests/test_engine_timeline.cpp` —— 已有 RTCP 接收路径回归用例。
- 只读 `tests/test_engine_video_incremental.cpp` —— 已有 RTCP 接收路径回归用例。
- 只读 `docs/plan/v1.4-plan.md` §11.4.1 —— 规划出处。
- 只读 `docs/plan/post-v1.4-gap-inventory.md` §5.2.3 —— 规划出处。
- 只读 `src/core/bytes.hpp` —— 公共基础类型（即 `nimrtc/core/bytes.hpp`）。
- 只读 `nimrtc/core/bytes.hpp` —— 同上。

> 若实施中发现必须改公共头（`src/engine/include/nimrtc/engine/engine.hpp`），**停下来**写 ADR。


## 设计

### 一、`rtcp_processor.hpp` 的纪律（照抄 `src/engine/src/rtp_packetizer.hpp`）

```cpp
/**
 * @file src/engine/src/rtcp_processor.hpp
 * @brief PRIVATE engine collaborator: the RTCP encoder / decoder.
 *
 * Architecture remediation plan §4.3 (D1 — engine split) and ADR-025
 * Decision 4: the `rtp::` usage for RTCP is *concentrated* into this
 * one place ...
 *
 * The header below deliberately contains **no** `rtp::` type.  The
 * collaborator speaks in plain scalars and byte spans ...
 */
#pragma once

#include <cstdint>
#include <vector>
#include <nimrtc/core/bytes.hpp>
#include <nimrtc/plugins/...>   // 仅限 plugins 层的 BufferView

namespace nimrtc::engine::detail {

class RtcpProcessor {
public:
    // ---- Receiver-side sequence bookkeeping (RFC 3550 A.1) ----
    struct RxState { ... };          // 原 AudioRxState 的 RTCP 相关子集
    void note_inbound_packet(std::uint32_t ssrc, std::uint16_t seq,
                             std::uint32_t rtp_timestamp,
                             std::int64_t arrival_us,
                             std::uint32_t clock_rate) noexcept;

    // ---- Receiver report (RFC 3550 §6.4.2) ----
    // 产出待发送的 RR 字节，由引擎负责 SRTCP 保护与发送。
    bool build_receiver_report(std::int64_t now_us,
                               core::ByteBuffer& out) noexcept;

    // ---- Send-report / XR / TMMBR hooks ----
    // ...（按 engine_rtcp_xr.cpp 的现有行为逐项搬移）

    // ---- Inbound demux ----
    // 返回分发结果，引擎据此驱动 video_sender_ / net_feedback_ / xr_report_
    struct InboundAction { ... };
    void demux(core::ByteSpan packet,
               std::vector<InboundAction>& out) noexcept;
};

}  // namespace nimrtc::engine::detail
```

**注**：`rtp::demux_rtcp` 与 `rtp::RrBuilder` 的**具体类型**只出现在
`rtcp_processor.cpp`。`demux()` 把 `rtp::RtcpBlock` 转换成本层的
`InboundAction`（纯标量 + span），引擎侧再按其 `kind` 分发。action 向量由
`RtcpProcessor` **内部复用持有**（`engine_scratch.hpp` 只读，不能新增
`rtcp_actions_scratch` 字段），`handle_rtcp` 迭代 `impl_->rtcp_processor.actions()`。
这样 `engine_media.cpp` 的 `handle_rtcp()` 体变成：

```cpp
void NimRTCEngine::handle_rtcp(plugins::BufferView view) noexcept {
    core::ByteSpan compound(view.data, view.size);
    impl_->rtcp_processor.demux(compound);
    for (const auto& a : impl_->rtcp_processor.actions()) {
        switch (a.kind) {
            case RtcpProcessor::InboundAction::kSenderReport: ...
            case RtcpProcessor::InboundAction::kRtpFeedback: ...
            // ...
        }
    }
}
```

—— 分发本身留在引擎（因为它触达 `video_sender_` / `net_feedback_` / `xr_report_`，
这些是引擎的成员），**解析**进处理器。这是戒律式划分：**处理器解码，引擎动作**。

### 二、`engine_impl.hpp` 预算

`engine_impl.hpp` 本片起点实测 **399 行**（规格早稿写「370 行」是 `686f9128`
之前的旧快照，HEAD 已涨到 399；此数字由实施 agent 在 2026-11-26 复核实测）。余量 1 行。
本片新增 `RtcpProcessor rtcp_processor;` 字段（一行）+ 一个 include（一行）；
实施时可删去 `engine_impl.hpp` 中与 `engine_scratch.hpp:36` 重复的
`#include <nimrtc/rtp/rtcp.hpp>`（冗余）以抵消，使总数**恰好 ≤ 400**。
若同时把 `AudioRxState` 中**纯 RTCP 字段**
（`expected_prior` / `received_prior` / `jitter` / `have_transit` / `last_transit` /
`last_sr_lsr` / `last_sr_recv_us`）移入 `RtcpProcessor::RxState`，`engine_impl.hpp`
还会进一步缩小。无论哪种方式，判据 8 要求 `engine_impl.hpp` **不超过 400 行**。

### 三、守则（`tools/check_engine_layering.py` 新增）

在 `RTP` 守则之后加一条同构的 `RTCP` 守则：

> `rtp::RrBuilder`、`rtp::demux_rtcp`、`rtp::RtcpBlock` 等具体 RTCP 类型
> 只允许在 `src/engine/src/rtcp_processor.cpp` 里被命名。

这条守则的**前提**是：`engine_rtcp.cpp` / `engine_rtcp_xr.cpp` 里的具体类型
已全部搬走。若守则报出这两个文件有残留，说明搬移不完整。

**窄豁免（owner 裁决 2026-11-26）**：`src/engine/src/engine_scratch.hpp` 为只读
（不在写集），其 `rtcp_blocks_scratch` 字段声明了 `rtp::RtcpBlock`，搬移后成为死字段
却不能就地删除。守则为 **(file, symbol) 精确豁免**：仅
`engine_scratch.hpp` × `rtp::RtcpBlock` 允许出现，其余文件 × 其余符号照常收口。
checker 里以显式例外表实现该豁免，并在注释中记录理由（等待未来的
`engine_scratch.hpp` 清理切片移除）。**豁免不得外溢**到任何其它文件或符号。

## 验收标准

### 一、协作类存在且纪律正确

1. `src/engine/src/rtcp_processor.hpp` 存在，**不含**任何 `rtp::` 类型名
   （`rtp::RrBuilder` / `rtp::demux_rtcp` / `rtp::RtcpBlock` / `rtp::ReportBlock`）。
2. `src/engine/src/rtcp_processor.cpp` 存在，且**是唯一**命名上述具体 `rtp::`
   RTCP 类型的文件（`engine_rtcp.cpp` / `engine_rtcp_xr.cpp` / `engine_media.cpp` /
   `engine_transport.cpp` 中皆无）。唯一例外：只读文件 `engine_scratch.hpp` 的
   `rtcp_blocks_scratch` 字段（见 §三守则「窄豁免」）。
3. `rtcp_processor.hpp` 的顶部注释包含「no `rtp::` type」的声明（与
   `src/engine/src/rtp_packetizer.hpp` 同句式）。

### 二、行为不变（回归）

4. `tests/test_engine_timeline.cpp` 与 `tests/test_engine_video_incremental.cpp`
   全部通过（它们覆盖 RTCP 接收路径）。
5. **新增** `tests/test_engine_rtcp_processor.cpp`，覆盖至少：
   - 序列号单调递增时 `expected` 计算正确；
   - 序列回绕（`0xFFFF -> 0x0000`）时 `max_seq` 的 cycle bump 正确；
   - 乱序 / 重复（`udelta < kMaxMisorder` 与 `udelta` 为负两种）不改 `max_seq`
     但计入 `received`；
   - 流重启（`udelta >= kMaxDropout`）重置计数；
   - jitter 在两次等间隔 arrival 下趋近于 0。

   该测试必须在 `tests/CMakeLists.txt` 中注册为可构建 target（照 `test_rtp_packetizer`
   块写法，把 `src/engine/src/rtcp_processor.cpp` + `src/engine/src/engine_feedback_guard.cpp`
   一起编入、链接 `nimrtc::core + nimrtc::rtp + GTest::gtest_main`）。
   **`tests/CMakeLists.txt` 的唯一允许改动：追加这一个 `add_executable(test_engine_rtcp_processor ...)`
   注册块，不得触碰其它已有 target。**
6. `ctest -R 'Rtcp|rtcp|Timeline|VideoIncremental'` 全绿。

### 三、守则

7. `tools/check_engine_layering.py` 新增 RTCP 守则，且在本次 tree 上**通过**。
8. `engine_impl.hpp` 行数 **≤ 400**。
9. `src/engine/src/engine_media.cpp` 中 `handle_rtcp()` 的**函数体**行数
   ≤ 60 行（原约 243 行）—— 即分发骨架仍在，解析已搬走。

### 四、公共头未动

10. 公共头 `src/engine/include/nimrtc/engine/engine.hpp` 的 diff **为空**（`git diff --stat` 无该文件）。
11. `scripts/api_freeze_scan.js` / `scripts/check_api_manifest.py` 通过（由门禁②覆盖，
    本片不改公共头即应自动通过）。

### 五、文档

12. `CHANGELOG.md` 有对应条目：「RTCP 行为收进 `RtcpProcessor` 协作类，行为不变」。
13. `specs/slices/v1-rtcp-processor-collaborator.md` 在实施结束时补「实施发现」。

## 归属

**`version/v3`**。

**前置**：`v1-dtls-cert-outside-submodule` 已签字合入；`version/v3` @ `686f9128`。

**串行约束**：本片与 A1（`v1-video-pipeline-collaborator`）、A2
（`v1-audio-pipeline-collaborator`）均改 `engine_media.cpp`，**必须串行**。
执行顺序由 owner 定为：**A3 先行**，A1 / A2 紧随其后。本片先把 RTCP 移出
`engine_media.cpp`，正是为 A1 / A2 减少同文件冲突面。

**与 A1/A2 的交接**：本片之后 `engine_media.cpp` 仍含音频 / 视频媒体平面的行为，
A1/A2 各自搬移。本片不预先设计它们的接口。

## 实施发现（2026-11-26 合入时记录）

**1. `engine_rtcp.cpp` / `engine_rtcp_xr.cpp` 选「缩减为引擎转发桩」而非删除。**
§目标.3 留了二选一。删除文件需要把 11 个引擎成员（`note_inbound_audio_packet` /
`maybe_send_receiver_report` / `maybe_send_extended_report` / `maybe_send_tmmbr` /
`flush_tmmbn` / `handle_inbound_tmmbr` / `on_tmmbr_received` /
`note_peer_reference_time` / `send_rtcp_packet` / `rtcp_reporter_ssrc` / 三个
observability 访问器）的定义搬到别处——但这些定义本就属于引擎自身
（`send_rtcp_packet` 走 SRTCP + ICE，`on_tmmbr_received` 读引擎的
`audio_state.audio_ssrc`），搬走只是换文件、不减行数。保留为转发桩 = 最小 diff，
且守则（具体 `rtp::` RTCP 类型只在 `rtcp_processor.cpp` 命名）在这两个文件里
自然成立——桩只剩「调用处理器 + 发送成功后写 post-send 状态」。

**2. 判据 5 的「乱序 / 重复不改 `max_seq`」描述的是 RFC 3550 A.1 的理想算法，
不是引擎既有实现。** 旧 `note_inbound_audio_packet()` 的 `else` 分支里，
`udelta < kMaxDropout` 恒为真——`restarted` 已覆盖 `udelta >= kMaxDropout`——
所以重复 / 乱序包会**回绕 bump** 扩展最大序号（`max_seq += 65536`），并非「不改
`max_seq`」。搬移严格保留了这一算术；新测试 `ReorderDuplicateWrapBumpsExtendedMaximum`
把实际行为钉死，而不是按判据字面去「改正」——那会是行为变更，违反「搬移后行为
等价」这一唯一正确性判据。判据 5 该小句与实现不符，合入时如实记录，留待规格修订。

**3. `AudioRxState` 的纯 RTCP 字段整体移入 `RtcpProcessor::RxState`。**
`expected_prior` / `received_prior` / `jitter` / `have_transit` / `last_transit` /
`last_sr_lsr` / `last_sr_recv_us` 以及 ssrc / base_seq / max_seq / received 记账全部
进处理器；`AudioState::audio_rx` 只保留一个 SSRC 镜像（`note_inbound_audio_packet`
经 `rx_state()` 访问器回写），读只读协作者（audio frames / video streams）照常工作。

**4. `engine_impl.hpp` 精确落在 400 行（预算上限）。** 新增 `rtcp_processor` 成员
（1 行）+ `#include "rtcp_processor.hpp"`（1 行），用删掉冗余的
`#include <nimrtc/rtp/rtcp.hpp>`（`engine_scratch.hpp:36` 已含）抵消，总数恰好
≤ 400。余量为零——A1 / A2 切片必须从该头里回收行数。

**5. `rtcp_processor.cpp` 文件内重复了 `steady_now_us()`。** LSR 接收时刻需要单调
时钟，但 `rtcp_processor.cpp` 不能 include `engine_impl.hpp`（否则与
`engine_impl.hpp` include `rtcp_processor.hpp` 构成循环）。文件内局部函数复制引擎的
`detail::steady_now_us()`——同一个 `core::SteadyClock` 读取，无跨时钟混用。

**6. `engine_media.cpp` 仍命名两个未收口的 `rtp::` 只读类型，是有意为之。**
`feed_timeline_sr` 重新构建 `rtp::SenderReport` 喂给 ADR-017 的 timeline tracker
（tracker 在引擎的 `TimelineState` 里，跨端时间线是引擎特性）。checker 的 RTCP 收口
表（17 个符号）刻意不含 `rtp::SenderReport` / `rtp::Parser` / `rtp::Ntp64`——它们是
「解析传递」而非「wire 格式操作」，且 checker self-test 明确允许 `rtp::Parser`
出现在 `engine_media.cpp`。判据 2 的检查清单与 checker 表保持一致。

**7. post-send 状态写入全部留在引擎桩。** `xr_reports_sent` / `tmmbr_last_sent` /
`last_tmmbr_bps` / `tmmbr_sent` / `tmmbn_sent` 都在 `send_rtcp_packet()` 成功之后
才递增/落戳——发送失败不推进 cadence。唯一例外：接收报告的 cadence 戳在
`build_receiver_report()` 里先消费，与原 `maybe_send_receiver_report()` 一致
（RFC 3550 §6.4.2，报告在后续 build / send 失败时照样推进时钟）。

**8. 写集之外留下三处「死字段」，全部未读、未删，等各自清理切片。**
`AudioRxState` 的纯 RTCP 记账（`max_seq` / `expected_prior` / `jitter` /
`last_sr_lsr` 等，`engine_audio_state.hpp`）、`VideoState::feedback_guard`
（`engine_video_state.hpp`）与 `engine_scratch.hpp` 的 `rtcp_blocks_scratch`
（§三窄豁免）在搬移后都是死字段，但所在文件不在本片写集内。实测确认：
全部引擎 TU 对它们只有**声明处**的引用，无任何读取路径；`note_inbound_audio_packet`
只回写 `audio_rx.ssrc` 镜像（只读协作者只读这个）。行为等价不受影响。
`rtcp_blocks_scratch` 有守则窄豁免；另两处无字段级守则，待 A1 / A2 或后续
清理切片移除。
