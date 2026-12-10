# Slice: s2-svc-negotiation

## Spec

**S2（1.4.x / v10）：为 VP9 SVC 发送做 SDP/协商——offer/answer 携带 SVC 元数据（`a=fmtp` 的 profile-id 等），并提供打开发送侧分层的引擎配置键；不支持的对端协商为单层。复用 R4 的协商形状，不另造方言（S2-1：SDP first，`scalability_mode` 作后续）。**

来源：只读 `docs/plan/v1.4x-svc-send-and-gm-interop-plan.md` §2 S2、§3 writeset、§4 S2 DoD、§5 S2-1。

## Summary

**SVC 发送的 SDP 元数据 + 引擎配置键；不支持则单层；复用 R4 协商形状。**

## 背景

- S1 已交付模块级发送（libvpx 空间层 + SS 写出），但引擎/SDP 还没有打开它的开关与协商面。
- R4 已有 simulcast 协商形状与 golden 测试；SVC 元数据的承载方式应与之同构，避免两套方言。

## 目标

1. SDP 层：VP9 的 `a=fmtp` 携带 SVC profile-id（具体参数名以计划为准，不自创）往返不丢。
2. 引擎配置键：新增 additive 配置（如 `svc_send_layers` 一类命名以 S1 统计字段为准），默认关（单层，与今天一致）。
3. 对端不支持时协商单层，不报错、不半开。
4. `svc_config.hpp` 的发送侧描述与 S1 的实际配置同源（层数、分辨率）。

## 边界（不做）

- 不做 `scalability_mode`（S2-1 后续）；不做浏览器 `RTCRtpParameters` 的 SVC（§6 在范围外）。
- 不做阶梯拆分（S3）、不做测量（S4）。
- 不改 `src/modules/vp9/**` 编码实现（S1 已交付）；发现接口缺口停下来问。
- 配置键不破坏 ABI：全部 additive（ADR-015）。

## 范围

- `src/modules/sdp/**`
- `src/engine/include/nimrtc/engine/svc_config.hpp`
- `src/engine/include/nimrtc/engine/engine.hpp`（仅配置键相关字段）
- `src/modules/sdp/tests/test_sdp.cpp` 等对应测试
- `docs/api/public_headers.manifest`、`tests/test_api_classification.cpp`（新公共头 artifact 时同步）
- `CHANGELOG.md`
- 本规格文件

**只读、不改**：

- 只读 `docs/plan/v1.4x-svc-send-and-gm-interop-plan.md` —— 本片所属计划
- 只读 `src/modules/vp9/**` —— S1 已交付的编码面（接口缺口停下来问）

> 与 B2 的关系：两者同写 `src/modules/sdp/**`，计划明确不得并发——B2 已结束后本片方可开跑；本片开跑期间 B3 亦不得碰 sdp（B3 已按只读声明）。

## 设计

- 复用 R4 的 `MediaDescription`/munger 形状承载 fmtp 元数据；golden 测试对齐 captured 形状（内部标准，不对浏览器方言负责——那是 B 线）。
- 配置键默认 0/关 = 单层旧行为；置 ≥2 时引擎把层数传给 S1 的编码面。
- 不支持对端：应答不含 SVC 元数据时发送侧走单层路径（与无配置键完全一致）。

## 验收标准

1. **往返**：带 SVC 元数据的 offer 经 parse→munge 后逐字段相等（golden 测试）。
2. **两进程**：双进程协商后发送侧按配置层数产流，接收侧（R6 裁判）解到请求层。
3. **不支持降级**：对端无元数据时单层成功协商且媒体通。
4. **默认不变**：不设配置键时现有 SDP/引擎测试全绿，无行为变化。

## DoD

- `ctest -C Debug -R sdp|svc` 全绿（定向跑，见仓库代理约定）。
- 公共头/manifest/分类基线同步（若新增符号）。
- `CHANGELOG.md` 一条 additive 条目。

## Checklists

- [ ] fmtp 元数据往返
- [ ] 引擎配置键（默认关）
- [ ] 不支持对端单层降级
- [ ] 两进程测试通过

## 风险

- 参数命名与 S1 实现对不齐：以 S1 落地代码为准，对不齐停下来问，不在 SDP 层发明新名。
- 与 S3 共写 `svc_config.hpp`/`engine.hpp`：S3 必须等本片合入后开跑。

## 归属

`1.4.x` / M5。依赖：S1 已合入。下游：S3、S4。
