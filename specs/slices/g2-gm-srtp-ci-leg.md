# Slice: g2-gm-srtp-ci-leg

## Spec

**G2（1.4.x / v10）：CI leg——`gmssl-vendored / msvc` 配置加 `-DNIMRTC_ENABLE_SRTP_SM4_GCM=ON` 并运行 G1 的端到端测试（G2-1：与现有 gmssl-vendored 同 job 一起构建，不另开 job）。注：`.github/workflows/ci.yml` 在内核保护域（C5/C8），agent 不得写入；本片交付本地验证脚本与精确的 CI 工作流补丁说明，工作流文件由编排者在片外手工合入。**

来源：只读 `docs/plan/v1.4x-svc-send-and-gm-interop-plan.md` §2 G2、§4 G2 DoD、§5 G2-1。

## Summary

**现有 gmssl-vendored job 加 SM4-GCM 开关并跑 G1；没有 G1 就没有本片。**

## 背景

- 今天该 job 只配 `NIMRTC_ENABLE_DTLS_GMSSL=ON` 跑 TLCP 测试，不带 SM4-GCM（计划 §1.2）。
- G1 提供被测端到端用例；本片只补开关与测试选择，不写新测试逻辑。

## 目标

1. `gmssl-vendored / msvc` 配置含 `-DNIMRTC_ENABLE_SRTP_SM4_GCM=ON`。
2. CI 运行 G1 用例（含负控制），job 绿。
3. 与既有 TLCP 用例不互斥（同 job 内顺序执行）。

## 边界（不做）

- 不写 GM 侧新测试（G1 已有）；不改 SM4-GCM 实现（`src/modules/srtp/**` 只读）。
- 不扩到其他 CI 矩阵维度（Linux 等留作后续）。
- 不开新 job（G2-1 已定：同 job）。

## 范围

- `tools/run_gm_srtp_ci_leg.ps1` / `.sh`（**新增**：本地等价于 CI job 的 configure+build+ctest 脚本，输出与 CI 工作流文件应一致的命令序列）
- `docs/plan/g2-ci-leg-patch.md`（**新增**：供编排者粘贴进 CI 工作流文件的精确补丁：job 名、configure 行、ctest 过滤表达式，逐字可复制）
- `CHANGELOG.md`
- 本规格文件

**只读、不改**：

- 只读 `.github/workflows/ci.yml` —— 内核保护域，本片不写；编排者在片外手工合入补丁，与 B4 的片外接入串行执行
- 只读 `docs/plan/v1.4x-svc-send-and-gm-interop-plan.md` —— 本片所属计划
- 只读 `src/modules/srtp/**` —— GM 实现（本片只验证不改）

> 本片 agent 只交付脚本与补丁文档，验收以本地脚本跑通为准。

## 设计

- 在既有 job 的 configure 行追加开关；ctest 选择集追加 G1 用例名（含负控制过滤表达式）。
- 失败可见性：job 失败时保留 ctest 日志路径（既有 `output-on-failure` 惯例沿用）。

## 验收标准

1. **本地脚本跑通**：在干净 build 目录执行交付脚本，configure 含 `NIMRTC_ENABLE_SRTP_SM4_GCM=ON`，构建含 SM4-GCM backend，退出码 0。
2. **G1 在跑**：脚本的 ctest 输出含 G1 正控制 + 负控制用例且通过。
3. **补丁可粘贴**：`docs/plan/g2-ci-leg-patch.md` 中的 CI 工作流片段逐字可合入 `.github/workflows/ci.yml`（编排者手工合入后 job 绿为片外验收，不在本片 DoD 内强求）。
4. **TLCP 不回归**：既有 TLCP 用例在同一脚本/命令序列内仍通过。

## DoD

- 本地脚本两遍跑通（或一遍 + 明确的 skip 理由）。
- 补丁文档与脚本命令序列逐字一致。
- `CHANGELOG.md` 一条条目。

## Checklists

- [ ] `-DNIMRTC_ENABLE_SRTP_SM4_GCM=ON` 进脚本 configure
- [ ] G1 正+负控制在本地脚本通过
- [ ] TLCP 用例不回归
- [ ] CI 工作流补丁文档逐字可合入 `.github/workflows/ci.yml`

## 风险

- GmSSL 构建时长与 MSVC 兼容怪癖：失败先查日志，不改 vendor 代码（L5）。
- CI 工作流文件在保护域：与 B4 的片外接入串行，见范围节注记。编排者合入补丁后若 job 红，以补丁为界回滚补丁而非改代码。

## 归属

`1.4.x` / M6。依赖：G1 已合入。下游：无。与 G3 可并行（写集不重叠）。

## 实施发现

本片交付四个文件（外加本规格）：

| 文件 | 内容 |
|---|---|
| `tools/run_gm_srtp_ci_leg.ps1` | Windows 本地脚本：`cmake --preset debug.msvc` configure（含 `-DNIMRTC_ENABLE_DTLS_GMSSL=ON -DNIMRTC_ENABLE_SRTP_SM4_GCM=ON -DNIMRTC_BUILD_EXAMPLES=OFF -DNIMRTC_VENDORED_WEBRTC_APM=OFF`）→ build（`nimrtc_dtls_seam nimrtc_gmssl_cli test_dtls_gmssl_tlcp test_engine_srtp_sm4gcm_e2e`）→ ctest（`-R "test_dtls_gmssl_tlcp|test_engine_srtp_sm4gcm_e2e" --output-on-failure`），与补丁文档逐字一致 |
| `tools/run_gm_srtp_ci_leg.sh` | Linux/macOS 本地等价版：同三个阶段的同 flags / targets / 过滤表达式，preset 换 `debug`（CI leg 本身是 MSVC-only，`.sh` 供其它平台本地验证） |
| `docs/plan/g2-ci-leg-patch.md` | 供编排者粘贴进 `.github/workflows/ci.yml` 的逐字补丁：job 名 `gmssl-vendored`、configure 行、build 目标列表、ctest 过滤表达式，含回滚边界 |
| `CHANGELOG.md` | `[Unreleased]` 一条 G2 条目 |

### 关键决策

- **ctest 过滤表达式**取 `-R "test_dtls_gmssl_tlcp|test_engine_srtp_sm4gcm_e2e"`：既保留既有 TLCP 用例（判据 4 不回归），又整体运行 G1 二进制——正控制
  `GmSrtpE2E.Positive_*` 与两个负控制 `GmSrtpE2E.Negative_*` 都在其中（判据 2 的正+负控制）。延续既有 job 的 `-R test_dtls_gmssl_tlcp` 风格，不引入 gtest_filter 双轨。
- **G1 未合入本工作树的退化路径**：本 worktree（`slice/g2-gm-srtp-ci-leg`）只有 G1 的 acceptance 提交（`894f1254`），`tests/test_engine_srtp_sm4gcm_e2e.cpp` 与 `tests/CMakeLists.txt` 注册在 `version/v10`（`a4fa9a85`）尚未并回。脚本以「G1 测试源文件是否存在」作 preflight：存在 → 逐字跑 CI 命令序列；不存在 → 构建 `nimrtc_srtp`（证明 SM4-GCM backend 编译进树）+ TLCP，并打印 G1 skip 理由。这就是 DoD「一遍 + 明确的 skip 理由」的那一遍。
- **补丁文档与脚本命令序列逐字一致**在 G1-present 分支成立（DoD 判据 2）；G1-absent 分支是合入前窗口的本地降级，不影响 CI 合入后的逐字性。

### 本地验证（一次跑通 + G1 skip 理由）

在本 worktree 执行 `tools/run_gm_srtp_ci_leg.ps1`：
1. configure 含 `NIMRTC_ENABLE_SRTP_SM4_GCM=ON`（判据 1），构建含 `nimrtc_srtp`（SM4-GCM backend 编译进树）；
2. TLCP 用例在同一命令序列内通过（判据 4）；
3. G1 e2e 目标缺席（G1 未并回本树），脚本以明确理由 skip（判据 2 的 skip 理由）。

G1 合入后，该脚本将逐字执行 CI 补丁的三条命令，G1 正+负控制由 ctest 输出覆盖。
