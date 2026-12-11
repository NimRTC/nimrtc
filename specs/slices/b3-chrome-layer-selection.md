# Slice: b3-chrome-layer-selection

## Spec

**B3（1.4.x / v10）：向真实 Chrome 证明图层选择——接收方在 answer 中请求一个 `rid`，切换时不重新协商（无 `setRemoteDescription`）、不冻结。选择规则本身是 R4-2 的 BWE/滞回规则；本片只在真实浏览器上取证，Chrome 自身的选择只观察、不驱动（B3-1）。**

来源：只读 `docs/plan/v1.4x-svc-send-and-gm-interop-plan.md` §2 B3、§4 B3 DoD、§5 B3-1。

## Summary

**接收方在 answer 中请求 rid，Chrome 侧切换不重协商；滞回规则沿用 R4-2，本片只取证。**

## 背景

- B1 已能与 Chrome 双向通话；B2 已交付 Chrome simulcast 方言（`a=rid` 参数、`~` 标记、answer 的 `recv` 方向）。
- R4-2 的图层选择/滞回规则已有实现与单元测试，但从未对真实浏览器验证过。

## 目标

1. NimRTC 作为接收方时，在 answer 的 `recv` 方向请求指定 `rid`。
2. 切换层时不调用 `setRemoteDescription`（无重协商），媒体不冻结（帧持续到达）。
3. 记录切换日志（请求时间、生效时间、目标层）为 harness artifact。

## 边界（不做）

- 不改 BWE/滞回规则（R4-2 的地盘）：规则不满足预期时停下来问，不在本片调参。
- 不做 Chrome 自身图层选择驱动（B3-1：只观察）。
- 不做 RTP `scalability_mode` 浏览器 SVC（§6 在范围外）；只做 simulcast/rid。
- 不改只读 `src/modules/sdp/**` 的方言实现（B2 已交付）；如需改动停下来问。

## 范围

- `interop/chrome/**`
- `tests/wolfssl_dtls/test_nimrtc_chrome.js`
- `interop/signaling/**`
- `CHANGELOG.md`
- 本规格文件

**只读、不改**：

- 只读 `src/modules/sdp/**` —— B2 已交付，与 S2 的写集避让关键
- 只读 `src/engine/**` —— R4-2 的选择代码（本片只观察，不驱动）
- 只读 `docs/plan/v1.4x-svc-send-and-gm-interop-plan.md` —— 本片所属计划

## 设计

- 场景：Chrome 发送 simulcast（多 rid），NimRTC 应答 `recv` 方向携带选中 rid。
- 切换：测试驱动 NimRTC 侧的请求层变化（0→1→0），观察 Chrome 实际发送层（经 `getStats`/RTP 观察），断言日志中无重协商事件。
- 滞回：请求变化须经过 R4-2 既有规则，禁止在测试里绕过规则直改。

## 验收标准

1. **请求生效**：指定 `rid` 后，Chrome 侧在限定时间内发送该层（harness 日志可查）。
2. **无重协商**：切换期间无 `setRemoteDescription`/`createOffer` 调用（日志断言）。
3. **不冻结**：切换前后均有解码帧到达，间隔不超过既有阈值（引用项目既有冻结定义，不自造）。
4. **可重复**：headless Chrome 下连续运行结果一致，artifact 含 SDP 对、双边 stats、切换日志。

## DoD

- harness artifact 已生成并可复跑（复跑命令写进 artifact 目录内的说明文件或本规格的验证节）。
- `CHANGELOG.md` 一条 additive 条目。

## Checklists

- [ ] answer 中 `recv` 方向 rid 请求发出
- [ ] 切换无重协商、无冻结
- [ ] 切换日志落盘为 artifact

## 风险

- Chrome 可能忽略 `recv` 方向请求或自选层：只观察并记录，不在本片强迫。
- 与 B4 共用 harness 代码：若 B4 先合入，本片基于其 artifact 格式。

## 验证

DoD 的「artifact 可复跑」：每次运行都向
`interop/chrome/artifacts/<UTC>-simulcast-recv/` 写入 `RERUN.txt`（内容即下述命令），
复跑同一目录时显式传 `--artifact-dir <同一目录>`。

```bash
# 需先构建 demo-p2p（cmake --build build --config Debug）并在 tests/wolfssl_dtls 装好
# puppeteer-core（npm install puppeteer-core --no-save --no-package-lock）
node tests/wolfssl_dtls/test_nimrtc_chrome.js --scenario simulcast-recv
```

运行驱动：本地起 `signaling_server.py` + `signaling_proxy.py`（demo-p2p 以
`--answerer --video --recv-rids q,f` 应答），headless Chrome 以
`test_chrome_simulcast.html` 出 offer（多 rid），驱动按 R4-2 规则（复刻于
`src/engine/src/video_simulcast_negotiation.hpp`）算出 0→1→0 请求序列，
经 `RTCRtpSender.setParameters` 逐层请求，从每编码 outbound-rtp
`framesSent` 观察生效。

answer 的 recv 列表必须带上**全部**层（`a=simulcast:recv q;f`），而不只是
选中的 rid：Chrome 会把未出现在 answer `a=simulcast:recv` 列表里的编码层
停用并从 `RTCRtpSender.getParameters()` 移除，之后就无法再用
`setParameters` 切回该层（0→1→0 的第二跳会失败）。选中 rid（`--requested-rid`，
本片为 `q`）在 recv 列表首位、页面初始只激活该层，R4-2 驱动再逐层切换 active
标志。验收四条的断言均落在 `switch_log.json` 与
`meta.json`：answer 携带 recv 方向 rid 请求（`answer_carries_recv_rid`）、
切换窗口无重协商（`no_renegotiation_during_switches`）、切换前后帧持续到达、
无 ≥150ms 冻结间隙（`no_freeze`，阈值沿用
`src/modules/video_stats/.../video_stats.hpp` 的 `freeze_threshold_ms = 150`）、
指定 rid 在限定时间内实际发送（`effect_observed`）。Chrome 若忽略请求，
harness 如实记录并 exit 1，不强迫。

## 归属

`1.4.x` / M7。依赖：B1、B2 已结束。下游：无（B 线收尾）。`src/modules/sdp/**` 只读，避免与 S2 写集冲突。
