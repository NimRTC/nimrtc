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

### 四个归档为什么「装不上」

它们各自的原因**不一样**，所以安装规则**不能**写成一行：

| 归档 | 原因 | 安装做法 |
|---|---|---|
| `nimrtc_vendor_dav1d` | wrapper **直接编译上游源码**（上游是 Meson 构建，没有 CMake `install()` 规则） | NimRTC 自己的安装规则装 |
| `nimrtc_vendor_libsamplerate` | 同上（wrapper 直接编译上游源码） | NimRTC 自己的安装规则装 |
| `nimrtc_vendor_libvpx` | 同上（上游是手写的 `configure` 脚本，不是 CMake） | NimRTC 自己的安装规则装 |
| `yuv` | **上游 libyuv 自己的 archive 名**（wrapper 的 NimRTC target 是 INTERFACE，链的是上游的 `yuv`）；wrapper 需要给上游目录加 `EXCLUDE_FROM_ALL`，所以上游的安装规则**被抑制了** | NimRTC 自己的安装规则装（`if(TARGET yuv)`） |
| `SvtAv1Enc` | **上游 SVT-AV1 自己的 archive 名**，且上游**自带** `install(TARGETS SvtAv1Enc ...)` | 上游自己装 —— NimRTC 只**链** |

> **`nimrtc_vendor_libvpx` 是 2026-12-07 补上的第四个**，形状与 GmSSL
> （`nimrtc_vendor_gmssl`）**完全一样**：wrapper 直接编译上游源码，上游
> 因此没有自己的 `install()` 规则，所以安装清单必须自己点名它。
> `vp9` 模块通过 `nimrtc_link_libvpx` **PRIVATE** 链它，于是
> `NIMRTC_VENDORED_LIBVPX=ON` 时装出来的 `nimrtc_vp9.lib` 带着 `vpx_*`
> 引用而背后空无一物 → LNK2019。
> **该选项默认 OFF**，这就是默认构建一直没能发现这个缺口的原因。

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
  `nimrtc_vendor_libsamplerate` / `nimrtc_vendor_libvpx` / `yuv`）
- `cmake/NimRTCConfig.cmake.in`（**可写**：链 `nimrtc_vendor_dav1d` /
  `nimrtc_vendor_libsamplerate` / `nimrtc_vendor_libvpx` / `yuv` / `SvtAv1Enc`）
- `.github/workflows/ci.yml`（**可写**：把本片的校验工具接进 CI）
- `tools/check_install_tree_vendor_closure.py`（**新增**：vendored 闭包校验工具）
- `tools/check_install_tree_apple_frameworks.py`（**新增**：Apple 系统框架闭包校验工具 —— 静态归档保留目标码但**不保留**链接属性，所以 vendored 归档引用的系统框架名会从安装后的链接行里消失，与 Windows SDK import library 同形）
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

**helper 调用是权威来源** —— 但**不是唯一**的来源（2026-12-07 修正）。

工具读每个 `src/modules/<name>/CMakeLists.txt`（排除 `tests/`），用

```
nimrtc_link_<x>(nimrtc_<module>)
```

的形状取出 helper 名，再用一张 `helper → 归档名` 的表映射到具体归档。
表里**只有**归档名与 wrapper 路径；**wrapper 路径的作用**是判断该 vendor
**到底有没有被填充**（submodule 在不在）。

> **修正（2026-12-07）**：把「helper 调用是权威来源」当成**唯一**来源，
> 工具就看不见另外两条路，于是 `nimrtc_vendor_libvpx` 从两份清单里
> 漏掉了整整一个归档期，而工具**报绿**。实测的两条盲路：
>
> 1. **直接链**：模块可以直接
>    `target_link_libraries(nimrtc_ice PRIVATE nimrtc_vendor_libjuice)`
>    —— 不经 helper。工具只扫 helper 调用，于是这类依赖**完全不进闭包**：
>    一棵带这种直接链、又没有把归档列进清单的合成树，会报
>    *"vendored archives pulled in by modules: 0"* 并**退出 0**。
>    绿，而下游宿主会撞上 LNK2019。
> 2. **表外的 helper**：helper 名不在表里时，工具**静默丢弃**它。代码注释
>    写着「会被报出来」，但代码只做了 `used.setdefault(target, set())`
>    —— 一个**空集**，它既不参与扁平的闭包，也不打印任何一行。
>    `nimrtc_link_libvpx` 正是这样一个表外 helper。
>
> 所以工具现在**两条路都扫**：helper 调用**和**模块里的直接
> `target_link_libraries(<vendor>)`；表外 helper 则**从它自己的定义**
> 反解出归档（读 wrapper 的 `add_library` 形状）。
>
> 反解要分清三种结果，**不能**混为一谈：
>
> - **解出来了** —— 归档进了闭包，**被检查了**。表里缺这个 helper 是一条
>   **表缺口**（可见，但不是失败）。
> - **只链了 vendor SDK**（NVENC / AMF / oneVPL / VA-API / DirectX MF）
>   —— 宿主**本来就有**那些，所以**没有归档**要装或要链。已解决，不是缺口。
> - **解不出来** —— 这个 helper 的归档**根本不在本检查的射程内**，
>   这**是**失败。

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
5. 工具**看得见直接链**：模块用
   `target_link_libraries(<module> PRIVATE <vendor>)` 直接链一个 vendored
   归档（不经 `nimrtc_link_*` helper）时，那个归档**必须**进闭包。
6. 工具**看得见表外的 helper**：helper 名不在表里时，工具从它自己的定义
   反解出归档，那个归档**必须**进闭包；解不出来**必须**报红。
7. 工具**认得只链 vendor SDK 的 helper**（NVENC / AMF / oneVPL / VA-API /
   DirectX MF）：那种 helper **不**报缺口（宿主本来就有那些 SDK）。

### 二、源侧

8. `cmake/NimRTCInstall.cmake` **装** `nimrtc_vendor_dav1d` /
   `nimrtc_vendor_libsamplerate` / `nimrtc_vendor_libvpx` / `yuv`。
9. `cmake/NimRTCConfig.cmake.in` **链** `nimrtc_vendor_dav1d` /
   `nimrtc_vendor_libsamplerate` / `nimrtc_vendor_libvpx` / `yuv` /
   `SvtAv1Enc`。

### 三、树侧

10. 暂存的 `<prefix>/lib/` 里**有** `nimrtc_vendor_dav1d.lib` /
    `nimrtc_vendor_libsamplerate.lib` / `yuv.lib`。
11. 暂存的 `NimRTCConfig.cmake` **链**这三个归档。

> **树侧判据是「配置」的属性，不是「代码」的属性**（2026-12-08 实测）。
>
> 这三个归档各自被一个**默认 OFF** 的开关门着：
>
> | 归档 | 开关 | 默认 |
> |---|---|---|
> | `nimrtc_vendor_dav1d` | `NIMRTC_PLUGINS_DAV1D` | **OFF** |
> | `nimrtc_vendor_libsamplerate` | `NIMRTC_VENDORED_LIBSAMPLERATE` | **OFF** |
> | `yuv` | `NIMRTC_VENDORED_LIBYUV` | **OFF** |
>
> 开关关着的时候 wrapper 声明的是**空的 INTERFACE 桩** —— 归档**根本没被
> 构建**，于是当然不会被安装，于是判据 10 **必然失败**。实测：把三个开关
> 都关掉重建再暂存，树里 `nimrtc_vendor_dav1d.lib` /
> `nimrtc_vendor_libsamplerate.lib` / `yuv.lib` **三个都不在**，
> 判据 5 报
> `nimrtc_vendor_dav1d.lib 必须在暂存安装树的 lib/ 里`。
>
> 所以这条判据**只在「构建了这些归档的配置」下有意义**。CI 的三个平台
> leg 都带 `-DNIMRTC_PLUGINS_OPENH264=ON -DNIMRTC_PLUGINS_DAV1D=ON`，
> 但**这三片安装树验收根本没有在 CI 里跑**（CI 只接了本片的**工具**
> `--self-test` 与报告两步，验收文件本身只在本地的
> `v1-install-tree-module-closure` 执行腿里被间接触发）。
> 于是这条判据的实际状态是：**谁恰好把开关打开，谁就绿** ——
> 它测的是配置，不是代码。
>
> **更要紧的是：现在**没有任何一层**能抓住「暂存树里少了归档」。**
> 三件事同时成立：
>
> 1. **vendored 闭包是承重的** —— 实测：消费者一旦拉起 av1 的那个成员，
>    `nimrtc_av1.lib(dav1d_decoder.obj)` 就需要 `dav1d_open` /
>    `dav1d_default_settings` / `dav1d_data_create` / `dav1d_data_unref` /
>    `dav1d_picture_unref`；把 `nimrtc_vendor_dav1d.lib` 从暂存树里删掉，
>    链接立刻报 **LNK2019**。所以缺归档**一定会**在某个消费者身上炸。
> 2. **但 CI 的下游证明拉不起那个成员** —— CI 的消费者 `main()` 只调用
>    引擎的 API，ld 于是**不拉** av1 的任何成员，缺失的归档就**看不见**。
>    实测：同一个消费者在 `nimrtc_vendor_dav1d.lib` 被删掉的情况下
>    **链接照样成功**（`find_library()` 找不到就静默跳过，链上少一个
>    归档，而没人引用它的符号）。
> 3. **也没有工具看暂存树** —— `check_install_tree_module_closure.py` /
>    `check_install_tree_vendor_closure.py` /
>    `check_install_tree_link_order.py` **三个都只读源码**；只有
>    `check_install_tree_video_deps.py` 接 `--root` 能查暂存树。
>    而「归档在暂存树的 `lib/` 里」这条断言只写在**判据 5** 里 ——
>    一个**不在 CI 跑**、且**在默认配置下必然失败**的用例。
>
> 于是三层的结论是：**这条判据是唯一知道「暂存树少了归档」的那一层，
> 而它恰好是唯一没有门禁的那一层。**

### 四、边界与回归

12. `src/engine/` **不**被修改。
13. `src/modules/**` **不**被修改。
14. `src/third_party/**` **不**被修改。
15. 模块闭包那片的验收**仍然绿**（本片不回归它）。

### 五、文档与契约

16. `CHANGELOG.md` 有对应条目。
17. 本片规格记录实施中的发现。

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

## 实施记录（2026-12-07）

本片签下之后又跑了一轮，同一形状的缺口**又漏了一个**，而这轮把**工具本身**
的两个盲路也堵上了 —— 因为「漏一个」和「工具看不见」是同一件事的两面。

- **`nimrtc_vendor_libvpx` 是第四个漏掉的归档**，形状与 GmSSL
  （`nimrtc_vendor_gmssl`）**完全一样**：wrapper 直接编译上游源码，上游是
  手写的 `configure` 脚本而不是 CMake，所以**没有**自己的 `install()` 规则
  —— 安装清单必须自己点名它，而它当时在两份清单里都**不在**。
  `vp9` 模块通过 `nimrtc_link_libvpx` **PRIVATE** 链它，于是
  `NIMRTC_VENDORED_LIBVPX=ON` 时装出来的 `nimrtc_vp9.lib` 带着 `vpx_*`
  引用而背后空无一物 → LNK2019。**该选项默认 OFF**，这正是默认构建
  一直没能发现它的原因。
- **工具的两个盲路**（设计 §一 的两条）：
  - **只扫 helper 调用** → 模块的**直接** `target_link_libraries(<vendor>)`
    完全不进闭包。一棵带这种直接链、又没有把归档列进清单的合成树会报
    *"vendored archives pulled in by modules: 0"* 并**退出 0** —— 绿，
    而下游宿主会撞上 LNK2019。
  - **表外 helper 被静默丢弃** → 代码注释写着「会被报出来」，但代码只做了
    `used.setdefault(target, set())`，一个**空集**：既不参与扁平的闭包，也
    不打印任何一行。`nimrtc_link_libvpx` 正是这样一个表外 helper。
- **修法**：工具**两条路都扫**（helper 调用 + 直接链），表外 helper 从它
  自己的定义**反解**归档；反解分三种结果 —— **解出来了**（归档被检查，
  表缺口可见但不是失败）、**只链了 vendor SDK**（NVENC / AMF / oneVPL /
  VA-API / DirectX MF，宿主本来就有，不是缺口）、**解不出来**（**是**失败）。
  闭包从 **9** 个归档涨到 **14** 个，自测从 **5** 条涨到 **9** 条。
- **验证**：工具在真实树上绿；把 libvpx 那一条拿掉就**红**；合成直接链的
  树也**红**。安装守卫（`if(TARGET ...)` + `STATIC_LIBRARY` 检查）让新条目
  在选项关闭时是 no-op，所以默认 bundle 不变。

## 实施记录（2026-12-08）

- **树侧判据（10/11）测的是配置，不是代码。** 见上面 §三 的方框：三个
  归档各自被一个**默认 OFF** 的开关门着，关着的时候 wrapper 声明的是空
  INTERFACE 桩，归档根本没被构建，于是也不会被安装，于是判据**必然**
  失败。实测把三个开关都关掉重建暂存，三个 `.lib` 全都不在树里，判据
  报 `nimrtc_vendor_dav1d.lib 必须在暂存安装树的 lib/ 里`。
  CI 的平台 leg 带 `-DNIMRTC_PLUGINS_DAV1D=ON`，但**这三片安装树验收
  根本没在 CI 里跑**（CI 只接了工具本身），所以这条判据的实际状态是
  「谁恰好把开关打开谁就绿」。
  **这不是一条可以现在就修掉的缺陷** —— 修它要么把三个归档改成无条件
  构建（改默认构建的体积与依赖面，**越界**），要么把判据改成
  「**开关开着时**才断言归档在树里」（承认它测的是配置）。
  两条都要改**验收文件的语义**，属于产品决定，**留给 owner 拍**。
- **`nimrtc_vendor_libvpx` 的 wrapper 有三个桩形状，不是两个**：开关关
  (`if(NOT NIMRTC_VENDORED_LIBVPX)`)、submodule 缺席
  (`if(NOT EXISTS ...)`)、**没有 perl**（`find_program(... perl)`）——
  上游的 `rtcd.pl` 生成器需要 perl，缺了就退化成空桩。工具的
  「填充与否」判定读的是 `if(NOT EXISTS ...)` 守卫，所以第三种（缺 perl）
  它**看不见**：它会认为 libvpx **被构建了**，于是要求归档在安装清单里
  —— 而实际构建里它是空桩，归档**不存在**，也就没有缺口要报。
  这个方向是**保守的**（宁可多查，不可漏查），所以目前**不是缺陷**，
  但「libvpx 在清单里」这条断言在**缺 perl 的机器**上是在断言一个
  **永远不会出现在树里**的归档 —— 那条断言要等 perl 才有意义。

## 实施记录（2026-12-08 · 第二轮）

- **vendored 闭包是承重的，CI 的下游证明却拉不起它。** 实测两步：
  - 一个引用了 av1 编解码器（`video_codec_name = "av1"`）的消费者，
    链接**成功**；把 `nimrtc_vendor_dav1d.lib` 从暂存树删掉后，同一个
    消费者报 **LNK2019**（`dav1d_open` / `dav1d_default_settings` /
    `dav1d_data_create` / `dav1d_data_unref` / `dav1d_picture_unref`，
    全部出自 `nimrtc_av1.lib(dav1d_decoder.obj)`）。
  - 但 CI 的下游证明**拉不起**那个成员：它的 `main()` 只调用引擎的 API，
    ld 于是不拉 av1 的任何成员 —— 实测**删掉归档后链接照样成功**。
    `find_library()` 找不到就静默跳过，于是链上少一个归档，而没人引用
    它的符号，**没有任何东西报红**。
  所以 CI 的下游证明**证明不了** vendored 闭包：它证明的是**模块**闭包
  （模块归档在链上、且被拉起），vendored 那层它看不见。
- **也没有工具看暂存树。** 四个安装树工具里，只有
  `check_install_tree_video_deps.py` 接 `--root` 能查暂存树；模块闭包 /
  vendored 闭包 / 链顺序三个都**只读源码**。
  于是「暂存树里少了 vendored 归档」这一形状：
  - 工具**看不见**（三个都只读源码）；
  - 验收**看得见但不在 CI 跑**（判据 5，且默认配置下必然失败）；
  - CI 的下游证明**看不见**（拉不起那个成员）。
  **三层同时失守。**
- **可能的修法**（都要动产品语义，**留给 owner 拍**）：
  ① 让 vendored 闭包工具接 `--root`（像 video-deps 那样），在暂存树上
     直接断言归档在 `lib/` 里 —— 这是**最小**的一层，且与既有工具的
     形状一致；② 把 CI 的下游证明改成**引用 av1 编解码器**，让那个成员
     被拉起 —— 这会让缺归档立刻变成 LNK2019；③ 承认判据 5 是「配置」的
     属性（见上一条实施记录），在开关关着时**不**断言归档在树里。

## 实施记录（2026-12-08 · 第三轮：三个修法的**实测**结论）

上一轮把「可能的修法」列成三条，说「留给 owner 拍」。这一轮把三条都
**实测**了 —— 不是推理，是真的改了暂存树、真的重新链接。结论：

**修法 B（让 CI 的下游证明拉起那个成员）—— 实测可行，且只要一行。**

同一个消费者，三种写法，都在「`nimrtc_vendor_dav1d.lib` 被删掉」的暂存树
上链接：

| 消费者的 `main()` | 结果 |
|---|---|
| 只 `printf(NIMRTC_API_VERSION_STRING)`（**CI 现在的写法**） | **链接成功** —— 漏掉了 |
| `NimRTCEngine engine(cfg);`（默认配置） | **LNK2019**（`dav1d_*`） |
| `NimRTCEngine engine(cfg);` + `cfg.video_codec_name = "av1"` | **LNK2019**（`dav1d_*`） |

**关键**：只要**构造一个引擎**就够了，**不需要**选 av1 编解码器。
`NIMRTC_API_VERSION_STRING` 是**编译期**宏，所以 CI 现在那个消费者
**根本没有引用引擎的任何一个符号**，ld 于是从引擎归档里**什么都不拉** ——
这就是它看不见缺归档的原因。

而且构造引擎的消费者**运行也是干净的**：对暂存好的 bundle 链接、
运行，exit 0，打印 `nimrtc 1.4.0`，stderr 空 —— 所以把它加进 CI 的
下游证明**不会**因为「引擎需要 ICE agent / 事件循环」而失败。

CI 三个平台 leg（windows / linux-gcc / macos-clang）各带**一份逐字节相同**
的消费者（`ci.yml` 的 474 / 1908 / 2798 行），改一处要**改三处**。
（本机只能实测 Windows 那条；linux / macOS 两条**未实测**。）

**修法 A（给 vendored 闭包工具接 `--root`）** —— 与既有工具同形：
`check_install_tree_video_deps.py` 已经这么做了（它有 `--root`，
另外三个闭包工具都只读源码）。这是**最小**的一层，且不改变 CI 证明的
语义 —— 但它查的是「归档**在不在**」，查不出「归档**在但链错了**」。

**修法 C（把判据 5 改成「开关开着时才断言」）** —— 承认判据测的是配置。
代价：判据变弱 —— 开关关着时，它**不再**证明任何东西。

**三者不互斥**：A 管「装没装」，B 管「链不链得上」，C 只是把 A/B 的
前提说清楚。若三者都做，「暂存树少一个 vendored 归档」这件事就有
**两层**独立的网。

**注意 B 的一个副作用**：B 一旦生效，CI 的下游证明就**依赖 dav1d 被构建**
（因为 DAV1D=ON 时引擎会拉起 av1 的成员）。而 dav1d 是
`NIMRTC_PLUGINS_DAV1D=ON` 才有的 —— CI 的三个 leg 都带这个开关，所以
现状可行；但这意味着**下游证明从此依赖那个开关**，若哪天某个 leg 不带
DAV1D，它就会**红**在一个与「下游证明」无关的地方。这是 B 的真实代价，
必须写下来，不能装作没有。

## 实施记录（2026-12-08 · 第四轮：三个修法**落地**）

owner 授权执行 **B + A + C**。这一轮把三个都做掉，并补上「工具自己
也要能抓住它」的那一层。

### 修法 B：CI 的下游证明拉起引擎成员（三个平台 leg）

三个 leg 的消费者都改成**构造一个引擎**：

```cpp
#include <nimrtc/engine/engine.hpp>
#include <cstdio>
int main() {
    nimrtc::engine::EngineConfig cfg;
    nimrtc::engine::NimRTCEngine engine(cfg);
    std::printf("nimrtc %s\n", NIMRTC_API_VERSION_STRING);
    return 0;
}
```

**实测**（Windows leg，暂存好的 bundle）：

- `nimrtc_vendor_dav1d.lib` 在树里 → 编译、链接、运行全过，exit 0，
  打印 `nimrtc 1.4.0`，stderr 空；
- `nimrtc_vendor_dav1d.lib` 被挪走 → **链接失败**，**8 个 LNK2019**
  （`dav1d_*`，全部出自 `nimrtc_av1.lib(dav1d_decoder.obj)`）。

**代价已经付了**：下游证明从此**依赖 dav1d 被构建**。三个 leg 都带
`-DNIMRTC_PLUGINS_DAV1D=ON`，所以现状可行；这条代价写在上一节的方框里，
没有装作没有。

### 修法 A：vendored 闭包工具接 `--root`，看暂存树

工具现在有三种模式：

| 模式 | 做什么 |
|---|---|
| 默认 | 源侧检查 + 自动发现 `build/_install/*` 的树侧检查 |
| `--root <prefix>` | 只跑这几个前缀的树侧检查（可重复） |
| `--build-dir <dir>` | 指定产出这个 bundle 的构建树（默认 `<repo>/build`） |

**树侧的问法**：「暂存树里少了**被构建过的**归档吗？」

它读的是**bundle 自己的符号关系**，不是一张选项表：

- 暂存的**模块**归档带 LTO bitcode，所以它**提到**的符号名（`dav1d_open`、
  `I420Scale`、`Pa_GetVersion` …）从归档的符号索引与 bitcode 字符串表里
  读出来；
- 暂存的**vendored** 归档是普通 C，所以它**导出**的符号从 COFF 符号表里
  读出来（`SectionNumber > 0` 的那些）；
- 两者相交，且该符号**只被这一个 vendored 归档导出**（`_volmd` 那种
  所有归档共有的 CRT 符号因此被排除），就是一条**真实的依赖关系**。

**没有选项表怎么做到配置感知**：一个**没被构建**的 vendor 既不贡献归档，
也**不留下引用**（模块编的是「unavailable」桩）。所以：

- DAV1D=ON 的树 → `nimrtc_av1.lib` 提到 `dav1d_*` → dav1d 归档**必须**在
  `<prefix>/lib/` 里；
- DAV1D=OFF 的树 → `nimrtc_av1.lib` **不提** `dav1d_*` → **没什么可断言**，
  检查保持沉默。

**这测的是「代码」，不是「配置」** —— 这正是判据 5 做不到的事。

**实测**（真实暂存树）：

| 场景 | 结果 |
|---|---|
| 树完整 | exit 0 |
| 挪走 `nimrtc_vendor_dav1d.lib` | exit 1，报 `nimrtc_vendor_dav1d is missing from the bundle, but nimrtc_av1 references nimrtc_vendor_dav1d (dav1d_close, dav1d_data_create, dav1d_data_unref)` |
| 挪走 `yuv.lib` | exit 1，报 `yuv is missing from the bundle, but nimrtc_video_frame references yuv (ARGBToI420, I420Scale, I420ToARGB)` |
| 指向一个空构建目录（模拟「什么都没构建」） | exit 0 —— **不断言** dav1d 必须在 |

**可移植性**：归档读取器用 `struct` 解析 `ar` 容器（MSVC `.lib` 与 GNU
`.a` 共用）与 COFF 符号表，**不需要任何工具链** —— 没有 `dumpbin`、没有
`nm`、没有 `ar`。这一条是必须的：检查要在 CI 的**每个**平台 leg 上跑。

### 修法 C：判据 5 改成**配置感知**

判据 5 现在的形状是**条件式**的：

- 归档**在构建树里**（被构建了）→ **必须**在暂存树的 `lib/` 里；少了它，
  下游宿主链接它的消费者会撞上 LNK2019；
- 归档**根本没被构建** → **不断言**它在树里。

「被构建了没有」是从**构建树**读出来的，不是从开关名读出来的 —— 读开关名
要维护一张选项表，那正是会悄悄烂掉的东西。

**并且新增判据 5b**：工具以 `--root` 看暂存树，**必须绿**；而且它**必须
能抓住「树里少一个归档」** —— 判据 5b 亲自把 `nimrtc_vendor_dav1d.lib`
挪走，断言工具**报红且点名**那个归档，然后把它挪回去。

> 判据 5b 是这一轮最重要的一条：一个只会说「绿」的检查证明不了任何事。
> 5b **证明它能红**。

### 工具的自测：从 9 条涨到 15 条

新增 6 条**树侧**用例，且**全部经过变异验证**（把工具的逻辑改坏，自测
必须变红）：

| 变异 | 必须被哪条抓住 |
|---|---|
| `check_tree()` 永远返回绿 | 11（缺归档必须红） |
| 「没被构建」当成缺陷 | 12（配置感知那半必须绿） |
| 去掉符号归属过滤 | 13 / 14（共有符号不算依赖） |
| COFF 读取器返回空 | 10 / 11（完整的树必须绿、缺归档必须红） |

**4 个变异，4 个都被抓住。** 第一版的第 13 条**没能**抓住归属过滤的
变异（它用的符号不共有，归属过滤对它没影响）—— 所以第 13 条被改成用
**两个 vendor 共有的**符号，重写后变异才被抓住。这条记在这里，因为
「自测绿了」本身不说明自测有效。

### 归一化：一个模块键名曾把整棵树错判成「无依赖」

`module_helper_calls()` 返回的键带 `nimrtc_` 前缀（`nimrtc_av1`），
而 `module_direct_vendor_links()` 返回的是裸模块名（`ice`）。两者合到
一张表时，键**对不上**，于是 `_archive_path(libdir, "nimrtc_" + module)`
去找 `nimrtc_nimrtc_av1` —— **找不到**。整个模块归档于是被跳过，
一个真实的依赖被报成「没被引用」。

**症状**：真实树上 `nimrtc_av1` 与 dav1d 的关系**从来没被检查过**，
而工具报绿。修法是把所有键**归一化**成 `nimrtc_<module>`。

**教训**：两个来源拼一张表时，**键的形状必须先归一化**，否则「查不到」
会被读成「不存在」—— 而「不存在」在报告里是绿色。

### 写集边界：本轮**没有**被这批改动触发，但仓库里另有一处红灯

本片验收的写集边界判据在本轮**报红**，但**列出的 10 个文件一个都不是
本轮的改动** —— 它们是**别的片**（RTP 的 stream-id 工作、benchmark 的
拥塞守卫）留在工作区里的未提交文件。

同一个红灯在 `v1-install-tree-module-closure` 的验收里**一模一样**地出现
（同样的 10 个文件）。所以这不是本片引入的。

**根因**（实测，不是推测）：归属索引的切片集合是
`sliceIdsWithSpecs(root)` —— 它只收**有验收套件**的切片
（**54** 片）。而工作区里那些文件属于**没有验收套件**的切片
（`v0-src-modules` / `v0-tools` / `v0-tests` 等 **87** 片规格里有、
**33** 片没套件）。那些片的路径在归属索引里**不存在** → 文件落进
「无人认领」→ 照旧计入**每一个**片 → 每个片都因它判红。

实测对照：

| 文件 | 用「有套件的 54 片」建索引 | 用「有规格的 87 片」建索引 |
|---|---|---|
| `src/modules/rtp/src/builder.cpp` | 认领者 `[]` | 认领者 `["v0-src-modules"]` |
| `tools/README.md` | 认领者 `[]` | 认领者 `["v0-tools"]` |
| `tests/bench/bench_saturation.cpp` | 认领者 `[]` | 认领者 `["v0-15-0-web-transport-product-route", "v0-tests"]` |

**归属判据的注释写明了这个取舍是刻意的**（「规格里有、但没有套件的切片
不参与归属」），理由是「只有套件才需要判越界」。但这个取舍在**多 agent
共享工作区**下是**错的**：没有套件的切片**照样会改文件**，而那些改动
照样落进每个片的改动清单。

**但这不是本片能修的**：归属判据是 `v1-writeset-session-isolation` 片的
产物（ADR-085），它的规格把 `tests/acceptance/v5-writeset-acceptance/`
标成**只读**（本片只读 `tools/`、不改任何既有套件的 allow 清单 ——
那是 ADR-085 §4.1 的禁令）。改归属索引的切片集合属于**那片**的写集。

**记录下来，交给 owner**：这是一个**真缺陷**，但它属于**另一片**，
而且修法有**两个方向**（把归属索引扩到「有规格的全部 87 片」，或者把
没有套件的切片也配上套件），选哪个是**产品决定**。


## 实施记录（2026-12-08 · 第五轮：macOS leg 暴露的**又一层**）

前四轮把「暂存树少一个 vendored 归档」这件事接住了三层。owner 授权执行
B + A + C 之后，三个修法都落地了，Windows 与 Linux 的 leg 都绿了。

**然后 macOS 的 leg 红了** —— 而它红的方式**又是同一形状**。

### 症状

PR #217 的 `macos-clang / arm64` leg 在「Install + downstream proof」这一步
链接失败：

```
ld: warning: ignoring duplicate libraries: '.../libnimrtc_engine.a'
Undefined symbols for architecture arm64:
  "_AudioComponentFindNext", referenced from:
     _OpenAndSetupOneAudioUnit in libnimrtc_vendor_portaudio.a[15](pa_mac_core.c.o)
  "_AudioUnitRender", referenced from:
     _AudioIOProc in libnimrtc_vendor_portaudio.a[15](pa_mac_core.c.o)
  "_SecCertificateCopyData", referenced from:
     _LoadSystemCaCertsMac in libwolfssl.a[37](ssl.c.o)
  "_SecTrustEvaluateWithError", referenced from:
     _DoAppleNativeCertValidation in libwolfssl.a[34](internal.c.o)
  ... （共 31 个）
ld: symbol(s) not found for architecture arm64
```

**按来源归档分**（从日志里逐条抓出来的）：

| 归档 | 未定义符号数 | 符号前缀 |
|---|---|---|
| `libnimrtc_vendor_portaudio.a` | 24 | `Audio*`（CoreAudio / AudioToolbox / AudioUnit） |
| `libwolfssl.a` | 7 | `Sec*`（Security） |

### 根因：闭包之上**还有一层**

静态归档保留**目标代码**，但**不保留链接属性** —— 这一条本片前面几轮
一直在用它（PRIVATE 链的东西在安装后消失）。同一形状在 Apple 上还多
一层：**框架**。

安装后的 config 的 `elseif(APPLE)` 分支**只点名了闭包模块需要的框架**
（Metal / QuartzCore / AVFoundation / CoreMedia / CoreVideo /
CoreGraphics / CoreFoundation / Foundation / AppKit /
ApplicationServices / ScreenCaptureKit / VideoToolbox），
**没有**点名 **vendored 归档**需要的那些：

| vendored 归档 | Apple 上需要的框架 | 出处 |
|---|---|---|
| `nimrtc_vendor_portaudio` | CoreAudio, AudioToolbox, AudioUnit, CoreFoundation, CoreServices | `src/third_party/portaudio/CMakeLists.txt` 的 `elseif(APPLE)` 分支 |
| `wolfssl` | Security, CoreFoundation | 上游自己的 CMake：`find_library(SECURITY_FRAMEWORK Security)` + `target_link_libraries(wolfssl PUBLIC ${CORE_FOUNDATION_FRAMEWORK} ${SECURITY_FRAMEWORK})` |
| `msquic_platform` | Security, CoreFoundation | 上游 `src/platform/CMakeLists.txt` 的 `CX_PLATFORM STREQUAL "darwin"` 分支 |
| `nimrtc_vendor_gmssl` | Security | `src/third_party/gmssl/CMakeLists.txt` 的 `elseif(APPLE)` 分支 |

所以**修法 B（下游证明构造一个引擎）把这一层也照出来了**：下游证明
一旦真的链上 vendored 归档的符号，缺框架就从「静默」变成「LNK2019 /
Undefined symbols」。

> **这是 B 的副作用，也是 B 的价值**：B 之前，下游证明只引用编译期宏，
> 什么都不拉，所以**缺框架也看不见**。B 让缺框架第一次可见。

### 修法：config 的 Apple 分支补上 vendored 归档的框架

```cmake
  list(APPEND _nimrtc_found_libs "-framework CoreAudio")
  list(APPEND _nimrtc_found_libs "-framework AudioToolbox")
  list(APPEND _nimrtc_found_libs "-framework AudioUnit")
  list(APPEND _nimrtc_found_libs "-framework CoreServices")
  list(APPEND _nimrtc_found_libs "-framework Security")
```

（`CoreFoundation` 已经在模块那一份里了。）

**为什么不是把上游的框架列表照抄一遍**：那是一张会悄悄烂掉的表。
所以**另起一条工具**从树上把它算出来 ——
`tools/check_install_tree_apple_frameworks.py`。

### 新工具：`check_install_tree_apple_frameworks.py`

它问的问题很具体：**已发布的 vendored 归档在 Apple 上需要的框架，
安装后的 config 是不是都点名了？**

- **框架从树上读**：`-framework <Name>` 字面量与
  `find_library(<var>_FRAMEWORK <Name>)` 调用，都在某个 vendor wrapper
  的 **Apple 分支**里。分支是按**缩进**取的（CMake 的块结构就是这么读的）。
- **归档 → wrapper 是按 target 名匹配**的（`add_library` / `ALIAS` /
  `install(TARGETS …)` / `target_link_libraries` / `set_target_properties`），
  **不是**按目录名 —— 归档名与 wrapper 目录名无关
  （`nimrtc_vendor_portaudio` 在 `portaudio/`，`yuv` 在 `libyuv/`）。
- **已发布的归档**从 config 的 `_nimrtc_vendor_names` 读出来 —— 跟 bundle
  走，而不是维护一份拷贝。

**条件感知**（这一层不做，工具就会误报）：

```cmake
if (ENABLE_SM4_CL)          # 默认 OFF
    target_link_libraries(gmssl "-framework OpenCL")
endif()
```

无条件点名 `OpenCL` 会**弄坏**没有它的宿主；不点名又会留下一个**潜在**
的洞（哪天有人把开关打开）。所以工具分两种：

- 开关**默认 ON** → 那个框架**现在就需要** → config 必须点名 → 缺了是
  **FAIL**；
- 开关**默认 OFF** → 现在**不需要** → 缺了是 **NOTE**，不是失败。

开关的默认值从 vendor 树自己的 `option()` / `add_option()` 声明里读，
所以 vendor 翻了默认值，检查跟着走。

**submodule 的处理**：几个 vendor 树是 git submodule。**没 checkout 出来
时**，上游自己的 CMakeLists 不在盘上，它的框架引用就**发现不了**。那
**不是缺口** —— 那是「vendor 树没填充」，所以报 NOTE，工具保持绿。

> 这条在实现时被真实撞到过：git worktree **不** checkout submodule
> 内容，所以第一版工具在 worktree 里把 wolfssl 读成「0 个框架」，
> 在主树里（submodule 已填充）才读出 `Security` + `CoreFoundation`。

### 自测与变异验证

新工具的自测有 **5 条**，全部经过**变异验证**（把工具的逻辑改坏，自测
必须变红）：

| 变异 | 结果 |
|---|---|
| 归档扫描被禁用（永远返回空） | **抓住** |
| 开关条件被忽略 | **抓住** |
| 开关永远当成 OFF | **抓住** |
| config 的 Apple 分支不读 | **抓住** |
| `-framework` 字面量不认 | **抓住** |
| 「缺框架」的比较被取反 | **抓住** |

**6 个变异，6 个都被抓住。**

**反向验证**（最重要的一条）：把 config 里的
`list(APPEND _nimrtc_found_libs "-framework Security")` 那一行删掉，
工具**报红**并点名 `Security` —— 也就是**当年那个真实的洞**。

这条反向验证同时进了**验收**（判据 6c）：验收亲自把那行删掉、断言工具
报红、再把它写回去。

### 新增验收判据

| 判据 | 内容 |
|---|---|
| 6 | 安装后的 config 的 Apple 分支点名了每个 vendored 归档需要的框架（工具跑绿 + 报出它检查了什么） |
| 6b | 工具的自测跑绿 |
| 6c | **反向**：config 少一个框架 → 工具必须报红并点名它 |

### 写集

新工具与新判据都落在本片既有的写集里
（`tools/check_install_tree_apple_frameworks.py` 已加入 allow 清单与
required 产物清单）。
