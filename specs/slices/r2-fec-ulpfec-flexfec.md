# Slice: r2-fec-ulpfec-flexfec

## Spec

**R2（1.4.x / Track R wave 2）：FEC —— ULPFEC（RFC 5109）与 FlexFEC（RFC 8627），
两者**共用 R1 的 `plugins::IRedundancyCodec` 缝**、一个 `fec/` 模块、两个 scheme id
（`"ulpfec"` / `"flexfec"`）；发送端的保护策略是一个**预算**（固定开销百分比、
封顶、受 pacer 速率钳制）；接收端从 FEC 流**恢复**丢失的包，
恢复**计入 `fec_recovered` 而不是 RTX 重传**，NACK 率相对同 profile 的
RTX-only 基线**下降**。**

    10|来源：只读 `docs/plan/v1.4x-loss-layers-plan.md` §2 R2、§3.1 依赖顺序、
§4 writeset、§5 R2 DoD、§6 R2-1（一个 `fec/` 模块两个 scheme id）/
R2-2（20 % 最大开销；conference 与 remote-desktop 开、其余关；ULPFEC 先、FlexFEC 后）。

本片是 `v1.4.0` tag 之后 Track R 的第二片（wave 2）。它**建立**在 R1 的冗余缝之上：
R1 交付了 `plugins::IRedundancyCodec` 这个缝、RFC 2198 RED 的实现，
以及 associated-PT 的入站 demux。**FEC 是这条缝的第二个实现** —— 不是新缝。

## Summary

**ULPFEC + FlexFEC 两个 FEC 方案，共用 R1 的缝；发送端按预算发，接收端恢复并计数。**
    20|
## 目标

1. **一个 `fec/` 模块，两个 scheme id**（R2-1）：`"ulpfec"`（RFC 5109）
   与 `"flexfec"`（RFC 8627）。**ULPFEC 先、FlexFEC 后，同一片内按此顺序**。
2. FEC 实现**实现 R1 的 `plugins::IRedundancyCodec`** —— 引擎**只**通过
   这个缝驱动 FEC，引擎**不** include `fec/` 的头文件（Layout Invariant 4）。
3. **发送端的保护策略是一个预算**：固定开销百分比、封顶、
   受 pacer 速率钳制。引擎**读** `plugins::IPacer`，**不实现** pacer。
4. **接收端从 FEC 流恢复**丢失的包；恢复**计入 `fec_recovered`**，
   **不**计入 RTX 重传。
5. **NACK 率相对同 profile 的 RTX-only 基线下降**；基线与 FEC-run 两份产物**提交**。

## 与其它片的边界（本片**不做**）

- **不做** SDP 里的 `a=ssrc-group:FEC-FR` / `a=rtpmap:… ulpfec` 的完整编解码器
  协商之外的浏览器方言 —— 只做 NimRTC↔NimRTC。
- **不做** RTCP 反馈的 FEC 专用包型（RFC 5109 的 `FEC` 反馈不在本片）——
  恢复靠 FEC 流本身，计数只进统计。
- **不做** R5/R6：与编码器拆分、SVC 接收无关。
- **不做** R7 的测量本体：本片交付**可被测**的东西（开关 + 计数），
  测量的对比产物属于 R7。
- **不做** 公共头破坏性改动：所有新符号 additive。

> **只读清单**（与 R1/R3 同批在途文件，分开成条以免只读作用域扩散）：
>
> - 只读 `cmake/NimRTCStageCerts.cmake` —— 不由本片修改
> - 只读 `scripts/test_stage_dtls_certs.py` —— 不由本片修改

## 范围

- `src/plugins/include/nimrtc/plugins/redundancy_codec.hpp`（缝的文档补充：FEC 也是它的实现）
- `src/modules/fec/include/nimrtc/fec/fec.hpp`（FEC 模块的公共类型）
- `src/modules/fec/src/ulpfec.cpp`（RFC 5109：XOR 掩码，每组一个保护包）
- `src/modules/fec/src/flexfec.cpp`（RFC 8627：交织 / burp 形状与其 `a=rtpmap`）
- `src/modules/fec/src/fec_codec.cpp`（把两个方案适配到 `IRedundancyCodec`）
- `src/modules/fec/CMakeLists.txt`（构建接线）
- `src/modules/fec/tests/CMakeLists.txt`（构建接线）
- `src/modules/fec/tests/test_ulpfec.cpp`（ULPFEC 格式测试）
- `src/modules/fec/tests/test_flexfec.cpp`（FlexFEC 格式测试）
- `src/modules/fec/tests/test_fec_recovery.cpp`（恢复测试：丢包 → 从 FEC 流恢复）
- `src/engine/src/engine_fec_state.hpp`（发送端预算状态 + 接收端恢复计数）
- `src/engine/src/engine_transport.cpp`（出站保护生成、入站 FEC 恢复）
- `src/engine/include/nimrtc/engine/engine.hpp`（additive 公共表面：配置键 + 统计字段）
- `src/engine/CMakeLists.txt`（构建接线，若需要）
- `tests/CMakeLists.txt`（构建接线）
- `tests/test_r2_fec_budget.cpp`（发送端预算测试：开销封顶 + pacer 钳制）
- `docs/api/public_headers.manifest`（ADR-015：新增公共头的清单同步）
- `tests/test_api_classification.cpp`（ADR-015：新增公共头的基线同步）
- `CHANGELOG.md`（ADR-015：新增公共头的变更记录条目）
- `tests/acceptance/v1-4x-r2-fec/**`（切片验收）

## 设计

### 一个模块，两个 scheme id（R2-1）

`src/modules/fec/` 是**一个**模块，注册**两个** id：`"ulpfec"` 与 `"flexfec"`。
理由（R2-1）：两个模块 = 两个「方案名被匹配」的地方。

`IRedundancyCodec::scheme_id()` 返回 `"ulpfec"` 或 `"flexfec"`；
`Config::redundancy_codec_name` **不变** —— 它选的是**方案**，不是「类别」。
R1 的 `"red"` 仍是第三个可选实现（同一个缝的第三个实现）。

### FEC 与 RED 的关系

三者共用一个缝，但**语义不同**：

| 方案 | 保护什么 | 恢复方式 | 时间关系 |
|---|---|---|---|
| RED（RFC 2198） | 音频的**旧**编码 | 后续包里的冗余块 | 冗余块**更早** |
| ULPFEC（RFC 5109） | 一组媒体包 | **另一个包**里的 XOR 掩码 | 保护包**同组** |
| FlexFEC（RFC 8627） | 一组媒体包 | 交织的 FEC 包 | 保护包**更晚** |

关键差别：**RED 的冗余是「更早的编码」（延迟换取），
FEC 的保护包是「同组或更晚的包」（不延迟，但占带宽）**。
这决定了 FEC 的接收端必须**缓存**待保护的包（ULPFEC）或**重排**（FlexFEC），
而 RED 不需要 —— 这是本片与 R1 的实质区别，不是格式细节。

### 发送端预算

「多少媒体包配多少保护包」是一个**预算**，不是一个固定比率：

- **上限**：配置的开销百分比（默认 **20 %**，R2-2）；
- **钳制**：受 pacer 的速率钳制 —— 链路紧张时**先**降保护包，
  再降媒体码率。引擎**读** `plugins::IPacer` 的速率，**不实现** pacer。
- 达不到预算时（链路很差）：**宁可不发保护包**，也不发超出预算的。

### 接收端恢复

- 收到的 FEC 包按 `(ssrc, group)` 归组；
- 缺包时用组内的 FEC 包恢复；
- 恢复的包**计入 `fec_recovered`**，**不**计入 RTX 重传
  （这正是 R2 DoD 的可观测点：恢复归恢复，重传归重传）；
- FEC 包本身**不**进媒体路径。

### 公共表面（全部 additive）

- `Config` 新增：
  - `fec_overhead_percent`（默认 **20**，R2-2）—— 发送端预算上限；
  - `fec_scheme_name`（默认空 = FEC 关）—— 选 `"ulpfec"` / `"flexfec"`；
  - `fec_enabled_profiles` —— 哪些连接 profile 默认开
    （默认：`conference` 与 `remote-desktop`，R2-2）。
- 统计新增：`fec_recovered`（恢复的包数）、`fec_sent`（发出的保护包数）、
  `fec_overhead_bps`（实际开销）。

## 与 R4 的文件重叠

R2 与 R4 都在 `src/engine/src/engine_transport.cpp`（R2 的 FEC 出入站、
R4 的 SDP 装配）与 `src/engine/include/nimrtc/engine/engine.hpp` 相遇
（计划 §4 的 writeset 表把两者都列在这一行）。

计划 §3.1 只规定了 **R2 after R1** 与 **R4 after R3** 这两条**依赖**顺序，
**没有**规定 R2 与 R4 之间的先后 —— 但它们在两个文件上重叠，
所以**必须串行**：R4 合入 `version/v7` 之后 R2 才能起跑，
否则两片在同一文件上并行会撞车。

## 验收标准

1. ULPFEC 的格式**逐字节**符合 RFC 5109：
   验证方式：格式测试 —— 固定输入的 FEC 包做 golden 比对。
2. FlexFEC 的格式**逐字节**符合 RFC 8627：
   验证方式：格式测试 —— 固定输入的 FEC 包做 golden 比对。
3. 接收端能**从 FEC 流恢复**一个丢失的媒体包：
   验证方式：恢复测试 —— 丢掉一个媒体包，收 FEC 包，断言媒体包被恢复。
4. 恢复**计入 `fec_recovered`**，**不**计入 RTX 重传：
   验证方式：恢复测试断言两个计数器各自的值。
5. 发送端的保护包**不超过**预算上限，且受 pacer 钳制：
   验证方式：预算测试 —— 链路紧张时保护包比例下降，且总量不超上限。
6. FEC **默认关**（与 R1 的 RED 一致），profile 白名单里才开：
   验证方式：验收测试 —— 默认配置下 `fec_scheme_name` 为空、无 FEC 包。

## Checklists

- [ ] `src/modules/fec/` 落地，注册 `"ulpfec"` 与 `"flexfec"` 两个 scheme id
- [ ] 两个方案都实现 `plugins::IRedundancyCodec`，引擎只通过缝驱动
- [ ] ULPFEC 格式符合 RFC 5109，golden 比对通过
- [ ] FlexFEC 格式符合 RFC 8627，golden 比对通过
- [ ] 发送端预算：开销封顶 + pacer 钳制 + 宁可不发也不超预算
- [ ] 接收端从 FEC 流恢复，计入 `fec_recovered` 而非 RTX 重传
- [ ] 公共表面全部 additive，manifest 与基线同步
- [ ] 切片验收 `tests/acceptance/v1-4x-r2-fec/` 全绿

## 归属

`version/v7`（1.4.x Track R wave 2，base 为 R3 合入后的 `00882eee`）。
依赖：**R1 必须先合并**（FEC 骑 R1 的缝与 PT 接线 —— 计划 §3.1「R2 after R1」）。
下游：R7（测量）比较 FEC 与 RTX-only 基线；R1/R3 已合入，本片与 R4 无文件冲突。
