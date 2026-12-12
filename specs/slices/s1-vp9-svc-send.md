# Slice: s1-vp9-svc-send

## Spec

**S1（1.4.x / v1.4x-svc-send-and-gm-interop-plan）：VP9 发送侧 SVC ——
一个 **VP9** 编码器至少产出**两个空间层**（libvpx 的 spatial layers，
经 `VP9E` 的 SVC 参数配置），把 **SS（Scalability Structure）** 数据写进
RFC 9559 的 payload descriptor，并且**每层都有对应的 encoder**。
已有的接收侧解析器（`src/modules/vp9/include/nimrtc/vp9/接收侧解析头 (svc header)`、
`src/modules/vp9/src/接收侧解析实现 (svc impl)`）是本片的**验收裁判**：
发送端产出的流必须能**解到所请求的层为止**，**上下切换不冻结**，并**报告实际解的层**。**

来源：只读 `docs/plan/v1.4x-svc-send-and-gm-interop-plan.md` §2 S1、
§3 writeset、§4 S1 DoD、§5 S1-1（默认：至少两层）。

本片是 `v1.4.x` 线上 SVC 发送的第一片，与 R6（SVC 接收）**互为对侧**：
R6 交付了「接收端解到请求层为止」，本片交付「发送端真的产出可被这样解的层」。

## Summary

**VP9 发送：至少两个空间层，SS 写进 payload descriptor，每层一个 encoder；
接收侧解析器是验收裁判。**

## 背景

- R6 只做了**接收**半：`接收侧解析头 (svc header)` / `接收侧解析实现 (svc impl)` 能解析 SS 与 dependency 闭包，
  并按请求层选择要解的层。R6 的头文件明确写了发送侧不在其范围。
- `libvpx_vp9_codec.cpp` 今天是**单层**编码器：`open()` 只配置一个
  `vpx_codec_enc_cfg_t`，`encode()` 每帧产出一个 access unit，
  没有任何 `VP9E_SET_SVC*` 控制，也没有 SS 数据。
- vendored libvpx 已在树里（`NIMRTC_MODULE_VP9` 为 ON），
  所以本片**不需要**引入新的第三方依赖（L5 不受影响）。
- 软件编解码器在 `src/modules/vp9/src/libvpx_vp9_codec.cpp`，
  插件适配在 `src/modules/vp9/src/codec_plugin.cpp`。

## 目标

1. 编码器配置 libvpx 的**空间分层**（`VP9E_SET_SVC` +
   `VP9E_SET_SVC_PARAMETERS`，每层的分辨率与目标码率）。
2. **至少两个空间层**（S1-1 的默认值）。不为了「看起来完整」而虚构第三层。
3. **每层一个 encoder**：层 i 的输出由层 i 自己的编码状态产生，
   不是把一整帧缩放后冒充（层间参考必须是真的）。
4. **写 SS 数据**：每帧的 RFC 9559 payload descriptor 里
   `V`（`kScalabilityDataPresent`）置位，SS 结构（`n_s`、每层分辨率、
   依赖位）与发送端的层配置**一致**。
5. 层 ID 写进 descriptor 的 layer info：`SID` 与该帧所属层一致，
   `D`（inter-layer dependency）在层 i > 0 时置位。

## 与其它片的边界（本片**不做**）

- **不做** 引擎接线（S2）：本片只改 VP9 模块内部，不碰 `src/engine/**`。
- **不做** SDP / 协商（S2）：`a=fmtp`、`scalability_mode` 与 `src/modules/sdp/**`
  归 S2，本片不写。
- **不做** AV1 SVC、VP8 SVC（§6 已记为不做 / 推迟，附理由）。
- **不做** 浏览器 simulcast（B1–B4）。
- **不做** 阶梯拆分（S3）与测量（S4）。
- **不做** 接收侧解析器的语义改动：`接收侧解析头 (svc header)` / `接收侧解析实现 (svc impl)` 是**裁判**，
  不是本片要改的对象；若发现解析器有 bug，**停下来问**，不在本片顺手改。
- **不做** 公共头破坏性改动：所有新符号 additive。

## 范围

- `src/modules/vp9/src/libvpx_vp9_codec.cpp`（多层编码器：SVC 参数、每层 encoder）
- `src/modules/vp9/src/svc_writer.cpp`（**新增**：descriptor + SS 写出）
- `src/modules/vp9/include/nimrtc/vp9/svc_writer.hpp`（**新增**：写出侧的公共表面）
- `src/modules/vp9/src/codec_plugin.cpp`（把分层的编码结果交给 descriptor 写出）
- `src/modules/vp9/tests/test_vp9_svc_send.cpp`（**新增**：合成 SS + 真实 libvpx 输出）
- `src/modules/vp9/tests/test_vp9_svc_send_switch.cpp`（**新增**：切换测试）
- `src/modules/vp9/CMakeLists.txt`、`src/modules/vp9/tests/CMakeLists.txt`（构建接线）
- `src/third_party/libvpx/**`（vendored libvpx 构建包装修复：rtcd 生成与 CRLF 处理、生成的头文件）
- `src/plugins/include/nimrtc/plugins/video_codec.hpp`（VideoCodecStats 新增每层统计与 SVC 发送控制面）
- `docs/api/public_headers.manifest`
- `tests/test_api_classification.cpp`（公开头分类登记）
- `CHANGELOG.md`（ADR-015：新增公共头的变更记录条目）

> **只读清单**：
>
> - 只读 `src/modules/vp9/include/nimrtc/vp9/接收侧解析头 (svc header)` —— 本片的**验收裁判**，不由本片修改
> - 只读 `src/modules/vp9/src/接收侧解析实现 (svc impl)` —— 同上
> - 只读 `src/modules/vp9/tests/test_vp9_接收侧解析实现 (svc impl)` —— 同上，接收侧的基线
> - 只读 `src/engine/**` —— 引擎接线是 S2
> - 只读 `src/modules/sdp/**` —— S2 拥有

## 设计

### libvpx 的空间分层

libvpx 的 VP9 编码器用三组控制配置 SVC：

- `VP9E_SET_SVC`：打开 SVC（参数：`spatial_layers > 1`、`temporal_layers`）。
- `VP9E_SET_SVC_PARAMETERS`：每层的 `Vp9SvcConfig` / `Vp9SvcConfig` 参数
  （每层的目标分辨率与目标码率）。
- `VP9E_SET_SVC_LAYER_ID`：每帧告诉编码器「这一帧属于哪一层」。

配置顺序是 libvpx 的契约：`vpx_codec_enc_init` → 应用控件 → 首帧。
`g_w` / `g_h` 是**最高层**的分辨率，低层由 SVC 参数缩放。

已知的 libvpx 怪癖（写进实现时的注释，不靠记忆）：

- 空间层的分辨率必须**逐层可整除**（libvpx 会拒绝不合法比例）；
- 层数变化不能在不重新初始化的情况下中途改（切换是在**已声明的层**之间选，不是改层数）；
- `cfg.ts_target_bitrate` / `cfg.layer_target_bitrate` 的数组长度是
  `VPX_TS_MAX_LAYERS`，只填前 `spatial_layers` 项。

### 每层一个 encoder

「每层一个 encoder」指的是**每层的编码状态是独立的**：
层 i 的参考帧与层 i-1 不同，层 i 的解码不依赖层 i+1。
实现上这是 libvpx 的 SVC 模式**本身**的语义（一个 codec 实例、每层一组编码状态），
本片不去手工拆成 N 个 `vpx_codec_ctx_t` 再拼包 —— 那样层间参考就断了，
接收侧的解码就不再是「解到请求层为止」。

**注意**：这是规格里唯一允许的实现自由度。如果 libvpx 的 SVC 模式
不能满足「每层独立 encoder」的验收（例如层间参考不成立），
**停下来问**，不要自己改成 N 个实例。

### SS 数据的写出

每帧（或每个 SS 变化点）写出 payload descriptor：

```
first octet: P | L | B | E | V        (关键帧时 P=0)
picture id:  I + 7/15 bit
layer info:  TID | U | SID | D         (L=1)
SS data:     N_S | Y | G ...           (V=1)
```

SS 的内容与发送端配置**同源**：`n_s = spatial_layers - 1`，
每层 `width` / `height` 取该层的实际编码分辨率，`depends_on_spatial`
对层 i 置第 i-1 位（链式依赖，与接收侧 `select_spatial_layer_mask` 的假设一致）。

写出函数与解析函数**对称**：
`svc::write_scalability_structure(ss, out)` 产出的字节，
必须被 `svc::parse_scalability_structure()` **逐字段读回相等**。
这条对称性是单元测试的第一条，不依赖 libvpx。

### 切换

切换是**接收端**的请求层变化，发送端不因此重新配置：

- 接收端请求层 0 → 1：开始解层 1；层 0 继续解（祖先闭包）；
- 接收端请求层 1 → 0：停止解层 1；层 0 继续。

发送端要保证的是：**任意一层的切换点都是可解的**（`U` 位 / switching up point
在可以切换的帧上置位），且**不需要关键帧**。所以：

- 切换时**不重置解码器**（`vpx_codec_dec_init` 不重来）；
- 切换时**不请求关键帧**（不调用 `force_keyframe()`，也不因切换置 `VPX_EFLAG_FORCE_KF`）。

### 统计

`plugins::VideoCodecStats` 的既有字段之外，本片新增（additive）：

- `spatial_layers`：已声明的层数；
- `encoded_layer`：最近一帧写出的 `SID`；
- `layers_encoded[]`：每层编码的帧数与字节数。

接收侧的 `decoded_layer` 是 R6 的字段，本片**不改**它。

## 验收标准

1. **合成 SS 与解析器往返一致**：
   验证方式：`test_vp9_svc_send.cpp` 用合成的 SS（两层/三层、带/不带分辨率）
   调 `write_scalability_structure()`，再用 `parse_scalability_structure()`
   读回，断言 `n_s`、每层分辨率、`depends_on_spatial` **逐字段相等**。
2. **真实 libvpx 输出至少两个空间层**：
   验证方式：`test_vp9_svc_send.cpp` 用真实 libvpx 编码若干帧，
   对每帧调 `parse_payload_descriptor()`，断言 `ss_data.has_value()`、
   `ss_data->spatial_layer_count() >= 2`，且至少观察到 `SID = 0` 与 `SID = 1` 两种帧。
3. **每层的 descriptor 与 SS 一致**：
   验证方式：同一测试断言每帧的 `SID` 与其 SS 中的层数范围相符，
   层 i > 0 的帧 `inter_layer_dependency == true`。
4. **切换不重置、不请求关键帧**：
   验证方式：`test_vp9_svc_send_switch.cpp` 在层 0 ↔ 层 1 之间切换，
   断言切换前后（a）解码器**没有**被重新初始化（实例地址与计数器不变），
   （b）编码器**没有**收到 `force_keyframe()` / `VPX_EFLAG_FORCE_KF`（计数为 0）。
5. **报告层跟随请求**：
   验证方式：切换测试断言统计里的 `encoded_layer` 在请求层变化后
   跟随变化（请求 1 → 编码层 1；请求 0 → 编码层 0），且 `layers_encoded[]` 的计数单调增长。
6. **接收侧回归**：
   验证方式：`ctest --test-dir build -C Debug -R vp9` 全绿，
   包含既有的 `test_vp9_svc`（接收侧解析）与 `test_vp9_hw_backends`。

## DoD

- `ctest --test-dir build -C Debug -R vp9` **全绿**（VP9 发送与接收的模块测试）。
- **VP9 接收测试无回归**：`test_vp9_svc` 的用例数不减、全部通过。
- 新公共头同步 `docs/api/public_headers.manifest` 与 `tests/test_api_classification.cpp`
  基线（ADR-015；若本片的头走同一评审，则在本 PR 一并同步）。
- `CHANGELOG.md` 有一条 additive 条目。

## Checklists

- [ ] libvpx 配置空间分层（`VP9E_SET_SVC` + `VP9E_SET_SVC_PARAMETERS`），至少两层
- [ ] 每层的编码状态独立（层间参考是真的，不是缩放冒充）
- [ ] SS 数据写进 payload descriptor（`V` 位 + `SID` + `D`）
- [ ] 写出与解析**对称**（合成 SS 往返相等）
- [ ] 真实 libvpx 输出可被接收侧解析器读出 ≥ 2 层
- [ ] 切换不重置解码器、不请求关键帧
- [ ] 统计报告实际编码的层
- [ ] `ctest -R vp9` 全绿，接收侧无回归

## 风险

- **libvpx 空间层 API 的怪癖**：`VP9E_SET_SVC_PARAMETERS` 的分辨率比例、
  `layer_target_bitrate` 数组长度、控件必须在首帧前应用 —— 这些都靠
  编码器的运行时错误码暴露，不靠文档记忆。失败就**停下来问**，不猜。
- **层码率记账**：`g_error_resilient`、`rc_target_bitrate` 与每层目标码率的
  叠加关系容易算错；统计里的每层字节数必须来自实际输出，不能是配置值。
- **与既有接收门禁的交互**：引擎的接收门禁用内联 SID 解析（ADR-025，不 include 本模块）。
  本片新增的 SS 写法必须让那个内联解析与 `接收侧解析头 (svc header)` 的解析**读同一份字节得到同一个 SID**；
  引擎侧的回归测试（R6 的基线）是证据，本片不改引擎代码。
- **范围漂移**：修解析器 bug、改 SDP、接引擎都**不属于**本片；发现就停下来问。

## 归属

`1.4.x` 线（`v1.4x-svc-send-and-gm-interop-plan` M5）。
依赖：**R6**（接收侧解析器，作为验收裁判）已合并。
下游：S2（SDP / 引擎接线）、S3（阶梯拆分）、S4（测量）。
