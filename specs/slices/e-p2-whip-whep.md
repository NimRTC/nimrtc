# Slice: e-p2-whip-whep

## 目的
提供一个 WHIP（推流）/ WHEP（拉流）信令的示例，让 NimRTC 能以标准 HTTP 信令接入
媒体服务器。这是示例与工具层的能力，**不是** SFU 模块。

## 现状核实（写规格时的树状态，main @ db4f5ae）

- **已在**：引擎可生成/消费 SDP；`relay` profile 可做转发网关。
- **缺**：WHIP/WHEP 的 HTTP 端点封装与示例。
- **边界**：SFU 模块已于 2026-10-19 被裁定为 NO（只读 `docs/plan/v1.0-plan.md` §7）；
  本片只做信令客户端/服务端封装示例，不做 SFU 媒体转发。

## 范围
要改的：
- `examples/whip-whep/**`

只读参考：
- 只读 `src/engine/include/nimrtc/engine/engine.hpp`

## 需求
1. 示例：一个 WHIP 客户端（POST SDP offer → 收 answer）与一个 WHEP 客户端；
2. 示例可对着任意兼容的媒体服务器跑（不含服务器实现）；
3. 示例不修改引擎公共 API。

## 验收标准
1. 示例编译通过并带 `--help`；验证方式：构建 + 运行。
2. 对本地 mock HTTP 端点完成一次 offer/answer 交换；
   验证方式：验收脚本起 mock 端点断言请求体是合法 SDP。
3. 示例文档明确「这是信令示例，不是 SFU」；验证方式：验收脚本读文档断言。

## 风险
1. 触碰已关闭的 SFU 议题边界；应对：规格和文档都明写边界，且只做信令。
