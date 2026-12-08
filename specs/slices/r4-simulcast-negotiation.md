# Slice: r4-simulcast-negotiation

## Spec

**R4（1.4.x / Track R wave 3）：simulcast 协商与层选择 —— SDP 写出 / 解析
`a=simulcast:send l,h,q` 与 `a=rid:` 行（RFC 8853 §5.1、§6），
发送端按协商结果发送三个 encoding；接收端**切层**（answer 里给出请求的 rid，
之后由 BWE 估计驱动切换）**不重协商、不冻结**；
接收端**没有请求**的层**不以满码率发送**；被选中的层在统计里**点名**。**

    10|来源：只读 `docs/plan/v1.4x-loss-layers-plan.md` §2 R4、§3.1 依赖顺序、
§4 writeset、§5 R4 DoD、§6 R4-1（默认 NimRTC↔NimRTC）/ R4-2（默认 BWE + 迟滞带）。

本片是 `v1.4.0` tag 之后 Track R 的第三片（wave 3）。它**建立**在 R3 的
encoding 列表之上：R3 交付了「一个流携带 N 个 encoding，每个自己的 SSRC」，
本片交付「这些 encoding **如何被协商**、以及**选哪一个**」。

## Summary

**simulcast SDP 协商 + 接收端层选择；不重协商、不冻结。**
    20|
## 目标

1. SDP 层获得 `a=simulcast` 与 `a=rid` 的**写出与解析**（RFC 8853 的形状）：
   offer 里 `a=rid:f send;h send;q send` + `a=simulcast:send l,h,q`；
   answer 里 `a=rid:<rid> recv` + `a=simulcast:recv <rid>`（对端请求的 rid）。
2. **发送端**按协商结果发送多个 encoding：只有被对端接受的 encoding 才发。
   R3 的 `VideoEncoding::rid` 从「只存」升级为「**写进 SDP**」。
3. **接收端层选择**：answer 里给出请求的 rid，之后由 **BWE 估计 + 迟滞带**
   （R4-2）驱动切换。切换**不重协商、不冻结** —— 同一个 SSRC 换编码内容，
   接收端按 SSRC 继续解。
4. **未请求的层不以满码率发送**：非选中层降码率（不是停发），避免白白占带宽。
5. **统计点名被选中的层**：`VideoStreamStats` 的 per-encoding 统计里
   能看出当前选中哪个 encoding。

## 与其它片的边界（本片**不做**）

- **不做** 采集侧的编码器拆分（R5）：本片假设宿主的每档 encoding 已经存在
  （R3 的 `Config::video_encodings` 已经能配多档），R5 负责把**一路源**
  拆成多档分辨率。
- **不做** SVC 接收（R6）：R6 需要 R4–R5 给出的 layer 集合。
- **不做** 浏览器方言（R4-1）：本片只做 NimRTC↔NimRTC 的形状。
- **不做** `RtcpProcessor` 抽取（那是 Gate A 的 A3）：本片的切换提示
  写在 `engine_rtcp.cpp` 里，**A3 之后**由抽取带走 —— 计划 §2 R4 明说
  「R4 写下这个提示，由 A3 的抽取携带」。
- **不做** 公共头破坏性改动：所有新符号 additive。

> **只读清单**（与 R1/R3 同批在途文件，分开成条以免只读作用域扩散）：
>
> - 只读 `cmake/NimRTCStageCerts.cmake` —— 不由本片修改
> - 只读 `scripts/test_stage_dtls_certs.py` —— 不由本片修改

## 范围

- `src/modules/sdp/include/nimrtc/sdp/session_description.hpp`（`a=simulcast` / `a=rid` 的模型字段）
- `src/modules/sdp/src/parser.cpp`（解析 `a=simulcast` / `a=rid`）
- `src/modules/sdp/src/munger.cpp`（写出 `a=simulcast` / `a=rid`）
- `src/modules/sdp/tests/test_sdp.cpp`（SDP 层的往返测试）
- `src/engine/src/video_simulcast_negotiation.hpp`（协商状态的私有类型；计划 §2 R4 点名的兄弟文件）
- `src/engine/src/engine_video_streams.cpp`（发送端按协商结果发；接收端切层）
- `src/engine/src/engine_video_state.hpp`（层选择状态：当前选中 rid、迟滞带）
- `src/engine/src/engine_rtcp.cpp`（切换提示的入口）
- `src/engine/src/engine_transport.cpp`（offer/answer 的 SDP 装配点）
- `src/engine/include/nimrtc/engine/engine.hpp`（additive 公共表面：配置键 + 统计字段）
- `src/engine/CMakeLists.txt`（构建接线，若需要）
- `tests/CMakeLists.txt`（构建接线）
- `tests/test_r4_simulcast_negotiation.cpp`（协商测试：offer/answer 形状）
- `tests/test_r4_layer_selection.cpp`（层选择测试：迟滞带、不冻结、不重协商）
- `docs/api/public_headers.manifest`（ADR-015：新增公共头的清单同步）
- `tests/test_api_classification.cpp`（ADR-015：新增公共头的基线同步）
- `CHANGELOG.md`（ADR-015：新增公共头的变更记录条目）
- `tests/acceptance/v1-4x-r4-simulcast/**`（切片验收）
- `specs/slices/r4-simulcast-negotiation.md`（本片规格）
- `src/modules/rtp/include/nimrtc/rtp/packet.hpp`（RTP Stream Identifier 扩展 URI 与长度常量 —— RFC 8852 §3.3）
- `src/modules/rtp/src/builder.cpp`（写出 rtp-stream-id 扩展元素；与 abs-send-time 共用扩展块 —— RFC 8285 §4.1.2）
- `src/modules/rtp/src/parser.cpp`（解析 rtp-stream-id 扩展元素）
- `src/modules/rtp/tests/test_rtp.cpp`（RTP 层的往返测试）
- `src/engine/src/rtp_packetizer.hpp`（`RtpPacketSpec` 的 rid / rid_ext_id 字段）
- `src/engine/src/rtp_packetizer.cpp`（打包时带上 rid 元素）
- `tests/test_rtp_packetizer.cpp`（打包器的 rid 用例）
- `tests/test_engine_inbound_rtp_stats.cpp`（入站统计按 rid 分桶）
- `tests/test_r4_simulcast_signaling.cpp`（R4 的线路信令回归测试）

## 设计

### SDP 模型（RFC 8853）

`MediaDescription` 新增两组字段（additive）：

- `a=rid:<id> <direction> [params...]` —— 一组
  `RtpRestriction`（`id` / `direction` / `restrictions`），
  direction 取 `send` / `recv`。
- `a=simulcast:<send|recv> <rid-list>` —— 一组
  `Simulcast`（`send_rids` / `recv_rids`）。

写出的**顺序**必须符合 RFC 8829 §5 的属性排序（`a=rid` 在 `a=simulcast` 之前，
`a=rid` 在 `a=ssrc` 之前），并且 `a=simulcast` 的 rid 列表**顺序即优先级**
（从高到低）—— RFC 8853 §5.1 的 `l,h,q` 顺序就是优先级顺序。

### 协商状态（`video_simulcast_negotiation.hpp`）

一个**私有**类型持有协商结果：

- offer 侧的 rid 列表与它们的发送方向；
- answer 侧接收方请求的 rid；
- 当前**选中**的 rid（接收端）与当前**启用**的 rid 集合（发送端）。

它**不**是公共类型 —— 宿主通过 `Config` 与 `Stats` 看到效果，不直接操作协商状态。

### 发送端

发送端在 answer 到达后知道对端请求了哪些 rid：
- 对端请求的 rid → 该 encoding **满码率**发送；
- 对端没请求的 rid → 该 encoding **降码率**（不送满帧率），而不是停发 ——
  计划 §2 R4 说的是「not sent **at full rate**」，降码率而非断流，
  因为断流会让接收端误判层丢失。

### 接收端层选择（R4-2：BWE + 迟滞带）

接收端按 **BWE 估计** 与 **迟滞带（hysteresis band）** 选择层：

- 估计带宽**跌破**（下带 - 迟滞） → 降一层；
- 估计带宽**升过**（上带 + 迟滞） → 升一层；
- 带内 → **不动**（迟滞带的意义就是防止在边界抖动）。

「一层」= 优先级列表里的下一档（`l,h,q` 的相邻项）。

**切换不重协商、不冻结**：切换 = 接收端改变「解哪个 SSRC」，
SSRC 集合不变 → 对端的 SDP 不变 → **不需要重新 offer/answer**；
接收端也不冻结（不要求关键帧重置 —— 本片不做这一层）。

### 公共表面（全部 additive）

- `Config` 新增：`simulcast_enabled`（bool，默认 false = 今天的行为）、
  接收端的 `simulcast_max_layer`（初始层，默认最高）、
  迟滞带宽（`simulcast_hysteresis_bps`，默认 0 = 不迟滞，即纯 BWE 阈值）。
- `VideoStreamStats` 新增：`active_rid`（当前选中的 rid，`""` = 单编码路径）
  与 `active_encoding_id`。
- `VideoEncodingStats` 新增：`is_active`（该 encoding 是否是当前选中的层）
  与 `send_rate_percent`（非选中层降码率后的相对发送比例）。

## 验收标准

1. offer 与 answer 都能写出并**解析回来** RFC 8853 形状的
   `a=simulcast` / `a=rid`：
   验证方式：SDP 层往返测试 —— 写出后解析回来，字段逐项相等。
2. 两个 NimRTC 对端协商出**三个 encoding**，发送端发出三个 SSRC：
   验证方式：协商测试断言 answer 里包含对端请求的 rid，且出站有对应 SSRC。
3. 接收端**切层**：BWE 估计变化导致选中层改变，且**不重协商**
   （SDP 不变、SSRC 集合不变）、**不冻结**：
   验证方式：层选择测试断言切换前后 SDP 与 SSRC 集合不变。
4. 迟滞带有效：估计值在带内**抖动不切换**；越界才切：
   验证方式：层选择测试断言带内反复抖动时选中层不变。
5. 未请求的层**不以满码率发送**：
   验证方式：层选择测试断言非选中层的发送帧率/码率低于选中层。
6. 被选中的层在统计里**点名**：
   验证方式：统计测试断言 `active_rid` / `is_active` 与实际选中的层一致。

## Checklists

- [ ] SDP 模型新增 `a=rid` / `a=simulcast` 字段（additive）
- [ ] 解析器与写出器支持 `a=rid` / `a=simulcast`，顺序符合 RFC 8829 §5
- [ ] `video_simulcast_negotiation.hpp` 协商状态落地
- [ ] 发送端按协商结果发：请求的层满码率，未请求的层降码率
- [ ] 接收端按 BWE + 迟滞带选层，切换不重协商、不冻结
- [ ] 统计点名被选中的层（`active_rid` / `is_active`）
- [ ] 公共表面全部 additive，manifest 与基线同步
- [ ] 切片验收 `tests/acceptance/v1-4x-r4-simulcast/` 全绿

## 归属

`version/v7`（1.4.x Track R wave 3，base 为 R3 合入后的 `00882eee`）。
依赖：**R3 必须先合并**（层切换需要 encoding 列表 —— 计划 §3.1「R4 after R3」）。
下游：R5（编码器拆分）、R6（SVC 接收）、R7（测量）都建在本片之上。
