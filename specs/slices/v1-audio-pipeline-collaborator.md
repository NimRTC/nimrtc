# Slice: v1-audio-pipeline-collaborator

## Summary

**把音频平面的编排行为收进一个具名协作者 `AudioPipeline`，让 `engine_media.cpp` 不再独管音频的六个环节。**

v1.4 补充项 A2（`docs/plan/v1.4-plan.md` §11.4.1，`docs/plan/post-v1.4-gap-inventory.md` §5.2.2，架构整改计划 §4.3（D1 — engine split））。ADR-025 的目标形态是：`engine_impl.hpp` < 400 行，状态与行为按关注点分入具名协作者。四个协作者里，本片是**最后一个**。

### 现状核实（写规格时的真实状态，2026-12-01，`main` @ `860c2f16`）

A1（`VideoPipeline`）已经落地，所以本片面对的是**已经被清理过的**音频平面。实测：

| 位置 | 内容 | 行为行数 |
|---|---|---|
| `src/engine/src/engine_media.cpp` | **共 2349 行**（A1 之前是 4392 行） | — |
| └ `init_audio_modules()` | 创建并接线 3A / codec / 接收管线 | **~222** |
| └ `send_audio()` | PCM → 3A → 编码 → RTP → 调度器入队 | **~356** |
| └ `on_audio_frame_decoded()` | 解码后 → 3A 渲染 → PCM tap | ~112 |
| └ `maybe_update_audio_bitrate()` | 码率自适应 | ~149 |
| └ `apply_audio_bitrate()` | 码率下发 | ~18 |
| └ `resolve_audio_bitrate_ceiling()` | 码率上限 | 6 |
| └ `append_audio_stream_stats()` | 音频流统计 | 72 |
| `src/engine/src/engine_audio_frames.cpp` | **共 79 行** | — |
| └ `deliver_audio_frame_info()` | 详细帧回调（spec E-1/E-2） | ~30 |
| └ `remote_audio_format()` | 协商后的远端音频格式（E-4） | ~25 |
| `src/engine/src/engine_impl.hpp` | 引擎私有状态头 | **398**（预算 400，余 2 行） |
| `src/engine/src/engine_audio_state.hpp` | **音频状态已在 `detail::AudioState`** | 已拆出 |

> **注意**：`engine_media.cpp` 的 4392 行是 A1 **之前**的数字。A1 把视频平面搬走后，文件已经是 2349 行 —— 所以本片的实际工作面是那**六个音频函数**，而不是整份文件。

### 关键事实：音频的「状态桶」已经拆好了，行为没有

与 A1 同样的结论（gap inventory §5.1）：状态已完成，行为未开始。

- `detail::AudioState`（`engine_audio_state.hpp`）持有音频计数器、协商结果、接收端配置、`audio_rx` 子状态等。
- **本片不搬状态。** 只搬*编排行为*。

### 关键事实：A2 的规模比 A1 **小**，但融合**更深**

`engine_audio_frames.cpp` 只有 79 行 —— 它**已经**是按关注点分出去的样子。本片的实际工作是 `engine_media.cpp` 里的**六个函数**（`init_audio_modules` / `send_audio` / `on_audio_frame_decoded` / 码率自适应三件套），合计约 **860 行**。

**融合更深**，现在两处：

1. **`send_audio()` 的 356 行是音频路径上最长的单一函数**，它涵盖：
   参数校验 → DTLS 状态闸门 → PCM 拷贝 → 3A 处理 → 帧累加器 →
   编码 → RTP 头（含 abs-send-time 时间戳）→ 序列化进复用 scratch →
   SR 计数 → 调度器入队 → 客户端缓冲器。

   **这条链上有 6 个不做假设的判断**（比率、码率闸门在 `tick()` 刷过，但*必须***在 `send_audio()` 里**再刷一次**，
   见 `engine_media.cpp` 的注释）。迁移时这 6 个判断*一个都不能少*。

2. **`engine_audio_frames.cpp` 的两个函数依赖 `impl_->audio_state`**：
   `deliver_audio_frame_info()` 读 `impl_->audio_state.audio_rx.ssrc`，
   `remote_audio_format()` 读 `impl_->audio_state.negotiated_audio_pt`。

   这两个是**纯查询**（读状态 → 填结果 → 返回），*编排行为很少*。

   **本片是否搬它们，是个判断题** —— 见 §设计 三。

### 与 A1 的关系（本片与 A1 **串行**，且 A1 必须先做）

A1 与 A2 都改 `src/engine/src/engine_media.cpp` —— **写集重叠**，
两片**必须串行**。gap inventory §5.2 的排序建议是：
`VideoPipeline` 和 `RtcpProcessor` 相对独立，可先做；`AudioPipeline` 应排在 §1 音频接线之后。

**A1 先做**：A1 把本视频之后，`engine_media.cpp` 剩下*一个已经清掉视频*的音频平面。
本片面对的是一个**已经清理过的音频平面**。

**本片的写集与 A1 共享**：`engine_media.cpp` / `engine_impl.hpp` /
`src/engine/CMakeLists.txt` / `tools/check_engine_layering.py`。**这是串行的直接原因**，也是版本计划里 A1 与 A2 的原因。

## 目标

**`AudioPipeline` 成为引擎音频行为的唯一具名归属；引擎侧只剩回调入口。**

1. 新建 `src/engine/src/audio_pipeline.hpp` / `audio_pipeline.cpp`：
   - header **不含任何具体 `nimrtc::` 模块类型**（与
     `src/engine/src/rtp_packetizer.hpp` / `video_pipeline.hpp` 同一纪律）；
   - 承载音频的*编排行为*：
     - `init_audio_modules()` 的子系统创建与接线；
     - `send_audio()` 的编码链（3A → 编码 → RTP → 调度器）；
     - 码率自适应（ceiling / maybe_update / apply）。
2. `engine_media.cpp` 里的**引擎成员函数保留签名**
   （它们是 `NimRTCEngine` 的私有方法或公共 API），
   但函数体变成**转发**，参数**整体转交**给 `impl_->audio_pipeline`。
3. **状态不搬**：`detail::AudioState` 已经在 `engine_audio_state.hpp`，
   本片**不动**它。`AudioPipeline` 持有对它的*引用*。
4. `engine_impl.hpp` 的行数**不得增长**（现在是 398，预算 400）。
5. `engine_audio_frames.cpp` 的两个函数按 §设计 三 的判断处理。

### 与其它片的边界（本片**不做**）

- **不做** 任何**音频行为变更**。本片是*纯搬移 + 收口*。
  音频的 wire 格式、编码参数、DTX 行为、3A 链、码率自适应策略、
  绝对发送时间戳的语义**全部保持不变**。
  **「搬移后行为等价」是本片唯一的正确性判据。**
- **不做** `detail::AudioState` 的拆分或改名 —— 状态已经拆好了。
- **不做** `VideoPipeline`（A1）—— A1 已先做完成；本片*不碰*视频代码。
- **不做** 公共变更集：`src/engine/include/nimrtc/engine/engine.hpp`
  **一个字都不改**（协作者是*私有*的）。
  若实施中发现必须改公共头：**停下来** + ADR。
- **不做** 引入新依赖。
- **不做** 音频设备泵（device pump）的搬移 —— gap inventory §5.2.2
  提到设备泵归属 §1 的 `engine_audio_pump.cpp`，本片**不碰**设备层。

## 范围

- `src/engine/src/audio_pipeline.hpp`（新增）
- `src/engine/src/audio_pipeline.cpp`（新增）
- `src/engine/src/engine_media.cpp`
- `src/engine/src/engine_audio_frames.cpp`
- `src/engine/src/engine_impl.hpp`
- `src/engine/CMakeLists.txt`
- `tools/check_engine_layering.py`
- `tests/test_engine_audio_pipeline.cpp`（新增）
- `tests/CMakeLists.txt`
- `tests/acceptance/v1-audio-pipeline-collaborator/acceptance.test.cjs`（新增）
- `CHANGELOG.md`
- `specs/slices/v1-audio-pipeline-collaborator.md`

上述写集里有几个需要说明的边界：

- `tests/CMakeLists.txt` — 只允许*追加* 一个 `test_engine_audio_pipeline` 注册块，
  **不得**触碰其它已有 target。
- `tools/check_engine_layering.py` — 新增音频符号集中规则（设计四）。
  *不得*放宽任何既有规则。
  **注意**：A1 加的是*并行*的*视频*集中规则，本片加的是*音频*集中规则。
  两条**并存**，一条都不能被另一条顶掉。
- `src/engine/src/engine_audio_state.hpp` — **不在写集**（状态不搬）。
  若实施中发现必须改它：**停下来**。

只读参考（本片不改）：

- 只读 `src/engine/src/rtp_packetizer.hpp` — 协作者模式样板。
- 只读 `src/engine/src/rtcp_processor.hpp` — A3 的先例。
- 只读 `src/engine/src/video_pipeline.hpp` — **A1 的产物**。
  本片的**形状**应与它**保持一致**（两个协作者的纪律要一样级别）。
- 只读 `src/engine/src/engine_audio_state.hpp` — 音频状态，**不动**。
- 只读 `src/engine/src/engine_impl.hpp` 的协作者表 — 本片要加一行。
- 只读 `src/engine/include/nimrtc/engine/engine.hpp` — 公共头，**不改**。
- 只读 `src/modules/audio3a/**`、`src/modules/audio_rx/**`、
  `src/modules/audio_device/**` — 音频模块，**不改**。
- 只读 `src/plugins/include/nimrtc/plugins/audio3a.hpp` — 3A seam（`plugins::IAudio3A`）。
- 只读 `tests/test_engine_audio_device.cpp`、`tests/test_engine_call_state.cpp` —
  已有音频回归用例。
- 只读 `docs/plan/v1.4-plan.md` §11.4.1、`docs/plan/post-v1.4-gap-inventory.md` §5.2.2 — 规划出处。

> 若实施中发现必须改公共头：**停下来** + ADR。

## 设计

### 一、`audio_pipeline.hpp` 的形状（照抄 `rtp_packetizer.hpp` / A1）

```cpp
/**
 * @file src/engine/src/audio_pipeline.hpp
 * @brief PRIVATE engine collaborator: the audio plane's orchestration.
 *
 * Architecture remediation plan §4.3 (D1 — engine split) and ADR-025:
 * the engine's audio behaviour is *concentrated* into this one place.
 *
 * **This is not the `nimrtc::audio3a` module and not the
 * `plugins::IAudio3A` seam.**  Those are the *implementations*; this is
 * the engine's private collaborator that creates and drives them.
 *
 * The header below deliberately contains **no** concrete `nimrtc::`
 * module type.  The collaborator speaks in plain scalars and byte spans,
 * and the concrete types are named in `audio_pipeline.cpp` only.
 */
```

**与 A1 的对照**：A1 的 `VideoPipeline` 与 A2 的 `AudioPipeline` 是*一对*：
纪律、文件命名、方法命名风格、header 注释结构**都应一致**。
评审时应当把两片放在一起看。

### 二、`send_audio()` 的搬迁（本片需要小心的地方）

`send_audio()`（356 行）的链：

| 段 | 内容 | 搬迁时的风险 |
|---|---|---|
| 参数校验 | 空 buffer / 常长不合法 | 低 |
| **DTLS 状态闸门** | 非 Connected 则拒绝并上报 | **高** — 闸门的刷新时机 |
| PCM 拷贝 | 索引来自自有 buffer | 低 |
| **3A 处理** | `IAudio3A::process` | 中 — 回调语义 |
| **帧累加器** | 收满一帧才发 | **高** — 跨调用状态 |
| 编码 | 插件 seam | 低 |
| RTP 头 | 载荷类型用**协商后**的 | **高** — 用的是协商值不是配置值 |
| 序列化进复用 scratch | 零分配 | **高** — 性能契约 |
| SR 计数 | Sender Report 的发送者信息 | 低 |
| **调度器入队** | 有调度器走调度器，无则直发 ICE | **高** — 两条路径都要在 |
| 客户端缓冲器 | 每帧一个 RTP 包 | 低 |

**必须逐条核对的判断**（这些是：写错了也不会立刻报错的地方）：

1. **DTLS 闸门必须在 `send_audio()` 里再刷一次** —— 不能只靠 `tick()`
   （`engine_media.cpp` 的注释说明了这一点）。
   少了这一步，ICE 连上 → DTLS 握手之间会有窗口：
   RTP 包会到达一个拒绝一切的 transport。
2. **RTP 载荷类型必须用协商后的**（`negotiated_audio_pt`），
   不是 `config_.audio_codec.payload_type`。
3. **abs-send-time 的时钟读数只取一次** —— 同时服务于绝对发送时间戳
   和 Sender Report。读两次会让 SR 与媒体包的时间戳不一致。
4. **序列化必须写进索引指的复用 scratch** —— 不能改成每包新分配。
   那会破坏 Phase 3 §3.5 的零分配契约。
5. **调度器有/无两条路径都要在**。

**这五条应当出现在 `audio_pipeline.cpp` 的注释里** —— 而不只是在本规格里。
因为下一个读这段代码的人需要知道。

> 为什么要再刷一次闸门？

### 三、`engine_audio_frames.cpp` 的两个函数：搬还是不搬

**判断题**，两个选项：

| 选项 | 做法 | 优点 | 缺点 |
|---|---|---|---|
| **X** | 两个函数**留在原文件**，只把 `impl_->audio_state` 的读取改成经由协作者 | 改动最小；这两个函数是**纯查询**，不是编排 | 文件名与内容不符（`engine_audio_frames.cpp` 里的函数不监听帧） |
| **Y** | 两个函数**搬进** `audio_pipeline.cpp`，原文件删除 | 音频行为归 AudioPipeline。这句话**字面为真** | 改动更大：`deliver_audio_frame_info()` 是*公共 API 的实现*（`AudioFrameInfo` 是 P1 公开 SDK 的一部分），搬动它要额外核对公共面的行为不变 |

**本片选 X**，理由：

- 这两个函数是**纯查询**（读状态 → 填结果 → 返回），
  没有编排行为。编排的定义是「决定调用什么、什么时候调用」。
  这两个函数不决定任何东西。
- `deliver_audio_frame_info()` 触及 `AudioFrameInfo` —— *公开 SDK 类型*，
  搬动它的实现要额外核对公共面的行为不变，风险回报比不好。
- 行为归 AudioPipeline、状态归 AudioState。这条线**没有**因此被破坏：
  这两个函数读的是**状态**，不是编排。

**但** `engine_audio_frames.cpp` 的文件头注释要更新，
说明：本文件是音频的**帧查询面**；编排行为在 `audio_pipeline.cpp`，
免得下一个读者以为这文件被漏掉了。

### 四、新增守则（`tools/check_engine_layering.py`）

**本片新增第六条**：*音频具体类型的集中规则*。

**具体规则**：音频侧的具体类型（`plugins::IAudio3A` 的具体实现、
`plugins::IAudioDecoder` / `plugins::IAudioEncoder` 的具体实现、
`nimrtc::audio3a::` 命名空间下的具体类型名）
**只能在 `audio_pipeline.cpp` 里被命名**，其它引擎文件一律不得出现。

**与 A1 的关系**：A1 加的是*并行*的*视频*集中规则，
本片加的是*音频*集中规则。两条**并存**，一条都不能被另一条顶掉。

**注意**：`engine_media.cpp` 里现有的音频类型引用**必须一视同仁**，
否则规则会立刻失败。这是「监听 + 加规则」必须同片完成的原因。

**关于 `engine_audio_frames.cpp`**：它**不在**集中规则的计算范围内，
因为它用的是 `plugins::AudioOutputFrame` —— *seam 类型*，不是具体实现。
集中规则管的是*具体实现类型*；seam 类型到处都能用。
若实施中发现 `engine_audio_frames.cpp` 引用了具体类型，
说明它有编排行为，*那就要*随选项 Y 一起搬 —— 这时**停下来**评估，不要硬来。

### 五、`AudioPipeline` 与 `AudioState` 的关系

```cpp
class AudioPipeline {
public:
    explicit AudioPipeline(detail::AudioState& state) noexcept;
    ...
private:
    detail::AudioState& state_;   // 引用，不是拷贝
};
```

与 A1 的 `VideoPipeline` **完全对称**：持有*引用*，不拷贝、不接管所有权。
理由与 A1 相同：两处状态会分叉是最难查的一类 bug。

### 六、`engine_impl.hpp` 的行数预算

现状 **398** 行，预算 **400**。本片要加一个成员（`detail::AudioPipeline audio_pipeline;`），
所以*必须同时*把至少等量的行数*挤出去*。

**注意 A1 已经挤过一次了** —— 到本片开始时，`engine_impl.hpp` 的行数是
**A1 迁移之后的值**（A1 把它压到了 ≤ 398），所以本片的基准是
**A1 交付时的行数**，不是 398。
规格实施时读 `engine_impl.hpp` 的当前行数，把它记进实施发现，
实测发现后，以它为基准。

**挤法**（至少要挤出等量的行数）：

- 音频平面**只被音频侧用**的成员（`audio_codec_`、`audio_sender_`、
  `audio_receiver_`、`audio_3a_` 等）移进 `detail::AudioState`
  或移进 `AudioPipeline` 自身；
- 相应的前向声明与 include 随之减少。

### 七、验收测试的方法

`tests/acceptance/v1-audio-pipeline-collaborator/acceptance.test.cjs`，
沿用 `tests/acceptance/v1-video-pipeline-collaborator/acceptance.test.cjs`
（A1）的形状：

- **静态断言**：新文件存在、`AudioPipeline` 类名与命名空间对、
  `engine_media.cpp` 里的音频函数已拆分（**没有单个音频函数超过 200 行**）、
  `engine_impl.hpp` 行数**不大于 A1 交付时的行数**、
  `audio_pipeline.hpp` **不含**具体 `nimrtc::` 模块类型、
  `engine_audio_frames.cpp` 的文件头注释已更新、
  `CHANGELOG` 有条目、规格的「实施发现」已填。
- **真跑**：`python tools/check_engine_layering.py --verbose`、
  `--self-test`、`scripts/api_freeze_scan.js`、
  `scripts/check_api_manifest.py`、`ctest -R 'Audio|audio'`。
- **判据**：行为等价由**全量 build + ctest** 覆盖。

## 验收标准

### 一、协作者存在且形状正确

1. `src/engine/src/audio_pipeline.hpp` 与 `audio_pipeline.cpp` 存在。
2. `AudioPipeline` 在 `nimrtc::engine::detail` 命名空间下。
3. `audio_pipeline.hpp` **不含任何具体 `nimrtc::` 模块类型**
   （无 `nimrtc::audio3a::`、无具体的 `IAudio3A` / `IAudioDecoder` /
   `IAudioEncoder` 实现类型）。
4. `audio_pipeline.hpp` 的文件注释写明它与 `nimrtc::audio3a` 模块 /
   `plugins::IAudio3A` seam 的区别。
5. `AudioPipeline` 持有 `detail::AudioState` 的*引用*，不拷贝状态桶。
6. `AudioPipeline` 与 A1 的 `VideoPipeline` **纪律一致**
   （header 不含具体类型、持有状态引用、命名空间相同）。
   单测或评审记录确认这一点。

### 二、听得见

7. `engine_media.cpp` 里*没有*单个音频函数超过 **200 行**
   （`send_audio()` 的 356 行必须被拆开）。
8. `engine_media.cpp` 里的音频引擎成员函数**保留签名**
   （`init_audio_modules` / `send_audio` / `on_audio_frame_decoded` /
   `maybe_update_audio_bitrate` / `apply_audio_bitrate` /
   `resolve_audio_bitrate_ceiling` / `append_audio_stream_stats`），
   函数体是**转发**。
9. **`send_audio()` 的五条判断**（设计 二）在 `audio_pipeline.cpp`
   里*有对应注释*（DTLS 闸门再刷一次、协商后的载荷类型、
   时钟只读一次、复用 scratch、调度器两条路径）
   与*行为等价*（既有音频回归用例全绿）。
10. `engine_audio_frames.cpp` 的两个函数*仍在该文件*
    （选项 X），且该文件的*文件头注释已更新*，
    说明编排行为在 `audio_pipeline.cpp`、本文件是帧查询面。
11. `engine_impl.hpp` 的行数*不大于 A1 交付时的行数*
    （不只是小于 400）。A1 交付时的行数记在实施发现里。

### 三、守则

12. `tools/check_engine_layering.py` 新增音频符号集中规则，
    且*没有*任何既有守则一条能被*放宽* ——
    `git diff tools/check_engine_layering.py` 里**没有**任何
    `EXEMPT_MODULES` / `CONCENTRATED_SYMBOLS` /
    `TRANSPORT_CONCENTRATED_SYMBOLS` / `VIDEO_CONCENTRATED_SYMBOLS` /
    `STATE_HEADER_MAX_LINES` 的*改宽*改动（新增条目可以有）。
13. **A1 加的视频集中规则仍在**（没有被本片顶掉）。
14. `python tools/check_engine_layering.py` 退出码 0。
15. `python tools/check_engine_layering.py --self-test` 退出码 0，
    且新增了**至少一个**能钉住音频集中规则的用例
    （一个「该文件命名了具体音频类型 → 违规」的合成用例，
    一个「别的文件里命名 → 违规」的合成用例）。

### 四、不回归

16. **行为等价**：全量 `ctest` 绿；既有音频回归用例
    （`test_engine_audio_device` / `test_engine_call_state` 等）不受影响。
17. **公共面零改动**：`git diff src/engine/include/` 为空。
18. `scripts/api_freeze_scan.js` 通过（公共面无新增）。
19. `scripts/check_api_manifest.py` 通过（未新增公共头）。
20. `detail::AudioState`（`engine_audio_state.hpp`）**未被修改**。
21. `src/modules/audio3a/**`、`src/modules/audio_rx/**`、
    `src/modules/audio_device/**` **零改动**。
22. `src/modules/srtp/**`、`src/plugins/**`、`src/modules/dtls/**`
    **零改动**（那是 A6/A7/A8 的写集）。
23. **视频侧零改动**：`src/engine/src/video_pipeline.*`
    **未被修改**（那是 A1 的产物，本片只读）。

### 五、文档

24. `CHANGELOG.md` 有条目，并如实描述为
    「音频编排行为收口到 `detail::AudioPipeline`（行为等价，无功能变更）」。
    **不得**写成「新增音频功能」。
25. `src/engine/src/engine_impl.hpp` 的*协作者表*
    加了 `AudioPipeline` 那一行。
26. 本规格的「实施发现」章节已填写，并记录了：
    拆成了哪几个方法、`send_audio()` 拆开后各段去了哪、
    `engine_impl.hpp` 挤出了哪几行、A1 交付时的行数基准。

## 归属

**`version/v6`**（v6 定位：Gate A 收尾，dependsOn `v5`；
`v5` 已于 2026-11-28 交付，tag `plan-1795166129234/v5`）。

**前置**：

- **A1（`v1-video-pipeline-collaborator`）必须先落地** ——
  两片共享 `engine_media.cpp` / `engine_impl.hpp` /
  `src/engine/CMakeLists.txt` / `tools/check_engine_layering.py`，
  **写集重叠，必须串行**。
  本片面对的是一个*已经把视频拆干净*的 `engine_media.cpp`。
- A3（`v1-rtcp-processor-collaborator`）—— 已交付于 `v5`。
- A4（`TransportManager` 七片）—— 已交付于 `v5`。
- §1（音频接线 / D1）—— 已在 v1.4 内落地。
  gap inventory §5.2.2 的前置已满足。

**并行关系**：

- 与 **A6/A7**（`v1-gm-srtp-backend`）：写集**完全不相交**，可并行。
- 与 **A8**（`v1-gm-srtp-profile`）：写集**完全不相交**，可并行。
- 与 **A1**：*串行*（A1 在前）。

**交付门**：A1–A8 八项**全部**关闭，`v1.4.0` 的 tag hold 排除条件满足。

## 实施发现

（2026-12-01，基于 `main` @ `860c2f16` + A1 的交付。）

### A1 交付时的行数基准

`engine_impl.hpp` 在 A1 交付时是 **398 行**（守卫预算 400，余 2 行）。
本片以 **398** 为基准，实施结束后仍为 **398 行**（不增减）。

### `engine_impl.hpp` 挤出了哪几行

加入 `detail::AudioPipeline audio_pipeline;` 一个成员（+其声明与注释），
同时挤出了以下几行（净减少 3 行）：

1. 删除 `#include <nimrtc/audio3a/audio3a.hpp>`（-1）——
   具体的 3A 类型只需要在 `audio_pipeline.cpp` 里。
2. 删除 `std::unique_ptr<audio3a::IAudio3A> audio3a_concrete;` 及其注释（-2）——
   具体的 3A fallback 现在存在协作者自己里（类型掩藏后的
   `std::shared_ptr<void>`），引擎不再持有它。
3. 合并视频 / 音频两段行为注释（-2）——
   两个协作者的行为都是“这条平面的编排”，
   合并成一个注释块不会损害可读性。

### 拆成了哪几个方法

`detail::AudioPipeline` 的公开方法（按关注点分组）：

| 方法 | 对应的旧身体 |
|---|---|
| `init()` | `init_audio_modules()` 的**序列** |
| `init_3a()` | `init_audio_modules()` 的 3A 部分 |
| `init_codec()` | `init_audio_modules()` 的 codec 部分 |
| `init_receiver()` | `init_audio_modules()` 的接收管线部分 |
| `outbound_gate_open()` | `send_audio()` 的 DTLS / ICE 闸门 |
| `process_capture()` | `send_audio()` 的 3A 捕获阶段 |
| `emit_frame()` | `send_audio()` 里的 `emit_frame` lambda（编码 + RTP 头 + 序列化 + SR 计数） |
| `protect_and_send()` | `emit_frame` lambda 尾部的 SRTP + 交递 |
| `send()` | `send_audio()` 的**序列**（校验 → 闸门 → 拷贝 → 3A → 累加器 → 帧循环） |
| `on_frame_decoded()` | `on_audio_frame_decoded()` |
| `resolve_bitrate_ceiling()` | `resolve_audio_bitrate_ceiling()` |
| `maybe_update_bitrate()` | `maybe_update_audio_bitrate()` |
| `apply_bitrate()` | `apply_audio_bitrate()` |
| `append_stream_stats()` | `append_audio_stream_stats()` |

### `send_audio()` 拆开后各段去了哪

| 原片段 | 现在的家 |
|---|---|
| 参数校验 + 空 buffer 报错 | `send()` |
| DTLS 闸门 + ICE 闸门（含刷新） | `outbound_gate_open()` |
| PCM 拷贝到 engine 自有 buffer | `send()` |
| 3A 捕获阶段 | `process_capture()` |
| 帧长计算 + 零帧长拒绝 | `send()` |
| 累加器消费与残留 | `send()` |
| 编码 | `emit_frame()` |
| RTP 头（协商后 PT）+ abs-send-time 戳下 | `emit_frame()` |
| 序列化进复用 scratch | `emit_frame()` |
| SR 计数（包含只读一次的时钟） | `emit_frame()` |
| SRTP 保护 + 调度器 / 直发两条路径 | `protect_and_send()` |

### 实施期间发现的两个需要记下来的事

**1. `mark_started()` 不能随着音频初始化一起搬。**

`audio_state.audio_streams.mark_started()` 原来在 `init_video_plugins()` 里（A1 的产物），
而不是在 `init_audio_modules()` 里。两个函数的调用时机不同：

- `init_audio_modules()` 在 `init_modules_once()` 里，即 **`pre_open()`** 时跑；
- `init_video_plugins()` 在 `open()` 里，即 **open()** 时跑。

而每流的码率是「起点之后的字节数 ÷ 已过时间」——
把起点从 open() 提到 pre_open() 会把分母改掉。

实施时第一版把这一行也复制过去了（它在视频协作者里——
当时 A2 尚未接手），实施发现后**已撤回**：起点仍然留在
`init_video_plugins()` 里，并在 `init_audio_modules()` 处留了一段说明为何不搬。

> **一个小差异**：原代码里的 `mark_started` 在 `init_video_plugins()`（**open()**），
> 新代码里在 `init_audio_modules()`（**pre_open()**）。这一差异会改变每流码率的分母。
> **实施时必须以原代码为准。**

**2. 私有头不能改，所以状态必须借用。**

`audio_bitrate_current_bps_` / `audio_bitrate_ceiling_bps_` / `audio_bitrate_last_step_` 是
`engine.hpp` 里的**私有成员**，而 `stats()` 直接读它们。
公共头一字不能改（规格 §范围），所以协作者不能拥有它们，
只能**借**：`set_bitrate_state(int*, int*, time_point*)` 把三个地址交给协作者，
协作者**就地修改**引擎的成员。

这与状态的借用纪律同律：一个数字只有一个家。

### 头文为什么不含具体模块类型

头文里的 3A fallback 是**具体的** `audio3a::NullAudio3A`（它实现的是
`audio3a::IAudio3A`，而不是 seam 的 `plugins::IAudio3A`）。如果头文直接写下那个类型，
头文就会拉进整个 `audio3a` 模块，并且把具体类型的信息变化
绑到每个 include 这个头文的文件上。

解法：**类型掩藏**。 fallback 作为 `std::shared_ptr<void>` 存放，
具体的 deleter 被转换保留下来（对象恰好销毁一次）；
`audio_pipeline.cpp` 里再把它回归成 `audio3a::IAudio3A*`。

后果：头文里一个 `nimrtc::` 具体类型都没有，而守卫
`AUDIO_CONCENTRATED_SYMBOLS` 规则也因此可以是「头文不得出现」而不是
「头文里允许出现」。

### 新的守则

`tools/check_engine_layering.py` 新增 `AUDIO_CONCENTRATED_SYMBOLS`（四个符号：
`audio3a::IAudio3A` / `audio3a::NullAudio3A` / `audio3a::Config` / `audio3a::Frame`），
owner 均为 `audio_pipeline.cpp`。自测新增了四个合成用例（
「该文件命名了具体 3A 类型 → 不违规」与
「别的文件里命名 → 违规」、以及一个「注释里提到不违规」的用例。

A1 的视频规则**仍在**（验收对象中有一条判据专门检查它）。

### 选项 X 的处理

`engine_audio_frames.cpp` 的两个函数（`deliver_audio_frame_info()` /
`remote_audio_format()`）**留在原文件**，未拆下。只把文件头注释更新为
「本文件是音频的**帧查询面**；编排行为在 `audio_pipeline.cpp`」。

实施时核对过：这两个函数里没有任何 `nimrtc::` 具体模块类型，
只用 `plugins::AudioOutputFrame`（*seam* 类型），所以它们不在集中规则的计算范围内——
无需把它们一起搬过去。
