# Slice: p3-googcc-trendline-r2

> **取代 `p3-googcc-trendline`。** 本规格是同一目标的重述（r2）：正文与该切片
> 一致，区别在写集与验收目录指向 r2。两者不要同时引用；以本文件为准。

## Summary

把 Goog-CC 的**延迟判据**从「到达间隔趋势 + 固定 RTT 阈值」换成真正的
**trendline 估计器**：在 (send_time, arrival_time) 上做最小二乘求斜率，
阈值随目标码率自适应，并由 Overuse 状态机决定何时真的降码率。

为什么值得做：机器人遥操作的链路是满队列型的（不是丢包型），
固定阈值要么在低码率下反应太慢、要么在高码率下被噪声触发。
自适应阈值让同一个估计器在 200 kbps 的控制流和 4 Mbps 的视频流上都判得准。

## 目标

把 Goog-CC 前端从「到达间隔趋势 + RTT 基线」升级为**真正的 trendline 延迟梯度估计器**：
在 (send_time, arrival_time) 序列上做最小二乘线性回归求斜率，用**自适应阈值**（由当前
码率的 mean/stddev 推出）判定 overuse，并以 OveruseDetector 的状态机
（Normal / Overuse / Underuse）驱动码率调整。全部在既有的 `plugins::IBwe` 接缝之后，
不改变引擎可见的 API 形状。

模块：`bwe`

## 背景：现状与差距

- 现有的 `src/modules/bwe/src/arrival_trend.hpp` 是**到达间隔趋势**：对相邻包间隔取
  累积和，与窗口最小值基线比较，`spacing > baseline * 1.25` 且增长 `>= 0.5 ms` 判 overuse。
  它不是 Google 的 trendline（后者对 (发送时刻, 到达时刻) 做回归，斜率即延迟梯度）。
- 现有 `GoogCcBwe` 的延迟判据是 **RTT 基线**（`observe_rtt` + `is_overuse`），
  阈值是固定常数，不随码率自适应。
- 只读 `README.md` 与只读 `docs/zh/architecture.md` 明确写着「simplified Goog-CC-style BWE …
  not a full trendline port」；本切片就是把这句话变成过去式。

## 范围

- `src/modules/bwe/src/trendline_estimator.hpp`（新：回归与阈值）
- `src/modules/bwe/src/overuse_detector.hpp`（新：状态机）
- `src/modules/bwe/src/goog_cc_bwe.cpp`
- `src/modules/bwe/src/arrival_trend.hpp`
- `src/modules/bwe/include/nimrtc/bwe/bwe.hpp`
- `src/modules/bwe/src/bwe_plugin.cpp`
- `src/modules/bwe/tests/test_bwe.cpp`
- `src/modules/bwe/tests/CMakeLists.txt`
- `src/plugins/include/nimrtc/plugins/bwe.hpp`
- `src/engine/src/transport_manager.cpp`
- `tests/CMakeLists.txt`
- `docs/api/public_headers.manifest`
- `tests/test_api_classification.cpp`
- `CHANGELOG.md`
- `tests/acceptance/p3-googcc-trendline-r2/**`
- `specs/slices/p3-googcc-trendline-r2.md`

## 前置切片

- v11

## Design

1. **TrendlineEstimator**：维护一个按到达时刻排序的样本窗口（默认 20 个），对
   `x = send_time_ms`、`y = arrival_time_ms` 做最小二乘，得到累积延迟梯度斜率；
   再按样本数与自相关做平滑（Google 的 `smoothing_coef` 随样本数自适应）。
2. **自适应阈值**：`threshold = k * modified_trend`，其中 `modified_trend = trend * 样本数`，
   `k` 由当前目标码率下的延迟不确定性（`mean`/`stddev` 的指数平滑）推出；码率越高，
   同样毫秒的排队延迟对应的队列字节越少，因而阈值收紧。
3. **OveruseDetector 状态机**：`kOverusingTimeThreshold`（默认 10 ms）之外，
   进入 Overuse 需要 `modified_trend > threshold` **持续**满足，避免一次抖动就降码率；
   Underuse 用于在队列排空后允许更快的回升。
4. **保留既有能力**：丢包判据（只读参考 `loss_criterion.hpp`）、REMB 覆写、`change_interval`
   限幅、EMA 平滑、`[min,max]` 钳位都不动，只替换延迟判据的来源。
5. **可回退**：旧的间隔趋势保留为可选项（`bwe_name = "goog-cc-legacy-trend"`），
   默认走新的 trendline；这样 A/B 与回归定位都可做。
6. **不改变 `plugins::IBwe` 的接口形状**；若 `BweConfig` 需要新字段，一律带默认值，
   并在 `bwe.hpp` 标注 `NIMRTC_API_UNSTABLE`。

## 验收标准

1. **回归基础正确**：给定一条无噪声、斜率为 0 的 (send, arrival) 序列，
   `modified_trend` 收敛到 0，状态机保持 Normal。
2. **正斜率判 overuse**：给定到达时刻比发送时刻增长更快的序列（模拟排队），
   状态机在不超过 10 个样本内进入 Overuse。
3. **负斜率判 underuse**：给定到达间隔缩短（队列排空）的序列，状态机进入 Underuse。
4. **自适应阈值随码率变化**：同样的延迟梯度，在更高目标码率下
   `threshold` 更小（更敏感）——一条断言即可。
5. **一次抖动不降码率**：单个样本的离群点不引起乘性下降（状态机需持续判据）。
6. **持续 overuse 触发下降**：连续 overuse 后码率乘性下降，且下降幅度受
   `change_interval` 限幅。
7. **丢包与延迟互不干扰**：丢包引起的下降与延迟引起的下降各自独立计数；
   既有 `GoogCcBweTest.ASingleLostPacketInAWindowIsNotCongestion` 等用例保持绿色。
8. **REMB 仍受守卫**：延迟 overuse 期间，REMB 抬升被拒绝
   （既有 `GoogCcBweTest.ARembDoesNotUndoTheRttDrivenBackOff` 保持绿色）。
9. **路径改变不锁死在底部**：既有 `APathChangeDoesNotLockTheEstimateAtTheFloor` 保持绿色。
10. **默认口径明确**：`bwe_name` 的默认值在本切片内**不变**（仍为 `"aimd"`），
    是否切换默认由单独的决策切片决定，本切片只提供能力与测试。
11. **变异验证**：对第 2、4、5 条各做一次变异（把持续判据去掉 / 把阈值改为常数），
    对应用例必须变红，并记录在规格末尾。

## 不在范围内

- 切换引擎默认的 BWE 实现（另开决策切片）。
- 发送侧 transport-cc 序列号扩展的生成（另开切片）。
- 改变 `plugins::IBwe` 的接口形状。

## 目录分级的默认授权（ADR-171）

| 目录 | 默认 |
|---|---|
| `tests/**`、`docs/**` | 可写（driver/工具/文档层） |
| `src/modules/bwe/**` | 可写（仅限本切片所属模块） |
| `CHANGELOG.md`、`docs/api/public_headers.manifest` | 可写 |
| `.github/workflows/**` | **不可写**（内核保护域） |

## 变异验证记录（验收第 11 条）

在本切片收尾时对 `src/modules/bwe/src/overuse_detector.hpp` 做了两次真实变异，
各自重新编译 `test_bwe_test` 并运行 `ctest -R bwe`，然后恢复源码并确认回到全绿：

| 变异 | 对应用例 | 结果 |
|---|---|---|
| 持续判据改为恒假（`arrival_ms - *overuse_started_ms_ < false`） | `OveruseDetectorTest.ASingleSpikeIsNotOveruse`、`GoogCcBweTest.AReorderedPacketKeepsTheArrivalSeriesDriving` | 变红 |
| 码率缩放钳成常数（`std::clamp(ratio, min, min)`） | `OveruseDetectorTest.AHighTargetTightensTheThreshold` | 变红 |

`tests/acceptance/p3-googcc-trendline-r2/acceptance.test.cjs` 的 AC-11 另外在临时
副本上做文本级变异，验证验收断言本身依赖那两段代码。

## 实现现状与已知差异

- **Trendline 实现**：回归是对 `(arrival, smoothed delay)` 求最小二乘斜率，
  平滑系数固定为 `0.9`（不是随样本数自适应）。规格 Design 1 描述的是
  `(send_time, arrival_time)` 上的回归与自适应平滑；之所以不同，是因为
  `BweFeedback` 目前不携带发送时刻，发送间隔由到达间隔的最小值重建。
- **阈值**：`k_up = 0.0087`、`k_down = 0.039`、`trend_gain = 8.0`、
  `min_threshold = 0.5`，学习方式是幅值驱动的 EMA，而不是由 mean/stddev 推出 `k`。
  这些数值没有在真实链路上标定过，因此本切片的 benchmark 数字不能直接与
  Goog-CC 文献对照；调整它们需要单独的标定工作与数据。
