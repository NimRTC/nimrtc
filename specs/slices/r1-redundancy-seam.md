# Slice: r1-redundancy-seam

## Spec

**R1（1.4.x / Track R wave 1）：在引擎里建立冗余缝 `plugins::IRedundancyCodec`，
落地 RED（RFC 2198）格式模块与关联的 payload-type 入站解复用；FEC（R2）作为
同一条缝的第二个实现接入，引擎不认识 "ULPFEC" 这个名字。**

来源：只读 `docs/plan/v1.4x-loss-layers-plan.md` §2 R1、§4 writeset、§5 R1 DoD。
本片是 `v1.4.0` tag 之后的 R-track 的第一片，owner 已授权在当前 1.4 代码上提前开工
（2026-12-02），但**不碰** v1.4 正在进行的修复 —— 只读 `cmake/NimRTCStageCerts.cmake`、
只读 `scripts/test_stage_dtls_certs.py`，不由本片修改；版本分支从干净的
`main` HEAD `d95e44d1` 建出。

> **补充（2026-12-02，门禁阻塞的裁决）**：ADR-015 要求新增公共头时同步更新
> API 清单与变更记录，本片因此把 `CHANGELOG.md`、
> `docs/api/public_headers.manifest`、`tests/test_api_classification.cpp`
> 纳入写集。
>
> 仍然只读的两个在途文件（分开成条，避免只读作用域扩散）：
>
> - 只读 `cmake/NimRTCStageCerts.cmake` —— 不由本片修改
> - 只读 `scripts/test_stage_dtls_certs.py` —— 不由本片修改

## Summary

**冗余格式模块 + 冗余缝 + associated-PT demux，RED 默认关闭。**

## 目标

1. 新增 `src/modules/redundancy/` 模块（RED framing、块头、timestamp-offset
   算术 —— 与 `rtx/` 相同的「format, not transport」形状）。
2. 新增插件缝 `plugins::IRedundancyCodec`（id `"red"`），发送/接收路径经注册表解析。
3. SDP 写出 `a=rtpmap:<pt> red/…` + `a=fmtp:<pt> …`；解析对端 offer 里的 RED PT 关联。
4. 入站 demux 把 associated payload type 当作冗余数据处理，不当作媒体；
   接收端把冗余 payload 还原为原始 PT；**负对照**：冗余块损坏只丢一个包。
5. RED 默认关闭（per-stream 开关），好链路不付字节代价。

## 与其它片的边界（本片**不做**）

- **不做** FEC（R2）：本片只交付 RED 与冗余缝；ULPFEC/FlexFEC 是 R2。
- **不做** 分层（R3–R6）：本片不引入 encoding list / simulcast / SVC。
- **不做** 公共头破坏性改动：`engine.hpp` 上的新键只能是 additive（默认 0/false）。
- **不做** v1.4 在途文件（见上文补充裁决）：本片不修改这些工作树文件。

## 范围

- `src/modules/redundancy/**`（新增模块：CMakeLists.txt + include/ + src/ + tests/）
- `src/plugins/include/nimrtc/plugins/redundancy_codec.hpp`（新增缝）
- `src/modules/sdp/**`（RED rtpmap/fmtp 写出与解析）
- `src/engine/src/engine_transport.cpp`（associated-PT 入站 demux）
- `src/engine/include/nimrtc/engine/engine.hpp`（additive 配置键，默认关闭）
- `src/engine/CMakeLists.txt`（构建接线）
- `tests/CMakeLists.txt`（构建接线）
- `tests/test_r1_redundancy.cpp`（模块格式测试，由 Q3-a 决定新增）
- `tests/test_r1_redundancy_engine.cpp`（引擎测试，由 Q3-a 决定新增）
- `docs/api/public_headers.manifest`（ADR-015：新增公共头的清单同步）
- `tests/test_api_classification.cpp`（ADR-015：新增公共头的基线同步）
- `CHANGELOG.md`（ADR-015：新增公共头的变更记录条目）
- `tests/acceptance/v1-4x-r1-redundancy/**`（切片验收；切片记录的验收目录
  `acceptance.dir` 对齐到此处，不新建 `tests/acceptance/r1-redundancy-seam/`）

## 设计

RED 缝与 RTX 一样只处理格式，不处理传输。`plugins::IRedundancyCodec`
暴露 encode（主 payload + 冗余块）/ decode（还原主 payload）与 scheme id；
`red` 是第一个实现，`ulpfec`/`flexfec` 留给 R2。引擎侧只认缝，不认 scheme 名。

### 三项已确认的实现决定（2026-12-02，owner 对 zelto agent 提问的答复）

- **注册（Q1-a）**：`PluginRegistry` 的 typed slot 固定且 `src/core/**` 不可改
  （L1/L6），**不新增 redundancy slot**。`IRedundancyCodecFactory` 同时继承
  `ICodecFactory`，以 `NIMRTC_REGISTER_CODEC("red", &factory)` 注册；缝头提供
  inline `plugins::resolve_redundancy_codec(id)`，内部走 `get_codec(id)` +
  `static_cast<IRedundancyCodecFactory*>`。已知代价：`"red"` 会出现在
  `list_codecs()` 枚举中，R2 的 ULPFEC/FlexFEC 同法登记；factory 对
  `ICodecFactory::create(CodecConfig)` 返回 `nullptr`，创建实例只走
  `IRedundancyCodecFactory::create()`。
- **CMake（Q2-a）**：只在 `src/engine/CMakeLists.txt` 加
  `add_subdirectory(../modules/redundancy <binary_dir>)` + PRIVATE link
  `nimrtc::redundancy`；模块**不引入** `NIMRTC_MODULE_REDUNDANCY` option，
  按 engine 强制开关接线，不扩写集到 `src/modules/CMakeLists.txt`。
- **测试（Q3-a）**：按 rtx 模式在 `tests/` 新增 `test_r1_redundancy.cpp`
  （模块格式测试）与 `tests/test_r1_redundancy_engine.cpp`（引擎 round-trip + 负对照），
  在 `tests/CMakeLists.txt` 用 `nimrtc_add_engine_test` 登记；切片验收
   `.cjs` 的 WRITE_SET 同步列入这两个文件。只读 `tools/check_engine_layering.py`
   （符号级门禁，不修改）。

SDP 侧遵循 RFC 2198：本地 offer 在允许 RED 时写出 `a=rtpmap:<pt> red/48000/2`
与 `a=fmtp:<pt> <primary-pt>/<primary-pt>`；answer 解析对端的关联关系，
把 associated PT 记入 inbound 映射。

入站 demux 在 `engine_transport.cpp` 按「关联 PT → 冗余数据」路由：
RED 包进入 `IRedundancyCodec::decode()`，还原出主 payload 后再走原有媒体路径；
**负对照**：冗余块校验失败的数据包只计一次丢包，不产生第二个媒体包。

## 验收标准

1. 发送端开启 RED 时，SDP offer 含 `a=rtpmap:<pt> red/...` 与 `a=fmtp:<pt> ...`；
   验证方式：SDP golden 测试对 offer 文本断言两行同时存在。
2. 接收端把 RED 冗余 payload 还原成原始 payload type 并交给媒体路径；
   验证方式：模块格式测试 + 引擎级 round-trip 测试断言还原后 PT 与载荷。
3. 负对照：损坏的冗余块只丢一个包，不产生重复或幽灵媒体包；
   验证方式：确定性负对照测试断言输出包数恰好为零、丢包计数加一。
4. RED 默认关闭时，SDP 与出站包流与今天逐字节一致；
   验证方式：identity 测试对默认配置下的 offer 与 RTP 序列做 golden 比对。
5. 引擎只通过 `plugins::IRedundancyCodec` 识别冗余方案，源码中不出现具体
   scheme 实现名（ULPFEC/FlexFEC）；验证方式：`tools/check_engine_layering.py`
   的符号级规则 + 只读引用检查。

## Checklists

- [ ] `src/modules/redundancy/` 模块可独立编译并跑格式测试
- [ ] `plugins::IRedundancyCodec` 缝注册 id 为 `red`，引擎只认缝
- [ ] SDP offer/answer 的 RED rtpmap/fmtp 两行同时出现并能解析
- [ ] 入站 associated-PT demux 把 RED 路由到冗余解码而非媒体路径
- [ ] 负对照测试证明损坏冗余块只丢一个包
- [ ] RED 默认关闭时与现有行为逐字节一致
- [ ] 切片验收 `tests/acceptance/v1-4x-r1-redundancy/` 全绿

## 归属

`version/v7`（1.4.x Track R wave 1，base `d95e44d1`，只从干净 main 建分支）。
依赖：无（可与 1.4 在途修复并行）。下游：R2（FEC）消费本片交付的冗余缝。
