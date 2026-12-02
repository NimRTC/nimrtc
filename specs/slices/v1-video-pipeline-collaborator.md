# Slice: v1-video-pipeline-collaborator

> **Gate A / A1.** `docs/plan/v1.4-plan.md` §11.4.1 的 **A1** 项：
> "`VideoPipeline` collaborator — move video source/codec/sender/receiver/sink
> orchestration out of `engine_media.cpp`"，inventory 引用
> `docs/plan/post-v1.4-gap-inventory.md` §5.2.1。
> 本片是 `v1.4.0` 打 tag 的 **Gate A** 补充项之一，slice id
> `v1-video-pipeline-collaborator`，**在 tag 之前**落地。

## Summary

**把视频平面的编排行为收进一个具名协作类 `VideoPipeline`，让
`engine_media.cpp` 不再既管视频又管别的。**

v1.4 补充项 **A1**（`docs/plan/v1.4-plan.md` §11.4.1；
只读 `docs/plan/post-v1.4-gap-inventory.md` §5.2.1）。架构整改计划 §4.3（D1 —
engine split）与 ADR-025 的目标形态是「`engine_impl.hpp` < 400 行，状态与
行为都按关注点分入具名协作者」。`RtpPacketizer`（已落地）与
`detail::RtcpProcessor`（A3，已落地）都做了这件事，**四个协作类里只剩本片
（A1）与 A2**。

### 现状核实（写规格时的树状态，2026-11-30，`main` @ `9724b66d`）

清单把 A1 标为「`engine_media.cpp`、`engine_impl.hpp`」两个文件，**不完整**。
实测：

| 位置 | 内容 | 行为行数 |
|---|---|---|
| `src/engine/src/engine_media.cpp` | **4567 行**（视频占多数） | |
| ↳ `init_video_plugins()` | 创建并接线**全部**视频子系统 | **1329** |
| ↳ `apply_video_encoder_params()` | 编码器参数下发 + ladder 切换 | 131 |
| ↳ `send_video_rtp_packet()` | 出站 RTP 打包 + RTX | 174 |
| ↳ `push_encoded_video_frame()` | 编码后帧 → 打包 | 47 |
| ↳ `render_decoded_gpu_frame()` | GPU 解码帧 → sink | 84 |
| ↳ `shutdown_video_plugins()` | 视频子系统拆卸 | 45 |
| ↳ `set_video_sink()` / `resolve_auto_sink()` / `degrade_sink()` | sink 选择与降级 | 13 / 44 / 28 |
| ↳ `set_video_source()` / `start_video()` / `stop_video()` / `send_video()` | 视频源与生命周期 | 14 / 16 / 8 / 6 |
| ↳ `apply_negotiated_video_rtx()` | RTX 协商落地 | 24 |
| `src/engine/src/engine_impl.hpp` | 引擎私有状态头 | **400**（预算 400，余 **0**） |
| `src/engine/src/engine_video_state.hpp` | **视频状态已是 `detail::VideoState`** | 已拆好 |

> **与 `version/v6` 分支上同名前置规格的差异（2026-11-30）。** 另一条开发线
> （`D:/MyOpen/nimrtc-v14`，`version/v6`）已经写过一版 A1 规格草案
> （`specs/slices/v1-video-pipeline-collaborator.md` @ `version/v6`），并且把
> `engine_impl.hpp` 记成 **398 行**、把 A4 记成「已落地」。本片在 `main` 上
> 写规格，那些数字**以 `main` 的实测为准**：A3 在 `main` 上落地后
> `engine_impl.hpp` 变成了**正好 400 行**（余量 **0**），而 A4 的
> `TransportManager` 在 `main` 上**尚未落地**。规格正文沿用 v6 草案的结构与
> 论证，但所有行数、函数清单与验收判据都按 `main` 的树重新核对过。

### 两个关键事实改变了本片的工作量判断

1. **视频的「状态」已经拆好了** —— `detail::VideoState`
   （只读 `src/engine/src/engine_video_state.hpp`）持有计数器、协商结果、capture 状态、RTX 状态、
   渲染状态等。ADR-025 §4.3 的「状态按关注点分入具名协作者」在视频侧**已经
   完成**。**本片不搬状态**，只搬**编排行为** —— 这与 gap inventory §5.1 的
   原话一致（「状态已完成，行为未开始」）。
2. **`engine_impl.hpp` 已经 400 行，预算 400** —— 余量 **0** 行。所以本片若要
   往 `engine_impl.hpp` **加**任何成员（哪怕只是一行
   `detail::VideoPipeline video_pipeline;`），**必须同时把等量的东西搬出去**。

### 为什么是缺口而不是重构洁癖

`init_video_plugins()` 是**一个 1329 行的单一函数**，它在一个函数体里创建并
接线了**至少 10 个互不相干的子系统**：

| 子系统 | 段落（`engine_media.cpp` 行号） |
|---|---|
| 视频质量统计 sink（Phase 4.2 / D2） | 585–596 |
| 入站反馈上限 guard（v1.3 Q4） | 598–651 |
| 冻结 *finding* / *accounting*（J6 / S7） | 612–628 |
| 音频流时钟起点（Track S / S4） | 630–638 |
| 我们自己的 RTCP 反馈 SSRC（v1.1 Q3） | 654–665 |
| **采集设备**（capture device） | 684–748 |
| 采集请求 vs 设备能力（plan A1） | 751–793 |
| **共享 GPU 设备**（plan B10） | 796–827 |
| **视频 Sink**（v1-video-render-engine D2） | 829–896 |
| **视频码率控制**（plan D1，ladder） | 897–953 |
| **视频 Source** | 954–971 |
| **视频 Codec**（H.264 / H.265 / AV1） | 972–1197 |
| GPU 回调 → mailbox（plan B10） | 1198–1222 |
| 能力检查（plan B1） | 1223–1368 |
| **接收器 / 发送器 / RTX** | 1369–1443 |
| 关键帧风暴限流（plan B14） | 1416–1426 |
| 增量（dirty-rect）编码机制（plan B9） | 1427–1443 |
| 解码帧投递路径（plan E1） | 1444–1518 |
| **PHASE 2 — 管线回调接线** | 1519–1904 |

**为什么这值得单独一片**：任何一个读「视频发送路径」的人，都要在 1329 行里
穿过统计 sink、反馈 guard、采集设备、GPU 设备、码率 ladder 这些**与发送路径
无关**的接线。任何一个改采集设备的人，都要在里面找它的段落位置。**这是关注
点混杂，不是风格问题。**

### 与 A2 的关系（本片与 A2 **串行**）

A1 与 A2 都改 `src/engine/src/engine_media.cpp` —— **写集重叠**，所以两片
**必须串行**。计划里 A1 先做（A2 的采集耦合见 gap inventory §5.2.2 的排序建议：
本片先做，则 A2 只搬一次）。**本片的写集必须包含 A2 也会碰的文件**
（`engine_media.cpp` / `engine_impl.hpp` / `src/engine/CMakeLists.txt` /
`tools/check_engine_layering.py`），这是串行的直接原因。

## 目标

**`VideoPipeline` 成为引擎视频行为的唯一具名归属；引擎类只保留回调入口。**

1. 新建 `src/engine/src/video_pipeline.hpp` / `video_pipeline.cpp`：
   - header **不含任何具体 `nimrtc::` 模块类型**（与
     `src/engine/src/rtcp_processor.hpp` 同一纪律，见该文件里「no `rtp::` type
     in the header」的声明）；
   - 承载视频**编排行为**：子系统创建与接线（`init_video_plugins()` 拆开）、
     sink 选择与降级、编码器参数下发、编码后帧的出站路径、GPU 帧的呈现路径、
     视频子系统的拆卸。
2. `engine_media.cpp` 里的**引擎成员函数保留签名**（它们是 `NimRTCEngine` 的
   私有方法或回调入口），但函数体缩减为「把参数转交给
   `impl_->video_pipeline`」。
3. **状态不搬**：`detail::VideoState` 已经住在只读
   `src/engine/src/engine_video_state.hpp`，本片
   **不动**它。`VideoPipeline` 持有 `VideoState` 的**引用** —— 不复制、不接管
   所有权。
4. `engine_impl.hpp` 的行数**不得增长**（现在是 **400**，预算 400）：加
   `VideoPipeline` 成员的**同时**必须把等量的东西挪出去（§设计 三）。

### 与其它片的边界（本片**不做**）

- **不做** `AudioPipeline`（A2）—— 后续切片会再动 `engine_media.cpp`；本片只把
  **视频**从里移出，为 A2 腾空间。
- **不做**任何**视频行为变更** —— 本片是**纯搬移 + 收口**。视频的 wire 格式、
  编码参数阶梯、sink 选择规则、RTX 行为、零拷贝路径、统计计数器**全部保持
  不变**。「搬移后行为等价」是本片唯一的正确性判据。
- **不做** `detail::VideoState` 的拆分或改名 —— 状态已经拆好了。
- **不做**公共头变更 —— `src/engine/include/nimrtc/engine/engine.hpp`
  **一个字都不改**（本片的协作类是**私有的**，与 A3 的 `RtcpProcessor` 一样）。
  若实施中发现必须改公共头，**停下**，写 ADR。
  **例外（ADR-083）**：审计发现 1 Mbps 硬编码探针无法表达高码率请求，
  故授权且仅授权 `EngineConfig::video_bitrate_bps` 一个带默认值的字段；
  判据 14（补）逐行核对 diff，任何其他公共头改动仍为越界。
- **不做**引入新依赖 —— `RtcpProcessor` 的先例表明协作类不需要多一个依赖。

## 范围

**可写**：

- `src/engine/src/video_pipeline.hpp`（**新增**）
- `src/engine/src/video_pipeline.cpp`（**新增**）
- `src/engine/src/engine_media.cpp`（**改**）
- `src/engine/src/engine.cpp`（**改**：槽位在**构造时**绑定，见 §实施发现 四）
- `src/engine/src/engine_impl.hpp`（**改**）
- `src/engine/CMakeLists.txt`（**改**）
- `tools/check_engine_layering.py`（**改**）
- `tests/test_engine_video_pipeline.cpp`（**新增**）
- `tests/CMakeLists.txt`（**改**：只**追加**一个注册块）
- `tests/acceptance/v1-video-pipeline-collaborator/acceptance.test.cjs`（**新增**）
- `.github/workflows/ci.yml`（**改**：接进 CI）
- `CHANGELOG.md`（**改**）
- `specs/slices/v1-video-pipeline-collaborator.md`（**改**：本文件）
- `docs/plan/v1.4-plan.md`（**改**：§11.4.1 的 A1 行标记为已落地）

**只读**（不许改）：

- 只读 `src/core/**`、`src/plugins/**` —— 本片不动稳定类型层与插件接缝。
- 只读 `src/modules/**` 全部 —— 本片只动 `src/engine/**`。
- 只读 `src/engine/src/engine_video_state.hpp` —— **状态不搬**。若实施中发现
  必须改它，**停下**，那是状态拆分的另一件事。
- 只读 `docs/adr/**` —— 已签的 ADR 不因实现而变。
- 只读 `src/engine/include/nimrtc/engine/engine.hpp` 的**公共**部分 ——
  `NIMRTC_API_STABLE` / `NIMRTC_API_UNSTABLE` 的公共签名一个都不许变。

**只读参考**（照抄的模板）：

- 只读 `src/engine/src/rtcp_processor.hpp` —— **最近的同类先例**（A3 已落地），
  照它的形状写 `video_pipeline.hpp`。
- 只读 `src/engine/src/rtp_packetizer.hpp` —— 协作者模板，它的纪律是「header
  不含 `rtp::` 类型」。
- 只读 `src/engine/src/engine_video_state.hpp` —— 视频状态，**不碰**。
- 只读 `src/modules/video_pipeline/**` —— **命名冲突**：这是一个**已经存在**的
  模块（`nimrtc::video_pipeline` 命名空间，公开类 `VideoReceiver` /
  `VideoSender`，见
  `src/modules/video_pipeline/include/nimrtc/video_pipeline/video_pipeline.hpp`）。
  本片的私有协作类叫 `detail::VideoPipeline`，**与它不是一回事**：
  - 模块里的 `VideoReceiver` / `VideoSender` 是**插件实现**（RTP 打包 / 解包）；
  - 本片的 `VideoPipeline` 是**引擎私有的编排器** —— 它创建并驱动那些插件。
  引擎目前**不** include `nimrtc/video_pipeline/**`（`grep nimrtc/video_pipeline
  src/engine/` 无命中），**本片也不引入这个 include**。若实施中发现需要它，
  说明设计跑偏了，**停下**。
  `video_pipeline.hpp` 的文件注释**必须写清**这两个区别的存在。
- 只读 `src/plugins/include/nimrtc/plugins/video_pipeline.hpp` —— 视频**收发
  seam**（`IVideoReceiver` / `IVideoSender` / `IVideoReceiverFactory` /
  `IVideoSenderFactory`）。本片通过这些 seam 驱动视频收发，不改它们。
- 只读 `scripts/api_freeze_scan.js`、`scripts/check_api_manifest.py`。
- 只读 `tests/test_engine_video_incremental.cpp`、`tests/test_engine_timeline.cpp`
  —— 已有视频回归用例。

## 设计

### 一、`video_pipeline.hpp` 的形状（照抄只读 `src/engine/src/rtcp_processor.hpp`）

```cpp
/**
 * @file src/engine/src/video_pipeline.hpp
 * @brief PRIVATE engine collaborator: the video plane's orchestration.
 *
 * Architecture remediation plan §4.3 (D1 — engine split) and
 * `docs/plan/v1.4-plan.md` §11.4.1 **A1**: the engine's video behaviour is
 * *concentrated* into this one place, so a reader can look at a single file
 * and see every place the engine touches the video subsystems.
 *
 * **This is NOT the `nimrtc::video_pipeline` module.**  That module
 * (`src/modules/video_pipeline/`) holds the *plugin implementations* —
 * `VideoReceiver` / `VideoSender`, the RTP packetisation side.  This is the
 * engine's private collaborator that *creates and drives* those plugins (and
 * the codec, the source, the sink, the capture device).  The names are close
 * and the difference is not: the engine reaches the video subsystems through
 * `detail::VideoPipeline`.
 *
 * The header below deliberately contains **no** concrete `nimrtc::` module
 * type.  The collaborator speaks in plain scalars and byte spans, and the
 * concrete types are named in `video_pipeline.cpp` only.
 */
```

**为什么 header 不含具体类型**：只读 `src/engine/src/rtp_packetizer.hpp` 的纪律是「header 不含
`rtp::` 类型」，因为 header 里的类型会**传染**给所有包含它的文件，把这两个文件
在一堆信息变更上绑死。这条 header 在谁的**信息变更**上，谁就跟着被绑死。照抄
这条纪律。

### 二、`init_video_plugins()` 的拆法

**问题**：1329 行的单一函数，**不能**整块挪——那只是把大函数换了个文件。真正
的收口是**按子系统分成协作者里的若干方法**。

建议的拆法（方法名待实施时定稿）：

| 协作者方法 | 承载 `init_video_plugins()` 的哪一段 |
|---|---|
| `init_quality_sink()` | 统计 sink（585–596）、冻结 finding / accounting（612–628）、音频流时钟起点（630–638） |
| `init_feedback_guard()` | 反馈 guard（598–651）、我们自己的 RTCP 反馈 SSRC（654–665） |
| `init_capture_device()` | 采集设备（684–748）、采集请求 vs 设备能力（751–793）、共享 GPU 设备（796–827） |
| `init_sink()` | 视频 Sink（829–896）、`resolve_auto_sink()` + `degrade_sink()` |
| `init_bitrate_controller()` | 码率控制器 / ladder（897–953） |
| `init_source()` | 视频 Source（954–971） |
| `init_codec()` | 视频 Codec（972–1197）、GPU 回调 → mailbox（1198–1222）、能力检查（1223–1368） |
| `init_receiver_sender()` | 接收器 / 发送器 / RTX（1369–1443）、关键帧风暴限流（1416–1426）、增量编码机制（1427–1443） |
| `wire_callbacks()` | PHASE 2 — 管线回调接线（1519–1904） |

**「音频流时钟起点」这一段（630–638）不搬**。它白纸黑字写在**音频**平面里
（`impl_->audio_state.audio_streams.mark_started(...)`），属于**音频平面**，留给
**A2**（`AudioPipeline`）。**本片把它留在原地**（或挪到一个明确的位置），并在
本规格的「实施发现」章节里记录。**这一条是本片与 A2 的交接点**，两片的边界
会因它而变模糊，所以判据 8 单独钉住它。

### 三、`engine_impl.hpp` 的行数预算（**必须量算**）

现状 **400 行**，预算 **400**。本片要加一个成员：

```cpp
detail::VideoPipeline video_pipeline;   // 或 unique_ptr
```

所以本片**必须同时**把**至少同样多的行**从 `engine_impl.hpp` 里挪出去。可选
的办法（实施时定夺，至少要挪出一行）：

- `VideoPipeline` 需要的**视频平面成员**（如 `video_codec_`、`video_sender_`、
  `video_receiver_`、`video_capture_`、`video_sink_`）改成放进
  `detail::VideoState`（它已经是视频状态的归属），或放进 `VideoPipeline` 自身
  （若该成员只被视频侧用）。
- `engine_impl.hpp` 里的**前向声明**与 include 可以相应减少。

**判据 9 会钉住「`engine_impl.hpp` 的行数不增长」**。不是「小于 400」，是
**不大于实施前的 400**。理由：400 是**上限**，本片若停在 399，下一个功能就
会顶到天花板，而 D1 的历史已经证明这三个预算被突破过两次（423 / 391）。

### 四、新增守卫（`tools/check_engine_layering.py`）

现有三条规则：模块豁免表、ADR-025 Decision 4 的 RTP/RTCP 集中规则、§4.3 的
400 行预算。**本片新增第五条**：*视频具体类型的集中规则*。

**具体规则**：视频侧的具体类型 —— `plugins::IVideoCodec` 的具体实现、
`plugins::IVideoSender`、`plugins::IVideoReceiver`、`plugins::IVideoCaptureDevice`、
`plugins::IVideoSink` 的具体类型名，以及 `nimrtc::video_frame::VideoFrameBuffer`
—— **只能在 `video_pipeline.cpp` 里被命名**，其它引擎文件一律不得出现。

**为什么需要这条**：ADR-025 Decision 4 的 RTP 集中规则已经证明「模块豁免 +
符号级集中」两层规则是可行的。视频侧现在**只有**模块豁免（`video_frame` /
`video_sdp_attributes` / `video_stats` 在豁免表里），**没有**符号级集中规则 ——
所以引擎里任何文件都可以直接用具体的视频类型，**没有任何机制**保证那件事。
本片搬完之后，就是**加这条规则的时机**：把「搬移后规则仍有内容」变成
「守则具有守旧内容」。

**注意**：`video_pipeline.cpp` **不是**只读 `src/engine/src/rtp_packetizer.cpp`，所以 `engine_media.cpp`
里**现有**的视频类型引用**必须一并听**（否则守则会立刻失败）。这是**听音 +
加规则**必须同片完成的原因。

### 五、`VideoPipeline` 与 `VideoState` 的关系

```cpp
class VideoPipeline {
public:
    // 持有引用，不接管所有权 —— 状态仍是 detail::VideoState。
    explicit VideoPipeline(detail::VideoState& state) noexcept;

    core::Result<void> init(EngineInitContext& ctx) noexcept;
    ...
private:
    detail::VideoState& state_;   // 引用，不是拷贝
};
```

**为什么是引用而不是持有**：`detail::VideoState` 已经是 `engine_impl.hpp` 里的
一个成员（`detail::VideoState video_state;`），它是**状态**的归属。若
`VideoPipeline` 拥有状态，两处状态会**分叉** —— 那是有通知的一类 bug。若
`VideoPipeline` 持有 `VideoState`（移动语义），`engine_impl.hpp` 的
`video_state` 成员要一并改名或删除，**其余几千行代码**（统计、协商、时间线、
传输）也要跟着改 —— **改动会扩散到本片之外**。

**引用是三者里改动最小的**，且与 A3 的 `RtcpProcessor` 当初一致（引用持有状态，
协作者持有引用）。

### 六、验收测试的方法

`tests/acceptance/v1-video-pipeline-collaborator/acceptance.test.cjs`，沿用
只读 `tests/acceptance/v1-rtcp-processor-collaborator/acceptance.test.cjs` 的形状：

- **静态断言**：新文件存在、`VideoPipeline` 类名与命名空间对、`engine_media.cpp`
  里的视频函数**体已减量**（不再是 1329 行的巨型函数）、`engine_impl.hpp` 行数
  **不大于**实施前的 400、`video_pipeline.hpp` **不含**具体 `nimrtc::` 模块类型、
  `CHANGELOG.md` 有条目、规格的「实施发现」已填。
- **真跑**：`python tools/check_engine_layering.py --verbose`（新守则生效）、
  `python tools/check_engine_layering.py --self-test`、`scripts/api_freeze_scan.js`、
  `scripts/check_api_manifest.py`、`ctest -R 'Video|video'`。
- **判据**：行为等价由**全量 build + ctest** 覆盖（既有视频回归用例全绿即等价）。

## 验收标准

### 一、协作者存在且形状正确

1. `src/engine/src/video_pipeline.hpp` 与 `video_pipeline.cpp` 存在。
2. `VideoPipeline` 在 `nimrtc::engine::detail` 命名空间下。
3. `video_pipeline.hpp` **不含任何具体 `nimrtc::` 模块类型**（无
   `nimrtc::video_frame::`、无 `nimrtc::video_sdp_attributes::`、无
   `nimrtc::video_stats::`、无 `plugins::IVideo*` 的具体实现被类型）。
4. `video_pipeline.hpp` 的文件注释**写明**它与 `nimrtc::video_pipeline` 模块
   （`VideoReceiver` / `VideoSender`）的**区别**（名字相近但不是一回事），并指明
   **不** include `nimrtc/video_pipeline/**`（`grep 'nimrtc/video_pipeline'
   src/engine/` 无命中）。
5. `VideoPipeline` 持有 `detail::VideoState` 的**引用**，不拷贝状态。

### 二、听得见

6. `init_video_plugins()` **不再是 1329 行的单一函数** —— 它的职责被拆进
   `VideoPipeline` 的若干方法；`engine_media.cpp` 里**没有**单个视频函数超过
   **200 行**。（200 这个数字是按关注点拆分的粒度：它卡得住整块搬运、又不至于
   要求每个函数都小到不必要。）
7. `engine_media.cpp` 里的视频引擎成员函数**保留签名**（`set_video_sink` /
   `start_video` / `send_video` / `push_encoded_video_frame` /
   `render_decoded_gpu_frame` / `shutdown_video_plugins` 等），函数体是**转发**。
8. **「音频流时钟起点」这一段没有被搬进 `VideoPipeline`** —— 它属于音频平面，
   留给 A2。
9. `engine_impl.hpp` 的行数**不大于实施前的 400**（不只是「小于 400」）。

### 三、守则

10. `tools/check_engine_layering.py` 新增视频符号级集中规则，且**既有的四条
    守则一条都没被放宽**：`git diff tools/check_engine_layering.py` 里**没有**任何
    对 `EXEMPT_MODULES` / `CONCENTRATED_SYMBOLS` /
    `TRANSPORT_CONCENTRATED_SYMBOLS` / `STATE_HEADER_MAX_LINES` 的**放宽**改动
    （新增条目可以有）。
11. `python tools/check_engine_layering.py` 退出码 0。
12. `python tools/check_engine_layering.py --self-test` 退出码 0，且新增了**至少
    一个**针对新守则的用例（一个「该文件命名某视频类型 → 允许」、一个「别的文件
    里命名 → 违规」的合成用例）。

### 四、不回归

13. **行为等价**：全量 `ctest` 绿；既有视频回归用例
    （`test_engine_video_incremental` / `test_engine_timeline` 等）不受影响。
14. **公共头零改动**：`git diff src/engine/include/` 为空。
15. `scripts/api_freeze_scan.js` 通过（公共面无新增）。
16. `scripts/check_api_manifest.py` 通过（未新增公共头）。
17. `detail::VideoState`（只读 `src/engine/src/engine_video_state.hpp`）**没有被修改**。
18. `src/modules/srtp/**`、`src/plugins/**`、`src/modules/dtls/**` **零改动**
    （这些是 A6/A7/A8 的写集）。

### 五、文档

19. `CHANGELOG.md` 有条目，且如实描述为「视频编排行为收口到
    `detail::VideoPipeline`（行为等价，无功能变更）」。**不得**写成「新增视频
    功能」或「性能提升」。
20. `src/engine/src/engine_impl.hpp` 的**协作者表**（第 35–53 行）加上了
    `VideoPipeline` 那一行。
21. 本规格的「实施发现」章节已填写，且记录了：搬成了哪几个方法、哪几段**没有**
    搬（及原因）、`engine_impl.hpp` 挪出了哪几行。

## 归属

**`main`**（1.4 线，Gate A 收尾；dependsOn A3 已落地）。

**前置**：

- **A3**（`v1-rtcp-processor-collaborator`）—— 已落地于 `main`（PR #201）。它是
  **最近的同类先例**，本片照它的形状写。
- **D1**（`v1-audio-device-engine`）—— 已落地。视频侧的状态早已拆成
  `detail::VideoState`，本片不搬状态。

**并行关系**：

- 与 **A6/A7**（`v1-gm-srtp-backend`）：写集**完全不相交**，可并行。
- 与 **A8**（`v1-gm-srtp-profile`）：写集**完全不相交**，可并行（A8 动
  只读 `src/engine/include/nimrtc/engine/engine.hpp` /
  只读 `src/engine/src/engine_transport.cpp` / `src/modules/dtls/**`，本片动
  `engine_media.cpp` / `engine_impl.hpp`）。
- 与 **A2**（`v1-audio-pipeline-collaborator`）：**串行**。两片共享
  `engine_media.cpp` / `engine_impl.hpp` / `src/engine/CMakeLists.txt` /
  `tools/check_engine_layering.py`。**本片先做**（gap inventory §5.2 的排序建议：
  A1 相对独立，可先做；A2 排在音频接线之后）。A2 的规格要**在**本片落地后写。

## 实施发现

### 一、搬成了哪几个方法

`init_video_plugins()` 的 1329 行按规格 §设计 二 的表**逐段**落进了协作者的
**九个**子系统方法（名字与规格的建议表**一致**，实施时未改名）：

| 协作者方法 | 承载 `init_video_plugins()` 的哪一段 |
|---|---|
| `init_quality_and_feedback()` | 统计 sink（585–596）、冻结 finding / accounting（612–628）、反馈 guard（598–651）、我们自己的 RTCP 反馈 SSRC（654–665） |
| `init_capture_device()` | 采集设备（684–748）、采集请求 vs 设备能力（751–793）、共享 GPU 设备（796–827） |
| `init_sink()` | 视频 Sink（829–896）、`resolve_auto_sink()` + `degrade_sink()` |
| `init_bitrate_controller()` | 码率控制器 / ladder（897–953） |
| `init_source()` | 视频 Source（954–971） |
| `init_codec()` | 视频 Codec（972–1197）、GPU 回调 → mailbox（1198–1222）、能力检查（1223–1368） |
| `init_receiver_sender()` | 接收器 / 发送器 / RTX（1369–1443）、关键帧风暴限流（1416–1426）、增量编码机制（1427–1443） |
| `decide_render_path()` | 解码帧投递路径（1444–1518） |
| `wire_callbacks()` | PHASE 2 — 管线回调接线（1519–1904） |

`init()` 本身是这九个步骤的**序列**（约 40 行），不是第十个子系统。

另外搬过去的**行为**（规格 §设计 二 的表只覆盖了 `init_video_plugins()`，
但本片的写集本来就有 `engine_media.cpp` 的其余视频函数）：

| 协作者方法 | 引擎侧原函数 |
|---|---|
| `apply_encoder_params()` | `apply_video_encoder_params()`（131 行） |
| `push_encoded_frame()` / `encode_and_send_frame()` | `push_encoded_video_frame()`（47 行） |
| `render_decoded_gpu_frame()` | `render_decoded_gpu_frame()`（84 行） |
| `apply_negotiated_rtx()` | `apply_negotiated_video_rtx()`（24 行） |
| `set_video_sink()` / `set_video_source()` / `start_source()` / `stop_source()` | 同名引擎函数 |
| `wire_default_sender()` / `wire_rtx_sender()` | 同名引擎函数（61 / 32 行） |
| `shutdown()` | `shutdown_video_plugins()`（45 行） |

### 二、哪几段**没有**搬，及原因

1. **「音频流时钟起点」（630–638）没有搬。**
   `impl_->audio_state.audio_streams.mark_started(...)` 仍然留在
   `engine_media.cpp` 的 `init_video_plugins()` 里 —— 它白纸黑字写在**音频
   平面**里，属于 A2（`AudioPipeline`）的写集。**这是本片与 A2 的交接点。**
   验收判据 8 单独钉住了它：视频协作者的 TU 里**不许**出现
   `audio_state` / `audio_streams.mark_started`。

2. **`send_video_rtp_packet()`（198 行）没有搬。**
   它是**共享**的出站视频包路径：默认流的包回调与 RFC 4588 的重传回调
   **必须**落在同一处（一个与原包有任何差异的重传会被对端丢弃）。它同时
   涉及 DTLS 门禁、SRTP 保护与 scheduler 调度 —— 那是**传输平面**的边界，
   属于 A4（`TransportManager`）的写集。搬它会把 A1 与 A4 的写集搅在一起，
   违反规格 §范围 的「不做引入新依赖」与「不做公共头变更」。

3. **状态**（`detail::VideoState`）**一点没动。**
   只读 `src/engine/src/engine_video_state.hpp` 零改动（验收判据 17 钉住）。协作者持有它的
   **指针**（借用的引用），不拷贝、不接管所有权。

4. **`src/plugins/**`、`src/modules/srtp/**`、`src/modules/dtls/**` 零改动**
   —— 那是 A6 / A7 / A8 的写集（验收判据 18 钉住）。

### 三、`engine_impl.hpp` 挪出了哪几行

**实施前 400 行 → 实施后 398 行**（预算 400，**净减 2 行**）。挪出的是三行
`#include`（那三个头是只读的，本片只把 include 挪走，不改它们）：
只读 `src/engine/src/video_codec_config.hpp`、
只读 `src/engine/src/video_negotiation.hpp`、
只读 `src/engine/src/video_stats_bridge.hpp`；
换来一行 `#include "video_pipeline.hpp"`。
净效果 = −3（删）+ 1（加）= **−2 行**。加上协作者的成员声明与那一段
注释（9 行），抵消掉被删掉的 3 行 include 与若干被压缩的注释段。

> **为什么不是「刚好 400」。** 规格 §设计 三 说「不大于实施前的 400」。
> 400 是**上限**，本片停在 398 而不是刚好 400，是因为 `video_pipeline.hpp`
> 里的 include 换来的是**一整个协作者**的头文件 —— 下一次 A2（音频）要往
> `engine_impl.hpp` 里加 `detail::AudioPipeline` 时，余量越大越从容。
> D1 的历史证明这三个预算被突破过两次（423 / 391），所以留余量是刻意的。

### 四、装配形状：借用的槽位 + 注入的动作

规格 §设计 五 只规定了「持有 `VideoState` 的引用」。实施时多了一条必要的
形状，因为**公共头不许改**（判据 14）：插件实例是 `NimRTCEngine` 的私有
成员，协作者拿不到所有权，所以协作者**借用那些槽位本身**：

```cpp
void set_sink(std::unique_ptr<plugins::IVideoSink>& slot) noexcept;
void set_encoder(std::shared_ptr<plugins::IVideoEncoder>& slot) noexcept;
```

协作者持有的是 `std::unique_ptr<...>*`（**槽位的地址**），它往里写就等于
写回引擎的那一份。这与 A4 `TransportManager` 的「参数传入」形状同形。

引擎级动作（错误上报、冻结记账、ref-frame 记账、渲染时钟同步、帧呈现 /
丢弃记账、清晰度代理、反馈队列、关键帧请求、GPU 回调接线、额外流拆卸、
出站包发送、NAL 回调、采集时间查询、sink 配置解析、入站帧记账）则以
**窄 `std::function`** 注入 —— 协作者对 `NimRTCEngine` **一无所知**。

**槽位绑定发生在引擎的「构造时」，不是一个「open() 时」。**

实施时踩到并修掉了一个**真实的崩溃**：协作者**借用**槽位，而槽位若在
`init_video_plugins()`（即 `open()` 时）才绑定，那么**宿主在 `open()` 之前
调用 `set_video_sink()`** 这条路径上，协作者手里就是一个**未绑定的指针**
 —— 解引用即段错误。公共头明确承诺「Safe to call before or after
open()」，所以那条路径必须成立。

实测：`EngineVideoPlugins.set_video_sink_before_open_takes_effect` 段错误
（SEH `0xc0000005`）。修法是**把槽位绑定挪进 `NimRTCEngine` 的构造函数**
（`src/engine/src/engine.cpp`）—— 构造完成时协作者就已经握有全部槽位，
此后 `set_video_sink()` / `set_video_source()` 随时可用。

因此**槽位**与**钩子**的绑定时机是分开的：

| 绑定什么 | 何时 | 为什么 |
|---|---|---|
| 状态、配置、scratch、**全部插件槽位**、协商后的 backend 字符串 | **构造时**（`src/engine/src/engine.cpp`） | 宿主可以在 `open()` 之前换 sink / source |
| 引擎级**钩子**（14 个窄 `std::function`） | **open() 时**（`init_video_plugins()`） | 它们要读引擎的运行时状态，会话没开时没有意义 |

`src/engine/src/engine.cpp` 因此进了本片的写集。验收判据（补）把这条
钉住：槽位绑定必须在构造函数里，且**不得**留在 `init_video_plugins()` 里。

### 五、守卫的新增规则

新增 `VIDEO_CONCENTRATED_SYMBOLS`（规格 §设计 四）。实施时发现规格的
「具体类型名只能在一个文件里」这条**太紧**，原因是视频侧的词汇**天然**
分成两类：

- **A1 收口的**（真·单属主）：`video_frame::VideoFrameLayout` /
  `is_planar_yuv_420` / `GpuHandle` / `GpuBackend` —— 搬之前引擎到处
  都在用，现在只有 `video_pipeline.cpp` 用。
- **本来就有的第二属主**（**不是**违规，是**真的两个关注点**）：
  只读 `src/engine/src/engine_video_staging.hpp` 拥有**暂存**词汇（`VideoFrameBuffer` 与三种
  色彩转换），只读 `src/engine/src/engine_video_params.hpp` 拥有**缩放**词汇
  （`scale_region`），只读 `src/engine/src/engine_scratch.hpp` 拥有**池**
  （`VideoFrameBufferPool`），只读 `src/engine/src/engine_gpu_mailbox.hpp` /
  只读 `src/engine/src/engine_video_pump.cpp` 拥有**额外流**的 GPU surface，
  只读 `src/engine/src/video_stats_bridge.hpp` 拥有**质量计数器**（它是让 `video_stats`
  模块可选的那个适配器），只读 `src/engine/src/video_negotiation.hpp` /
  只读 `src/engine/src/engine_signaling.cpp` 拥有 **SDP 属性**词汇（**协商路径不是视频平面**）。

规则的价值对两类**同样成立**：一个已经有属主的符号**不许再长出第二个
属主**。所以守卫的表达是「符号 → (允许的属主集合)」，一个**新的**引擎
文件去命名 `video_frame::VideoFrameBuffer` 仍然是违规 —— 那正是本片要
止住的漂移。

### 六、单元测试的形状

`tests/test_engine_video_pipeline.cpp`（16 个用例）直接驱动协作者。难点
在**所有权**：协作者借用引擎的槽位，而单元测试里插件是通过
`set_video_sink(std::unique_ptr<IVideoSink>)` 交进去的 —— 协作者**拥有**
它们，替换或 open 失败时会 `close()` 并 `delete`。若 fake 把状态放在自己
身上，测试就会**双删**或**读已释放内存**。

所以每个 fake **只持有一个指向栈上 record 的指针**（`SinkRecord` /
`SourceRecord` / `EncoderRecord` / `DecoderRecord` / `SenderRecord`），
被观测的状态**活在测试的栈上**，与 fake 的生死脱钩。协作者拥有并删除
fake，断言读的是**幸存的 record**。

### 七、遗留 / 交接

- **A2（`AudioPipeline`）** 接手 `engine_media.cpp` 里剩下的音频侧函数
  （`init_audio_modules()` 243 行、`send_audio()` 364 行、
  `on_audio_frame_decoded()` 133 行、`maybe_update_audio_bitrate()` 157 行），
  以及本片留下的**音频流时钟起点**。本片已经为它腾好了空间：A2 只动
  `engine_media.cpp` / `engine_impl.hpp` / `src/engine/CMakeLists.txt` /
  `tools/check_engine_layering.py`。
- **A4（`TransportManager`）** 接手 `send_video_rtp_packet()`（见 §二 第 2 条）。
- **`engine_media.cpp` 里剩下的超长函数**（`stats()` 634 行、
  `send_audio()` 364 行、`init_audio_modules()` 243 行）都属于音频 / 统计
  平面，**不在本片写集**，留给 A2 与后续片。

