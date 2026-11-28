# Slice: v1-video-pipeline-collaborator

## Summary

**把视频平面的编排行为收进一个具名协作类 `VideoPipeline`，让 `engine_media.cpp` 不再既管视频又管别的。**

v1.4 补充项 A1（`docs/plan/v1.4-plan.md` §11.4.1；
`docs/plan/post-v1.4-gap-inventory.md` §5.2.1）。
架构整改计划 §4.3（D1 — engine split）与 ADR-025 的目标形态是
「`engine_impl.hpp` < 400 行，状态与行为都按关注点分入具名协作者」。
`RtpPacketizer`（已落地）、`RtcpProcessor`（A3，已落地于 `v5`）、
`TransportManager`（A4，已落地于 `v5`）都做了这件事，
**四个协作类里只剩本片与 A2**。

### 现状核实（写规格时的树状态，2026-11-28，`feat/v14-turn-tls` @ `f64e08c4`）

清单里 A1 标为「`engine_media.cpp`、`engine_impl.hpp`」两个文件，**不完整**。实测：

| 位置 | 内容 | 行为行数 |
|---|---|---|
| `src/engine/src/engine_media.cpp` | **共 4392 行**（视频占多数） | — |
| └ `init_video_plugins()` | 创建并接线**全部**视频子系统 | **1224** |
| └ `apply_video_encoder_params()` | 编码器参数下发 + ladder 切换 | 129 |
| └ `send_video_rtp_packet()` | 出站 RTP 打包 + RTX | 174 |
| └ `push_encoded_video_frame()` | 编码后帧 → 打包 | 47 |
| └ `render_decoded_gpu_frame()` | GPU 解码帧 → sink | 83 |
| └ `shutdown_video_plugins()` | 视频子系统拆卸 | 43 |
| └ `set_video_sink()` / `resolve_auto_sink()` / `degrade_sink()` | sink 选择与降级 | 13 / 44 / 28 |
| └ `set_video_source()` / `start_video()` / `stop_video()` / `send_video()` | 视频源与生命周期 | 14 / 16 / 8 / 6 |
| └ `apply_negotiated_video_rtx()` | RTX 协商落地 | 24 |
| `src/engine/src/engine_impl.hpp` | 引擎私有状态头 | **398**（预算 400，余 2 行） |
| `src/engine/src/engine_video_state.hpp` | **视频状态已在 `detail::VideoState`** | 已拆分 |

**两个关键事实改变了本片的工作量判断**：

1. **视频的「状态」已经拆好了** —— `detail::VideoState`
   （`engine_video_state.hpp`）持有计数器、协商结果、capture 状态、
   RTX 状态、渲染状态等。ADR-025 §4.3 的「状态按关注点分入具名协作者」
   在视频侧**已经完成**。
   **所以 A1 剩下的只是「行为」** —— 这与 gap inventory §5.1 的原话一致
   （「状态已完成，行为未开始」）。
   **本片不搬状态**，只搬**编排行为**。
2. **`engine_impl.hpp` 已经 398 行，预算 400** —— 余量 **2 行**。
   所以本片若要往 `engine_impl.hpp` **加**任何成员（哪怕是一个
   `unique_ptr<VideoPipeline>`），**必须同时把等量的东西搬出去**。
   这一点在 §设计 三里量化。

### 为什么是缺口而不是重构洁癖

`init_video_plugins()` 是**一个 1224 行的函数**，它在一个函数体里
创建并接线了**至少 8 个互不相干的子系统**：

| 子系统 | 段落（`engine_media.cpp` 行号） |
|---|---|
| 视频质量统计 sink（Phase 4.2 / D2） | 615–627 |
| 入站反馈上限 guard（v1.3 Q4） | 628–641 |
| 冻结 *finding* / *accounting*（J6 / S7） | 642–660 |
| 音频流时钟起点（Track S / S4） | 661–683 |
| 我们的 RTCP 反馈 SSRC（v1.1 Q3） | 684–696 |
| **采集设备**（capture device） | 697–825 |
| **共享 GPU 设备**（plan B10） | 826–858 |
| **视频 Sink**（v1-video-render-engine D2） | 859–926 |
| **视频码率控制器**（plan D1，ladder） | 927–983 |
| **视频 Source** | 984–1001 |
| **视频 Codec**（H.264 / H.265 / AV1） | 1002–1125 |
| **GPU 回调 → mailbox**（plan B10） | 1126–… |
| **接收器 / 发送器 / RTX** | 后续段落 |

**为什么这值得单独一片**：任何一个读「视频发送路径」的人，
都要在 1224 行里穿过统计 sink、反馈 guard、采集设备、GPU 设备、
码率 ladder 这些**与发送路径无关**的接线。
任何一个改采集设备的人，都要在里面找它的段落位置。
**这是关注点混杂，不是风格问题。**

### 与 A2 的关系（本片与 A2 **串行**）

A1 与 A2 都改 `src/engine/src/engine_media.cpp` —— **写集重叠**，
所以两片**必须串行**。计划建议 A1 先做（A2 的采集耦合见 gap
inventory §5.2.2 的排序建议：本片先做，则 A2 只搬一次）。

**本片的写集必须包含 A2 也会碰的文件**（`engine_media.cpp` /
`engine_impl.hpp` / `CMakeLists.txt` / `check_engine_layering.py`），
这是串行的直接原因。

## 目标

**`VideoPipeline` 成为引擎视频行为的唯一具名归属；引擎类只保留回调入口。**

1. 新建 `src/engine/src/video_pipeline.hpp` / `video_pipeline.cpp`：
   - header **不含任何具体 `nimrtc::` 模块类型**（与
     `src/engine/src/rtp_packetizer.hpp` 同一纪律，见其
     「no `rtp::` type in the header」声明）；
   - 承载视频的**编排行为**：子系统创建与接线（把
     `init_video_plugins()` 拆开）、sink 选择与降级、
     编码器参数下发、编码后帧的出站路径、GPU 帧的呈现路径、
     视频子系统的拆卸。
2. `engine_media.cpp` 里的**引擎成员函数保留签名**
   （它们是 `NimRTCEngine` 的私有方法或回调入口），
   但函数体缩减为「把参数转交给 `impl_->video_pipeline`」。
3. **状态不搬**：`detail::VideoState` 已经在 `engine_video_state.hpp`，
   本片**不动**它。`VideoPipeline` 持有对 `VideoState` 的**引用**，
   不复制、不接管所有权。
4. `engine_impl.hpp` 的行数**不得增长**（现在是 398，预算 400）：
   加 `VideoPipeline` 成员的同时要把等量的东西挪出去（§设计 三）。

### 与其它片的边界（本片**不做**）

- **不做** `AudioPipeline`（A2）—— 后续切片会再改 `engine_media.cpp`，
  本片只负责**视频**从里移出，为 A2 腾空间。
- **不做** 任何**视频行为变更** —— 本片是**纯搬移 + 收口**。
  视频的 wire 格式、编码参数阶梯、sink 选择规则、RTX 行为、
  零拷贝路径、统计计数语义**全部保持不变**。
  「搬移后行为等价」是本片唯一的正确性判据。
- **不做** `detail::VideoState` 的拆分或改名 —— 状态已经拆好了。
- **不做** 公共头变更 —— `src/engine/include/nimrtc/engine/engine.hpp`
  **一个字都不改**（本片的协作类是**私有**的，
  与 A3 的 `RtcpProcessor` 一样）。
  若实施中发现必须改公共头，**停下来**写 ADR。
- **不做** 引入新依赖 —— `RtcpProcessor` 的先例表明协作类不需要多一个依赖。

## 范围

- `src/engine/src/video_pipeline.hpp`（新增）
- `src/engine/src/video_pipeline.cpp`（新增）
- `src/engine/src/engine_media.cpp`
- `src/engine/src/engine_impl.hpp`
- `src/engine/CMakeLists.txt`
- `tools/check_engine_layering.py`
- `tests/test_engine_video_pipeline.cpp`（新增）
- `tests/CMakeLists.txt`
- `tests/acceptance/v1-video-pipeline-collaborator/acceptance.test.cjs`（新增）
- `CHANGELOG.md`
- `specs/slices/v1-video-pipeline-collaborator.md`

上述写集里几个需要说明的边界：

- `tests/CMakeLists.txt` — 只允许**追加**一个
  `test_engine_video_pipeline` 注册块，**不得**触碰其它已有 target。
- `tools/check_engine_layering.py` — 新增 VideoPipeline 守则（§设计 四），
  **不得**放宽既有守则（module 豁免表、RTP/RTCP 集中规则、
  TransportManager 集中规则、400 行预算）。
- `src/engine/src/engine_video_state.hpp` — **不在写集里**（状态不搬）。
  若实施中发现必须改它，**停下来**，那是状态拆分的另一件事。

只读参考（本片不改）：

- 只读 `src/engine/src/rtp_packetizer.hpp` —— 协作类模板，照它的纪律写
  `video_pipeline.hpp`。
- 只读 `src/engine/src/rtcp_processor.hpp` —— **最近的同类先例**
  （A3 已落地于 `v5`），照它的形状写。
- 只读 `src/engine/src/transport_manager.hpp` —— A4 的先例。
- 只读 `src/engine/src/engine_video_state.hpp` —— 视频状态，**不搬**。
- 只读 `src/engine/src/engine_impl.hpp` 的协作者表（第 35–53 行）——
  本片要往那张表里加一行。
- 只读 `src/engine/include/nimrtc/engine/engine.hpp` —— 公共头，
  `NIMRTC_API_STABLE` 冻结中，**不改**。
- 只读 `src/modules/video_pipeline/**` —— **命名撞车，必须避让**：
  这是一个**已存在的模块**（`nimrtc::video_pipeline` 命名空间，
  公开类 `VideoReceiver` / `VideoSender`，见
  `src/modules/video_pipeline/include/nimrtc/video_pipeline/video_pipeline.hpp`）。
  本片的私有协作类叫 `detail::VideoPipeline`，**与它不是一回事**：
  - 模块的 `VideoReceiver` / `VideoSender` 是**插件实现**
    （RTP 打包 / 解包）；
  - 本片的 `VideoPipeline` 是**引擎私有的编排器**，
    它创建并驱动那些插件。
  引擎目前**不** include `nimrtc/video_pipeline/**`
  （`grep nimrtc/video_pipeline src/engine/` 无命中），
  所以本片也不引入这个 include ——
  **若实施时需要它，说明设计跑偏了，停下来。**
  `video_pipeline.hpp` 的文件注释必须写清这个区别。
- 只读 `src/plugins/include/nimrtc/plugins/video_pipeline.hpp` ——
  视频**收发 seam**（`IVideoReceiver` / `IVideoSender` /
  `IVideoReceiverFactory` / `IVideoSenderFactory`）。
  本片通过这些 seam 驱动视频收发，不改它们。
- 只读 `scripts/api_freeze_scan.js`、`scripts/check_api_manifest.py`。
- 只读 `tests/test_engine_video_incremental.cpp`、
  `tests/test_engine_timeline.cpp` —— 已有视频回归用例。
- 只读 `docs/plan/v1.4-plan.md` §11.4.1、`docs/plan/post-v1.4-gap-inventory.md`
  §5.2.1 —— 规划出处。

> 若实施中发现必须改公共头，**停下来**写 ADR。

## 设计

### 一、`video_pipeline.hpp` 的纪律（照抄 `rtcp_processor.hpp`）

```cpp
/**
 * @file src/engine/src/video_pipeline.hpp
 * @brief PRIVATE engine collaborator: the video plane's orchestration.
 *
 * Architecture remediation plan §4.3 (D1 — engine split) and ADR-025:
 * the engine's video behaviour is *concentrated* into this one place,
 * so a reader can look at a single file and see every place the engine
 * touches the video subsystems.
 *
 * **This is NOT the `nimrtc::video_pipeline` module.**  That module
 * (`src/modules/video_pipeline/`) holds the *plugin implementations* —
 * `VideoReceiver` / `VideoSender`, the RTP packetisation side.  This
 * is the engine's private collaborator that *creates and drives* those
 * plugins (and the codec, the source, the sink, the capture device).
 * The names are close and the difference is not: the engine reaches
 * the video subsystems through `detail::VideoPipeline`.
 *
 * The header below deliberately contains **no** concrete `nimrtc::`
 * module type.  The collaborator speaks in plain scalars and byte spans,
 * and the concrete types are named in `video_pipeline.cpp` only.
 */
```

**为什么 header 不含具体类型**：`rtp_packetizer.hpp` 的纪律是
「header 不含 `rtp::` 类型」，因为 header 里的类型会**传染**到所有包含它
的文件，把「这个文件在哪」的信息变成「这个 header 在哪」的信息。
照抄这条纪律。

### 二、`init_video_plugins()` 的拆法

**问题**：1224 行的单一函数，**不能**整块搬 —— 那只是把大函数换个文件。
真正的收口是**按子系统拆成协作类里的若干方法**。

建议的拆法（方法名待实施时定稿）：

| 协作类方法 | 承载 `init_video_plugins()` 的哪一段 |
|---|---|
| `init_quality_sink()` | 统计 sink（615–627） |
| `init_feedback_guard()` | 反馈 guard（628–641）+ 冻结 accounting（642–660） |
| `init_capture_device()` | 采集设备（697–825）+ 共享 GPU 设备（826–858） |
| `init_sink()` | 视频 Sink（859–926）+ `resolve_auto_sink()` + `degrade_sink()` |
| `init_bitrate_controller()` | 码率控制器 / ladder（927–983） |
| `init_source()` | 视频 Source（984–1001） |
| `init_codec()` | 视频 Codec（1002–1125）+ GPU 回调 mailbox（1126–…） |
| `init_receiver_sender()` | 接收器 / 发送器 / RTX |

**「音频流时钟起点」那一段（661–683）不搬** —— 它虽然写在
`init_video_plugins()` 里，但**属于音频平面**。
它应该搬到 **A2**（`AudioPipeline`）。
**本片把它留在原地**（或挪到一个明确的位置），并在「实施发现」里记录。

> **这一条是本片与 A2 的交接点。** 若本片顺手把音频那段也搬了，
> A2 的写集就变成空的一半，且两片的边界会糊掉。
> 规格的判据 8 会钉住这一点。

### 三、`engine_impl.hpp` 的行数预算（**必须量化**）

现状 **398 行**，预算 **400**。本片要加一个成员：

```cpp
detail::VideoPipeline video_pipeline;   // 或 unique_ptr
```

所以本片**必须**同时把至少等量的行从 `engine_impl.hpp` 里挪出去。
可选的挪法（实施时定夺，至少要挪够行数）：

- `VideoPipeline` 需要的**视频平面成员**（如 `video_codec_`、
  `video_sender_`、`video_receiver_`、`video_capture_`、`video_sink_`）
  改成**放进 `detail::VideoState`**（它已经是视频状态的归属），
  或放进 `VideoPipeline` 自身（若该成员只被视频侧用）。
- `engine_impl.hpp` 里的**前向声明**与 include 可以相应减少。

**判据 9 会钉住「`engine_impl.hpp` 的行数不增长」**——
不是「小于 400」而是「**不大于搬移前的 398**」。
理由：400 是**上限**，本片若停在 399，下一个功能来了又会顶破，
而 D1 的历史已经证明这个预算被顶破过两次（423 / 391）。

### 四、新增守则（`tools/check_engine_layering.py`）

现有四条守则：模块豁免表、ADR-025 Decision 4 的 RTP/RTCP 集中规则、
§4.3 的 400 行预算、TransportManager 的传输后端集中规则。

**本片新增第五条**：**视频具体类型的集中规则**。

**具体规则**：视频侧的具体类型
（`plugins::IVideoCodec` 的具体实现、`plugins::IVideoSender`、
`plugins::IVideoReceiver`、`plugins::IVideoCaptureDevice`、
`plugins::IVideoSink` 的具体类型名，以及
`nimrtc::video_frame::VideoFrameBuffer`）
**只能在 `video_pipeline.cpp` 里被命名**，
其它引擎文件一律不得出现。

**为什么需要这条**：ADR-025 Decision 4 的 RTP 集中规则已经证明
「模块豁免 + 符号级集中」两层规则是可行的。
视频侧现在**只有模块级豁免**（`video_frame` / `video_sdp_attributes` /
`video_stats` 在豁免表里），
**没有符号级集中**——所以「引擎在别处直接用了具体的视频类型」
这件事现在**没有任何机制拦得住**。
本片搬完之后，正是加这条规则的时机：**搬移之后规则才有内容可守**。

**注意**：`video_pipeline.cpp` **不是** `rtp_packetizer.cpp`，
所以 `engine_media.cpp` 里现有的视频类型引用**必须一起搬走**，
否则守则会立刻失败。这是「搬移 + 加规则」必须同片完成的原因。

### 五、`VideoPipeline` 与 `VideoState` 的关系

```cpp
class VideoPipeline {
public:
    // 持有引用，不接管所有权 —— 状态仍归 detail::VideoState。
    explicit VideoPipeline(detail::VideoState& state) noexcept;

    core::Result<void> init(EngineInitContext& ctx) noexcept;
    ...
private:
    detail::VideoState& state_;   // 引用，不是拷贝
};
```

**为什么是引用而不是持有**：`detail::VideoState` 已经是
`engine_impl.hpp` 里的一个成员（`detail::VideoState video_state;`），
它是**状态**的归属。
若 `VideoPipeline` 拷贝一份状态，两处状态就会分叉——
那是最难查的一类 bug。
若 `VideoPipeline` 持有 `VideoState`（移动），则
`engine_impl.hpp` 里的 `video_state` 成员要一起改，
而**读 `engine_impl.hpp` 的其它代码**（统计、协商）也要跟着改 ——
改动面会扩散到本片之外。

**引用是三者里改动面最小的**，且与 A3 的 `RtcpProcessor` 形状一致
（引擎持有状态，协作类持有引用/指针）。

### 六、验收测试的落法

`tests/acceptance/v1-video-pipeline-collaborator/acceptance.test.cjs`，
沿用 `tests/acceptance/v1-rtcp-processor-collaborator/acceptance.test.cjs`
的形状：

- 静态断言：新文件存在、`VideoPipeline` 类名与命名空间对、
  `engine_media.cpp` 里的视频函数体已缩减（不再是 1224 行的巨型函数）、
  `engine_impl.hpp` 行数**不大于**搬移前的 398、
  `video_pipeline.hpp` **不含**具体 `nimrtc::` 模块类型、
  `CHANGELOG` 有条目、规格的实施发现已填。
- 真跑：`python tools/check_engine_layering.py --verbose`（新守则生效）、
  `python tools/check_engine_layering.py --self-test`、
  `scripts/api_freeze_scan.js`、`scripts/check_api_manifest.py`、
  `ctest -R 'Video|video'`。
- 判据「行为等价」由门禁②的**全量 build + ctest** 腿覆盖
  （既有视频回归用例全绿即等价）。

## 验收标准

### 一、协作类存在且形状正确

1. `src/engine/src/video_pipeline.hpp` 与 `video_pipeline.cpp` 存在。
2. `VideoPipeline` 在 `nimrtc::engine::detail` 命名空间下。
3. `video_pipeline.hpp` **不含任何具体 `nimrtc::` 模块类型**
   （无 `nimrtc::video_frame::`、无 `nimrtc::video_sdp_attributes::`、
   无 `nimrtc::video_stats::`、无 `nimrtc::plugins::IVideo*` 的具体实现类型）。
4. `video_pipeline.hpp` 的文件注释**写明它与
   `nimrtc::video_pipeline` 模块（`VideoReceiver` / `VideoSender`）
   的区别**（名字撞车）。
   且引擎**不** include `nimrtc/video_pipeline/**`
   （`grep 'nimrtc/video_pipeline' src/engine/` 无命中）。
5. `VideoPipeline` 持有 `detail::VideoState` 的**引用**，不拷贝状态。

### 二、搬移到位

6. `init_video_plugins()` **不再是 1224 行的单一函数** ——
   它的职责被拆进 `VideoPipeline` 的若干方法；
   `engine_media.cpp` 里**没有**单个视频函数超过 **200 行**。
   （200 这个数是「按关注点拆开」的粗粒度判据：
   它挡得住「整块搬走」，又不至于要求每个函数都极小。）
7. `engine_media.cpp` 里的视频引擎成员函数**保留签名**
   （`set_video_sink` / `start_video` / `send_video` /
   `push_encoded_video_frame` / `render_decoded_gpu_frame` /
   `shutdown_video_plugins` 等），函数体是转交。
8. **「音频流时钟起点」那段没有被搬进 `VideoPipeline`**
   —— 它属于音频平面，留给 A2。
9. `engine_impl.hpp` 的行数**不大于搬移前的 398 行**
   （不只是「小于 400」）。

### 三、守则

10. `tools/check_engine_layering.py` 新增视频符号级集中规则，
    且**既有的四条守则一条都没被放宽**：
    `git diff tools/check_engine_layering.py` 里**没有**任何
    `EXEMPT_MODULES` / `CONCENTRATED_SYMBOLS` /
    `TRANSPORT_CONCENTRATED_SYMBOLS` / `STATE_HEADER_MAX_LINES`
    的**放宽**改动（新增条目可以有）。
11. `python tools/check_engine_layering.py` 退出码 0。
12. `python tools/check_engine_layering.py --self-test` 退出码 0，
    且新增了**至少一个**针对新守则的用例
    （一个「该文件里命名具体视频类型 → 允许」、
    一个「别的文件里命名 → 违规」的合成用例）。

### 四、不回归

13. **行为等价**：全量 `ctest` 绿；既有视频回归用例
    （`test_engine_video_incremental` / `test_engine_timeline` 等）不受影响。
14. **公共头零改动**：`git diff src/engine/include/` 为空。
15. `scripts/api_freeze_scan.js` 通过（公共面无新增）。
16. `scripts/check_api_manifest.py` 通过（未新增公共头）。
17. `detail::VideoState`（`engine_video_state.hpp`）**未被修改**。
18. `src/modules/srtp/**`、`src/plugins/**`、`src/modules/dtls/**`
    **零改动**（那些是 A6/A7/A8 的写集）。

### 五、文档

19. `CHANGELOG.md` 有条目，且如实描述为
    「视频编排行为收口到 `detail::VideoPipeline`（行为等价，无功能变更）」——
    **不得**写成「新增视频功能」。
20. `src/engine/src/engine_impl.hpp` 的**协作者表**（第 35–53 行）
    加了 `VideoPipeline` 那一行。
21. 本规格的「实施发现」章节已填，
    且记录了：拆成了哪几个方法、哪些段落**没搬**及原因、
    `engine_impl.hpp` 挪出了哪几行。

## 归属

**`version/v6`**（v6 定位：Gate A 收尾，dependsOn `v5`）。
`v5` 已于 2026-11-28 交付（tag `plan-1795166129234/v5`）。

**前置**：
- A3（`v1-rtcp-processor-collaborator`）已交付于 `v5` ——
  它是**最近的同类先例**，本片照它的形状写。
- A4（TransportManager 七片）已交付于 `v5`。

**并行关系**：
- 与 **A6/A7**（`v1-gm-srtp-backend`）：写集**完全不相交**，可并行。
- 与 **A8**（`v1-gm-srtp-profile`）：写集**完全不相交**，
  可并行（本片写 `engine_media.cpp` / `engine_impl.hpp`，
  A8 写 `engine.hpp` / `engine_transport.cpp` / `transport_manager.cpp` /
  `src/modules/dtls/**`）。
  **但两者都碰 `src/engine/`**，需要在版本计划里确认写集不重叠 ——
  已确认不重叠。
- 与 **A2**（`v1-audio-pipeline-collaborator`）：**串行**。
  两片共享 `engine_media.cpp` / `engine_impl.hpp` /
  `src/engine/CMakeLists.txt` / `tools/check_engine_layering.py`。
  **本片先做**（gap inventory §5.2 的排序建议：
  A1 相对独立，可先做；A2 排在音频接线之后）。
  A2 的规格要写明「A1 已把视频搬走，A2 面对的是一个已经瘦下来的
  `engine_media.cpp`」。

## 实施发现

（实施结束时填写。）
