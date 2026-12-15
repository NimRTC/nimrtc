# Production Readiness — 跨发布的「done for production」判定

> **本文回答一个问题：「现在离生产还差什么」。**
> 读这一份文档就够了，不用去读八份计划。
>
> **它是什么。** `v1.4x-loss-layers-plan.md` §2 的 **V4**（Lane V）——
> 一份跨发布的「done for production」定义：聚合每个版本的 DoD，
> 并点名**树内不可达**的部分（计划 §9 / gap inventory §7.2.4）。
> 每个「已就绪」的断言都指向具体的证据（文件路径 / 工件名），
> 而不是「计划里说完成了」。
>
> **它不是什么。** 不是发版许可。文档给出**判定标准**与**现状**，
> 替 owner 做「已就绪 / 未就绪」的最终发布决策不在本文范围；
> 任何既有计划的 DoD 仍是它自己的权威，本文不改写它们。
>
> **现状一句话（2026-12-14）：** 已发布的最高版本是 `v1.4.1`
> （2026-12-11 发布；`docs/plan/release-status-v1.4.md`）；Gate A 8/8 关闭、Gate B 已闭合（双机归档 2026-12-09 17:15）、
> Gate C 的稳定窗口**已满足**（2026-12-05 复核：7 天连续绿）；1.4.x Track R（R1–R7）已落到 `main`，
> 但未发布。**离「对外宣称生产可用」还差**：外部安全审计、AMF AV1
> 编码器本体（硬件）、国密 SRTP 的端到端证据（需要说 SM4-GCM 的对端）、
> OHOS 构建验证（需要宿主 SDK）——
> 全部见「树外不可达」。

---

## 判定标准 — 什么算「done for production」

「生产就绪」不是一句感觉，是可复核的门槛。**判定标准是「一类证据」，
不是「一个版本」**：任何一条「就绪」断言都必须能被下面的某一类证据坐实，
并且在本文的「证据索引」里给到路径。门槛如下（全部可复核）：

| # | 门槛 | 怎么复核 | 权威出处 |
|---|---|---|---|
| 1 | **该版本的 DoD 闭合**，且每条 DoD 有树内证据 | 读该版本计划自己的 §6 DoD 表；证据列指向测试 / 工件 | `docs/plan/v1.0-plan.md` §3、`docs/plan/v1.1-plan.md` §4、`docs/plan/v1.2-next-plan.md` §5、`docs/plan/v1.3-plan.md` §4、`docs/plan/v1.4-plan.md` §6、`docs/plan/v1.4x-loss-layers-plan.md` §5 |
| 2 | **公共面冻结**：每个公共符号带 `NIMRTC_API_STABLE` 分类，加号必须增量 | `scripts/api_freeze_scan.js` Missing: 0、`scripts/check_api_manifest.py`、`docs/api/public_headers.manifest` | `docs/adr/ADR-015-api-stability-policy.md` |
| 3 | **标准矩阵绿**：Windows / Linux x86_64 / macOS arm64 / Linux aarch64，build + ctest | 对应 CI 腿；本地等价于 `cmake --build` + `ctest` | `.github/workflows/ci.yml` |
| 4 | **下游消费证明**：安装树可被 `find_package(NimRTC)` 消费者构建 | v1.1 的 install 规则（N9 / v1.1 §4） | `cmake/NimRTCInstall.cmake`、`docs/plan/v1.1-plan.md` §4 |
| 5 | **发布卫生闸门**：signed tag、`.sha256` sidecar 兼容、稳定窗口（soak）、release 腿无 `continue-on-error` | `scripts/check-release-freeze.sh`、`tools/check_sha256_sidecars.py`、`tools/run_soak.py`、`tools/verify_tag_signature.py` | `RELEASING.md` §3.3 |
| 6 | **无回归**：Track E / S / Q / N / D 五条腿保持绿 | 各版本 Milestone 的「no regression」条款 | `docs/plan/v1.3-plan.md` §4、`docs/plan/v1.4-plan.md` §6 |
| 7 | **树外不可达项被点名，而不是被默认为完成** | 本文「树外不可达」一节逐项给「卡在哪 / 需要什么」 | `docs/plan/v1.4x-loss-layers-plan.md` §9 |

**一句话定义。** 一个版本称得上「done for production」，当且仅当：
它自己的 DoD 行全部闭合且证据在树内（门槛 1），公共面冻结（门槛 2），
标准矩阵与五条回归腿绿（门槛 3、6），下游可消费（门槛 4），
发布卫生闸门全过（门槛 5），并且凡是被外部条件挡住的项都被**显式点名**
而不是悄悄略过（门槛 7）。

> 门槛 7 是本文存在的理由：一个版本可以「按它自己的范围」生产就绪，
> 同时**明确列出**哪些东西不在树的射程内。被外部条件挡住 ≠ 被完成。

---

## 按发布的现状

下表逐版本给「DoD 出处 → 现状 → 就绪断言 + 证据路径」。
**每一行「就绪」断言后面都跟着证据路径，路径可在「证据索引」核对。**

| 发布 | DoD 出处 | 现状 | 就绪断言 / 证据 |
|---|---|---|---|
| **v1.0.0** | `docs/plan/v1.0-plan.md` §3 | ✅ 已发布（2026-10-30 打 tag） | **就绪**：DoD 十条闭合 —— Chrome↔NimRTC DataChannel 互通（DC-1）过、公共面按 ADR-015 逐符号分类、L1 调度、API_VERSION 宏、四平台矩阵绿。证据：`docs/plan/v1.0-plan.md` §3、`CHANGELOG.md`、`docs/adr/ADR-015-api-stability-policy.md` |
| **v1.0.1 / v1.0.2** | `docs/plan/v1.0-plan.md` §3（同一 DoD 的修补线） | ✅ 已发布（2026-11-02） | **就绪**：API 相对 v1.0.0 增量，补丁不破坏冻结面。证据：`CHANGELOG.md`、`docs/api/public_headers.manifest` |
| **v1.1.0** | `docs/plan/v1.1-plan.md` §4 | ✅ 已发布（2026-11-07，signed tag） | **就绪**：可复现基准、install 规则 + `find_package(NimRTC)` 下游证明、APM 预编译随包、release 硬化。**诚实注记**：v1.1/v1.2 的 7 天稳定窗口未满足且已记录（`docs/plan/v1.1-plan.md` §4.1），该条不是「就绪」断言。证据：`docs/plan/v1.1-plan.md` §4、`CHANGELOG.md` |
| **v1.2.0** | `docs/plan/v1.2-next-plan.md` §5 | ✅ 已发布（2026-11-18） | **就绪**：Track E（八项收敛）与 Track S（145 字段稳定统计面）闭合，usrsctp 退役。证据：`docs/plan/v1.2-next-plan.md` §5、`CHANGELOG.md`、`docs/api/public_headers.manifest` |
| **v1.3.0** | `docs/plan/v1.3-plan.md` §4 | ✅ 已发布（2026-11-20） | **就绪**：Track Q 七项闭合；24 h 受损链路窗口归档（Q5）；NVENC 硬件路径端到端 PASS（Q7）；弱网响应曲线工件提交。证据：`docs/plan/v1.3-plan.md` §4、`docs/benchmarks/remote_desktop_weaknet_windows_x86_64.json`、`CHANGELOG.md` |
| **v1.3.1** | `docs/plan/v1.3-plan.md` §9（`1.3.x` 行，Q1b） | ✅ 已发布（2026-11-24，patch） | **就绪**：Q1b（H.265 参数集断言硬件半）在 RTX 3060 / driver 616.92 上过；release 管线 line-format 缺陷修复，`.sha256` sidecar 与 `sha256sum -c` 兼容。证据：`docs/plan/v1.3-plan.md` §9、`tools/check_sha256_sidecars.py`、`CHANGELOG.md` |
| **v1.4.0** | `docs/plan/v1.4-plan.md` §6 | ✅ **tag 已切**（2026-12-09，`9c4a6dff`；其后由 `v1.4.1` 发布线接续） | **部分就绪**：N1–N9 + D1–D7 全部 signed + merged；Gate A（A1–A8）8/8 关闭；Gate B 三项闭合（真实设备真实 NAT 的 D7 调用、无 E/S/Q 回归、双机归档 2026-12-09）；Gate C 的稳定窗口**已满足**（2026-12-05 复核：`run_soak.py --require` 退出 0，windows 与 linux-x86_64 各 7 天连续绿）。证据：`docs/plan/release-status-v1.4.md`、`docs/evidence/gate-b-item1-real-device-real-nat.md`、`docs/plan/v1.4-plan.md` §6 |
| **v1.4.1** | `CHANGELOG.md` `[1.4.1]` | ✅ **已发布**（2026-12-11，tag `0613a0f4`，GitHub Release 已发布） | **已发布线**：1.4.x 后续修复与 Track R / Lane V / S / G / B 内容以 `[1.4.1]` 条目为准。证据：`CHANGELOG.md`、`docs/plan/release-status-v1.4.md` |
| **1.4.x Track R（R1–R7）** | `docs/plan/v1.4x-loss-layers-plan.md` §5 | ✅ 已落到 `main`（version/v7），随 `v1.4.1` **已发布** | **就绪（对 M4 里程碑而言）**：R1 RED + 冗余接缝、R2 ULPFEC/FlexFEC、R3 流内编码列表、R4 simulcast 协商 + 层切换、R5 多编码阶梯拆分、R6 VP9 SVC 接收、R7 三基线并排测量（rtx_only / rtx_fec / rtx_fec_simulcast 不输）。证据：`docs/plan/v1.4x-loss-layers-plan.md` §10、`src/modules/redundancy`、`src/modules/fec`、`src/engine/src/video_stream_set.hpp`、`src/engine/src/video_simulcast_negotiation.hpp`、`src/engine/src/bandwidth_allocation.hpp`、`src/modules/vp9/include/nimrtc/vp9/svc.hpp`、`docs/benchmarks/v1.4x-loss-layers.md` |
| **Lane V（V2 / V3 / V4）** | `docs/plan/v1.4x-loss-layers-plan.md` §2 | ✅ 按各自 §5 行判定 | **V2**：SVT-AV1 软编已实现，`NIMRTC_VENDORED_SVT_AV1` 默认 OFF（发行策略，非缺口）。证据：`src/modules/av1/src/svt_av1_encoder.cpp`、`docs/plan/post-v1.4-gap-inventory.md` §2.4.2。**V3**：dav1d 默认值已决（keep OFF，文档化变体，§6 V3-1）。证据：`docs/plan/v1.4x-loss-layers-plan.md` §6。**V4**：本文。证据：本文「证据索引」 |

**现状汇总。**

- **已发布且按自己 DoD 闭合**：v1.0.x / v1.1.0 / v1.2.0 / v1.3.0 / v1.3.1 / v1.4.1
  —— 它们满足判定标准的门槛 1–6（各自的「诚实注记」除外，
  v1.1/v1.2 的 7 天稳定窗口未满足是已记录的历史事实）。
- **已发布线**：`v1.4.1`（2026-12-11）承接 v1.4.0 的全部内容 + 1.4.x Track R（R1–R7）；PR #231 的后续内容尚在该线内待合并发布。
- **发布决策在 owner 手里**：`v1.4.1` 已发布（2026-12-11）。Gate C 的稳定窗口
  **已满足**（2026-12-05 复核），`scripts/check-release-freeze.sh` 亦退出 0
  （**8 项全部通过，0 跳过**，2026-12-07 复核）。`hardware` 项此前是唯一的
  跳过项，原因是它的最新 PASS 记录落在较旧的提交上；现在补齐了：
  在**被 tag 的提交**的干净 checkout 上补跑了一次真实硬件 e2e
  （`--require-hardware`，**PASS**，`encoder=nvenc hw=True`，RTX 3060 /
  driver 616.92，`mae=0.001 r=1.0`），该检查因此报
  `[PASS] hardware — the hardware-encode evidence is a PASS on this tree`。
  `--final-tag` 下唯一剩下的失败是 `version`
  （`NIMRTC_API_VERSION_PRE_RELEASE = "dev"`），那是打 tag 流程自身的
  版本号提升步骤（`RELEASING.md` §3.2 步骤 9），不是缺陷。
  所以闸门条件齐备，剩下的不是技术问题。
- **树内不可达（见下一节）**：外部安全审计、AMF AV1、国密端到端、
  OHOS 构建验证 —— 这些**不是**「没排期」，是被外部条件挡住。

---

## 树外不可达（计划 §9）

**这些项在树内无法推进**：缺的是外部条件（团队 / 预算 / 硬件 / 对端 /
宿主 SDK），不是代码。逐项给「卡在哪 / 需要什么 / 出处」。
**在外部条件满足之前，任何计划都不能把它们标记为完成。**

| 项 | 卡在哪 | 需要什么 | 出处 |
|---|---|---|---|
| **外部安全审计** | 目前只有内部自审（ADR 系列 + `tools/` 门禁），没有第三方审计 | 外部安全团队 + 预算（需决策） | `docs/plan/v1.4x-loss-layers-plan.md` §7 / §9、`docs/plan/post-v1.4-gap-inventory.md` §7.2.1 |
| **AMF AV1 编码器本体** | `src/modules/av1/src/amf_av1_encoder.cpp` 自述 "the AMF AV1 encoder body is not implemented yet" | AMD VCN 3.0/4.0 机器（硬件 leg） | `docs/plan/post-v1.4-gap-inventory.md` §2.4.3、`docs/plan/v1.4x-loss-layers-plan.md` §9 |
| **国密 SRTP 的端到端证据** | A7 的测试向量证明的是**本实现自洽**，不是与第三方互通；SM4-GCM 不在 IANA 的 SRTP Protection Profile 注册表里（NimRTC 自有 profile `SRTP_SM4_GCM`） | 一个**说 SM4-GCM 的对端**（GmSSL 系或测试 harness）——互通对象需决策 | `docs/adr/ADR-081-sm4-gcm-srtp-profile.md`、`docs/plan/release-status-v1.4.md`（ADR-081 段）、`docs/plan/v1.4x-loss-layers-plan.md` §9 |
| **OHOS 构建验证** | OH-DOD-1（`docs/plan/openharmony-support.md` §6 的 Stage 1 前置）需要本机装 OHOS SDK + aarch64 交叉工具链；CI 也没有官方 OHOS runner | 用户在本机安装 **OHOS SDK** | `docs/plan/openharmony-support.md` §6、`docs/plan/post-v1.4-gap-inventory.md` §4.3.1、`docs/plan/v1.4x-loss-layers-plan.md` §9 |

> **读法。** 这些项不是「离生产就差这几行代码」——它们是「外部条件没满足
> 就关不掉」的项。前两行是「需决策 + 需硬件」，第三行是「需要说 SM4-GCM
> 的对端（需决策是否建）」，第四行是「需要第二台主机」，第五行是「需要
> 用户装 SDK」。**在它们满足之前，把某一版宣布为「全范围生产可用」是不诚实的；**
> 一个诚实的发布会点名它们（门槛 7）。

---

## 证据索引

**每一条「就绪」断言指向的证据都在这里，逐条可 `git ls-files` / 文件系统核对。**
路径为仓库根相对路径。

- `docs/plan/production-readiness.md` — 本文（V4）
- `docs/plan/v1.0-plan.md` — v1.0.0 的 DoD 权威（§3）
- `docs/plan/v1.1-plan.md` — v1.1.0 的 DoD 权威（§4）
- `docs/plan/v1.2-next-plan.md` — v1.2.0 的 DoD 权威（§5）
- `docs/plan/v1.3-plan.md` — v1.3.0 / v1.3.1 的 DoD 权威（§4、§9）
- `docs/plan/v1.4-plan.md` — v1.4.0 的 DoD 权威（§6、§11.4）
- `docs/plan/v1.4x-loss-layers-plan.md` — 1.4.x 线（Track R + Lane V）的 DoD 权威（§2、§5、§9、§10）
- `docs/plan/release-status-v1.4.md` — v1.4.0 tag 与发布现状记录（Gate A/B/C 现状）
- `docs/plan/post-v1.4-gap-inventory.md` — gap 清单权威（§7.2.4 是本文的立项出处）
- `docs/plan/openharmony-support.md` — OHOS DoD（§6，OH-DOD-1 前置）
- `docs/evidence/gate-b-item1-real-device-real-nat.md` — Gate B 第 1 项：真实设备 + 真实 NAT 的 D7 调用记录
- `docs/benchmarks/remote_desktop_weaknet_windows_x86_64.json` — v1.3 弱网响应曲线工件
- `docs/benchmarks/v1.4x-loss-layers.md` — R7 三基线并排测量工件（rtx_only / fec_recovered 标记）
- `docs/adr/ADR-015-api-stability-policy.md` — 公共面冻结策略（门槛 2）
- `docs/adr/ADR-081-sm4-gcm-srtp-profile.md` — SM4-GCM SRTP profile 定义与互通 open question
- `src/modules/rtx` — RFC 4588 RTX 格式模块（v1.3 Q3）
- `src/modules/redundancy` — R1 RED + 冗余接缝（`plugins::IRedundancyCodec`）
- `src/modules/fec` — R2 ULPFEC / FlexFEC（同一接缝的两个 scheme）
- `src/modules/video_bitrate_control` — 阶梯 / 屏幕地板 / 关键帧成本预算
- `src/modules/video_pipeline` — Q4 关键帧限制器（`keyframe_limiter.hpp`）
- `src/modules/vp9` — R6 VP9 SVC 接收（`svc.hpp` 闭包解析）
- `src/modules/av1/src/svt_av1_encoder.cpp` — V2 SVT-AV1 软编实现
- `src/modules/av1/src/amf_av1_encoder.cpp` — AMF AV1 本体未实现（树外不可达的代码侧证据）
- `src/modules/srtp/include/nimrtc/srtp/srtp.hpp` — `SecuritySuite`（A5 的枚举扩展点）
- `src/modules/srtp/include/nimrtc/srtp/sm4gcm_backend.hpp` — A6 SM4-GCM 后端
- `src/modules/srtp/tests/test_srtp_sm4gcm.cpp` — A7 测试向量（自洽，非互通）
- `src/engine/src/video_stream_set.hpp` — R3 流内编码列表（`encodings` 字段）
- `src/engine/src/video_simulcast_negotiation.hpp` — R4 simulcast 协商
- `src/engine/src/bandwidth_allocation.hpp` — R5 音频/视频拆分规则（`allocate_encoding_shares`）
- `src/engine/src/rtp_packetizer.cpp` — D1 拆分首个协作类（RtpPacketizer）
- `src/engine/src/audio_pipeline.cpp` — D1 拆分 A2（AudioPipeline 协作类）
- `tools/check_engine_layering.py` — 分层守卫：`rtp::PacketBuilder` 只能在 `rtp_packetizer.cpp` 被命名
- `CMakePresets.json` — OHOS / 各平台预设
- `cmake/toolchains/ohos-aarch64.cmake` — OHOS 交叉工具链文件
- `cmake/NimRTCInstall.cmake` — install 规则（门槛 4 的下游消费证明载体）
- `RELEASING.md` — 发布闸门（§3.3）
- `scripts/api_freeze_scan.js` — 公共符号逐符号分类门禁（Missing: 0）
- `scripts/check_api_manifest.py` — 公共头清单门禁
- `docs/api/public_headers.manifest` — 公共头清单（冻结基线）
- `scripts/check-release-freeze.sh` — 发布冻结预检
- `tools/check_sha256_sidecars.py` — `.sha256` sidecar 兼容性门禁（v1.3.1 修复）
- `tools/verify_tag_signature.py` — signed tag 校验（`--tag v1.3.1` 应 `[OK]`）
- `tools/run_soak.py` — 稳定窗口收集器（`--require` 闸门）
- `tools/measure_loss_layers.py` — R7 测量脚本（确定性种子，可重跑）
- `tools/check_v14x_plan_status.py` — 1.4.x 计划漂移探测器（§10 执行者）
- `tools/check_v14_plan_status.py` — v1.4 计划漂移探测器
- `.github/workflows/ci.yml` — 标准矩阵 + 各 CI 腿

> **未在树内的事物不在此索引。** 树外不可达项的「证据」是**它们不在**：
> 没有第三方审计报告、没有 AMD VCN 硬件、没有 SM4-GCM 对端、没有第二台
> 物理主机、没有 OHOS SDK 环境 —— 这些以「树外不可达」一节为准，不在此列。

---

## 与其它文档的关系

| 文档 | 关系 |
|---|---|
| `docs/plan/v1.4x-loss-layers-plan.md` | 本文是它的 **V4**（§2 Lane V、§5 V4 DoD 行、§7「明确不做」、§9「被外部条件挡住」） |
| `docs/plan/post-v1.4-gap-inventory.md` | §7.2.4（「生产就绪尚无正式定义」）是本文的立项出处 |
| `docs/plan/v1.4-plan.md` | §11.4.2 **B5** 行（跨版本 production-ready DoD，scope decision）是本文的另一个出处 |
| `docs/plan/release-status-v1.4.md` | v1.4.0 的发布状态权威；Gate B/C 的现状 |
| `docs/adr/ADR-015-api-stability-policy.md` | 判定标准门槛 2 的依据 |
| `docs/adr/ADR-081-sm4-gcm-srtp-profile.md` | 国密端到端证据的互通边界 |

---

**文档版本**：2026-12-03 初稿（V4，`version/v8` 归属，1.4.x Lane V）；2026-12-05 更新 Gate C 现状。
**下次复核**：`v1.4.0` tag 状态变化时，或 `main` 推进 ≥ 20 个提交时。
