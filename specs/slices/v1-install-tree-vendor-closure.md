# Slice: v1-install-tree-vendor-closure

## Summary

**让暂存安装树链上模块**自己**的第三方依赖 —— 少一个就是一个 LNK2019。**

`v1-install-tree-module-closure`（ADR-041）把「装什么 / 链什么」两份清单对齐到了
**模块归档**那一层，并且在那片的 CHANGELOG 条目里已经写下了一句关键的话：

> Chaining the closure also surfaced that the closure is not only module
> archives: a closure module's own **private** system libraries are lost the
> same way.

那句话说的是**系统库**（Media Foundation 组 / `ole32` / `d3d11` / `dxgi`）。
但同一句话还有一个**没说出口**的另一半：模块 PRIVATE 链上的**第三方 vendored
归档**，丢的方式**一模一样**，而且**没有任何东西检查它**。

原因是工具侧的**刻意选择**：`check_install_tree_module_closure.py` **故意**
排除 `vendor` 命名空间（`core` / `plugins` / `vendor` 三个不是模块归档），
于是**第三方 vendored 归档**成了**第二条独立的闭包** —— 而第二条闭包
**一行检查都没有**。

结果是三个 vendored 归档既没装进安装树、也没被安装后的 config 链上：

| 归档 | 谁 PRIVATE 链了它 | 悬空的符号 |
|---|---|---|
| `nimrtc_vendor_dav1d` | `av1` 模块 | 8 个 `dav1d_*`（`dav1d_open` / `dav1d_data_create` / `dav1d_data_unref` / `dav1d_get_picture` / `dav1d_send_data` / `dav1d_default_settings` / `dav1d_close` / `dav1d_picture_unref`） |
| `nimrtc_vendor_libsamplerate` | `audio_device` 模块 | 5 个 `src_*`（`src_new` / `src_delete` / `src_get_name` / `src_process` / `src_set_ratio`） |
| `yuv` | `video_frame` 模块 | 1 个 `I420Scale` |

下游宿主链接 `nimrtc::engine` 时会撞上：

```
LNK2019: 无法解析的外部符号 dav1d_open
LNK2019: 无法解析的外部符号 src_new
LNK2019: 无法解析的外部符号 I420Scale
```

**二进制在，符号不在** —— 和模块闭包当年那个缺口是同一个形状。

## 目标

**让「第三方 vendored 归档的安装 + 链接」也变成可验证的事实。**

两件事必须同时成立：

1. **补上缺口** —— 三个漏掉的归档既**装**进 `<prefix>/lib/`，也被**安装后**的
   config **链**到消费者的最终链接行上。
2. **闭包被机器守着** —— 一条校验工具从仓库树算出「哪些模块 PRIVATE 链了哪些
   vendored 归档」，比对安装清单与链接清单，报出缺口；**不能只有一个「永远绿」
   的检查**。

### 现状核实（写规格时的树状态）

- `tools/check_install_tree_module_closure.py` 的模块 docstring 明确写了它
  **排除** `vendor` 命名空间 —— 所以 vendored 闭包**不在它的射程内**。
- `cmake/NimRTCInstall.cmake` §2b 的 vendored 安装循环是
  `foreach(_vtgt opus nimrtc_vendor_portaudio)` —— 只有两个。
- `cmake/NimRTCConfig.cmake.in` 的 `_nimrtc_vendor_names` 同样只有
  `opus` / `srtp3` / `juice` / `wolfssl` / `msquic` / `msquic_platform` /
  `nimrtc_vendor_portaudio`。
- `src/modules/av1/CMakeLists.txt` 用 `nimrtc_link_dav1d(nimrtc_av1)`；
  `src/modules/audio_device/CMakeLists.txt` 用
  `nimrtc_link_vendor_libsamplerate(nimrtc_audio_device)`；
  `src/modules/video_frame/CMakeLists.txt` 用
  `nimrtc_link_vendor_libyuv(nimrtc_video_frame)`。

> **核实点**：`nimrtc_link_*` 是 `cmake/NimRTHwPlugins.cmake` /
> `cmake/NimRTCVendored.cmake` 里的**函数**，从模块 CMakeLists 调用，**不是**
> `target_link_libraries` —— 所以**只**扫 `target_link_libraries` 的工具**看不
> 到**这条依赖。这正是模块闭包工具漏掉它的原因，也是本片的工具必须换一种
> 扫法的原因。

### 三个归档为什么「装不上」

它们各自的原因**不一样**，所以安装规则**不能**写成一行：

| 归档 | 原因 | 安装做法 |
|---|---|---|
| `nimrtc_vendor_dav1d` | wrapper **直接编译上游源码**（上游是 Meson 构建，没有 CMake `install()` 规则） | NimRTC 自己的安装规则装 |
| `nimrtc_vendor_libsamplerate` | 同上（wrapper 直接编译上游源码） | NimRTC 自己的安装规则装 |
| `yuv` | **上游 libyuv 自己的 archive 名**（wrapper 的 NimRTC target 是 INTERFACE，链的是上游的 `yuv`）；wrapper 需要给上游目录加 `EXCLUDE_FROM_ALL`，所以上游的安装规则**被抑制了** | NimRTC 自己的安装规则装（`if(TARGET yuv)`） |
| `SvtAv1Enc` | **上游 SVT-AV1 自己的 archive 名**，且上游**自带** `install(TARGETS SvtAv1Enc ...)` | 上游自己装 —— NimRTC 只**链** |

### 与其它片的边界（本片**不做**）

- **不做** 改引擎（`src/engine/` 一行不动）—— 缺口在**打包层**。
- **不做** 改任何模块的 `src/modules/<name>/CMakeLists.txt` —— 本片只动
  **安装层与配置层**。
- **不做** 重做模块闭包 —— `v1-install-tree-module-closure` 已经签了，本片是它的
  **另一半**，不重叠、不改它的清单。
- **不做** 改模块闭包工具 —— 它的 `vendor` 排除是**刻意的**，本片另起一条工具。
- **不做** 引入「自动发现 vendored 归档」的机制（扫所有 vendor 目录）——
  归档名与模块的对应关系目前由 `nimrtc_link_*` helper 决定，helper 才是
  **权威来源**；目录扫描会拿到一堆 helper 用不到的归档。

## 范围

- `cmake/NimRTCInstall.cmake`（**可写**：补装 `nimrtc_vendor_dav1d` /
  `nimrtc_vendor_libsamplerate` / `yuv`）
- `cmake/NimRTCConfig.cmake.in`（**可写**：链 `nimrtc_vendor_dav1d` /
  `nimrtc_vendor_libsamplerate` / `yuv` / `SvtAv1Enc`）
- `.github/workflows/ci.yml`（**可写**：把本片的校验工具接进 CI）
- `tools/check_install_tree_vendor_closure.py`（**新增**：vendored 闭包校验工具）
- `tests/acceptance/v1-install-tree-vendor-closure/acceptance.test.cjs`（**新增**：本片验收）
- `CHANGELOG.md`（**可写**）
- `specs/slices/v1-install-tree-vendor-closure.md`（**可写**）

**只读**（不许改）：

- 只读 `src/engine/` —— 引擎的链接声明是**闭包的定义源**，本片只读它、不改它。
- 只读 `src/modules/**` —— 模块的 `nimrtc_link_*` 调用是**依赖的定义源**，
  本片只读它、不改它。
- 只读 `src/third_party/**` —— vendor wrapper 的守卫与上游安装规则是
  **事实来源**，本片只读它、不改它。
- 只读 `tools/check_install_tree_module_closure.py` —— 模块闭包工具已签。
- 只读 `docs/adr/ADR-041-install-tree-module-closure.md` —— 已签。

## 设计

### 一、工具怎么找到「模块 PRIVATE 链了哪个 vendored 归档」

**helper 调用是权威来源。** 工具读每个
`src/modules/<name>/CMakeLists.txt`（排除 `tests/`），用

```
nimrtc_link_<x>(nimrtc_<module>)
```

的形状取出 helper 名，再用一张 `helper → 归档名` 的表映射到具体归档。

表里**只有**归档名与 wrapper 路径；**wrapper 路径的作用**是判断该 vendor
**到底有没有被填充**（submodule 在不在）。

### 二、「vendor 没填充」不是缺口

每个 wrapper 在 submodule 缺席时会声明一个 **INTERFACE 桩** target，helper
随之变成 no-op —— 那时**根本不存在归档**，也就没什么可装的。所以「vendor
树不在」与「归档建出来了却没装」必须**分得开**：前者**不算缺口**，后者算。

判断「填充与否」**不**在这里手写路径 —— 那是会悄悄烂掉的写法。工具读
wrapper **自己**的守卫：`if(NOT EXISTS "${<root_var>}/<probe>")`，再从
`set(<root_var> "${CMAKE_CURRENT_SOURCE_DIR}/<dir>")` 里解出 root 变量。
wrapper 挪了目录，检查跟着走。

### 三、安装侧要认得三种形状

「装了什么」不能只靠扫 `install(TARGETS ...)` 的名字，因为有三形状：

1. **NimRTC 自己的安装规则** —— `foreach(_vtgt ...)` 循环与 `yuv` 的
   `if(TARGET yuv)` 块，**名字出现**在安装文件里。
2. **OpenH264 的 GLOBAL property** —— 三个上游归档由 wrapper 自己发布
   （`NIMRTC_OPENH264_LINK_ARCHIVES`），安装逻辑读那个 property，所以
   **target 名字根本没出现在** `install()` 调用里。
3. **上游自己的 `install()` 规则** —— SVT-AV1 在自己的树里
   `install(TARGETS SvtAv1Enc ...)`。

所以「已安装集合」= 安装文件提到的所有名字 ∪ OpenH264 property 发布的
归档 ∪ 任何 vendor 树自己安装的归档。

### 四、链接侧同样有形状

`_nimrtc_vendor_names` 是**平铺列表**，但 OpenH264 的三个归档由**链接顺序
清单**带进来（ADR-038 的做法）。所以「已链接集合」= 列表 ∪ OpenH264 property
发布的归档。

### 五、缺哪一半都报红

- **装了但没链** —— archive 躺在 bundle 里当死重量，消费者的链接行没有它
  的符号。**这正是实际发生的那一半。**
- **链了但没装** —— `find_library()` 找不到，**静默跳过**，消费者的链接行
  悄悄少了它。

两种都必须报红，而且消息要**点名**是哪个归档、去看哪个文件。

## 验收标准

### 一、工具

1. `tools/check_install_tree_vendor_closure.py` 存在，对仓库树**跑绿**。
2. 工具**自测**跑绿 —— 对故意缺依赖的合成树**必须**报红：既没装也没链、
   装了没链、链了没装，三种都要红，且消息**点名**归档。
3. 一个 **vendor 树没填充**的 vendor **不**报缺口（不是假警报）。
4. 工具**只读**、确定性、不需要构建、不需要网络。

### 二、源侧

5. `cmake/NimRTCInstall.cmake` **装** `nimrtc_vendor_dav1d` /
   `nimrtc_vendor_libsamplerate` / `yuv`。
6. `cmake/NimRTCConfig.cmake.in` **链** `nimrtc_vendor_dav1d` /
   `nimrtc_vendor_libsamplerate` / `yuv` / `SvtAv1Enc`。

### 三、树侧

7. 暂存的 `<prefix>/lib/` 里**有** `nimrtc_vendor_dav1d.lib` /
   `nimrtc_vendor_libsamplerate.lib` / `yuv.lib`。
8. 暂存的 `NimRTCConfig.cmake` **链**这三个归档。

### 四、边界与回归

9. `src/engine/` **不**被修改。
10. `src/modules/**` **不**被修改。
11. `src/third_party/**` **不**被修改。
12. 模块闭包那片的验收**仍然绿**（本片不回归它）。

### 五、文档与契约

13. `CHANGELOG.md` 有对应条目。
14. 本片规格记录实施中的发现。

## 实施记录（2026-11-28）

本片实现时核实 / 修正了规格里几处「需要在实现时核实，不能猜」的点：

- **`yuv` 的安装**：libyuv 上游**同时**建 `yuv` 与 `yuv_shared`，wrapper 只要
  静态的那个。wrapper 给上游目录加了 `EXCLUDE_FROM_ALL`（它需要），**因此**
  上游的 `install()` 规则被抑制 —— 所以 `yuv` **必须**由 NimRTC 自己装，
  且用 `if(TARGET yuv)` 守卫（上游没建出来时不能装）。
- **`SvtAv1Enc` 只链不装**：上游 SVT-AV1 **自带**
  `install(TARGETS SvtAv1Enc ...)`，所以归档会自己落到 `<prefix>/lib/`；
  NimRTC **不需要**（也不应该）再装一遍 —— 只需要**链**。所以它在安装侧的
  检查靠「vendor 树自己装的」这一路通过。
- **helper 调用才是权威来源**：模块的 vendored 依赖**不**走
  `target_link_libraries`，走的是 `nimrtc_link_*` 函数。只扫
  `target_link_libraries` 的工具**看不到**它们 —— 这就是模块闭包工具漏掉
  这一半的**机制性**原因。
- **「vendor 没填充」的判据**：读 wrapper **自己**的
  `if(NOT EXISTS ...)` 守卫 + `set(<var> "${CMAKE_CURRENT_SOURCE_DIR}/<dir>")`，
  **不**在手写表里复制路径 —— wrapper 挪目录时检查跟着走。
- **写集边界的教训**：本片的验收文件与工具**必须**进自己的写集清单，
  否则 `v1-install-tree-module-closure` 的越界检查会把本片的未提交文件
  **当成它的越界**（未提交的工作树文件会被**每一个**切片验收归因）。

## 归属

**`version/v3`**。

**前置**：`v1-install-tree-module-closure`（ADR-041）已合入 —— 它把模块闭包
对齐了，并**已经预言**了本片要补的这一半（它的 CHANGELOG 条目里那句话）。

**后续**：本片合入后，「装出来的 bundle 一定链得上」这句话才**真的**对
**vendored** 归档也成立。

**并行**：与 `v1-install-tree-video-deps`（ADR-038）**写集不重叠**（它碰
`nvcodec` / openh264 / `d3d11` / `dxgi`，本片碰 dav1d / libsamplerate / yuv /
SvtAv1Enc）。
