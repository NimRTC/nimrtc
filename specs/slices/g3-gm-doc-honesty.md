# Slice: g3-gm-doc-honesty

## Spec

**G3（1.4.x / v10）：诚实文档——`CHANGELOG.md` 与 `docs/api/engine_config.md` 只述国密 profile 的 NimRTC↔NimRTC 互通；不得暗示与 wolfSSL/Chrome/Firefox 的 SM4-GCM 互通（ADR-081 §5、ADR-082 Consequences）。浏览器标准 profile 互通是 B1–B4 的单独断言，措辞不得混淆。随 G1 一起交付。**

来源：只读 `docs/plan/v1.4x-svc-send-and-gm-interop-plan.md` §2 G3、§4 G3 DoD。

## Summary

**文档只断言 NimRTC↔NimRTC 的 SM4-GCM；第三方互通暗示一律清零；随 G1 交付。**

## 背景

- SM4-GCM 是 NimRTC 自有 profile（非 IANA），浏览器与 wolfSSL 只接受标准 profile——任何「与 Chrome 走 SM4-GCM」的暗示都是误导。
- G1 落地后需要文档把边界说清：谁能与谁通、哪条 profile。

## 目标

1. `engine_config.md` 的 `srtp_profile = "SRTP_SM4_GCM"` 条目写清：仅 NimRTC↔NimRTC、需 GmSSL backend、需 `NIMRTC_ENABLE_SRTP_SM4_GCM=ON`。
2. `CHANGELOG.md` 对应条目同口径，与 G1 的断言对齐。
3. 全文扫一遍 GM/SM4 相关表述：无第三方互通暗示、无未经证明的能力声称。

## 边界（不做）

- 不写新能力：本片只改文档口径，不碰代码。
- 不重写浏览器互通叙述（B 线文档随 B1–B4）；只确保两条口径不串线。
- 不改 ADR 原文（ADR-081/082 只读引用）。

## 范围

- `CHANGELOG.md`
- `docs/api/engine_config.md`
- 本规格文件

**只读、不改**：

- 只读 `docs/plan/v1.4x-svc-send-and-gm-interop-plan.md` —— 本片所属计划
- 只读 `docs/adr/ADR-081-sm4-gcm-srtp-profile.md` —— profile 语义真源
- 只读 `docs/adr/ADR-082-dtls-use-srtp-negotiation-and-gmssl-patch-carrier.md` —— 协商与互通范围真源
- 只读 G1 的测试文件（引用其断言口径）

## 设计

- 口径句模板（写进两处文档同一语义）：「`SRTP_SM4_GCM` 仅支持 NimRTC↔NimRTC 互通（GmSSL backend）；与 wolfSSL/Chrome/Firefox 的互通使用标准 SRTP profile（见 B 线），不使用 SM4-GCM。」
- 扫雷清单：`grep -i "sm4\|国密\|GMSSL"` 命中的文档逐条核对。

## 验收标准

1. **两处口径一致**：`docs/api/engine_config.md` 与 `CHANGELOG.md` 对 SM4-GCM 的断言互相不矛盾。
2. **零暗示**：扫雷命中的表述中无「与第三方 SM4-GCM 互通」类暗示（逐条核对记录在 PR 描述或本规格验证节）。
3. **引用可达**：文档中引用的 ADR 编号与 G1 证据真实存在。

## DoD

- 两处文档差异仅限 GM 口径段落。
- `CHANGELOG.md` 条目本身即交付物之一（不另加重复条目）。

## Checklists

- [x] engine_config.md 口径更新
- [x] `CHANGELOG.md` 口径一致
- [x] 扫雷核对完成（记录在案）

## 风险

- 文档口径与将来 B 线证据冲突时以证据为准：本片只写当前已证事实。
- G1 未合入前文案悬空：与 G1 同批交付，不提前单独切。

## 归属

`1.4.x` / M6。依赖：G1 的断言定稿（随 G1 并行写作、随后合入）。与 G2 可并行（写集不重叠）。

---

## 实施发现

（2026-12-10 实施完成，文档片，随 G1 交付。）

### 一、两处口径已对齐（验收标准 1）

- `docs/api/engine_config.md` §2.2a 的 `SRTP_SM4_GCM` 条目已补三件事：
  ① **仅 NimRTC ↔ NimRTC 互通**（GmSSL backend）；② 需
  `NIMRTC_ENABLE_SRTP_SM4_GCM=ON` 编译时开启（默认构建**不注册**
  `gmssl-sm4` 后端）；③ 与 wolfSSL / Chrome / Firefox 的互通使用
  **标准 SRTP profile**（AES-CM / AES-GCM），是 B1–B4 的单独断言，
  **不使用 SM4-GCM**。
- `CHANGELOG.md` 的 A8b 条目（`EngineConfig::srtp_profile`，v1.4.0）
  「互通范围」段同口径：补「与 wolfSSL / Chrome / Firefox 的互通使用
  标准 SRTP profile，是 B1–B4 的单独断言，不使用 SM4-GCM」。
- 两处断言互相一致，无矛盾。
- 未新增重复 CHANGELOG 条目（DoD：条目本身即交付物）。

### 二、扫雷核对（`grep -i "sm4|国密|gmssl"`，验收标准 2）

扫雷范围：仓库内全部 `.md` 文档，逐条核对。结论：**无任何
「与第三方 SM4-GCM 互通」类暗示**。

| 类别 | 代表位置 | 核对结论 |
|---|---|---|
| 明确否定（NimRTC↔NimRTC / 不与 wolfSSL/Chrome/Firefox 互通） | `docs/api/engine_config.md` §2.2a、`CHANGELOG.md` A6/A7 与 A8a/A8b 条目、`docs/adr/ADR-081`、`docs/adr/ADR-082`、`specs/slices/v1-gm-srtp-profile.md` | ✅ 无暗示 |
| 标准 profile 的浏览器互通（DTLS 层，非 SM4-GCM SRTP） | `docs/adr/ADR-013`（wolfSSL 后端保持 Chrome/Firefox 互通）、`README.md` 功能表（GM/T 路径覆盖 DTLS 握手，SRTP 仍为国际套件） | ✅ 属标准 profile 断言，不涉 SM4-GCM SRTP |
| 明确「互不兼容 / 不能互通」 | `docs/plan/openharmony-support.md` §OH-RISK-6、`docs/guides/switching-dtls-backend.md` | ✅ 否定陈述 |
| 计划 / 证据缺口记录（未声称能力） | `docs/plan/production-readiness.md`（SM4-GCM 端到端证据需对端）、`CHANGELOG.md` 生产就绪条目 | ✅ 点名「未证明」，非能力声称 |
| 只读真源引用 | `docs/plan/v1.4x-svc-send-and-gm-interop-plan.md` G1/G3 条目、ADR-081/082 原文 | ✅ 本片不改，仅引用 |

### 三、引用可达（验收标准 3）

- `docs/api/engine_config.md` 引用的 ADR-081（`docs/adr/ADR-081-sm4-gcm-srtp-profile.md`）
  与 ADR-082（`docs/adr/ADR-082-dtls-use-srtp-negotiation-and-gmssl-patch-carrier.md`）均存在。
- 口径中提及的 B1–B4 存在于 `docs/plan/v1.4x-svc-send-and-gm-interop-plan.md` §2（浏览器直接互通四片）。
- 本片只引用已存在的 ADR 与计划条目，不引用尚未存在的 G1 产物（G1 证据随 G1 同批交付）。

### 四、门禁

- 本片为文档片：gate 只跑 `check-files`（`echo "doc-only: no build needed"`），无构建、无 ctest。
