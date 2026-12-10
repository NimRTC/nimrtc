# Slice: b4-chrome-harness

## Spec

**B4（1.4.x / v10）：把浏览器互通从一次性脚本变成常驻测试台——headless Chrome（puppeteer-core）+ signalling shim，CI 可运行，每次运行产出可审计 artifact（SDP 对、双边 stats、解码帧证据），使「浏览器互通」成为被测量的断言而非口头结论。**

来源：只读 `docs/plan/v1.4x-svc-send-and-gm-interop-plan.md` §2 B4、§4 B4 DoD、§3 writeset。

## Summary

**headless Chrome + signalling shim 的 CI 测试台；每跑必产 artifact；与 B1 并行起步。**

## 背景

- `tests/wolfssl_dtls/test_nimrtc_chrome.js` 今天是手工脚本：覆盖 Opus 音频、非 CI、无 artifact 契约。
- B1 的直连场景、B3 的图层选择都需要一个可重复的运行台，否则证据不可审计。

## 目标

1. headless Chrome 经 puppeteer-core 自动驱动 `RTCPeerConnection`。
2. signalling shim 完成 offer/answer 交换（本地、无外部服务）。
3. 每次运行产出 artifact：请求/应答 SDP、双边 `getStats`、解码帧计数、运行日志、Chrome 版本。
4. 本地可跑的 harness 经其运行脚本纳入验证；CI job 接线（只读 `.github/workflows/ci.yml`，内核保护域）由编排者在片外手工补齐，本片不写该文件。

## 边界（不做）

- 不扩展到 Firefox/Safari（B1-1：Chrome only）。
- 不把 browser adjunct 塞进引擎二进制；harness 与引擎进程分离。
- 不改 SDP 方言（B2）、不改引擎媒体路径；harness 只驱动与断言。
- artifact 不提交二进制转储进 git 历史意味着需明确保留/清理策略：artifact 目录与忽略规则写清，不猜。

## 范围

- `interop/chrome/**`
- `tests/wolfssl_dtls/test_nimrtc_chrome.js`（或其继任脚本，旧脚本去留写清）
- `interop/signaling/**`
- `CHANGELOG.md`
- 本规格文件

**只读、不改**：

- 只读 `.github/workflows/ci.yml` —— 内核保护域（C5/C8），本片不写；CI job 由编排者在片外手工接入，与 G2 的同类手工步串行执行
- 只读 `docs/plan/v1.4x-svc-send-and-gm-interop-plan.md` —— 本片所属计划

## 设计

- 运行台三件套：被测页（`interop/chrome/test_chrome_opus.html` 的继任，含音视频）+ shim + 驱动脚本。
- artifact 契约：单次运行一个目录，含 offer SDP、answer SDP、stats 数据、帧日志、元数据（Chrome 版本、时间、命令）五类文件。字段缺失视为失败。
- CI（片外手工）：固定 Chrome 版本获取方式（puppeteer-core + 本地 Chrome channel），无网时行为写清（跳过/失败二选一，不静默绿）。

## 验收标准

1. **无头可跑**：headless Chrome 完成 B1 场景（双向媒体），退出码 0。
2. **artifact 齐全**：上述五类文件齐全且非空，元数据文件含 Chrome 版本。
3. **失败可见**：故意破坏信令时运行脚本以非零退出、artifact 仍产出、保留路径明确（CI job 本身由编排者在片外接入后同样变红）。
4. **可重复**：本地连续两跑 artifact 结构一致。

## DoD

- 本地运行脚本两连跑通过（CI job 绿为编排者片外接入后的验收，不在本片 DoD 内强求）。
- artifact 目录列入正确的忽略/保留策略。
- `CHANGELOG.md` 一条 additive 条目。

## Checklists

- [ ] headless Chrome 自动驱动
- [ ] signalling shim 本地完成交换
- [ ] artifact 契约（五类文件）每次产出
- [ ] 运行脚本失败可见（非零退出 + artifact 仍产出）

## 风险

- CI 镜像无 Chrome：需决定下载策略与缓存；无网环境行为必须写清（片外接入时一并定）。
- CI 工作流文件在保护域：与 G2 的片外手工接入串行执行，见范围节注记。

## 归属

`1.4.x` / M7。依赖：B1 的 harness 雏形已在树内。与 B3 并行可跑（共用 harness 时以先合入者为基线）。
