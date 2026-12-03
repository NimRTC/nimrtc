# Slice: r7-loss-measurement

## Spec

**R7（1.4.x / Track R wave 5）：测量 —— 在已提交的 hostile profile 上，
三个数字**并排**报告并**作为产物提交**：**RTX-only**（v1.3.0 基线）、
**RTX + FEC**、**RTX + FEC + simulcast**（两层可用、一层被请求）。
产物报告**冻结次数、p95 端到端延迟、NACK 率、FEC 恢复数、层切换数**，
并且这次的**头条是后两者在每一项上都不输给前者**。**

    10|来源：只读 `docs/plan/v1.4x-loss-layers-plan.md` §2 R7、§3.1 依赖顺序、
§4 writeset、§5 R7 DoD、§6 R7-1（RTX-only 是 M3 固定码率基线的正确替代）。

本片是 `v1.4.0` tag 之后 Track R 的**最后一片**（wave 5）。
它**测量**R1–R6 交付的东西，不新增功能。

**它关闭的是什么**：只读 `docs/plan/remote-desktop-plan.md` §B.4 M3 剩下的那个开口 ——
「在真实硬件上跑固定码率基线对比」。R7 用**正确的基线**（RTX-only）关闭它，
并**点名这次替换**。

## Summary

**三个基线在同一 profile 上并排，产物提交，头条是后两者不输。**
    20|
## 目标

1. 在**已提交的 hostile profile** 上跑三个配置：
   - **RTX-only**（v1.3.0 基线）
   - **RTX + FEC**
   - **RTX + FEC + simulcast**（两层可用、只请求一层）
2. 报告并**并排**展示：**冻结次数、p95 端到端延迟、NACK 率、
   FEC 恢复数、层切换数**。
3. 产物**提交**（`docs/benchmarks/…`），**可以从它自己的数字重新推导**。
4. **头条**：后两个配置在**每一项**指标上**都不输给** RTX-only。

## 与其它片的边界（本片**不做**）

- **不做** 新功能：FEC 由 R2 交付、simulcast 由 R4 交付、层切换由 R4 交付、
  测量钩子由 v1.3 的 QoE 收集器（plan J3 / J6）交付。本片**只跑、只记、只写产物**。
- **不做** 改任何**协议行为**：如果测量暴露出问题，那是**另一个片**的事 ——
  本片**如实报告**，不为了好看去调参。
- **不做** 浏览器互操作的测量。
- **不做** 公共头破坏性改动（如果需要加测量专用配置键，则 additive）。

> **只读清单**（与其它片同批在途文件，分开成条以免只读作用域扩散）：
>
> - 只读 `cmake/NimRTCStageCerts.cmake` —— 不由本片修改
> - 只读 `scripts/test_stage_dtls_certs.py` —— 不由本片修改
> - 只读 `docs/plan/remote-desktop-plan.md` —— M3 开口的出处，本片**不改**它
> - 只读 `tools/check_v14x_plan_status.py` —— 自检纪律的**参照**，本片不改它

## 范围

- `docs/benchmarks/v1.4x-loss-layers.md`（**产物**：三基线并排的测量报告）
- `scripts/measure_loss_layers.py`（测量脚本：跑三个配置、收集指标、生成产物）
- `scripts/test_measure_loss_layers.py`（脚本的**自检**（synthetic corpus））
- `src/engine/include/nimrtc/engine/engine.hpp`（additive：测量所需的配置键，若需要）
- `tests/CMakeLists.txt`（构建接线，若需要）
- `tests/test_r7_measurement.py`（若指标以 C++ 侧断言更稳，则加这一条）
- `docs/api/public_headers.manifest`（ADR-015：新增公共头的清单同步）
- `tests/test_api_classification.cpp`（ADR-015：新增公共头的基线同步）
- `CHANGELOG.md`（ADR-015：新增公共头的变更记录条目）
- `tests/acceptance/v1-4x-r7-measurement/**`（切片验收）

## 设计

### 三个基线，一个 profile

**profile 是 hostile** —— v1.3 的 Q5 profile：5 % 丢包 / 80 ms / 40 ms 抖动 /
10 % 重排。选它的理由：**两个版本的证据可比**
（v1.3 的数字就是在它上面测的）。

三个配置：

| 配置 | RTX | FEC | Simulcast | 用途 |
|---|---|---|---|---|
| **rtx_only** | 开 | 关 | 关 | v1.3.0 基线 |
| **rtx_fec** | 开 | 开 | 关 | FEC 单独的贡献 |
| **rtx_fec_simulcast** | 开 | 开 | 开（两层可用，一层被请求） | 分层单独的贡献 |

第三个配置**必须**是「两层可用、只请求一层」 —— 因为计划 §2 R7 说的是
「simulcast（两层可用、一层被请求）」。测「三层全发」是另一个问题。

### 指标

| 指标 | 来源 | 为什么 |
|---|---|---|
| 冻结次数 | 渲染时钟（plan J3 / E9） | 冻结是用户体验里最刺眼的一个 |
| p95 端到端延迟 | 渲染时钟 | 冻结之外，延迟是第二个刺眼的 |
| NACK 率 | RTX 反馈 | FEC 的效果**体现在这里**（NACK 下降） |
| FEC 恢复数 | R2 的 `fec_recovered` | 恢复归恢复，重传归重传 |
| 层切换数 | R4 的层切换计数 | 分层是否真的在动 |

### 头条与「不输」

头条是：**后两个配置在每一项指标上都不输给 RTX-only**。

「不输」的判据要**明确写下来**，不能靠读：

- **NACK 率**：**不高于**基线（这是 FEC 的主要收益，应该**明显低于**）。
- **FEC 恢复数**：基线是 0（它没有 FEC），所以这一项**必然不输** ——
  产物的这一列是「基线 0 / FEC-run > 0」，**头条里不单独列**。
- **冻结次数 / p95 延迟**：**不高于**基线（在容差内）。
- **层切换数**：第三个配置 > 0 是**预期**，不是回归。

容差要写清楚（比如「p95 延迟允许 +2 % 以内的回归」），
否则「不输」是主观的，产物就不可复现。

### 产物

`docs/benchmarks/v1.4x-loss-layers.md`：

- 三个配置的**并排**表格；
- **profile 的完整定义**（丢包/抖动/重排/时长/轮次）；
- **运行环境**（机器、构建类型、commit）；
- **容差**与判据；
- **可以重新推导**的说明：给出跑它的命令。

计划 §10 的探针对本片的要求：产物里要有自己的标记
`rtx_only` / `fec_recovered`（检查器的 R7 行找的就是这两个）。

### 脚本的自检纪律

测量脚本必须有**自检**（synthetic corpus）—— 与
只读 `tools/check_v14x_plan_status.py --self-test` 同一套纪律：

- 用**合成的**输入（不是真的跑网络）验证指标提取与判据逻辑；
- 断言「不输」的判据在合成数据上**成立**与**不成立**两种情况下都给出正确结论。

理由（v1.4 §10 的教训）：一个只在「结果好看」时才对的判据，
在结果不好看时是**沉默的**。

## 验收标准

1. 三个配置在**同一** hostile profile 上跑出**并排**的数字：
   验证方式：产物里有三列数字，且 profile 定义**只出现一次**。
2. 产物报告**全部五项**指标（冻结、p95 延迟、NACK 率、FEC 恢复、层切换）：
   验证方式：产物里五项都在，且每项都有三个配置的数值。
3. 头条是「后两者在每一项上都不输」，且**容差写明**：
   验证方式：产物里有一条明确的判据句 + 容差数值。
4. 产物**可重新推导**：
   验证方式：产物里给出跑它的命令 + commit + 环境。
5. 测量脚本有**自检**，且合成数据上判据**两个方向**都正确：
   验证方式：`python scripts/test_measure_loss_layers.py` 绿。

## Checklists

- [ ] 测量脚本：跑三个配置、收集五项指标
- [ ] 脚本自检（synthetic corpus，判据两个方向都验证）
- [ ] 产物：并排表格 + profile 定义 + 环境 + 容差 + 重跑命令
- [ ] 产物含 `rtx_only` / `fec_recovered` 标记（plan §10 的 R7 探针）
- [ ] 头条：后两者在每项指标上不输，容差写明
- [ ] 切片验收 `tests/acceptance/v1-4x-r7-measurement/` 全绿

## 归属

`version/v7`（1.4.x Track R wave 5，Track R 的最后一片）。
依赖：**R2**（FEC）、**R4**（simulcast 与层切换）、**R6**（如果纳入层切换的测量）。
下游：M4 里程碑（计划 §5：R1–R7 全部关闭 + release notes + Track E/S/Q/N/D 验收不回归）。
