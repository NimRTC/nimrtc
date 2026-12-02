# ADR-083：编解码器码率必须可配置 —— 消除 1 Mbps 硬编码探针

**状态**：已决（2026-12-02）· 已落地
**日期**：2026-12-02
**相关**：ADR-015（API 稳定性）、ADR-025（引擎分层）、
`specs/slices/v1-video-pipeline-collaborator.md`（判据 14：公共头零改动）

## 背景来源

审计 `v1-video-pipeline-collaborator` 时发现：`VideoPipeline::init_codec()` 里

```cpp
const std::uint32_t want_bitrate_bps = 1'000'000;
```

这个常量同时扮演两个角色：

1. **B1 能力探针**（`:878`）：`caps.accepts_bitrate(want_bitrate_bps)` ——
   用来在 `open()` 时拒绝能力不足的编解码器；
2. **编码器初始码率**（`:683`）：`cfg.bitrate_bps = want_bitrate_bps;` ——
   这是真正下发给插件的码率。

两个角色都不属于用户：宿主无法表达「我要 20 Mbps 的 4K 流」，
`EngineConfig` 只有 `video_width/height/fps` 和 BWE 的
`video_start_bitrate_bps`（那是 ladder 的顶格，不是编码器的配置码率）。
于是一个只支持 1 Mbps 的编码器会被 B1 判为合格并成功 `open()`，
而宿主实际要的是高码率流 —— B1 的「open 就拒」对高码率场景失效。

## 两难的边界

这是 A1 协作切片，规格明确写着：

> **不做**：任何公共头文件 —— `src/engine/include/nimrtc/engine/engine.hpp` ——
> 的任何字段改动。协作类是 `NimRTCEngine` **私有的**……
> 实施中若发现必须改公共头，**停下**，写 ADR。

而判据 14 又钉住了「公共头零改动」。所以本 ADR 是改公共头的**前置条件**；
ADR 通过后，判据 14 的「零改动」语义需要随 ADR 更新（判据本身改为
「公共头改动仅限本 ADR 授权的字段」，并允许 `engine.hpp` 进写集）。

## 决策

在 `EngineConfig` 增加一个新字段：

```cpp
/** The encoder's requested bitrate in bits per second.
 *
 *  0 (the default) keeps the legacy 1 Mbps probe and is fully
 *  backward-compatible.  A non-zero value is used both as the
 *  B1 capability probe and as the encoder plugin's initial bitrate,
 *  so `open()` rejects a codec that cannot meet the requested rate. */
std::uint32_t video_bitrate_bps = 0;
```

选项与理由：

- **字段名 `video_bitrate_bps`**：与既有 `audio_bitrate_bps` / `video_start_bitrate_bps`
  的命名风格一致；不复用 `video_start_bitrate_bps`，因为那是 BWE ladder 的顶格，
  用户设置它并不等于「编码器必须以这个码率开」。
- **默认 0 = 保持 1 Mbps**：兼容既有调用者；不破坏任何已发布的 profile。
- **既作探针又作下发值**：保证「B1 检查的码率」和「编码器实际用的码率」
  是同一个值，杜绝二者漂移。
- **不改插件接口**：`plugins::VideoCodecConfig::bitrate_bps` 已经存在，
  只是之前被 1 Mbps 填入；现在填入用户请求值。

## 兼容性与影响面

- **ABI/API**：`EngineConfig` 是 header-only 的稳定类型，新增带默认值的字段
  是源码兼容的；二进制布局变化属于 ADR-015 允许的版本化变更。
- **公共头清单**：`docs/api/public_headers.manifest` 记录的是头文件**路径**集合，
  `engine.hpp` 本来就在清单里，所以本改动**不增加/删除头文件**，manifest 不变。
- **验收写集**：`engine.hpp` 与 `video_pipeline.cpp` 一起进入
  `v1-video-pipeline-collaborator` 的 `WRITE_SET`；判据 14 同步更新为
  「公共头只改本 ADR 授权的 `video_bitrate_bps` 字段」。

## 后果

- 高码率配置不再被 1 Mbps 探针误接受：`open()` 会用宿主请求的码率做 B1 检查。
- 未设置的宿主行为完全不变。
- 需要一条回归测试：请求一个超过 codec `max_bitrate_bps` 的码率，
  `open()` 必须在能力检查阶段拒绝，而不是在编码时才失败。

## 备选方案（被否决）

- **用 `video_start_bitrate_bps` 代替新字段**：语义错误 —— 那是 BWE ladder
  的顶格，且默认为 0（表示「没有控制器」），不能表达「编码器必须以 X 开」。
- **只改探针、不下发值**：会让「检查通过」和「实际使用」脱钩，
  重蹈本次缺陷的覆辙。
- **放宽 B1、不在 `open()` 检查码率**：违背 B1「open 就拒」的设计。
