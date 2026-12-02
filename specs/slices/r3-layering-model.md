# Slice: r3-layering-model

## Spec

**R3（1.4.x / Track R wave 1）：把一个视频流从「一个编码」升级为「一个编码列表」——
`VideoStream` 携带 encoding 列表（id / rid / SSRC / payload type / 分辨率 / 目标份额），
旧的单编码路径**就是**长度为 1 的列表，且对外承诺的逐字节一致性延伸到它；
多编码的流报告 per-encoding 统计。**

来源：只读 `docs/plan/v1.4x-loss-layers-plan.md` §2 R3、§4 writeset、§5 R3 DoD、
§6 R3-1（encoding 用自己的 SSRC —— 默认答案已定，无需再问）。

本片是 `v1.4.0` tag 之后的 R-track wave 1 的第二片。它**不碰** SDP：
`a=rid` / `a=simulcast` 是 R4 的事。R3 只交付**模型**与引擎管线，
可以用完全合成的三编码流验证（三个 SSRC，接收端现成的 SSRC demux 已经能处理）。

## Summary

**encoding 列表模型 + per-encoding 统计；单编码路径与今天逐字节一致。**

## 目标

1. `VideoStream` 持有 **encoding 列表**（`std::vector<VideoEncoding>`），
   每个 encoding 有：`id`（稳定标识）、`rid`（RFC 8853 的限制标识，本片不写 SDP）、
   `ssrc`、`payload_type`、分辨率（宽/高）、目标份额（相对份额，0 = 不参与）。
2. **单编码路径 = 长度为 1 的列表**。既有 API（`send_video` / `Stats::video_*`）
   全部指向第 0 个 encoding，行为**逐字节不变**。
3. 一个流可以携带多个 encoding：每个 encoding 有**自己的 SSRC**（R3-1），
   出站路径对每个 encoding 独立打包、独立计数。
4. per-encoding 统计：`Stats::video_streams` 的每个流带出它的 encoding 列表统计。
5. 新增公共表面**全部 additive**：新类型、新 stats 字段、新配置键。

## 与其它片的边界（本片**不做**）

- **不做** simulcast 协商（R4）：本片不写 `a=rid` / `a=simulcast`，不解析对端 rid。
- **不做** 层切换（R4）：本片不实现「按 BWE 切层」，只提供 R4 可以切换的**列表**。
- **不做** 编码器拆分（R5）：本片不做「一个源分成多档分辨率」的采集侧拆分；
  R3 的多编码流由宿主直接提供每档的帧（R5 负责把一路源拆成多档）。
- **不做** SVC 接收（R6）：R6 需要 R4–R5 给出的 layer 集合。
- **不做** 公共头破坏性改动：所有新符号 additive，默认值保持今天的行为。
- **不做** v1.4 在途文件（见下文只读清单）：本片不修改这些工作树文件。

> **只读清单**（与 R1 同批在途文件，分开成条以免只读作用域扩散）：
>
> - 只读 `cmake/NimRTCStageCerts.cmake` —— 不由本片修改
> - 只读 `scripts/test_stage_dtls_certs.py` —— 不由本片修改

## 范围

- `src/engine/src/video_stream_set.hpp`（encoding 模型：`VideoEncoding` 类型 + 列表）
- `src/engine/src/engine_video_streams.cpp`（多编码的创建、出站、统计）
- `src/engine/src/engine_media.cpp`（默认流的单编码路径接到列表的第 0 项）
- `src/engine/include/nimrtc/engine/engine.hpp`（additive 公共表面：类型 + stats 字段 + 配置键）
- `src/engine/CMakeLists.txt`（构建接线，若需要）
- `tests/CMakeLists.txt`（构建接线）
- `tests/test_r3_layering_model.cpp`（模型测试：三合成编码、三 SSRC、per-encoding 统计）
- `tests/test_r3_layering_identity.cpp`（identity 测试：单编码路径逐字节一致）
- `docs/api/public_headers.manifest`（ADR-015：新增公共头的清单同步）
- `tests/test_api_classification.cpp`（ADR-015：新增公共头的基线同步）
- `CHANGELOG.md`（ADR-015：新增公共头的变更记录条目）
- `tests/acceptance/v1-4x-r3-layering/**`（切片验收；切片记录的验收目录
  `acceptance.dir` 对齐到此处，不新建 `tests/acceptance/r3-layering-model/`）

## 设计

### 模型形状

新增私有类型 `VideoEncoding`（在 `video_stream_set.hpp` 里，与 `VideoStream` 同处）：

- `id`（稳定标识，如 `"default"`、`"low"`、`"high"`）
- `rid`（RFC 8853 的限制标识，如 `"f"`、`"h"`、`"q"`；本片只在模型里存，**不写 SDP**）
- `ssrc`（**自己的** SSRC —— R3-1）
- `payload_type`
- `width` / `height`（分辨率）
- `target_share`（相对份额；0 = 不参与分配）

`VideoStream` 新增 `std::vector<VideoEncoding> encodings`。

**单编码路径是长度为 1 的列表，不是特例分支。** 这是本片的核心不变式：
既有 `VideoStream::ssrc` / `payload_type` / `sender` / `encoder` 等字段**保留**，
但它们的值来自 `encodings[0]`；既有调用点（`send_video`、stats 追加、
`wire_stream_sender`）改为读 `encodings[0]`，而不是读自己的字段。
这样「单编码 = 今天」不是靠 if 分支保证的，是靠**只有一份状态**保证的。

### 多编码的出站

一个流携带 N 个 encoding 时，每个 encoding 是一个**独立的编码器实例**（宿主提供），
各自打出自己的 SSRC。复用现有的 `wire_stream_sender` 逻辑：
把「取哪个 encoding」变成参数，而不是把 sender 变成数组 —— 更小的改动面，
且 R4 的切换只需改这个参数。

per-encoding 计数（packets / bytes / keyframes / frames）挂在 encoding 上，
流级计数继续汇总。

### 公共表面（全部 additive）

- `VideoEncodingStats`（新公共结构）：`encoding_id`、`rid`、`ssrc`、`payload_type`、
  `width`、`height`、bitrate、frames/packets/bytes/keyframes 计数。
- `VideoStreamStats` 新增 `std::vector<VideoEncodingStats> encodings`（空 = 今天的行为）。
- 新增配置键（additive，默认空）：一次「为某流增加一个 encoding」的描述，
  含 `stream_id` / `encoding_id` / `rid` / 分辨率 / 目标份额。

新增公共头需要同步 `docs/api/public_headers.manifest` 与
`tests/test_api_classification.cpp` 的基线（ADR-015）。

### 与 R1 的文件重叠

R1 与 R3 都在 `src/engine/include/nimrtc/engine/engine.hpp` 相遇
（计划 §4 的 writeset 表把 R1–R6 都列在这一行）。两片**必须串行**：
R1 合并进 `version/v7` 之后 R3 才能起跑，否则两片在同一文件上并行会撞车。

## 验收标准

1. 一个流携带三个合成 encoding 时，出站产生**三个不同的 SSRC**；
   验证方式：模型测试断言三个 encoding 的 SSRC 互不相同且都出现在出站包序列里。
2. 单编码路径与今天**逐字节一致**：默认配置下 offer 与 RTP 序列做 golden 比对；
   验证方式：identity 测试断言 RTP 包头字段与载荷逐字节相同。
3. per-encoding 统计正确：每个 encoding 报自己的 bitrate / 帧数 / 包数；
   验证方式：模型测试断言三个 encoding 的计数互不串味（且总和等于流级计数）。
4. 公共表面全部 additive：旧的调用点与旧字段语义不变；
   验证方式：`tests/test_api_classification.cpp` 基线同步 + identity 测试。
5. 引擎源码中**不出现** `a=simulcast` / `a=rid` 的 SDP 写出（R4 的事）；
   验证方式：只读引用检查 —— 本片只在模型里存 rid 字段，不写 SDP。

## Checklists

- [ ] `VideoEncoding` 类型落地，`VideoStream` 持有 encoding 列表
- [ ] 单编码路径 = `encodings[0]`，既有字段与调用点改为读第 0 项
- [ ] 三个合成编码 → 三个不同 SSRC，出站可验证
- [ ] per-encoding 统计互不串味，总和等于流级计数
- [ ] identity 测试：单编码路径逐字节一致
- [ ] 公共表面全部 additive，manifest 与基线同步
- [ ] 切片验收 `tests/acceptance/v1-4x-r3-layering/` 全绿

## 归属

`version/v7`（1.4.x Track R wave 1，base `d95e44d1`）。
依赖：**R1 必须先合并**（`engine.hpp` 文件重叠，计划 §3.1 要求串行）。
下游：R4（simulcast 协商与层切换）消费本片的 encoding 列表；
R5（编码器拆分）与 R6（SVC 接收）同样建在本片之上。
