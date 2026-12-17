# Slice: e-p1-lowlatency-encoder

## 目的
把低延迟编码所需的关键参数暴露为可配置项（无 B 帧、切片编码、丢帧策略、
关键帧最短间隔），供 `teleop` 一类的闭环控制场景使用。

## 现状核实（写规格时的树状态，main @ db4f5ae）

- **已在**：`video_bitrate_control` 模块与 `plugins::IVideoCodec` 的参数集已有
  码率/关键帧相关参数（VA-API 可强制 IDR、AMF 有界提交 FIFO）。
- **缺**：无 B 帧、切片（slice）编码、最大帧丢弃策略这些低延迟参数没有统一入口。

## 范围
要改的：
- `src/plugins/include/nimrtc/plugins/video_codec.hpp`（参数结构体新增字段）
- `src/modules/video_bitrate_control/**`
- `docs/api/public_headers.manifest`（新公共头，ADR-015）
- `tests/test_api_classification.cpp`（API 头计数基线 215 → 216）
- `CHANGELOG.md`（记录新公共头）
- `tests/acceptance/e-p1-lowlatency-encoder/**`（本切片的验收套件）

只读参考：
- 只读 `src/modules/h264/`、`src/modules/h265/` 的参数消费点

## 需求
1. 参数结构体新增 `max_b_frames`（默认 0 = 无 B 帧）、`slice_mode`、
   `drop_frame_policy`、`min_keyframe_interval_ms`；
2. 后端不支持某参数时，要么接受并忽略（明确文档化），要么 `kErrUnsupported`，
   不得静默改变语义；
3. 默认值保持现有行为不变。

## 验收标准
1. 默认值下所有现有编码器测试不变；验证方式：回归单测。
2. 设置 `max_b_frames = 0` 后编码器参数集里无 B 帧；
   验证方式：单测断言参数透传。
3. 不支持切片编码的后端返回明确错误或文档化忽略；
   验证方式：单测用 stub 编码器断言。

## 设计

**字段放哪**：四个低延迟字段加在 `plugins::VideoEncoderParams` 上
（引擎推给编码器的那份唯一参数集），而不是 `VideoCodecConfig`。
理由：它们是运行期策略，会随场景变化，而 config 是 open 时的协商结果。

**默认值即旧行为**：`max_b_frames=0`、`slice_mode=kAuto`、
`drop_frame_policy=kNone`、`min_keyframe_interval_ms=0`。一个完全忽略这些字段
的后端，编出来的码流与改动前逐字节一致。

**诚实的降级规则**（`resolve_low_latency`）：
- *可以安全忽略*的（切片布局、关键帧下限）→ 丢弃、复位为后端默认值，
  并在 `ignored_mask` 里报告，状态仍为 `kOk`；
- *不可忽略*的（B 帧、丢帧策略）→ 拒绝，`kErrUnsupported`，在
  `rejected_mask` 里指出是哪一项。忽略它们会静默改变码流语义。
- `strict` 模式把安全忽略也升级为拒绝。

**为什么放在 `video_bitrate_control`**：这个模块已经是「视频策略」的归属地
（ladder、floor、keyframe budget 都在这里），低延迟 profile 是同类的策略，
而不是引擎编排。

**未改动的**：没有改任何后端实现，也没有改引擎；本片只提供参数面与策略。

## 风险
1. 新字段扩展公共头 → API 版本需要评估；应对：只做增量字段并走 ADR-015 的兼容性判定。
