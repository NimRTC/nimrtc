# Slice: p3-weaknet-30pct

## Summary

把「弱网可用」从宣称变成**可复现的基线**：在 **30% 丢包**下跑真实引擎对，
断言恢复能力与控制通道存活，并把结果固化成基线工件。

为什么值得做：机器人的无线链路（Wi-Fi 遮挡、工业现场干扰）经常掉到 30% 量级。
现有最差的已提交档位只有 10% 丢包（arena）和 5%+100ms（harsh），
30% 只出现在文档宣称里，没有任何测试真的跑过。

## 目标

在既有的**确定性、带种子的**损伤整形器（`net_sim::ImpairmentShaper`）之上，
新增 30% 丢包档位，并把结论写进 `docs/benchmarks/v1.5x-weaknet-30pct.md`。

模块：`net_sim`

## 背景：现状与差距

- 已经有：`ImpairmentShaper`（loss/delay/jitter/reorder/rate/queue/seed）、
  `NatRelay`、`examples/soak-p2p`（`--loss --delay-ms --jitter-ms --reorder --rate-kbps --seed --json`）、
  `tools/run_soak_impaired.py`（绿灯判据）、`tools/benchmark_weaknet.py`（档位表）。
- 缺口：**没有 30% 丢包档位**；最差已提交档位是 10%（arena）与 5%（harsh）。
  soak harness 是 example 二进制而非 ctest，验收多只断言工件结构。
- 只读参考：`docs/benchmarks/v1.4x-weaknet-arena.json`、`docs/benchmarks/v1.4x-loss-layers.md`。

## 范围

- `examples/soak-p2p/soak-p2p.cpp`
- `tools/run_soak_impaired.py`
- `tools/benchmark_weaknet.py`
- `src/modules/net_sim/include/nimrtc/net_sim/impairment.hpp`
- `src/modules/net_sim/src/impairment.cpp`
- `src/modules/net_sim/tests/test_net_sim_impairment.cpp`
- `docs/benchmarks/v1.5x-weaknet-30pct.md`
- `CHANGELOG.md`
- `tests/acceptance/p3-weaknet-30pct/**`
- `specs/slices/p3-weaknet-30pct.md`

## 前置切片

- v11

## Design

1. **档位**：在 `benchmark_weaknet.py` 的档位表里新增 `lossy-30pct`
   （loss 30%）、`lossy-30pct-jitter-100ms`（loss 30% + jitter 100 ms），
   并保持 `--tier` 选择方式不变。
2. **整形器**：若 30% 下需要区分「随机丢包」与「突发丢包」（Gilbert-Elliott 两态），
   在 `ImpairmentShaper` 上新增可选的 `burst_pct`（默认 0 = 现状行为不变），
   并在 `impairment.hpp` 里写清楚语义；默认路径的确定性必须逐字节不变。
3. **判据**（写进 `run_soak_impaired.py`）：30% 丢包下必须满足
   - 引擎不崩溃、会话不进入终止态；
   - 控制通道（DataChannel / 控制消息）**有消息成功送达**，且
   - 丢包结束后**恢复**：码率与画面在有限时间内回到可用水平。
4. **工件**：`docs/benchmarks/v1.5x-weaknet-30pct.md` 记录配置
   （loss/jitter/seed/编码器/分辨率）、指标（收帧数、丢帧数、末段码率、控制消息往返）
   与结论；数字由脚本生成，不手写。
5. **验收套件**：`tests/acceptance/p3-weaknet-30pct/acceptance.test.cjs` 重跑确定性模型
   并比对工件里的数字，防止文档与实现对不上。

## 验收标准

1. **30% 档位存在且可跑**：`benchmark_weaknet.py --tier lossy-30pct` 能完成并输出结果。
2. **丢包率属实**：整形器在 30% 配置下实测丢包比例落在 30%±3% 内（固定种子）。
3. **确定性**：同一 `(profile, seed)` 跑两次，输出逐字节相同。
4. **控制通道存活**：30% 丢包期间至少有一条控制消息成功送达并收到确认。
5. **不崩溃、不终止**：整个 soak 期间引擎无崩溃，会话状态不进入终止态。
6. **可恢复**：丢包档位结束后，码率在有限时间内回升到可用阈值以上。
7. **默认路径不变**：`burst_pct` 为默认值 0 时，既有 `test_net_sim_impairment.cpp`
   的全部用例保持绿色。
8. **工件与实现对得上**：验收套件重算的数字与 `v1.5x-weaknet-30pct.md` 中的一致。
9. **变异验证**：把 30% 档位改成 0% 丢包，第 2、4 条用例必须变红。

## 不在范围内

- 把 soak harness 改造成 ctest（另开切片）。
- 真实 netem（需要 root/Linux），仍用进程内整形器作为可移植替代。
- 双链路冗余（下一版）。

## 目录分级的默认授权（ADR-171）

| 目录 | 默认 |
|---|---|
| `tests/**`、`tools/**`、`docs/**`、`examples/**` | 可写（driver/工具/文档层） |
| `src/modules/net_sim/**` | 可写（仅限本切片所属模块） |
| `CHANGELOG.md` | 可写 |
