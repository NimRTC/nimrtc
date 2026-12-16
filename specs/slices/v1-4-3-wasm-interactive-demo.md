# Slice: v1-4-3-wasm-interactive-demo

## Spec

**v1.4.3 规划 WP-1（`docs/plan/v1.4.3-plan.md` §2 WP-1，P2-1）。**
`examples/wasm-demo/` 现状：wasm32 引擎可构建、静态落地页上线，
但无 `getUserMedia` 交互 demo（`examples/wasm-demo/README.md` 明说 still to come）。
本片把页面变成 Chrome 里真能与引擎交换音视频的交互演示。

来源：只读 `docs/plan/v1.4.3-plan.md` §2 WP-1。

## Summary

getUserMedia 适配 + 浏览器 WebTransport 通道上的双向音视频页内演示。

## 目标

1. 新增页面脚本：`getUserMedia` 音频+视频轨采集，帧回调喂引擎。
2. 传输走既有浏览器 WebTransport 后端：页 ↔ 原生 `demo-wtserver`。
3. 页内显示机械计数（发送/接收帧数、轨道状态），无真机时报告诚实跳过。
4. CI 无头跑通音频往返检查（紧邻 `wasm_wt_client_e2e`），失败可见。

## 与其它片的边界（本片**不做**）

- **不做** 两台引擎同页（成本高，页↔原生先行）。
- **不做** 浏览器原始 UDP ICE（浏览器无此路径，页内明说）。

> **只读清单**（分开成条）：
>
> - 只读 `examples/demo-wtserver/**` —— 原生对端不改
> - 只读 `docs/plan/v1.4.3-plan.md` —— 规划不改
> - 只读 `.github/workflows/ci.yml` —— 只核查既有 wasm 腿，不改工作流
> - 只读 `examples/wasm-demo/README.md` —— 本片要改的路径见「范围」，此条仅为引用消歧

## 范围

- `examples/wasm-demo/engine-demo.cpp`
- `examples/wasm-demo/www/index.html`
- `examples/wasm-demo/www/media-bridge.js`（新）
- `examples/wasm-demo/README.md`
- `tests/acceptance/v1-4-3-wasm-interactive-demo/**`

## 设计

音频轨：`AudioWorklet`/`ScriptProcessor` 思路收敛为脚本内
`getUserMedia({audio})` + WebAudio 泵送到引擎 PCM 回调；
视频轨：`getUserMedia({video})` 的 `VideoFrame`/canvas 抽帧到引擎帧回调。
接收帧回填 `<video>`/`<audio>` 元素。计数经页面 DOM 暴露，
无头 Chrome 验收脚本读计数断言 >0，两腿（有设备/无设备）分别报告。

## 验收标准

1. `media-bridge.js` 调用 `getUserMedia` 且桥接音频与视频轨道。
   验证方式：验收脚本读文件断言。
2. 桥接代码引用既有 WebTransport 会话接口（不新造传输）。
   验证方式：验收脚本读文件断言。
3. 无头检查存在并注册进 wasm CI 腿（或写明手动命令与诚实跳过原因）。
   验证方式：验收脚本读 `.github/workflows/ci.yml` 或 `examples/wasm-demo/README.md` 断言。
4. 页面明说不支持项（浏览器无原始 UDP ICE）。
   验证方式：验收脚本读 `examples/wasm-demo/www/index.html` 断言。
5. 验收文件没有遗留 `test.todo`。
   验证方式：验收脚本读自身文件断言。

## Checklists

- [ ] 媒体桥接脚本（音频+视频）
- [ ] 页面接线与计数显示
- [ ] 无头往返检查进 CI
- [ ] 验收套件绿

## 归属

**`v1.4.3` WP-1**（`docs/plan/v1.4.3-plan.md`）。
