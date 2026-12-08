# Slice: v1-bwe-loss-window

## Summary

**丢包率必须在一个观测窗口上测量、平滑后再判定；一次 feedback 里的一个丢包不是一次拥塞事件。**

本片修的是拥塞控制纵向里剩下的一条**「近似判据」**缺陷：transport-cc 路径把
「本次 feedback 里丢了几个包」直接算成一个比率，拿它跟一个硬阈值比，跨过就
触发一次乘性下降。规格要求的判据是**在时间窗口上测量、指数平滑后的丢包率**，
两者在正常路径上等价，在**单包丢失**的路径上不等价。

本片同时修掉一处**误引**：代码里那句「RFC 8698 §5.1: 一次丢包事件一次减半，
2% 阈值」在 RFC 8698 里**不存在**。详见 §依赖事实 一。

## 依赖事实（本片修正了树里的两处误引）

### 一、「RFC 8698 §5.1」不是这条判据的出处

实测 RFC 8698 = **NADA**（*Network-Assisted Dynamic Adaptation*，Cisco/Intel，
2020-02）。它的 §5.1 是「Receiver-Side Operation」，其下三小节讲的是
**接收端怎么估**延迟、丢包率、接收速率：

- §5.1.2「Estimation of Packet Loss/Marking Ratio」的原文判据是：
  *「The instantaneous packet loss ratio p_inst is estimated as the ratio
  between the number of missing packets over the number of total transmitted
  packets **within the recent observation window LOGWIN**. The packet loss
  ratio p_loss is obtained after **exponential smoothing**:
  `p_loss = ALPHA*p_inst + (1-ALPHA)*p_loss`」*
  默认 `LOGWIN = 500 ms`（表 2）、`ALPHA = 0.1`（表 2）。
- 全文**没有 2% 阈值**，也**没有「减半」**。

「一次丢包事件 = 一个窗口内的若干丢包，理由是『TCP 在单个 RTT 内通常只做
一次减半』」出自 **TFRC（RFC 5348）§5.2**，不是 RFC 8698。

**结论**：树里 `src/modules/bwe/src/bwe.cpp` 的三处 `RFC 8698 §5.1` 引用是
**误引**。本片把判据的出处改成它真正的地方，并把 2% 阈值如实标成本仓库
自己的调参。

### 二、规格判据与当前实现的差在哪

| | 规格（RFC 8698 §5.1.2） | 当前实现 |
|---|---|---|
| 测量范围 | **时间窗口** `LOGWIN`（500ms）内的丢包 | **单次 feedback** 内的丢包 |
| 平滑 | **指数平滑** `ALPHA=0.1` | 无 |
| 阈值 | 参考比率 `PLRREF=0.01` + `DLOSS` 折算 | 硬阈值 2%（本仓库自定） |
| 计算位置 | **接收端**（反馈里带的是算好的 `p_loss`） | 发送端在 `transport_manager.cpp` 里临时算 |

当前实现里 `transport_manager.cpp:251-256` 每次 feedback 算一次
`tc_packets_lost / (tc_packets_received + tc_packets_lost)`，直接喂给
BWE 的 `loss_rate`。**feedback 之间的连续性完全没有进入判据**。

### 三、transport-cc 的窗口有一个特殊之处：窗口会重叠

`draft-holmer-rmcat-transport-wide-cc-extensions-01` §3.1 明写：

> *「This number is not necessarily increased for every feedback; in the case of
> reordering it may be decreased.」*
> *「In the case the base sequence number is decreased, creating a window
> overlapping the previous feedback messages, the status for any packets
> previously reported as received must be marked as "Packet not received" and
> thus no delta included for that symbol.」*

**即：连续两条 feedback 的 base_seq 区间可以重叠**，而且重叠部分必须被标成
「not received」。所以**逐条 feedback 累加丢包数会把重叠的包数重复计入** ——
这是「窗口化」必须处理的第一件事，也是本片把测量放在 `net_feedback`
（唯一知道哪些包是新的）而不是 BWE 侧的理由。

## 目标

1. transport-cc 的丢包率在**时间窗口**（默认 500ms）上测量，并做**指数平滑**
   （`ALPHA = 0.1`）。
2. **重叠的 `base_seq` 区间只算一次** —— 每个传输序号在一个会话里只贡献
   一次丢包或到达。
3. 窗口化 + 平滑后的丢包率进 `plugins::NetFeedbackSnapshot`，BWE 拿它做阈值
   判定，**阈值本身留在 BWE**（测量与判定分层）。
4. **一个包丢失不触发下降**；**持续丢失仍然触发**。两条都要有用例。
5. 修掉 `RFC 8698 §5.1` 的误引，并把 2% 阈值如实标成本仓库自己的调参。

## 与其它片的边界（本片**不做**）

- **不做** 改 `plugins::BweConfig` 的公开形状 —— 窗口与平滑系数是
  `net_feedback` 的配置（`plugins::NetFeedbackConfig`），**additive**。
- **不做** 改 transport-cc 的**线路格式**、不改 `rtp::` 的解析 —— 本片只
  改**聚合**。
- **不做** 改 RR（Receiver Report）路径的丢包语义 —— RR 的 fraction-lost
  本身就是**窗口值**（RTCP 的报告间隔），它没有这条缺陷。
- **不做** 改 delay 趋势（只读 `arrival_trend.hpp`）—— 那是**延迟**信号，不是丢包。
- **不做** 换拥塞控制算法 —— 本片换的是**判据**，不是机制。
- **不做** NADA 的完整实现 —— 本片不引入 `DLOSS` 折算、不引入 `PLRREF` 语义。

## 范围

- `src/plugins/include/nimrtc/plugins/net_feedback.hpp`（改：additive 配置字段 +
  snapshot 字段）
- `src/modules/net_feedback/include/nimrtc/net_feedback/net_feedback.hpp`（改：内部状态）
- `src/modules/net_feedback/src/collector.cpp`（改：窗口化 + 平滑 + 去重）
- `src/modules/net_feedback/tests/test_net_feedback.cpp`（改：新用例）
- `src/modules/bwe/src/bwe.cpp`（改：阈值判定改用窗口化丢包率；修引用）
- `src/modules/bwe/src/goog_cc_bwe.cpp`（改：同上；修引用）
- `src/modules/bwe/src/loss_criterion.hpp`（新增：判据只有一份实现，两个前端共用）
- `src/modules/bwe/tests/test_bwe.cpp`（改：新用例）
- `src/engine/src/transport_manager.cpp`（改：不再逐次 feedback 算瞬时比率）
- `tests/acceptance/v1-bwe-loss-window/acceptance.test.cjs`（新增）
- `CHANGELOG.md`
- `specs/slices/v1-bwe-loss-window.md`
- `tests/bench/bench_saturation.cpp`（饱和链路的 ABR 基准 —— 判据的实测载体）
- `tools/benchmark_saturation.py`（基准的包装器：跑一次、断言不变式）
- `tools/README.md`（基准的口径说明）
- `tools/fix_lost_characters.py`（丢字修复表：本片规格的损坏字符登记在此）

只读参考：

- 只读 `docs/adr/ADR-018-bandwidth-signal-policy.md`（信号选择策略）
- 只读 `src/modules/rtp/include/nimrtc/rtp/packet.hpp`（`TransportCcFeedback` 形状）
- 只读 `src/modules/bwe/src/arrival_trend.hpp`（延迟趋势的窗口做法 —— 本片的范本）

## 设计

### 一、窗口化丢包率的形状

在 `plugins::NetFeedbackConfig` 上加三个字段（**全部 additive，默认值即当前
行为之外的改进**）：

```cpp
struct NIMRTC_API_STABLE NetFeedbackConfig {
    NetFeedbackPolicy policy = NetFeedbackPolicy::kAuto;
    core::Milliseconds transport_cc_timeout = core::Milliseconds{3000};

    /** The observation window the transport-cc loss ratio is measured
     *  over (RFC 8698 §5.1.2's LOGWIN).  Default 500 ms. */
    core::Milliseconds loss_observation_window = core::Milliseconds{500};

    /** The exponential-smoothing factor of the loss ratio
     *  (RFC 8698 §5.1.2's ALPHA).  Default 0.1. */
    double loss_smoothing_alpha = 0.1;
};
```

在 `plugins::NetFeedbackSnapshot` 上加**两个**字段（additive）：

```cpp
    /** The transport-cc loss ratio, measured over the observation window
     *  and exponentially smoothed (RFC 8698 §5.1.2). */
    double tc_loss_ratio = 0.0;

    /** True once the loss ratio has been measured over at least one
     *  full observation window.  A ratio measured over a partial window
     *  is not comparable to a threshold expressed for a full one. */
    bool has_tc_loss_ratio = false;
```

`tc_loss_ratio` 与已有的 `loss_rate` **并存**：`loss_rate` 是**逐次**的瞬时值
（观测与调试用），`tc_loss_ratio` 是**窗口化**的（判定用）。已有的
`loss_rate` 语义**不变** —— 它是 `NIMRTC_API_STABLE` 字段，不能改语义。

### 二、去重：每个传输序号只算一次

`net_feedback` 侧维护一个「已计入的传输序号」集合。关键是：**同一序号在
后续 feedback 里再次出现时，必须被忽略**（无论它被标成 received 还是
not received）—— 因为它的状态在第一次出现时已经定过了。

实现上不需要一个无界的集合：transport-cc 的 `base_seq` 是 16 位且**单调
不减**（重叠时可能回退，但回退幅度有限），所以维护「已经计入到的最高序号」
+ 「一个小的最近序号环形缓冲」就够。但**最简单且正确**的做法是：

> 维护 `last_accounted_seq`（已计入的最高传输序号）与一个**固定容量**的
> 环形记录（最近 N 个序号的状态，N 取 `kMaxArrivalSamples` 同量级）。
> 一条 feedback 里的每个序号：
> - 若序号**已计入过** → 跳过（不重复计入丢包，也不计入到达）。
> - 否则 → 计入，并记录它的状态。

这与草案 §3.1 的要求一致：**重叠部分的状态是「not received」，但那个包
已经在上一条 feedback 里被算过一次了**，所以第二次看到它时不能把它又算成
一次丢包。

### 三、时间窗口：到达时刻 vs 反馈时刻

反馈里**没有发送时间戳**，只有到达时刻（`arrival_deltas_ms`，相对
`reference_time`）。RFC 8698 §5.1.2 的 LOGWIN 是**接收端**的时间窗口。

本片用**反馈到达时刻**（`on_rtcp_block` 的 `now` 参数）作为窗口的时间轴：
每个 feedback 落在它到达的那一刻，窗口 = `[now - LOGWIN, now]`。

理由：**transport-cc 的反馈周期（50–100ms）远小于 LOGWIN（500ms）**，所以
窗口内总有 5–10 条 feedback，窗口是「几条 feedback 的和」而不是「一条」。
用反馈到达时刻而不是到达时刻序列，是因为**只有 feedback 的到达时刻是
接收端可直接观测的绝对时刻**（到达时刻序列是相对 `reference_time` 的，而
`reference_time` 是发送端自选的基准）。

**窗口的推进**是**滚动**的：每来一条 feedback，窗口右移，掉出窗口的
feedback 的贡献被减去。为了做到这一点，窗口里保存的是**每条 feedback 的
(到达时刻, 计入的丢包数, 计入的到达数)**，而不是一个累加和 —— 这样窗口
右移时可以把最老的一条减掉。

**平滑**按 RFC 8698 §5.1.2 的公式，在**每次 feedback 到达时**做一次：

```
p_loss = ALPHA * p_inst + (1 - ALPHA) * p_loss
```

其中 `p_inst` = 窗口内（本次到达后）的丢包比率。

**第一条 feedback** 时 `p_loss` 还没有初值 → 用 `p_inst` 作为初值（这与
指数平滑的常规做法一致，且不会把第一条反馈的丢包打折）。

### 四、`has_tc_loss_ratio`：窗口没满不算数

一个窗口需要**填满**才能比较。判定条件：

> `has_tc_loss_ratio` 为真的条件是：**窗口内至少有一条 feedback，且窗口
> 已经覆盖了完整的时间跨度**（第一条 feedback 的到达时刻距离现在
> ≥ `LOGWIN`），或者**窗口内累计的包数达到一个下限**。

第二条给的是**包数**下限而不是纯时间下限，因为 transport-cc 的一小段
feedback 可能只覆盖了几毫秒（低码率时）。判据写成：

```
窗口已满 = (窗口内最早一条 feedback 的时刻距今 >= LOGWIN)
        || (窗口内累计计入的包数 >= kMinWindowPackets)
```

`kMinWindowPackets` 取一个能撑起 2% 阈值判定的数量 —— 2% 阈值在
「窗口内只有 1 个包」时是没有意义的（丢 1 个就是 100%）。取 **50**：
2% 阈值在 50 个包上意味着 1 个包的粒度（2%），是可判定的。

**未满窗口时**：`has_tc_loss_ratio = false`，BWE **不**做阈值判定 ——
它退回「上一次判定的结果」，而不是用半窗口的比率去比阈值。

### 五、BWE 侧：阈值判定改用窗口化丢包率

`plugins::BweFeedback` 加一个 additive 字段：

```cpp
    /** The transport-cc loss ratio, measured over an observation window
     *  and exponentially smoothed.  0 when the window is not yet full. */
    double windowed_loss_rate = 0.0;

    /** True once `windowed_loss_rate` is meaningful (the window is full). */
    bool has_windowed_loss_rate = false;
```

BWE 的丢包事件判定改成：

- **有** `has_windowed_loss_rate` → 用 `windowed_loss_rate` 跟阈值比。
- **没有** → 沿用现有的 `loss_rate`（逐次瞬时值）判定。

这样**不破坏现有行为**：任何不产出窗口化比率的调用方（自定义
`INetFeedback` 实现、单元测试直接构造 `BweFeedback`）都走原路径。

**「一次丢包事件一次减半」的语义保留**：边沿触发（loss rate 跨过阈值）、
一次事件一次下降 —— 这部分（RFC 5348 §5.2 的「一个窗口内若干丢包算一次
事件」）**是对的**，本片不动它。本片修的是**「事件」被识别得太多**：
逐次 feedback 的瞬时比率让每一次单包丢失都成为一次「跨过阈值」。

### 六、2% 阈值：本仓库自己的调参

`kLossEventThreshold = 0.02` **不是 RFC 规定的**（RFC 8698 用
`PLRREF = 0.01` 作为**参考比率**参与 `DLOSS` 折算，不是硬阈值）。本片：

- 把它**如实标成本仓库的调参**，注释里写明它不是任何 RFC 的阈值；
- **不改它的值**（改值是另一个决定，且没有依据）；
- 在规格里记录它**为什么是 2%**（在 50 包窗口上 1 个包 ≈ 2%，是可判定的
  最小粒度）。

### 七、不动的部分

- **RR 路径**：RTCP 的 fraction-lost **本身就是窗口值**（报告间隔），没有
  这条缺陷。`snap_.loss_rate` 保持逐次语义。
- **延迟趋势**：只读 `arrival_trend.hpp` 的 `kBaselineWindow = 8`（按**样本数**）
  是延迟信号的窗口，与丢包窗口无关，不动。
- **`change_interval` 闸门**：上一轮已加，不动。

## 验收标准

### 一、窗口化与去重

1. **单包丢失不触发下降**：一条包含 1 个丢包（窗口内 50+ 包）的 feedback
   **不**产生乘性下降。
   验证方式：`src/modules/net_feedback/tests/test_net_feedback.cpp` 与
   `src/modules/bwe/tests/test_bwe.cpp` 各有一条断言。
2. **持续丢失仍然触发**：窗口内持续丢包，窗口化比率跨过阈值，**触发**一次
   乘性下降。
3. **重叠的 `base_seq` 不重复计入**：连续两条 feedback 的 `base_seq` 区间
   重叠，重叠部分的包**只算一次**。
   验证方式：一条断言，两条 feedback 后窗口化比率与「不重叠」的等效场景
   **相同**。
4. **窗口未满不算数**：`has_tc_loss_ratio` 在窗口填满前为 `false`，BWE 在
   这期间不因它判定。
5. **平滑生效**：连续两条等比率的 feedback，平滑后的比率按
   `ALPHA=0.1` 收敛（第二条是 `0.1*p + 0.9*p_prev`）。

### 二、行为不变

6. **RR 路径不变**：`loss_rate` 与 `snap_.loss_rate` 的语义不变。
7. **不产窗口化比率的调用方行为不变**：直接构造 `BweFeedback`（不填新
   字段）的现有测试**全部仍然通过**。
8. **transport-cc 的到达序列不变**：`tc_arrival_deltas_ms` 的形状与内容不变。

### 三、门禁与文档

9. `CHANGELOG.md` 有对应条目。
10. `docs/adr/ADR-018-bandwidth-signal-policy.md` 的 **Implementation notes**
    更新（窗口化丢包率是 Decision 4「loss」那一项的实现细化）。
11. 公共头的 `docs/api/public_headers.manifest` 与
    只读 `tests/test_api_classification.cpp` 无需变更（**纯 additive**，无新头）。
12. `specs/slices/v1-bwe-loss-window.md` 在实施结束时补「实施发现」。

### 四、可证伪性（本片的硬要求）

13. 每条新用例都做过**变异验证**：把修复前的代码放回去，对应用例**必须失败**。
    验证方式：提交信息里点名每个变异与它抓住的用例。

## Checklists

- [ ] 窗口化 + 平滑的丢包率实现（`net_feedback` 侧）
- [ ] 重叠 `base_seq` 的去重
- [ ] `has_tc_loss_ratio` 的「窗口已满」判据
- [ ] `BweFeedback` 的 additive 字段 + BWE 侧判定切换
- [ ] `transport_manager.cpp` 不再逐次算瞬时比率
- [ ] 修掉 `RFC 8698 §5.1` 误引；2% 阈值如实标注
- [ ] 单测（net_feedback + bwe）+ 变异验证
- [ ] acceptance 套件
- [ ] `CHANGELOG.md` + ADR-018 Implementation notes + §实施发现

## 归属

`version/v7`（1.4.x 线的后续修复片）。

上游：`v1-transport-manager-bwe`（BWE 接线）、`v1-4x-r7-measurement`（测量纪律）。
本片**不依赖** R1–R6 —— 它修的是既有代码的判据，不新增功能。

## 实施发现

### 一、误引的确切形状（规格 §依赖事实 一 属实）

`src/modules/bwe/src/bwe.cpp` 与 `goog_cc_bwe.cpp` 原本各写「RFC 8698 §5.1：
一次丢包事件一次减半，2% 阈值」。实施时逐条核对：

* RFC 8698 = **NADA**（*Network-Assisted Dynamic Adaptation*，Cisco/Intel，
  2020-02）。§5.1 是「Receiver-Side Operation」，§5.1.2 是「Estimation of
  Packet Loss/Marking Ratio」—— **这才是本片判据的出处**（窗口 `LOGWIN`、
  平滑 `ALPHA`），但**没有** 2% 阈值、**没有**「减半」。
* 「一次丢包事件 = 一次减半」的出处是 **TFRC（RFC 5348）§5.2**，理由是
  「TCP 在单个 RTT 内通常只做一次减半」。

实施时把两处都改对：BWE 前端引用改为 **RFC 5348 §5.2**（事件语义）+
**RFC 8698 §5.1.2**（测量语义），2% 阈值在两个前端的注释里都明确标成
**本仓库自己的调参**。

### 二、去重的实现形态：滑动窗口位图，不是无界集合

规格 §二 设想的是「`last_accounted_seq` + 一个固定容量的环形记录」。实施时
换成了**按序号直接索引的滑动窗口位图**，理由是它把测试从 O(n) 降到 O(1)：

* transport-wide 序号是 16 位且单调前进，一个包只可能在**反馈窗口仍然重叠**
  的期间内再次出现。
* 槽位用 **tag**（槽位最后持有的序号）标记：tag 不匹配 = 槽位已被回收给
  别的序号 = 未记账过。位图清零即等价于「无 tag」（tag 本身就是序号，
  没有可表示的「空」值，所以清位图而不是清 tag）。
* `kSeqWindow = 4096` 是草案能描述的最宽反馈（16 位包状态向量）的四分之一
  量级，且是 2 的幂，索引即掩码。

实施时**发现**的第一版实现是**向量 + 线性扫描**（O(n²)）—— 那条路径是
引擎线程上的每秒 10-20 次反馈、每次几百个包，几百万次比较在做无事，换成了
上面的位图。

### 三、窗口「已满」的判据：两条，取或

规格 §四 给的是「时间跨度满 **或** 包数够」。实施照办，并明确了两个下界的
理由：

* **时间**：`now - loss_window_.front().at >= loss_observation_window`。
* **包数**：`kMinWindowPackets = 50` —— 2% 阈值在 50 个包上意味着「1 个包」
  的粒度（2%），是可判定的最小粒度；在 1 个包上，丢与不丢是 0% / 100%，
  与 2% 阈值不可比。

窗口**右移**时把最老一条 feedback 的贡献**减回去**（窗口存的是每条 feedback
的 `(到达时刻, 计入的接收数, 计入的丢包数)` 三元组，不是累加和）。

### 四、两条实现上必须说清的事

1. **窗口未满时 `has_tc_loss_ratio` 为假，BWE 退回到「上一次的判定」**，而不是
   用半窗口的比率去比阈值。BWE 侧的实现在 `bwe.cpp` / `goog_cc_bwe.cpp` 里
   是一条 `judged_loss_rate` 的三元选择：
   `has_windowed_loss_rate ? windowed_loss_rate : loss_rate`。
2. **`loss_rate` 的语义一个字没改** —— 它是 `NIMRTC_API_STABLE` 字段，改语义
   就是破坏契约。它仍然是**逐次**的瞬时值（观测与调试用），窗口化的那个是
   **新增字段** `windowed_loss_rate`。两条并存。

### 五、与本片一起修掉的两处相邻缺陷（超出本片规格的「不做」清单，但同源）

实施本片时在同一条判据链路上发现并修掉两处：

* **Goog-CC 的 REMB 覆写后门**（`goog_cc_bwe.cpp`）：该分支原只查
  `loss_event_pending_`，而那个闩锁是边沿触发的 —— 减半施加后**立刻清空**，
  持续丢包期间不会重新置位，于是 `!loss_event_pending_` 恒真，REMB 在丢包
  持续期间把速率抬回去（减半有界、抬升无界）。改后该分支同时查 `is_lossy`。
  **与本片同源**：本片把「判定用的比率」换成窗口化比率之后，这个后门就更是
  一个「用另一条不受约束的路径绕过判定」。
* **`net_feedback` 的 O(n²) 序号记账**（见 §二）。

另外，**GMSSL 控制通道的能力判断**（`control_transport()` 只判
`dtls.lock()` 非空）也在这轮里修掉了：DTLS seam 加
`supports_app_data()`，引擎据此对「扛不住 app data 的后端」明确报错。

### 五之一、REMB 抬升绕过了刚加上的「变更速率有界」（同源的第三条）

上面那条 Goog-CC 的 REMB 覆写后门修的是**「链路有损时不该抬」**。实施这轮
里又发现同一处分支还有**另外三条**同形状的缺陷 —— 都是「改速率的路径没有
看链路的真实状态」：

1. **抬升完全不受 `change_interval` 约束。** 那条闸门是本仓库自己加的
   （配置把它记为「两次连续码率变化之间的最小间隔」），当时只加在了**下降**
   路径上。REMB 覆写是一次**抬升**，它每条干净样本都把速率搬到对端的数字，
   从不查那条间隔 —— 对端每 50 ms 报一次 REMB 就是每秒搬 20 次。
   结果是**减半有界、抬升无界**：刚修好的「变更速率有界」在抬升路径上
   完全没用。
   改后抬升也走 `may_change()` 闸门；**来不及采纳的 REMB 被延迟而不是丢弃**
   —— 「间隔没到」不是「对端错了」，丢掉它等于让估计器在对端下次发之前
   一直不听对端的话。
2. **「抬升」可以把速率压低。** 那条判据只比了 `smoothed_bps_`。而
   `smoothed_bps_` 是指数平滑值，它**滞后于**当前目标：抬升之后它还在
   目标**下面**，于是夹在两者之间的 REMB 过了判据，覆写把速率设成
   **低于**刚抬上去的那个数 —— 一个把拥塞响应撤销掉的「抬升」。
   改后候选值同时比 `smoothed_bps_` 和 `current_bps_`。
3. **Goog-CC 的拥塞守卫在它最该守的那条路径上是空的。** 它查的是
   **延迟趋势**（`delay_overuse`）而不是**拥塞判决**（`overuse`）。
   transport-cc 路径上两者是同一个东西（趋势就是判决），但 **loss/RTT
   路径**上判决来自 RTT 闸门，`delay_overuse` 恒为假 —— 那条路径上守卫
   什么都没做，REMB 在估计器自己刚判「这条路径拥塞」的报告上被采纳。

另外，REMB 抬升现在**记作一次变更**（`last_change_time_`）并**结束本轮
探测**（`last_probe_time_`），所以加性增量不会在 REMB 抬升之上再领一次
探测时间。

两个前端带**同一条**规则 —— 换个前端就换了行为，这条在拥塞链路上不可接受。

### 五之一之二、丢包阈值低于它自己的分辨率（本片第三条，也是本片最后一条）

上面 §五之一 修的是「REMB 绕过变更速率有界」，是**频率**上的洞。本片原来
的判据还有**分辨率**上的洞，而这一条是外部审阅点名的：

> **丢包阈值低于它自己的分辨率。** `loss_rate` 是单窗口比率，分辨率 1/N；
> 20 包/窗时丢 1 个就是 5%，是 2% 阈值的 2.5 倍，丢 20% 也是同一档。
> `a3ada72d` 只限住了频率，没修分辨率 —— 一个抖动包换 20 秒糊画。

实施时把这条查到底，得到三个结论：

**一、本片（`5b0b5f24`）已经把「单窗口比率」换掉了，但没换掉「比率」。**
§五 换掉的是**测量的范围**（逐次 feedback → 观测窗口），这条换掉的是**判据
的分辨率**。两者不是一回事：窗口化之后，判据仍然是「比率 ≥ 2%」，而 **N 个
包的比率分辨率就是 1/N**，所以 2% 阈值比它的测量**更细**：

| 窗口内丢包 | 窗口内总包 | 比率 | 相对 2% 阈值 |
|---|---|---|---|
| 1 | 50 | 2 % | 正好压在阈值上 |
| 1 | 20 | 5 % | 2.5 倍 |
| 20 | 100 | 20 % | 10 倍 |

**三种情况落在同一档**，判据无法区分。后果是**一个抖动包**（乱序、单次队列
溢出都能造成）就足以换掉整个拥塞区间的带宽。

**二、修的不是阈值的「值」，是判据「用上了什么」。** 换一个百分比（1%？5%？
10%？）只是挪动「哪一种情况先跨过」，**任何一个百分比都分辨不了**「一个包被
抖掉了」和「五分之一的窗口掉了」—— 百分比是一个**不含分辨率**的陈述。
分辨它们的是**计数**：比率是把信息扔掉的那个测量，**计数**才是把两种情况
分开的那一个。

所以判据变成**两条**：

1. 窗口化比率 ≥ 2 %；
2. **窗口内丢掉的包数 > 1**。

一个包是测量能分辨的**最细区别**，按构造就是噪声；**两个包**才是一「串」，
一串才是拥塞。阈值本身（2 %）与 `kMinWindowPackets`（50）都没动。

**三、计数必须与比率描述同一批包，所以计数由采集器报。** `net_feedback` 侧
把窗口的**去重后**计数（`tc_window_packets_lost` / `tc_window_packets_total`）
与比率一起报出来，引擎把它送进 `BweFeedback::windowed_packets_lost` /
`windowed_packets_total`。如果计数取的是**最后一次 feedback** 的，它与窗口
的比率就不是同一批包 —— 判据在拿两个测量互相比较。

**四、判据只有一份实现**（`src/modules/bwe/src/loss_criterion.hpp`），两个前端
共用。这条与 §五之一 是同一个理由：**前端是宿主的选择**，换个前端就换了行为，
在拥塞链路上不可接受。**没有计数时**（自定义 `INetFeedback`、手搓
`BweFeedback` 的既有调用方）回落到「只看比率」，逐字保持它们一直以来的行为。

### 五之二、能力声明与实现必须同源（这条是实施中踩出来的真缺陷）
上面那条 `supports_app_data()` 的修复**自己带出了第二个缺陷**，而且它比
第一个更难看见，值得单列：

`supports_app_data()` 的默认值是 `false`，seam 上 `send_app_data()` 的默认值
是「返回 `kErrNotReady` 的空实现」—— 两个默认值**互相印证**，所以「两个都
没实现」的后端是一致的。但「**只实现了一个**」的后端不一致，而 C++ 没有
办法直接问「你是否覆写了某个虚函数」，所以能力声明只能靠人工记得加。

QoE 套件的假 DTLS session 正是这种：它的 `send_app_data` / `take_app_data`
**一直是真的**（往 bus 上真投递），但它是**在能力查询存在之前**写的，所以
没有声明。引擎于是判它「扛不住 app data」，拒绝开控制通道，**15 个 QoE
用例**全红 —— 而且错误信息说的是「这个后端扛不住 app-data 记录」，指的
却是**完全相反**的事。

两条修法：

1. 假后端声明它有的能力（机械修复，恢复那 15 个用例）。
2. 声明与实现**必须一起动**，所以 seam 现在两边都问：**覆写了
   `send_app_data` 却没覆写 `supports_app_data()`** 的后端，是引擎会误判的
   后端，而树上没有任何东西会这么说，直到某个跑在 app-data 通道上的用例
   以一个**指错原因**的错误信息变红。现在有一条守卫用例直接说这件事。

守卫用例的**变异验证**：把假后端的声明改成 `false`，**6** 个用例变红（守卫
本身 + 5 个跑在 G1 通道上的）。改回，12 个全过。

另外，实施时对全树做了同形状的审计（覆写 `send_app_data` 却没声明能力）：
`src/modules/dtls/**` 与 `tests/**` 现在是一致的。**GMSSL 后端两个都没实现**
（它没有 `send_app_data`，也没有 `supports_app_data`），所以它**扛不住**
app data —— 这正是「扛不住就明确报错」这条修复要暴露的情况。

### 六、变异验证记录（验收标准 13）

每条新用例都做过变异验证 —— 把修复前的实现放回去，对应用例**必须失败**：

| 变异 | 变红的用例 |
|---|---|
| `account_sequence` 恒返回 true（去重去掉） | `NetFeedback.AnOverlappingFeedbackIsNotCountedTwice`、`NetFeedback.AnOverlapMarkedNotReceivedIsNotCountedAsALoss` |
| BWE 判回 `feedback.loss_rate`（窗口化去掉） | `BweTest.ASingleLostPacketDoesNotCutTheBitrate`、`GoogCcBweTest.ASingleLostPacketDoesNotCutTheGoogCcBitrate`、`BweTest.TheWindowedRatioIsWhatTheEdgeTriggerCompares` |
| `ALPHA` 视作 1（平滑去掉） | `NetFeedback.TheSmoothingFactorIsApplied` |
| 总是报 `has_tc_loss_ratio`（窗口未满判定去掉） | `NetFeedback.TheLossRatioIsNotMeasuredBeforeTheWindowIsFull` |
| 窗口不右移（滚动去掉） | `NetFeedback.TheWindowRollsAndForgetsOldFeedbacks` |
| Goog-CC 的 REMB 守卫去掉 `!is_lossy` | `GoogCcBweTest.SustainedLossDoesNotLetTheRembOverrideTheEstimate` |
| `dtls_can_carry_app_data()` 换回裸 `dtls.lock()` | `EngineControlChannel.ADtlsBackendThatCannotCarryAppDataIsAHardError` |
| 假后端的 `supports_app_data()` 改成 `false`（声明与实现脱节） | `EngineControlChannel.TheAppDataCapableFakeDeclaresTheCapability` + 5 个跑在 G1 通道上的用例 |
| REMB 抬升去掉 `may_change()` 闸门 | `BweTest.TheRembRaiseIsBoundedByTheChangeInterval`、`BweTest.ADeferredRembIsAppliedOnceTheIntervalHasPassed`、`GoogCcBweTest.TheRembRaiseIsBoundedByTheChangeInterval`、`GoogCcBweTest.ADeferredRembIsAppliedOnceTheIntervalHasPassed` |
| 延迟的 REMB 被丢弃（`pending_remb_bps_ = 0`） | `BweTest.ADeferredRembIsAppliedOnceTheIntervalHasPassed`、`GoogCcBweTest.ADeferredRembIsAppliedOnceTheIntervalHasPassed` |
| 抬升判据去掉 `remb > current_bps_` | `BweTest.ARembBetweenTheSmoothedValueAndTheTargetDoesNotLowerIt` |
| Goog-CC 的守卫换回 `!delay_overuse` | `GoogCcBweTest.ARembDoesNotUndoTheRttDrivenBackOff` |
| **判据去掉计数条件**（`packets_lost < kMinLossPackets` 不再拒绝） | `BweTest.ASingleLostPacketInAWindowIsNotCongestion`、`BweTest.TheCountAndTheRatioMustAgree`、`GoogCcBweTest.ASingleLostPacketInAWindowIsNotCongestion`、`GoogCcBweTest.TheCountAndTheRatioMustAgree`、`GoogCcBweTest.TheTwoFrontEndsJudgeTheSameWindowTheSameWay`（5 条） |
| **采集器不报窗口计数**（`tc_window_packets_*` 置 0） | 上面那 5 条 + `NetFeedback.TheWindowReportsItsLostPacketCount`、`NetFeedback.TheWindowsCountsAreTheDeduplicatedOnes`（7 条） |
| **引擎把计数清零**（不送进 `BweFeedback`） | `TransportManagerBwe.FeedBweCarriesTheWindowsCounts`（1 条） |
| **Goog-CC 前端只比比率**（不复用共享判据） | 10 条（含 `GoogCcBweTest.ASingleLostPacketInAWindowIsNotCongestion`、`GoogCcBweTest.TheTwoFrontEndsJudgeTheSameWindowTheSameWay`、`GoogCcBweTest.LossCausesMultiplicativeDecrease`） |

### 七、验收套件

`tests/acceptance/v1-bwe-loss-window/acceptance.test.cjs`：13 条验收标准逐条
落成真实断言，手段是「跑 build 树里的 gtest 二进制（`test_net_feedback_test`
/ `test_bwe_test`）+ 读源码静态断言 + 真跑只读 `scripts/api_freeze_scan.js` /
只读 `scripts/check_api_manifest.py`」。
