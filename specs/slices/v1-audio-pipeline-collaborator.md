# Slice: v1-audio-pipeline-collaborator

## Summary

**把音频平面的编排行为收进一个具名协作类 `AudioPipeline`，让 `engine_media.cpp` 不再既管音频又管别的。**

v1.4 补充项 A2（`docs/plan/v1.4-plan.md` §11.4.1；
`docs/plan/post-v1.4-gap-inventory.md` §5.2.2）。
架构整改计划 §4.3（D1 — engine split）与 ADR-025 的目标形态是
「`engine_impl.hpp` < 400 行，状态与行为都按关注点分入具名协作者」。
四个协作类里，本片是**最后一个**。

### 现状核实（写规格时的树状态，2026-11-28，`feat/v14-turn-tls` @ `f64e08c4`）

清单里 A2 标为「`engine_media.cpp`、`engine_audio_frames.cpp`」两个文件。实测：

| 位置 | 内容 | 行为行数 |
|---|---|---|
| `src/engine/src/engine_media.cpp` | **共 4392 行** | — |
| └ `init_audio_modules()` | 创建并接线 3A / codec / 接收管线 | **222** |
| └ `send_audio()` | PCM → 3A → 编码 → RTP → 调度器 | **356** |
| └ `on_audio_frame_decoded()` | 解码帧 → 3A 渲染 → PCM tap | 112 |
| └ `maybe_update_audio_bitrate()` | 码率自适应 | 149 |
| └ `apply_audio_bitrate()` | 码率下发 | 18 |
| └ `resolve_audio_bitrate_ceiling()` | 码率上限 | 6 |
| └ `append_audio_stream_stats()` | 音频流统计 | 72 |
| `src/engine/src/engine_audio_frames.cpp` | **共 91 行** | — |
| └ `deliver_audio_frame_info()` | 详细帧回调（spec E-1/E-2） | ~30 |
| └ `remote_audio_format()` | 协商后的远端音频格式（E-4） | ~25 |
| `src/engine/src/engine_impl.hpp` | 引擎私有状态头 | **398**（预算 400，余 2 行） |
| `src/engine/src/engine_audio_state.hpp` | **音频状态已在 `detail::AudioState`** | 已拆分 |

### 关键事实：音频的「状态」已经拆好了，「行为」没有

与 A1 同样的结论（gap inventory §5.1：「状态已完成，行为未开始」）：

- `detail::AudioState`（`src/engine/src/engine_audio_state.hpp`）持有音频计数器、
  协商结果、接收端配置、`audio_rx` 子状态等。
- **本片不搬状态**，只搬**编排行为**。

### 关键事实：A2 的规模**远小于** A1，但耦合**更深**

`engine_audio_frames.cpp` 只有 91 行 —— 它已经是「按关注点分出去」的形状。
所以本片的实际工作面是 `engine_media.cpp` 里的**四个函数**
（`init_audio_modules` / `send_audio` / `on_audio_frame_decoded` /
码率自适应三件套），合计约 **860 行**。

**但耦合更深**，体现在两处：

1. **`send_audio()` 356 行是音频路径里最长的单一函数**，它一路串起：
   参数校验 → DTLS 状态闸门 → PCM 拷贝 → 3A 处理 → 累加器 →
   编码 → RTP 头（含 abs-send-time 时间戳）→ 序列化进复用 scratch →
   SR 计数 → 调度器入队 → 冲刷累加器。
   **这条链上有 6 个「不做就错」的判据**（比如
   「码率闸门在 `tick()` 里刷新，但**必须**在 `send_audio()` 里再刷一次」，
   见 `engine_media.cpp:2018` 的注释）。
   搬移时这些判据**一个都不能丢**。
2. **`engine_audio_frames.cpp` 的两个函数依赖 `impl_->audio_state`**：
   `deliver_audio_frame_info()` 读 `impl_->audio_state.audio_rx.ssrc`，
   `remote_audio_format()` 读 `impl_->audio_state.negotiated_audio_pt`。
   这两个是**纯查询**（读状态、填结果、返回），**编排行为很少**。
   **本片是否搬它们，是个判断题** —— 见 §设计 三。

### 与 A1 的关系（本片与 A1 **串行**，且 A1 必须先做）

A1 与 A2 都改 `src/engine/src/engine_media.cpp` —— **写集重叠**，
两片**必须串行**。gap inventory §5.2 的排序建议是
「`VideoPipeline` 和 `RtcpProcessor` 相对独立，可先做；
`AudioPipeline` 应排在 §1 音频接线之后」——
§1（音频接线 / D1）已在 v1.4 内落地，前置已满足。

**A1 先做**：A1 搬走视频之后，`engine_media.cpp` 会**瘦下来**，
本片面对的是一个已经清爽的音频面。
反过来（本片先做）则 A1 要在一个混着音视频的 4392 行文件里定位视频段落。

**本片的写集与 A1 共享**：`engine_media.cpp` / `engine_impl.hpp` /
`src/engine/CMakeLists.txt` / `tools/check_engine_layering.py`。
**这是串行的直接原因**，也是版本计划里 A1、A2 排在同一版本的原因。

## 目标

**`AudioPipeline` 成为引擎音频行为的唯一具名归属；引擎类只保留回调入口。**

1. 新建 `src/engine/src/audio_pipeline.hpp` / `audio_pipeline.cpp`：
   - header **不含任何具体 `nimrtc::` 模块类型**（与
     `src/engine/src/rtp_packetizer.hpp` / `src/engine/src/rtcp_processor.hpp` 同一纪律）；
   - 承载音频的**编排行为**：`init_audio_modules()` 的子系统创建与接线、
     `send_audio()` 的编码链路、3A 渲染、
     码率自适应（ceiling / maybe_update / apply）。
2. `engine_media.cpp` 里的**引擎成员函数保留签名**
   （它们是 `NimRTCEngine` 的私有方法或公共 API），
   但函数体缩减为「把参数转交给 `impl_->audio_pipeline`」。
3. **状态不搬**：`detail::AudioState` 已经在 `src/engine/src/engine_audio_state.hpp`，
   本片**不动**它。`AudioPipeline` 持有对它的**引用**。
4. `engine_impl.hpp` 的行数**不得增长**（现在是 398，预算 400）。
5. `engine_audio_frames.cpp` 的两个函数按 §设计 三的判断处理。

### 与其它片的边界（本片**不做**）

- **不做** 任何**音频行为变更** —— 本片是**纯搬移 + 收口**。
  音频的 wire 格式、编码参数、DTX 行为、3A 链、
  码率自适应策略、绝对发送时间戳的语义**全部保持不变**。
  「搬移后行为等价」是本片唯一的正确性判据。
- **不做** `detail::AudioState` 的拆分或改名 —— 状态已经拆好了。
- **不做** `VideoPipeline`（A1）—— A1 已先做完；本片**不碰**视频代码。
- **不做** 公共头变更 —— `src/engine/include/nimrtc/engine/engine.hpp`
  **一个字都不改**（协作类是**私有**的）。
  若实施中发现必须改公共头，**停下来**写 ADR。
- **不做** 引入新依赖。
- **不做** 音频设备泵（device pump）的搬迁 ——
  gap inventory §5.2.2 提到设备泵属于 D1 的
  只读 `src/engine/src/engine_audio_pump.cpp`；
  本片**不碰**设备层。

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

上述写集里几个需要说明的边界：

- `tests/CMakeLists.txt` — 只允许**追加**一个
  `test_engine_audio_pipeline` 注册块，**不得**触碰其它已有 target。
- `tools/check_engine_layering.py` — 新增音频符号级集中规则
  （§设计 四），**不得**放宽既有守则。
  **注意**：A1 已加了一条视频集中规则，本片加的是**平行的**一条，
  不是替换它。
- `src/engine/src/engine_audio_state.hpp` — **不在写集里**（状态不搬）。
  若实施中发现必须改它，**停下来**。

只读参考（本片不改）：

- 只读 `src/engine/src/rtp_packetizer.hpp` —— 协作类模板。
- 只读 `src/engine/src/rtcp_processor.hpp` —— A3 的先例（已落地于 `v5`）。
- 只读 `src/engine/src/video_pipeline.hpp` —— **A1 的产物**（若 A1 已落地）。
  本片照它的形状写，并与之**保持一致**（两个协作类的纪律要一样）。
- 只读 `src/engine/src/engine_audio_state.hpp` —— 音频状态，**不搬**。
- 只读 `src/engine/src/engine_impl.hpp` 的协作者表 —— 本片要加一行。
- 只读 `src/engine/include/nimrtc/engine/engine.hpp` —— 公共头，**不改**。
- 只读 `src/modules/audio3a/**` —— 音频模块，**不改**。
- 只读 `src/modules/audio_rx/**` —— 音频模块，**不改**。
- 只读 `src/modules/audio_device/**` —— 音频模块，**不改**。
- 只读 `src/plugins/include/nimrtc/plugins/audio3a.hpp` ——
  3A seam（`plugins::IAudio3A`）。
- 只读 `tests/test_engine_audio_device.cpp` —— 已有音频回归用例。
- 只读 `tests/test_engine_call_state.cpp` —— 已有音频回归用例。
- 只读 `docs/plan/v1.4-plan.md` §11.4.1 —— 规划出处。
- 只读 `docs/plan/post-v1.4-gap-inventory.md` §5.2.2 —— 规划出处。

> 若实施中发现必须改公共头，**停下来**写 ADR。

## 设计

### 一、`audio_pipeline.hpp` 的纪律（照抄 `src/engine/src/rtp_packetizer.hpp` / A1）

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

**与 A1 的对称性**：`VideoPipeline` 与 `AudioPipeline` 是**一对**，
纪律、文件命名、方法命名风格、header 注释结构**都应一致**。
评审时应当把两片放在一起看。

### 二、`send_audio()` 的搬法（本片最需要小心的地方）

`send_audio()`（356 行）的链路：

| 段 | 内容 | 搬移时的风险 |
|---|---|---|
| 参数校验 | 空 buffer / 帧长不合法 | 低 |
| **DTLS 状态闸门** | 未 Connected 则拒绝并上报 | **高**：闸门的刷新时机 |
| PCM 拷贝 | 进引擎自有 buffer | 低 |
| **3A 处理** | `IAudio3A::process` | 中：回调语义 |
| **累加器** | 攒够一帧才发 | **高**：跨调用状态 |
| 编码 | 插件 seam | 中 |
| RTP 头 | 载荷类型（**协商后的**）、abs-send-time | **高**：用的是协商值不是配置值 |
| 序列化 | 复用 scratch，零分配 | **高**：性能契约 |
| SR 计数 | Sender Report 的发送者信息 | 中 |
| 调度器入队 | 有调度器走调度器，无则直发 ICE | **高**：两条路径都要在 |
| 冲刷累加器 | 每整帧一个 RTP 包 | 中 |

**必须逐条核对的判据**（这些是「搬错了也不会立刻报错」的地方）：

1. **DTLS 闸门必须在 `send_audio()` 里再刷一次**，
   不能只靠 `tick()`（`engine_media.cpp:2018` 的注释明说这一点）。
   少了这一步，ICE 断开到 DTLS 告警之间会有窗口，
   RTP 包会到达一个拒绝一切的 transport。
2. **RTP 载荷类型必须用协商后的**（`negotiated_audio_pt`），
   不是 `config_.audio_codec.payload_type`。
3. **abs-send-time 的时钟读数只取一次**，
   同时服务绝对发送时间戳与 Sender Report（`engine_media.cpp:2174`）。
   读两次会让 SR 与媒体包的时间戳不一致。
4. **序列化必须写进引擎的复用 scratch**，
   不能改成每包新分配 —— 那会破坏 Phase 3 §3.5 的零分配契约。
5. **调度器有/无两条路径都要在**。

**这五条应该出现在 `audio_pipeline.cpp` 的注释里**，
而不只是在本规格里 —— 因为下一个读这段代码的人需要知道
「这里为什么要在 send_audio 里再刷一次闸门」。

### 三、`engine_audio_frames.cpp` 的两个函数：搬还是不搬

**判断题**，两个选项：

| 选项 | 做法 | 优点 | 缺点 |
|---|---|---|---|
| **X** | 两个函数**留在原文件**，只把 `impl_->audio_state` 的读取改成经由协作类 | 改动面最小；这两个函数是**纯查询**，不是编排 | 文件名与内容不符（`engine_audio_frames.cpp` 里的函数不搬） |
| **Y** | 两个函数**搬进** `audio_pipeline.cpp`，原文件删除 | 「音频行为归 AudioPipeline」这句话**字面为真** | 改动面大；`deliver_audio_frame_info()` 是**公共 API 的实现**（`AudioFrameInfo` 是 P1 公开 SDK 的一部分），搬动它要确认公开头的行为不变 |

**本片选 X**，理由：

- 这两个函数是**纯查询**（读状态 → 填结果 → 返回），
  没有编排行为 —— 编排的定义是「决定调用谁、什么时候调用」，
  这两个函数不决定任何东西。
- `deliver_audio_frame_info()` 触碰 `AudioFrameInfo`，
  而 `AudioFrameInfo` 是**公开 SDK 类型**（P1 公开 SDK），
  搬动它的实现要额外核对公开面的行为，风险收益比不划算。
- 「行为归协作类、状态归 `AudioState`」这条线**没有因此被破坏**：
  这两个函数读的是**状态**，不是编排。

**但**：`engine_audio_frames.cpp` 的文件头注释要更新，
说明「本文件是音频的**帧查询**面；编排行为在 `audio_pipeline.cpp`」，
免得下一个读者以为这里漏搬了。

### 四、新增守则（`tools/check_engine_layering.py`）

**本片新增第六条**：**音频具体类型的集中规则**。

**具体规则**：音频侧的具体类型
（`plugins::IAudio3A` 的具体实现、`plugins::IAudioDecoder` /
`plugins::IAudioEncoder` 的具体实现、`nimrtc::audio3a::` 命名空间下的
具体类型名）
**只能在 `audio_pipeline.cpp` 里被命名**，
其它引擎文件一律不得出现。

**与 A1 的关系**：A1 加的是**平行的**第五条（视频），
本片加的是音频那条。两条**并存**，一条都不能被另一条顶掉。

**注意**：`engine_media.cpp` 里现有的音频类型引用**必须一起搬走**，
否则守则会立刻失败。这是「搬移 + 加规则」必须同片完成的原因。

**关于 `engine_audio_frames.cpp`**：它**不在**集中规则的管辖范围内，
因为它用的是 `plugins::AudioOutputFrame`（**seam 类型**，不是具体实现）。
集中规则管的是**具体实现类型**，seam 类型到处都能用。
若实施中发现 `engine_audio_frames.cpp` 引用了具体类型，
说明它有编排行为，**那就要考虑选项 Y** ——
此时**停下来**评估，不要硬套。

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

与 A1 的 `VideoPipeline` **完全对称**：持有**引用**，不拷贝、不接管所有权。
理由与 A1 相同：两处状态会分叉是最难查的一类 bug。

### 六、`engine_impl.hpp` 的行数预算

现状 **398 行**，预算 **400**。本片要加一个成员
（`detail::AudioPipeline audio_pipeline;`），
所以**必须**同时把至少等量的行挪出去。

**但 A1 已经挪过一次了** —— 到本片开始时，`engine_impl.hpp` 的行数是
**A1 搬移后的值**（判据 9 要求 A1 把它压到 ≤398）。
所以本片的基准是「**A1 交付时的行数**」，不是 398。
规格实施时读 `engine_impl.hpp` 的当前行数，
把它记进「实施发现」，并以它为基准。

**基准已核实（2026-12-01，A1 落地后）**：A1 交付时
`src/engine/src/engine_impl.hpp` 是 **400 行**（按 `check_engine_layering.py`
的 `wc -l` 量法，即**恰好等于** `STATE_HEADER_MAX_LINES = 400` 的预算上限，
**零余量**）。
本片**不得增长** —— 判据 11 的「不大于 A1 交付时的行数」即 400 行。

⚠️ **零余量意味着本片必须先挪出再加入**：
加一个 `detail::AudioPipeline audio_pipeline;` 成员（哪怕只是一行）
就必须同时挪走至少等量的行，否则 `check_engine_layering.py`
的行预算规则立刻失败。

**挪法**（至少要挪够行数）：
- 音频平面**只被音频侧用**的成员（`audio_codec_`、`audio_sender_`、
  `audio_receiver_`、`audio_3a_` 等）移进 `detail::AudioState`
  或移进 `AudioPipeline` 自身；
- 相应的前向声明与 include 随之减少。

### 七、验收测试的落法

`tests/acceptance/v1-audio-pipeline-collaborator/acceptance.test.cjs`，
沿用只读 `tests/acceptance/v1-rtcp-processor-collaborator/acceptance.test.cjs`
与 A1 的形状：

- 静态断言：新文件存在、`AudioPipeline` 类名与命名空间对、
  `engine_media.cpp` 里的音频函数已拆分（**没有单个音频函数超过 200 行**）、
  `engine_impl.hpp` 行数**不大于 A1 交付时的行数**、
  `audio_pipeline.hpp` **不含**具体 `nimrtc::` 模块类型、
  `engine_audio_frames.cpp` 的文件头注释已更新、
   `CHANGELOG.md` 有条目、规格的实施发现已填。
- 真跑：`python tools/check_engine_layering.py --verbose`、
  `--self-test`、只读 `scripts/api_freeze_scan.js`、
  只读 `scripts/check_api_manifest.py`、`ctest -R 'Audio|audio'`。
- 判据「行为等价」由门禁②的**全量 build + ctest** 腿覆盖。

## 验收标准

### 一、协作类存在且形状正确

1. `src/engine/src/audio_pipeline.hpp` 与 `audio_pipeline.cpp` 存在。
2. `AudioPipeline` 在 `nimrtc::engine::detail` 命名空间下。
3. `audio_pipeline.hpp` **不含任何具体 `nimrtc::` 模块类型**
   （无 `nimrtc::audio3a::`、无具体的 `IAudio3A` / `IAudioDecoder` /
   `IAudioEncoder` 实现类型）。
4. `audio_pipeline.hpp` 的文件注释写明它与
   `nimrtc::audio3a` 模块 / `plugins::IAudio3A` seam 的区别。
5. `AudioPipeline` 持有 `detail::AudioState` 的**引用**，不拷贝状态。
6. `AudioPipeline` 与 A1 的 `VideoPipeline` **纪律一致**
   （header 不含具体类型、持有状态引用、命名空间相同）——
   有测试或评审记录确认这一点。

### 二、搬移到位

7. `engine_media.cpp` 里**没有**单个音频函数超过 **200 行**
   （`send_audio()` 的 356 行必须被拆开）。
8. `engine_media.cpp` 里的音频引擎成员函数**保留签名**
   （`init_audio_modules` / `send_audio` / `on_audio_frame_decoded` /
   `maybe_update_audio_bitrate` / `apply_audio_bitrate` /
   `resolve_audio_bitrate_ceiling` / `append_audio_stream_stats`），
   函数体是转交。
9. **`send_audio()` 的五条判据**（§设计 二）在 `audio_pipeline.cpp`
   里**有对应注释**（DTLS 闸门再刷一次、协商后的载荷类型、
   时钟只读一次、复用 scratch、调度器两条路径），
   且**行为等价**（既有音频回归用例全绿）。
10. `engine_audio_frames.cpp` 的两个函数**仍在该文件**
    （选项 X），且该文件的**文件头注释已更新**，
    说明编排行为在 `audio_pipeline.cpp`、本文件是帧查询面。
11. `engine_impl.hpp` 的行数**不大于 A1 交付时的行数**
    （不只是「小于 400」）；A1 交付时的行数是 **400**（见 §设计 六）。

### 三、守则

12. `tools/check_engine_layering.py` 新增音频符号级集中规则，
    且**既有的守则一条都没被放宽**：
    `git diff tools/check_engine_layering.py` 里**没有**任何
    `EXEMPT_MODULES` / `CONCENTRATED_SYMBOLS` /
    `TRANSPORT_CONCENTRATED_SYMBOLS` / `STATE_HEADER_MAX_LINES`
    的**放宽**改动（新增条目可以有）。
13. **A1 加的视频集中规则仍在**（没有被本片顶掉）。
14. `python tools/check_engine_layering.py` 退出码 0。
15. `python tools/check_engine_layering.py --self-test` 退出码 0，
    且新增了**至少一个**针对音频新守则的用例
    （一个「该文件里命名具体音频类型 → 允许」、
    一个「别的文件里命名 → 违规」的合成用例）。

### 四、不回归

16. **行为等价**：全量 `ctest` 绿；既有音频回归用例
    （`test_engine_audio_device` / `test_engine_call_state` 等）不受影响。
17. **公共头零改动**：`git diff src/engine/include/` 为空。
18. 只读 `scripts/api_freeze_scan.js` 通过（公共面无新增）。
19. 只读 `scripts/check_api_manifest.py` 通过（未新增公共头）。
20. `detail::AudioState`（`src/engine/src/engine_audio_state.hpp`）**未被修改**。
21. `src/modules/audio3a/**`、`src/modules/audio_rx/**`、
    `src/modules/audio_device/**` **零改动**。
22. `src/modules/srtp/**`、`src/plugins/**`、`src/modules/dtls/**`
    **零改动**（那些是 A6/A7/A8 的写集）。
23. **视频侧零改动**：`src/engine/src/video_pipeline.*`
    **未被修改**（那是 A1 的产物，本片只读）。

### 五、文档

24. `CHANGELOG.md` 有条目，且如实描述为
    「音频编排行为收口到 `detail::AudioPipeline`（行为等价，无功能变更）」——
    **不得**写成「新增音频功能」。
25. `src/engine/src/engine_impl.hpp` 的**协作者表**
    加了 `AudioPipeline` 那一行。
26. 本规格的「实施发现」章节已填，且记录了：
    拆成了哪几个方法、`send_audio()` 拆开后各段去了哪、
    `engine_impl.hpp` 挪出了哪几行、A1 交付时的行数基准。

## 归属

**`version/v6`**（v6 定位：Gate A 收尾，dependsOn `v5`）。
`v5` 已于 2026-11-28 交付（tag `plan-1795166129234/v5`）。

**前置**：
- **A1（`v1-video-pipeline-collaborator`）必须先落地** ——
  两片共享 `engine_media.cpp` / `engine_impl.hpp` /
  `src/engine/CMakeLists.txt` / `tools/check_engine_layering.py`，
  **写集重叠，必须串行**。
  本片面对的是一个**已经把视频搬走**的 `engine_media.cpp`。
- A3（`v1-rtcp-processor-collaborator`）已交付于 `v5`。
- A4（TransportManager 七片）已交付于 `v5`。
- §1（音频接线 / D1）已在 v1.4 内落地 —— gap inventory §5.2.2
  的前置已满足。

**并行关系**：
- 与 **A6/A7**（`v1-gm-srtp-backend`）：写集**完全不相交**，可并行。
- 与 **A8**（`v1-gm-srtp-profile`）：写集**完全不相交**，可并行。
- 与 **A1**：**串行**（A1 在前）。

**交付后**：A1–A8 八项**全部**关闭，
`v1.4.0` 的 tag hold 解除条件满足。

## 实施发现

本片已落地：音频平面的编排行为收口到 `detail::AudioPipeline`，行为等价，
无功能变更。

### 拆成了哪几个方法

音频平面的**编排行为**住进 `detail::AudioPipeline` 的七个具名方法
（引擎侧同名成员函数保留签名，函数体变成转发器）：

| 引擎侧函数 | 协作者方法 | 职责 |
|---|---|---|
| `init_audio_modules()` | `init_audio_modules()` | 3A / codec / 接收管线的创建与接线，`NullAudio3A` 兜底 |
| `send_audio()` | `send_audio()` | 采集 → 3A → 累加 → 编码 → RTP → SRTP → 调度器 / ICE |
| `on_audio_frame_decoded()` | `on_audio_frame_decoded()` | 解码帧计数、3A render 参考、设备路径、render clock |
| `resolve_audio_bitrate_ceiling()` | `resolve_audio_bitrate_ceiling()` | 码率上限解析 |
| `maybe_update_audio_bitrate()` | `maybe_update_audio_bitrate()` | BWE 联动自适应步进 |
| `apply_audio_bitrate()` | `apply_audio_bitrate()` | 把新码率推进运行中的编码器 |
| `append_audio_stream_stats()` | `append_audio_stream_stats()` | 逐流统计投影 |

外加一个只读访问器 `concrete_3a_handle()`（供 `engine.cpp` 的
`impl_->audio3a_concrete.reset()` 拿类型擦除句柄）。

### `send_audio()` 拆开后各段去了哪

原本 356 行的一段函数按五条判据（§设计 二）保持原序：

1. 错误上报 lambda（`report_error`）留在 `send_audio()` 开头；
2. 两条闸门（DTLS、ICE send gate）原地保留 —— 判据 1「DTLS 闸门再刷
   一次」与判据 2「协商后的载荷类型」逐条带着注释搬过来；
3. PCM 拷进 scratch → 3A（插件 seam 优先、`NullAudio3A` 兜底）→
   累加器 → 按帧取出 —— 各段原地保留；
4. 编码失败路径（A-8：计数 + 节流上报 + 序列号留隙、媒体时钟继续走）
   原地保留；
5. RTP 头（协商载荷类型）、abs-send-time（判据 3「时钟只读一次」，
   同一次读取同时喂 SR 的 `audio_last_send_unix_us`）、
   `detail::RtpPacketizer` 序列化进 scratch（判据 4）、
   SRTP / 调度器两条路径（判据 5）原地保留。

搬移是**机械的**：`send_audio()` 的五条判据注释原样出现在
`audio_pipeline.cpp`，行为等价由既有音频回归用例 + 全量 `ctest` 覆盖。

### `engine_impl.hpp` 挪出了哪几行

- `#include <nimrtc/audio3a/audio3a.hpp>`（具体 3A 模块头）从
  `engine_impl.hpp` 挪进 `audio_pipeline.cpp` —— 具体类型只在协作者
  的 .cpp 里命名（守则 `AUDIO_CONCENTRATED_SYMBOLS` 强制）。
- `Impl::audio3a_concrete` 成员从**具体** `unique_ptr` 改为**类型擦除**
  `std::shared_ptr<void>`：对象由 `AudioPipeline` 持有，`close()` 只丢
  引擎侧那一份引用（`engine.cpp` 原行不变）。
- 协作者表（文件头）加了 `AudioPipeline | audio_pipeline.hpp` 一行。

### 行数基准

A1 交付前 `engine_impl.hpp` 是 **400 行**（§设计 六 的判据 11 基准）；
A1 交付时实测 **398 行**（`860c2f16` 引入 `video_pipeline.hpp` 那一刻）。
A2 交付时实测 **389 行**（`4df5b30b` 引入 `audio_pipeline.hpp` 那一刻）——
不大于判据 11 的 400 行上限，也不大于 A1 交付值。

本片从 `engine_impl.hpp` 净挪出的行数：400 → 389，即 **11 行**（含 A1 已
挪走的 2 行）。
