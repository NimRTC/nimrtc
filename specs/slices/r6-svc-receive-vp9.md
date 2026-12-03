# Slice: r6-svc-receive-vp9

## Spec

**R6（1.4.x / Track R wave 4）：SVC 接收侧 —— 一个 **VP9** 空间分层流
（SS 结构，RFC 9628 的 dependency descriptor）被接收时，接收端**解到**所请求的层为止，
**上下切换不冻结**，并**报告它实际解的层**。**

    10|来源：只读 `docs/plan/v1.4x-loss-layers-plan.md` §2 R6、§3.1 依赖顺序、
§4 writeset、§5 R6 DoD、§6 R6-1（默认：只做接收）。

本片是 `v1.4.0` tag 之后 Track R 的第四片（wave 4，与 R5 同波）。
它**建立**在 R3（encoding 列表）、R4（协商与层选择）、R5（阶梯拆分）之上。

**为什么是 VP9**：VP9 SVC 是树里**唯一**有编解码器的 SVC
（`src/modules/vp9/` 存在，`libvpx` 是 vendored 的）。
**发送侧不在本片范围** —— AV1 SVC 要等 V2 的编码器，VP9 SVC 发送是编解码器侧的改动，
阶梯也不需要它。

## Summary

**VP9 SVC 接收：解到请求层为止，切换不冻结，报告实际解的层。**
    20|
## 目标

1. 接收一个 **VP9 空间分层流**（SS 结构，RFC 9628 的 dependency descriptor）。
2. 接收端**只解到**所请求的层为止（不��解全部层 —— 那是浪费）。
3. **上下切换不冻结**：请求层变高/变低时，解码继续，不要求关键帧重置。
4. **报告实际解的层**（统计里点名，与 R4 的 `active_rid` 同一形状）。

## 与其它片的边界（本片**不做**）

- **不做** SVC 发送（VP9 或 AV1）：本片只做接收侧。
- **不做** AV1 SVC（§7 已记为推迟，附理由）。
- **不做** 协商与层选择（R4）：本片消费「请求层」这个结果，不重新协商。
- **不做** 阶梯拆分（R5）：那是发送侧的带宽分配；本片是接收侧。
- **不做** 公共头破坏性改动：所有新符号 additive。

> **只读清单**（与 R1/R3 同批在途文件，分开成条以免只读作用域扩散）：
>
> - 只读 `cmake/NimRTCStageCerts.cmake` —— 不由本片修改
> - 只读 `scripts/test_stage_dtls_certs.py` —— 不由本片修改

## 范围

- `src/modules/vp9/**`（VP9 的 SS / dependency descriptor 解析与分层解）
- `src/engine/src/engine_video_state.hpp`（接收侧的 layer 状态）
- `src/engine/src/engine_video_streams.cpp`（接收路径的分层解接线）
- `src/engine/include/nimrtc/engine/engine.hpp`（additive 公共表面：配置键 + 统计字段）
- `src/engine/CMakeLists.txt`（构建接线，若需要）
- `tests/CMakeLists.txt`（构建接线）
- `tests/test_r6_svc_receive.cpp`（接收侧分层解测试）
- `tests/test_r6_layer_switch.cpp`（切换测试：不冻结 + 报告层）
- `docs/api/public_headers.manifest`（ADR-015：新增公共头的清单同步）
- `tests/test_api_classification.cpp`（ADR-015：新增公共头的基线同步）
- `CHANGELOG.md`（ADR-015：新增公共头的变更记录条目）
- `tests/acceptance/v1-4x-r6-svc/**`（切片验收）

## 设计

### SS 结构与 dependency descriptor

VP9 的 SVC 用 **SS（spatial scalability）** 结构：
一个 **Spatial Layer Frame（SLF）** 由若干 **Spatial Layer Frame Component（SLFC）** 组成，
各层之间的依赖关系由 **dependency descriptor**（RFC 9628 §3）描述。

接收侧要做的三件事：

1. **解析 dependency descriptor** —— 得到「哪层依赖哪层」的图；
2. **选层** —— 请求层 N 时，需要解出 N 及其**所有祖先层**（依赖图上的闭包）；
3. **喂给解码器** —— 只喂这些层，不喂更高的。

「解到请求层为止」的关键点：**祖先层必须解**（数据依赖），
但**更高的层不必解**（纯浪费）。所以「解到 N 层」≠ 「解 N 层」。

### 切换不冻结

请求层从 N 变成 N+1（变高）时：只需**开始解**更高层 ——
已有的解码状态继续用，**不需要关键帧**（SS 结构的层间参考是逐层的，
不是靠关键帧重置）。

请求层从 N 变成 N-1（变低）时：只需**停止解**更高层 ——
解码器状态可以保留，也可以丢弃（保留更省）。

因此切换**不冻结**。这与 R4 的 simulcast 切换是同一个形状：
**接收侧决定解什么，不改变信令**。

### 与 R3 的关系 —— 本片要证明的事

R3 的模型（encoding 列表）是**层无关**的，不只服务于 simulcast。
R6 是这个断言的**证明**：同一套「请求层 → 实际解的层」的模型，
在 simulcast（R4，多个 SSRC 选一个）与 SVC（本片，一个流里多层选到 N）
两种形状上**都能用**。

所以本片的公共表面**复用 R4 的形状**：
统计里报告**实际解的层**（`active_rid` 同一形状：SVC 下是 `"sp0"` / `"sp1"` 之类）。

### 公共表面（全部 additive）

- `Config` 新增：
  - `svc_receive_enabled`（bool，默认 false = 今天的行为）；
  - `svc_max_layer`（请求的最高层，默认 0 = 只解基��）；
- 统计新增：接收侧报告**实际解的层**（`decoded_layer`）与
  每层解出的帧数。

## 验收标准

1. 一个 VP9 SS 流被接收，接收端**只解到**请求层为止：
   验证方式：接收测试断言请求层 1 时，层 2 的帧**没有**被解码。
2. **祖先层必须解**（依赖闭包）：
   验证方式：接收测试断言请求层 1 时，层 0 的帧**被**解码。
3. **上下切换不冻结**：
   验证方式：切换测试断言切换前后解码**没有中断**（无重置、无关键帧请求）。
4. **报告实际解的层**：
   验证方式：切换测试断言统计里的 `decoded_layer` 跟随请求层变化。

## Checklists

- [ ] dependency descriptor 解析（RFC 9628 §3）
- [ ] 选层 = 请求层的**依赖闭包**（祖先必解，更高不���）
- [ ] 上下切换不冻结
- [ ] 统计报告实际解的层（复用 R4 的形状）
- [ ] 公共表面全部 additive，manifest 与基线同步
- [ ] 切片验收 `tests/acceptance/v1-4x-r6-svc/` 全绿

## 归属

`version/v7`（1.4.x Track R wave 4）。
依赖：**R3**（encoding 列表）、**R4**（请求层的结果）、**R5**（layer 集合）。
下游：R7（测量）。
