# ADR-084: 安装树的链接顺序 — 「装好的 SDK 一定链得上」的第三半
| | |
|---|---|
| Number | 084 | 
| Status | **Proposed** |
| Date | 2026-12-02 |
| Phase | v1.4（打包层） |
| Bound to | v1.4.0 |
| Supersedes | — |
| Related | `docs/adr/ADR-041-install-tree-module-closure.md`（本片的直接前身：闭包判「**链什么**」）；`docs/adr/ADR-038-install-tree-video-dependencies.md`（§2.3 首次论证「顺序为什么重要」）；`docs/adr/ADR-036-sdk-sample-line-budget.md`（N6：缺口的发现者） |

---

## 1. 背景

2026-12-02，PR #211 的 CI 在两条腿上同时红：

- **macOS / arm64**：`ld: library 'gio-2.0' not found`。`cmake/NimRTCConfig.cmake.in`
  里接回系统库的那段是 `elseif(UNIX)`，而 **CMake 里 `APPLE` 蕴含 `UNIX`**
  —— macOS 走进了 Linux 那条路，`pkg_check_modules(gio-2.0)` 找到 Homebrew 的
  glib，把裸名 `gio-2.0` 塞进链接行；Homebrew 的库目录不在搜索路径里，macOS
  又用 `.dylib`，于是链接器找不到它。
- **Linux / gcc**：SDK 样例那条腿 250 个未解析符号。分两类：
  1. `libnimrtc_video_sink.a` 引用的 `egl` / `glesv2` / `wayland-client` /
     `wayland-egl` / `xcb-shm` —— 它 PRIVATE 链的系统库在安装后的静态 config
     里**没有接回**（与 ADR-041 §2.5 同形，只是又深一层：这次是 Unix 侧）；
  2. `HwCompositeCodec` / `HwVideoBackendRegistry` 未定义 —— 这两个符号由
     **`plugins`** 提供，而 `plugins` 被放在了平铺链的**最前面**。

第 2 类是本 ADR 的主题。根因是 `_nimrtc_module_shorts`（`cmake/NimRTCConfig.cmake.in`）
的**顺序**从来没被机器判定过：ADR-041 的闭包工具判的是「**链什么**」（集合覆盖），
判不到「**链的顺序对不对**」。而顺序恰恰是静态链接的契约：

> 一条 GNU `ld` 静态 archive 链接行**从左往右**扫，**只扫一遍**：
> 扫 archive X 时，只把「**此刻**仍未定义」的符号所对应的 member 拉进来。

所以对每一条边

```
模块 A  --target_link_libraries-->  nimrtc::X
```

archive X 必须排在 A **之后**。若 X 在前，`ld` 在 A 的引用出现之前就已经走过 X，
那次扫描再也不会回头，引用就永远悬空 —— 下游宿主 `undefined reference`。

`plugins` 提供几乎所有模块都要引用的注册表符号，它却排在链首：**68 处**违规。

## 2. 决策

### 2.1 决策一：顺序是可计算的拓扑序 —— 消费者在前、提供者在后

`_nimrtc_module_shorts` 的顺序改为模块依赖图的**拓扑序**：对每条边
「A 链 X」，X 排在 A 之后。边从源码重新推导，扫**整个 `src/` 树**：

- `src/modules/*/CMakeLists.txt` 里每个 `target_link_libraries(nimrtc_<x> ... nimrtc::<y>)`；
- `src/plugins/`、`src/log/`、`src/core/` 里的同名声明 —— 这三个目录也各有一个
  在链接行上的 archive（`nimrtc_plugins` / `nimrtc_log` / `nimrtc_registry`），
  漏掉就会出现真违规（`plugins → video_frame`、`registry → log`）；
- `src/engine/CMakeLists.txt` 里 `nimrtc_engine` 的 PRIVATE 链。

`src/third_party/`（vendor 命名空间，有自己的顺序清单）与所有 `tests/` 子目录
不参与。

**`plugins` 参与排序** —— 与闭包工具不同：闭包工具算的是「宿主必须带的
archive 集合」，`plugins` 在那里被排除；但 `src/plugins/` 真的构建出
`nimrtc_plugins` 这个 static archive，它**就在链接行上**，必须当普通 archive
对待。（`core` 是 OBJECT library、`vendor` 是命名空间，两者确实不在链接行上。）

**`plugins` 也不能排最后**：它 PUBLIC 链 `nimrtc::video_frame`（`video_codec.hpp`
重导出 VideoFrame / EncodedVideoFrame 类型），所以 `video_frame` 排在它**之后**。
`engine` 不在列表里：config 自己把它 `list(PREPEND)` 到链接行最前，
所以它永远第一，它 PRIVATE 链的一切都在它后面 —— 天然满足。

### 2.2 决策二：机器守着顺序 —— 新工具 `tools/check_install_tree_link_order.py`

工具只读仓库树（不构建、不暂存安装、不触网），确定性判定，输出形如：

```
FAIL link order: 'h264' (pos 19) links nimrtc::plugins (pos 46) but the
     provider comes FIRST — GNU ld scans left-to-right in one pass, so the
     provider must come AFTER the consumer
```

与既有检查器同形的两点：

- **自测**（`--self-test`）：用**合成树**造出「提供者在消费者之前」「重复条目」
  「依赖根本不在链上」等负样本，断言工具报红 —— 工具不可能「永远绿」；
- **CI 里先自测、再报告**（`ci.yml` 的 `install-tree` 那组步骤旁边）。

### 2.3 决策三：macOS 与 Unix 分支必须显式分开

CMake 里 `APPLE` 蕴含 `UNIX`，所以接回系统库的那段不能写成 `elseif(UNIX)`
就完事 —— 必须先判 `APPLE`：

- `elseif(APPLE)`：显式列出 macOS 需要的 framework（Metal / QuartzCore /
  AVFoundation / CoreMedia / CoreVideo / CoreGraphics / CoreFoundation /
  Foundation / AppKit / ApplicationServices / ScreenCaptureKit / VideoToolbox），
  写法是**单串** `"-framework Metal"`（`"-framework"` `"Metal"` 两段写法会被
  CMake 按 token 去重，留下裸库名去找 `libMetal.dylib`）；
- `elseif(UNIX)`：Linux/BSD 那条路，且 `UNIX` 分支必须**排在 `APPLE` 之后**。

Unix 分支同时补上 `video_sink` 的 PRIVATE 系统库：`egl` / `glesv2` /
`wayland-client` / `wayland-egl` / `xcb-shm`，以及 `rd_input_inject` 的 `xtst`。

### 2.4 决策四：既有项一个不动

Windows 分支（`d3d11 dxgi windowsapp mf mfplat mfreadwrite mfuuid ole32` 等）、
vendor archive 清单、openh264 顺序清单、APM 顺序清单 —— **全部原样保留**。
本片只做两件事：给 macOS 补一条分支、给 Unix 补几个 pkg-config 探测、
把 `_nimrtc_module_shorts` 重排。ADR-038 / ADR-041 的验收断言（只断言这些名字
**在**，不断言**只有**这些）继续绿。

## 3. 后果

- 平铺静态链**可解析**了：下游宿主从安装树链 `nimrtc::engine` 不再撞
  `undefined reference to 'HwCompositeCodec(...)'` 一类的悬空引用。
- 「装好的 SDK 一定链得上」这句承诺现在是**三层**：
  **链什么**（ADR-041 闭包）→ **链的顺序**（本 ADR）→ **链上的系统库**
  （本 ADR §2.3 与 ADR-041 §2.5）。三层各有机器守着的检查器。
- 顺序**对 MSVC 是 no-op**（MSVC 忽略 archive 顺序），但修法对所有工具链无害
  （同 ADR-038 §2.3 的理由）。
- 顺序仍是**手写**的：`tools/check_install_tree_link_order.py` 守的是「手写
  清单没有漂移」，不是「自动发现模块」。自动发现（扫源码生成清单）的理由与
  ADR-041 §2.4 相同，留作遗留。

## 4. 验证

- `python tools/check_install_tree_link_order.py` 对仓库树跑绿、退出码 0；
  对**修复前**的 config 跑红并点名 **63 处**违规；
- `python tools/check_install_tree_link_order.py --self-test` 对合成树的
  负样本报红、正样本不误报；
- `python tools/check_install_tree_module_closure.py`（既有）仍跑绿；
  `python tools/check_install_export.py`（既有）仍跑绿；
- CI 的 `linux-gcc` 与 `macos-clang` 两条腿的 SDK 样例腿由红转绿。
