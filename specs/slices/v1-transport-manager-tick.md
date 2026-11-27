# Slice: v1-transport-manager-tick

## Summary

**收尾 A4：把 `tick()` 瘦身成纯委托、加 `TransportManager` 分层守则、补齐回归测试与验收。**

这是 A4 的**最后一片**。前置六片已完成：

| 片 | 内容 | 状态 |
|---|---|---|
| A4a `v1-transport-manager-scaffold` | 建 `TransportManager` 骨架 + 纪律 + 空实现 + 单测 | 已合入 `version/v5` |
| A4b1 `v1-transport-manager-facade` | 传输栈状态搬入 `TransportManager` pimpl | 前置 |
| A4b2 `v1-transport-manager-session` | 搬传输策略 / 会话 / DTLS | 前置 |
| A4b3 `v1-transport-manager-bwe` | 搬 BWE 调度 | 前置 |
| A4b4 `v1-transport-manager-pacing` | 搬节奏 / 码率分配 | 前置 |
| A4b5 `v1-transport-manager-ice` | 搬 ICE 恢复 / 通话状态 / ICE 闸 / 入站 / SRTP | 前置 |
| **A4b6（本片）** | **`tick()` 瘦身 + 守则 + 回归 + 验收** | — |

**为什么单独一片**：`tick()` 是引擎主循环，它触达媒体平面与回调，
只有在**所有传输步骤都已委托出去**之后才能安全瘦身 ——
否则会在"还有一半步骤没搬"的状态下改主循环，风险不可控。
守则同理：它要检查"具体后端类型只出现在 `src/engine/src/transport_manager.cpp`"，
只有搬移全部完成才可能通过。

## 目标

1. **`NimRTCEngine::tick()` 瘦身**：函数体只保留「引擎级流程 + 对
   `TransportManager` 的委托调用」，传输编排细节全部下沉。
2. **新增 `TransportManager` 分层守则**（`tools/check_engine_layering.py`）：
   具体传输后端类型名只允许出现在 `src/engine/src/transport_manager.cpp`。
3. **`src/engine/src/engine_transport.cpp` 收口**：不再有具体 ICE/DTLS/SRTP 后端类型名；
   剩余成员全部是转发桩或引擎级逻辑。
4. **回归测试 + 验收测试**齐备。

## 范围

- `src/engine/src/engine_transport.cpp`（`tick()` 瘦身 + 转发桩收口）
- `src/engine/src/transport_manager.hpp`（必要时补 `tick()` 拆出的委托方法）
- `src/engine/src/transport_manager.cpp`
- `src/engine/src/engine.cpp`（若 `tick()` 的调用点需调整）
- `src/engine/src/engine_impl.hpp`（仅在需要腾行数时改）
- `tools/check_engine_layering.py`（新增守则）
- `tests/test_engine_transport_manager.cpp`（补齐测试）
- `tests/CMakeLists.txt`
- `tests/acceptance/v1-transport-manager-tick/acceptance.test.cjs`（新增）
- `CHANGELOG.md`
- `specs/slices/v1-transport-manager-tick.md`

显式**不写**：

- 只读 `src/engine/src/engine_media.cpp`（媒体平面，A1/A2 的地盘）
- 只读 `src/engine/include/nimrtc/engine/engine.hpp`（公共头，受 `NIMRTC_API_STABLE` 冻结）
- 只读 `src/engine/src/rtcp_processor.hpp`（A3 已交付）

只读参考：

- 只读 `src/engine/src/engine_impl.hpp` —— `Impl` 成员区与 `TransportManager` 成员
- 只读 `src/engine/src/engine_session_state.hpp` —— `detail::SessionState`
- 只读 `src/engine/src/rtcp_processor.hpp` —— 守则写法与协作类范本
- 只读 `tools/check_engine_layering.py` —— 现有守则（本片只新增，不改已有规则）
- 只读 `docs/plan/v1.4-plan.md` §11.4.1 —— 规划出处

> 若实施中发现必须改公共头（详见 `src/engine/include/nimrtc/engine/engine.hpp`），**停下来**写 ADR。

## 设计

### 一、`tick()` 的形态

`tick()` 留在 `src/engine/src/engine_transport.cpp`（它是引擎总调度，触达媒体平面与回调），
体变为：

```cpp
int NimRTCEngine::tick() noexcept {
    if (!is_open()) return 0;
    impl_->transport_manager.update_ice_send_gate();
    impl_->transport_manager.poll_ice_recovery();
    impl_->transport_manager.poll_call_state();
    impl_->transport_manager.update_pacing_rates();
    // ... 媒体平面仍由引擎驱动
}
```

**具体拆几个委托方法、边界在哪，由实施决定并在 §实施发现记录**；
判据只要求：
- `tick()` 体行数**显著低于起点**（起点见 §验收）；
- `src/engine/src/engine_transport.cpp` 中**不再有具体的 ICE/DTLS/SRTP 后端类型名**（守则判定）。

### 二、守则（`tools/check_engine_layering.py` 新增）

在 RTCP 守则之后加一条 `TransportManager` 守则：

> `ice::IceTransport`、`DtlsSessionWolfSSL`、`DtlsSession`、`SrtpContext` 等具体传输
> 后端类型，只允许在 `src/engine/src/transport_manager.cpp` 里被命名；
> `src/engine/src/engine_transport.cpp` 只允许通过对 `plugins::` 接口的调用与 `TransportManager`
> 的委托来使用它们。

前提：搬移已全部完成。若守则报残留，说明搬移不完整。

**注意**：`src/engine/src/transport_manager.hpp` 允许**前置声明**具体类型（仅声明、不含定义），
但守则只检查**命名出现在 `.cpp`**；若前置声明落在 `.hpp`，
守则需**显式豁免 `.hpp` 的前置声明**（只允许 `class X;` 形态，不允许出现成员/inherit）。
在 §实施发现记录守则的实际写法。

### 三、实施顺序（**强制**）

1. **第一步（`tick()` 瘦身）**：只读 `src/engine/src/engine_transport.cpp` 的
   `tick()` 段（约 1045–1458 行，起点行号以本 tree 实测为准）+ 只读
   `src/engine/src/transport_manager.hpp`。把 `tick()` 里属于传输编排的步骤
   改成对 `impl_->transport_manager.xxx()` 的委托。**编译通过** → commit。
2. **第二步（转发桩收口）**：`src/engine/src/engine_transport.cpp` 里剩余的传输成员，
   函数体缩减为转发桩或整体迁入 `src/engine/src/transport_manager.cpp`（二选一，按最小 diff 决定）。
   **编译通过** → commit。
3. **第三步（守则）**：只读 `tools/check_engine_layering.py`，加 `TransportManager` 守则 +
   `.hpp` 前置声明豁免。守则在本 tree **通过** → commit。
4. **第四步（测试与收尾）**：补 `tests/test_engine_transport_manager.cpp`；
   新建 `tests/acceptance/v1-transport-manager-tick/acceptance.test.cjs`；
   补 `CHANGELOG.md` 与 §实施发现。全绿 → commit。

**硬性要求**：每步结束时 slice 分支上有一次 commit。**不得回头重读前一步的整棵树。**

## 验收标准

### 一、`tick()` 收口

1. `tick()` 体行数**显著低于起点**。起点行数由实施在 §实施发现用**实测值**记录
   （规格撰写时该函数约 414 行，起点行号以本 tree 实测为准）。
2. `tick()` 体内**不再有**具体的 ICE/DTLS/SRTP 后端类型名。
3. `src/engine/src/engine_transport.cpp` 中**不再有**具体后端类型名（守则判定，见 §二）。

### 二、守则

4. `tools/check_engine_layering.py` 新增 `TransportManager` 守则，且在本 tree 上**通过**。
5. 守则**不改动**已有的任何规则（只新增）。

### 三、行为不变

6. 全部单测全绿（`ctest` 全量）。
7. `src/engine/src/engine_impl.hpp` 行数 **≤ 400**。
8. 公共头只读 `src/engine/include/nimrtc/engine/engine.hpp` 的 diff **为空**；
   只读 `scripts/api_freeze_scan.js` / 只读 `scripts/check_api_manifest.py` 通过。

### 四、文档

9. `CHANGELOG.md` 有对应条目：「ICE / DTLS / SRTP 编排收进 `TransportManager` 协作类，行为不变」。
10. `specs/slices/v1-transport-manager-tick.md` 在实施结束时补「实施发现」，
    至少记录：`tick()` 起点与终点行数、拆出的委托方法清单、守则的豁免写法。

## 归属

版本 `v5`。

**前置**：A4a（已合入）+ A4b1 + A4b2 + A4b3 + A4b4 + A4b5 全部合入 `version/v5`。

## 实施发现

### tick() 起终点

`src/engine/src/engine_transport.cpp` 的 `NimRTCEngine::tick()` 签名行
232-637（起点实测 406 行）→ 240-493（终点实测 254 行），体长 -37%。
剩余体全是引擎级流程（状态 / 事件轮询）与三条对 `detail::TransportManager`
的委托调用，不再含任何具体 ICE / DTLS / SRTP 后端类型名。

### 委托清单

从 `tick()` 拆出的三个 transport 步骤，均以参数传入模式（A4b2）落地：

- `push_bwe_estimate_to_scheduler` — BWE 估计经 peer TMMBR 限速钳制后
  推进 scheduler；
- `compute_video_stream_shares_from_bwe` — BWE → 视频流 `share_bps`
  拆分并写回 `VideoStreamSet`；
- `drain_scheduler` — scheduler 排空并经 ICE 发包（遵守 Q5 停发闸）。

### 守则豁免写法

`tools/check_engine_layering.py` 新增第四条守则 `check_transport_concentration`：
四个具体后端符号（`ice::IceTransport` / `DtlsSessionWolfSSL` /
`DtlsSession` / `SrtpContext`）只能命名于 owner 文件
`transport_manager.cpp`。豁免形状：

- **只扫 `.cpp`**：`.hpp` 里的前置声明（如 `class SrtpContext;`）与
  `engine_impl.hpp` 的成员类型名豁免；
- **唯一豁免**：`engine_transport_stats.cpp` 可命名 `DtlsSession`
  （`nimrtc::dtls::DtlsSession::state_name` 的实参），词界 `\b` 不命中
  `IDtlsSession` / `FakeDtlsSession`。
