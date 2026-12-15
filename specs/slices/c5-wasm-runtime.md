# Slice: c5-wasm-runtime

## Spec

**计划的 C5（`docs/plan/v1.4x-base-capabilities-plan.md` §1）。**
浏览器运行时一直是占位页（只读 `examples/wasm-demo/www/index.html` 自称
placeholder，没有 wasm 构建）。本片是可研：决定 wasm32 的加密与 ICE
后端，记录在本机验证过什么、被什么阻塞，以及下一步 spike 要回答的问题。

来源：只读 `docs/plan/v1.4x-base-capabilities-plan.md` §1 C5、
`examples/wasm-demo/README.md`（现有占位页的说明）。

## Summary

`docs/plan/wasm-runtime.md`：后端决策 + 已验证事实 + 阻塞原因 + spike 问题清单。

## 目标

1. 新增 `docs/plan/wasm-runtime.md`：
   - 两个接缝决策（wolfSSL DTLS + libsrtp；libjuice ICE）；
   - 第一个演示目标是「一页两引擎」（owner 决策 C5-1 缺省值）；
   - 本机已核实的事实（emcc 不在 PATH，无法跑真实 spike）；
   - spike 落地前必须回答的三个问题。
2. 不添加无法在本仓库任何主机上配置成功的 wasm preset 或 toolchain 文件
   （一个配置不了的 preset 只是装饰）。

## 与其它片的边界（本片**不做**）

- **不做** 真正的 wasm 构建或页面演示（被主机工具链阻塞）。
- **不做** 修改只读 `examples/wasm-demo/www/**` 的占位页。
- **不做** Chrome ↔ wasm 互通（C5-1 选择的是「一页两引擎」）。

> **只读清单**（分开成条）：
>
> - 只读 `docs/plan/v1.4x-base-capabilities-plan.md` —— 计划不改
> - 只读 `examples/wasm-demo/README.md` —— 占位页说明不改
> - 只读 `src/plugins/pal/**` 的接缝清单用来确认后端名
> - 只读 `CMakePresets.json` —— 本片确认其中没有 wasm preset，但不改它

## 范围

- `docs/plan/wasm-runtime.md`（新）
- `tests/acceptance/c5-wasm-runtime/**`

## 设计

可研文档的价值在于**诚实的阻塞记录**。第一次交付时主机没有
emscripten 工具链，所以只记录了决策与问题。之后 emsdk 装好，
spike 实际跑过：`transport` 与 `ice` 能在 wasm32 下编译，`engine` 被
msquic/quictls 阻塞。文档随实测结果更新，preset 仍不提前提交。

## 验收标准

1. `docs/plan/wasm-runtime.md` 存在，且记录 wolfSSL 与 libjuice 两个后端决策。
   验证方式：验收脚本读文件断言。
2. 文档明确第一个演示目标是「一页两引擎」。
   验证方式：验收脚本读文件断言。
3. 文档如实记录阻塞：`engine` 不能被 msquic / quictls 编到 wasm32
   （spike 实测；首次交付时则是主机没有 emscripten 工具链）。
   验证方式：验收脚本读文件断言。
4. 仓库没有新增配置不了的 wasm preset。
   验证方式：验收脚本读 CMakePresets.json 断言名为 wasm 的 configure preset
   （若存在）指向已提交的工具链文件，且文档记录的正是它。
5. 验收文件没有遗留 `test.todo`。

## Checklists

- [ ] `docs/plan/wasm-runtime.md`
- [ ] 验收套件绿

## 归属

**`1.4.x` Track C**（`docs/plan/v1.4x-base-capabilities-plan.md` C5）。
