# Slice: r5-ladder-split

## Spec

**R5（1.4.x / Track R wave 4）：多编码阶梯拆分 —— 一个流携带三个 encoding 时，
那个流的份额（钱）按**权重**用**最大余数法**分配给各 encoding ——
与音频/视频拆分**同一条规则**（只读 `src/engine/src/bandwidth_allocation.hpp`，
**一条规则不是两条**）；阶梯的档位变化按**确定的顺序**（高 → 低）移动 encoding；
一条**分辨率下限**规则保证至少一个 encoding 在下限之上。**

    10|来源：只读 `docs/plan/v1.4x-loss-layers-plan.md` §2 R5、§3.1 依赖顺序、
§4 writeset、§5 R5 DoD。

本片是 `v1.4.0` tag 之后 Track R 的第四片（wave 4，与 R6 同波）。
它**建立**在 R3（encoding 列表）与 R4（协商与层选择）之上：
R3 交付了「一个流携带 N 个 encoding」，R4 交付了「哪些 encoding 被启用」，
本片交付「**每个 encoding 分到多少带宽**」。

## Summary

**流的份额按权重用最大余数法分给各 encoding（复用既有规则）；阶梯按序移动；下限守住。**
    20|
## 目标

1. **一条规则，不是两条**（R5 的核心）：流的份额在 encoding 之间的分配，
   用 只读 `src/engine/src/bandwidth_allocation.hpp` 里**音频/视频已经在用的**同一条规则 ——
   按权重比例、**最大余数（Hamilton）法**、整数运算不丢比特。
   **不新写一个分配算法。**
2. `compute_video_stream_shares()` 增加**第二层调用**（不是第二个函数形状）：
   第一层分给流，第二层把流的份额分给它的 encoding。
3. 阶梯的档位变化按**确定的顺序**移动 encoding（**高 → 低**）：
   带宽变紧时先降**最高**档的 encoding。
4. **分辨率下限**：无论怎么分，至少**一个** encoding 保持在配置的分辨率下限之上。

## 与其它片的边界（本片**不做**）

- **不做** 采集侧的「一路源拆成多档」（R5 的另一半？——**做**，见下）：
  本片交付的是**带宽分配的拆分规则**；把**一路采集源**编码成多档分辨率
  是 R5 的采集侧部分，但**必须**与本片的分配规则同片落地 ——
  否则「分配的份额」没有对应的「被编码的档位」。
- **不做** SVC 接收（R6）：R6 是接收侧的 SVC，与本片的发送侧拆分不同。
- **不做** 协商与层切换（R4）：本片消费 R4 的结果，不重新协商。
- **不做** 测量（R7）。
- **不做** 公共头破坏性改动：所有新符号 additive。

> **只读清单**（与 R1/R3 同批在途文件，分开成条以免只读作用域扩散）：
>
> - 只读 `cmake/NimRTCStageCerts.cmake` —— 不由本片修改
> - 只读 `scripts/test_stage_dtls_certs.py` —— 不由本片修改
> - 只读 `src/engine/src/bandwidth_allocation.cpp` —— 本片**复用**它的规则，不改它
> - 只读 `src/engine/src/bandwidth_allocation.hpp` —— 本片**复用**它的规则，不改它
> - 只读 `src/modules/video_bitrate_control/**` —— 阶梯本身不变，本片只决定「谁先降」

## 范围

- 只读 `src/engine/src/bandwidth_allocation.hpp` —— **复用**其规则，本片不改它
- `src/engine/src/engine_video_streams.cpp`（第二层调用：流份额 → encoding 份额）
- `src/engine/src/engine_video_state.hpp`（encoding 份额与下限状态）
- `src/engine/src/video_stream_set.hpp`（encoding 的份额字段）
- `src/modules/video_bitrate_control/**` —— 阶梯本身不变，本片只决定「谁先降」
- `src/engine/include/nimrtc/engine/engine.hpp`（additive 公共表面：配置键 + 统计字段）
- `src/engine/CMakeLists.txt`（构建接线，若需要）
- `tests/CMakeLists.txt`（构建接线）
- `tests/test_r5_ladder_split.cpp`（拆分规则测试：最大余数法、权重、下限）
- `docs/api/public_headers.manifest`（ADR-015：新增公共头的清单同步）
- `tests/test_api_classification.cpp`（ADR-015：新增公共头的基线同步）
- `CHANGELOG.md`（ADR-015：新增公共头的变更记录条目）
- `tests/acceptance/v1-4x-r5-ladder/**`（切片验收）

## 设计

### 一条规则，不是两条

只读 `src/engine/src/bandwidth_allocation.hpp` 已经有：
- **保留流**（音频）先按 share 取份额，有**硬下限**；
- **弹性流**按 `weight` 比例分剩下的池子，用**最大余数（Hamilton）法**，
  整数运算，`leftover` 一比特不丢也不凭空造；
- 确定性 tie-break（同余数时靠前的赢）。

R5 **必须复用**这套语义。做法有两种，**选后者**：

- ❌ 在 `video_stream_set.hpp` 里另写一个「按权重分份额」的小函数 ——
  这就是「两条规则」，会漂移。
- ✅ **把 `allocate_bandwidth()` 提升为可复用的第二层调用**：
  encoding 列表本身就是一组「弹性需求」（`weight` = `target_share`），
  直接喂给同一函数。

也就是说：**同一条规则，跑两遍**。
第一遍：会话的估计 → 各流。第二遍：某流的份额 → 它的各 encoding。

`compute_video_stream_shares()` 因此**多一层调用**，但**不换一个函数形状**。

### 权重 = `target_share`

R3 已经给每个 encoding 一个 `target_share`（相对份额，0 = 不参与分配）。
R5 用它当弹性需求的 `weight`：

- `target_share == 0` 的 encoding **不参与**分配（沿用既有语义：
  零权重的弹性流不取池子，也不稀释别人的权重）；
- 其余按 `target_share` 比例分。

### 阶梯按序移动（高 → 低）

带宽变紧时，encoding 的档位要**让位**。顺序必须是**确定的**：

1. **先降最高档**的 encoding（它省下来的最多）；
2. 依次向下；
3. **最低档不动**（除非连它都保不住）。

「高 → 低」的依据是分辨率：降最高档省下的码率最多，
对画质的损伤最小（因为还有低档兜底）。

阶梯本身（`src/modules/video_bitrate_control/`）**不变** ——
**每个 encoding 拥有自己的一个 ladder**（R4 已经把 encoding 与 ladder 一一对应）。
本片只决定**谁先降**，不改 ladder 内部。

### 分辨率下限

一条规则保证：**无论怎么分，至少一个 encoding 在下限之上**。

- 下限是配置的（每档有自己的下限）；
- 分配**塌陷**（估计很小、权重很不均）时，规则把份额**保给**下限之上的那个 encoding；
- 断言：**至少一个 encoding 的分辨率 ≥ 它的下限**。

这条规则的存在理由：一个流如果所有 encoding 都被压到下限以下，
接收端就**没有任何可看的档** —— 流等于死了，而它还占着带宽。

### 公共表面（全部 additive）

- `Config` 新增：
  - `encoding_resolution_floor`（每档的分辨率下限，默认 0 = 不设下限）；
  - `encoding_split_enabled`（bool，默认 false = 今天的行为）。
- 统计新增：每个 `VideoEncodingStats` 带 `allocated_bps`（分到的份额）
  与 `ladder_level`（阶梯档位）。

## 验收标准

1. 流的份额按权重用**最大余数法**分给 encoding，**总和不丢比特**：
   验证方式：拆分测试断言各 encoding 的份额之和**等于**流的份额。
2. 分配用的是**既有规则**（不是新算法）：
   验证方式：单元测试与 `src/engine/src/bandwidth_allocation.cpp` 旁的既有测试**对照** ——
   同样的权重与池子，encoding 层的分配结果与既有函数的分配结果**逐项相同**。
3. `target_share == 0` 的 encoding 不参与分配，且不稀释别人：
   验证方式：拆分测试断言零权重 encoding 份额为 0，其余 encoding 份额不变。
4. 阶梯按**高 → 低**的顺序移动：
   验证方式：拆分测试断言带宽变紧时最高档先降。
5. 分配塌陷时**至少一个** encoding 在分辨率下限之上：
   验证方式：下限测试断言极端权重/极小估计下仍有 encoding 守住下限。

## Checklists

- [ ] 复用 只读 `src/engine/src/bandwidth_allocation.hpp` 的规则（同一函数、跑两遍）
- [ ] `compute_video_stream_shares()` 增加第二层调用，函数形状不变
- [ ] 权重 = `target_share`，零权重不参与也不稀释
- [ ] 阶梯按高 → 低移动，ladder 本身不变
- [ ] 分辨率下限规则：至少一个 encoding 守下限
- [ ] 公共表面全部 additive，manifest 与基线同步
- [ ] 切片验收 `tests/acceptance/v1-4x-r5-ladder/` 全绿

## 归属

`version/v7`（1.4.x Track R wave 4）。
依赖：**R3 必须先合并**（encoding 列表）、**R4 必须先合并**（哪些 encoding 被启用）。
下游：R6（SVC 接收需要 layer 集合）、R7（测量）。
