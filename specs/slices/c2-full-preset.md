# Slice: c2-full-preset

## Spec

**计划的 C2（`docs/plan/v1.4x-base-capabilities-plan.md` §1）。**
默认构建不带任何真实编解码器（`NIMRTC_PLUGINS_OPENH264`、
`NIMRTC_PLUGINS_DAV1D` 默认 OFF）。本片新增一个文档化的 **full** preset，
让「我想要真实视频」有一条一条命令的路，而**不改默认值**
（ADR-021 Decision 5 / V3-1 的「保持 OFF」决策不被覆盖）。

来源：只读 `docs/plan/v1.4x-base-capabilities-plan.md` §1 C2；
只读 `docs/plan/post-v1.4-gap-inventory.md` §2。

## Summary

`CMakePresets.json` 增加 `full`（Linux）与 `full.msvc`（Windows）配置 +
构建 preset，打开 OpenH264 与 dav1d；README Quick Start 指向它。

## 目标

1. `CMakePresets.json` 增加 `configurePresets`：`full`（继承 `dev.gcc`）与
   `full.msvc`（继承 `dev.msvc`），`cacheVariables` 设
   `NIMRTC_PLUGINS_OPENH264=ON`、`NIMRTC_PLUGINS_DAV1D=ON`、
   `NIMRTC_BUILD_EXAMPLES=ON`、`CMAKE_BUILD_TYPE=Release`。
2. 对应的 `buildPresets`：`full` 与 `full.msvc`。
3. `README.md` 的 Quick Start 增加一句：「真实视频用 `cmake --preset full`
   （或 `full.msvc`）」并说明默认值仍是 OFF、full 只是变体。
4. 不修改 `CMakeLists.txt` 里任何 `option(...)` 的默认值。

## 与其它片的边界（本片**不做**）

- **不做** 翻转默认值（那是 owner 决策 C2-1）。
- **不做** CI 工作流改动（`.github/workflows/**` 是保护域）。
- **不做** 编解码器本身的改动。

> **只读清单**（分开成条）：
>
> - 只读 `CMakeLists.txt` —— option 默认值不动
> - 只读 `src/modules/h264/**` / `src/modules/av1/**` —— 编解码器实现不改
> - 只读 `.github/workflows/ci.yml` —— 保护域，不改
> - 只读 `docs/plan/v1.4x-loss-layers-plan.md` §6 V3-1 —— 决策不改

## 范围

- `CMakePresets.json`
- `README.md`
- `tests/acceptance/c2-full-preset/**`

> **只读参考**：只读 `docs/plan/post-v1.4-gap-inventory.md` §2 —— 本片只引用，不改它。
> 只读 `README` —— Quick Start 的现状参考；写集里对应的是 `README.md`。
## 设计

preset 只是缓存变量的组合：`full` 继承 `dev.gcc`（Linux 主机）/`full.msvc`
继承 `dev.msvc`（Windows），除默认工具链外唯一的区别是那两个插件开关与
examples。这样「默认 OFF」与「一键全能力」两个事实可以同时成立，且没有
任何一行 `option()` 默认值被改写。

## 验收标准

1. `CMakePresets.json` 含 `full` 与 `full.msvc` 配置 preset，且二者的
   cacheVariables 都设了 `NIMRTC_PLUGINS_OPENH264: ON` 与
   `NIMRTC_PLUGINS_DAV1D: ON`。
   验证方式：验收脚本解析 JSON 断言。
2. 对应 buildPresets 存在且 configurePreset 指向正确。
   验证方式：验收脚本解析 JSON 断言。
3. `CMakeLists.txt` 的 OpenH264 与 dav1d option 仍是 OFF。
   验证方式：验收脚本读 CMakeLists 断言（防本片顺手翻转默认值）。
4. README 提到 `--preset full` 且说明默认仍是 OFF。
   验证方式：验收脚本读 README 断言。
5. 验收文件没有遗留 `test.todo`。

## Checklists

- [ ] `full` / `full.msvc` 配置与构建 preset
- [ ] README Quick Start
- [ ] 验收套件绿

## 归属

**`1.4.x` Track C**（`docs/plan/v1.4x-base-capabilities-plan.md` C2）。
