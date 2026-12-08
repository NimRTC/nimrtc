# Slice: v1-4x-parallel-enablement

## Spec

**Track R 的 R1–R7 是按「依赖链」串行跑完的，但计划从未禁止并行 ——
真正的瓶颈是 `src/engine/include/nimrtc/engine/engine.hpp`：
R1–R6 **六片全部**把它写进自己的写集，于是计划里唯一设计为同波并列的
wave 4（R5 · R6）也必须串行。**

本片把 `engine.hpp` 上**按切片归属**的配置键与统计字段**下沉到各自的
归属头**，让 `engine.hpp` 不再是每片必经之路，从而把后续切片的写集
**恢复为不相交**。本片**不改任何运行时行为**。

来源：只读 `docs/plan/v1.4x-loss-layers-plan.md` §3.1（依赖顺序）、
§3.2（并行如何被隔开）、§4（writeset 表：R1–R6 全部列在 `engine.hpp` 一行）、
§5（各片 DoD）；只读 `docs/adr/ADR-015*.md`（公共表面 additive 规则）；
只读 `docs/adr/ADR-025-sdp-rtp-not-pluggable.md`（引擎分层）。

## Summary

**把 `engine.hpp` 上按切片归属的配置/统计字段下沉到归属头，让写集重新可分。**

## 背景：并行为什么没发生（这是本片的依据）

### 事实一：计划层面本来就有并行设计

`docs/plan/v1.4x-loss-layers-plan.md` §3 有一整节叫
「**什么串行、什么并行、为什么**」，并且 §2 的波次表把
**R5 · R6** 放在**同一波（wave 4）**。§3.3 明确说 Lane V 的 V2–V4
「写 `src/engine/src/` 之外的路径，每片都可以在任何时候落地」。

### 事实二：但 §4 的写集表让 R1–R6 全部交汇到 `engine.hpp`

计划 §4 的表里第一行就是：

| 文件 | 相遇的内容 |
|---|---|
| `src/engine/include/nimrtc/engine/engine.hpp` | **R1–R6（配置键、统计字段）** |

七片的实际写集（`versions/plan-1796184654851.json`）也印证了这一点 ——
R1/R2/R3/R4/R5/R6/R7 **七片全部**列了
`src/engine/include/nimrtc/engine/engine.hpp`。

### 事实三：切片规格自己承认了「计划没规定，但文件重叠所以必须串行」

`specs/slices/r2-fec-ulpfec-flexfec.md` §「与 R4 的文件重叠」：

> 计划 §3.1 只规定了 **R2 after R1** 与 **R4 after R3** 这两条**依赖**顺序，
> **没有**规定 R2 与 R4 之间的先后 —— 但它们在两个文件上重叠，
> 所以**必须串行**。

`specs/slices/r3-layering-model.md` §「与 R1 的文件重叠」同样写着
「两片**必须串行**」。

**这两处「必须串行」是工程事实，不是计划约束** —— 而它们源于
`engine.hpp` 一个文件。

### 事实四：唯一设计为并行的波次也没并行

wave 4 的 R5 与 R6 共享 `engine.hpp` +
`src/engine/src/engine_video_streams.cpp` +
`src/engine/src/video_stream_set.hpp`，于是实际也是串行
（R5 于 2026-12-03 04:06 批准，R6 于 06:42 批准）。

### 事实五：Lane V 证明了「写集不重叠 = 真并行」

V3 有独立分支 `slice/v3-dav1d-default-posture`，V4 是纯文档片，
两者与 Track R **同时在跑** —— 因为它们不碰 `engine.hpp`。

## 目标

1. **`engine.hpp` 上按特性归属的**配置键**下沉到归属头**，使 `engine.hpp`
   不再**声明**每个具体特性的配置键。
2. **公共表面保持 additive**（ADR-015）：现有配置键**不删不改名不改类型**，
   下沉后 `engine.hpp` 仍然**可见**它们（通过 include 聚合），
   现有调用方**逐字节兼容**。
3. **写集可分**：下沉后，后续切片（例如 Lane V 的 V2、以及 1.4.x 后续
   Track R 切片）改某个特性的配置时**不再需要写 `engine.hpp`**，
   彼此的写集**可不相交**，可并行起跑。
4. **CI 门禁不破**：`docs/api/public_headers.manifest`、
   `tools/dump_stats_fields.py` 派生的 `docs/api/stats_field_reference.md`、
   `tests/test_api_classification.cpp` 三处保持绿。
5. **本片不改任何运行时行为**：所有配置键的值、默认值、语义**逐键保持**。

## 与其它片的边界（本片**不做**）

- **不做** 任何功能新增 —— 本片只**搬键**，不**加键**。
- **不做** 下沉**统计字段** —— 理由见 §「统计字段为什么本片不动」。
  统计字段的下沉是**独立的后续项**。
- **不做** 拆 `EngineConfig` —— 它是**一个**被构造/拷贝/聚合初始化的公共
  结构，拆它会破坏 `EngineConfig cfg = {...}` 的用法（破坏性改动）。
  本片只加**只读分组视图**（见 §「`EngineConfig` 的特殊处理」）。
- **不做** 任何行为改变 —— 字段的值、默认值、读写时机**一律不变**。
- **不做** 改 `docs/plan/v1.4x-loss-layers-plan.md` 的 §4 写集表
  （那是**计划的权威**，改它要 owner 决策）—— 本片只**让事实向计划靠拢**。
- **不做** 改 `src/plugins/**`（L2：插件层只有接口）。
- **不做** 改 `src/core/**`（L1：header-only 基础类型）。
- **不做** 触碰 `src/modules/**` 的模块实现 —— 下沉的目标头都在
  `src/engine/include/nimrtc/engine/` 下，属于**引擎的公共表面**。
- **不做** 重命名任何已有字段（ADR-015 §D-N6：字段不重命名、不改类型）。

> **只读清单**（分开成条以免只读作用域扩散）：
>
> - 只读 `docs/plan/v1.4x-loss-layers-plan.md` —— 计划的权威，不改
> - 只读 `docs/adr/ADR-015*.md` —— 公共表面规则，不改
> - 只读 `docs/adr/ADR-025-sdp-rtp-not-pluggable.md` —— 分层规则，不改
> - 只读 `src/modules/**` —— 本片一行模块代码都不动
> - 只读 `src/core/**` —— 本片一行都不动
> - 只读 `src/plugins/**` —— 本片一行都不动

## 范围

- `src/engine/include/nimrtc/engine/engine.hpp`（下沉 + 聚合 include）
- `src/engine/include/nimrtc/engine/redundancy_config.hpp`（**新增**：R1 的 RED 配置面）
- `src/engine/include/nimrtc/engine/fec_config.hpp`（**新增**：R2 的 FEC 配置面）
- `src/engine/include/nimrtc/engine/simulcast_config.hpp`（**新增**：R4 的 simulcast 配置面）
- `src/engine/include/nimrtc/engine/svc_config.hpp`（**新增**：R6 的 SVC 配置面）
- `docs/api/public_headers.manifest`（ADR-015：新增公共头的清单同步）
- `tests/test_api_classification.cpp`（ADR-015：新增公共头的基线同步）
- `docs/api/stats_field_reference.md`（CI 派生表：同步）
- `CHANGELOG.md`（ADR-015：新增公共头的变更记录条目）
- `tests/acceptance/v1-4x-parallel-enablement/**`（切片验收）

**本片的下沉范围只有「配置键」**（上面四个归属头）。**统计字段本片不下沉** ——
理由见 §「统计字段为什么本片不动」。这是刻意的收窄：写集恢复可分
**只需要**配置键这一侧先让开。

## 设计

### 归属划分：哪一行归谁

**判据**：一个配置键归**拥有它的机制**，而不是归「最先加它的那片」。
一个键若被两片共用，它归**两者共同的上层**（见 §「共用字段」）。

| 归属头 | 承接配置键 | 来自 | 理由 |
|---|---|---|---|
| `redundancy_config.hpp` | `redundancy_codec_name`、`redundancy_payload_type` | R1 | RED 是**一个**冗余方案，与 FEC 平级 |
| `fec_config.hpp` | `fec_scheme_name`、`fec_overhead_percent`、`fec_enabled_profiles` | R2 | FEC 保护策略是**发送端预算**，属于 FEC 自己的面 |
| `simulcast_config.hpp` | `simulcast_enabled`、`simulcast_max_layer`、`simulcast_hysteresis_bps` | R4 | 协商与切换是 simulcast 自己的事 |
| `svc_config.hpp` | `svc_receive_enabled`、`svc_max_layer` | R6 | SVC 接收是接收侧自己的事 |

### 统计字段为什么本片不动

`VideoEncodingStats` 与 `VideoStreamStats` 也带着 R3/R4/R5 的字段，
看起来同样该下沉。**本片不下沉** —— 三个理由：

1. **统计字段的下沉收益小、风险大。** 配置键下沉后，后续切片改
   「FEC 的预算逻辑」时改的是 `fec_config.hpp` + `engine_fec_state.hpp`，
   **不再碰 `engine.hpp`** —— 并行需要的让位**已经拿到**。
   而统计字段下沉会动 `tools/dump_stats_fields.py` 的派生逻辑
   （它用 `extract_block()` 在**单个文件文本**里配对花括号），
   那是 CI 门禁的核心机制 —— **为一个尚未发生的并行需求去动它不划算**。
2. **`Stats` 的直接字段一动，派生表就动。** `docs/api/stats_field_reference.md`
   是 CI 派生的，改动面比配置键大一个量级。
3. **归属不清会毁掉整个方案。** `VideoEncodingStats` 是 R3 建、R4 加两个、
   R5 加两个 —— 按片拆会让三片的写集**再次**交汇到同一个头，
   **那就没有解决问题**。要下沉就得**整体**下沉（一个结构一个头），
   整体下沉就撞上第 1、2 条。

**结论**：统计字段的下沉是**独立的后续项**，不在本片。
本片只做配置键这一侧 —— **足以让写集恢复可分**。

### 共用字段：留在 `engine.hpp`

以下字段**不属于任何一个特性**，它们是引擎级的聚合面，留在 `engine.hpp`：

- `EngineConfig` 里与 ICE/DTLS/SRTP/音频/设备/连接性相关的字段
- `Stats` 里与连接、传输、音视频流计数相关的字段
- `VideoStreamStats` 与 `VideoEncodingStats` 的**全部**字段（本片不动它们）

**判据一句话**：一个配置键若**在没有任何层/冗余/FEC 特性开启时也依然有意义**，
它就属于 `engine.hpp`；否则属于归属头。

### 聚合方式：`engine.hpp` 仍然包含全部字段

下沉**不删任何配置键**。`engine.hpp` 改为 `#include` 这些归属头，
于是：

- 现有调用方 `#include <nimrtc/engine/engine.hpp>` **逐字节兼容**
  —— 字段名、类型、默认值、顺序都不变。
- `tools/dump_stats_fields.py` 派生 `Stats` 字段表的行为**完全不受影响**
  —— 本片**不动 `Stats` 的任何字段**（统计字段本片不下沉，
  见 §「统计字段为什么本片不动」），所以那个脚本的 `extract_block()`
  在 `engine.hpp` 里看到的 `struct Stats { ... }` 文本**一字未变**。

**这是本片范围收窄换来的好处**：因为统计字段留在原处，
派生器的花括号配对逻辑**不需要改成跟随 include** ——
CI 门禁的核心机制**一行都不用动**。

**仍然要注意的一点**：归属头里**不要**放 `struct Stats` 的字段 ——
如果归属头里出现 `Stats` 的字段，那个脚本看不见它们，
派生表会变短，CI 会红（而红的原因不是代码错了，是派生器看不见了）。
本片的归属头**只放配置键的结构**，不放任何 `Stats` 的字段。

### `EngineConfig` 的特殊处理：**不下沉字段，只下沉分组**

`EngineConfig` 是**一个**结构，`EngineConfig cfg; cfg.fec_scheme_name = ...`
是**现有调用方**的写法。如果把字段从 `EngineConfig` 里搬出去，
调用方就得写 `cfg.fec.scheme_name` —— **那是破坏性改动**。

**因此本片对 `EngineConfig` 不做字段下沉。**

那怎么让 R2 的写集不含 `engine.hpp`？答案是**另一种机制**：
把配置**读**与配置**写**分开。

**具体做法**：归属头定义**纯数据**的配置分组（不含行为）：

```cpp
// fec_config.hpp
struct FecConfig {
    std::string scheme_name;        // empty = FEC off
    std::uint8_t overhead_percent = 20;
    std::vector<std::string> enabled_profiles = {"conference", "remote-desktop"};
};
```

`EngineConfig` **保留**现有的扁平字段（`fec_scheme_name` 等），
并**新增**一个可选的分组入口：

```cpp
// engine.hpp（EngineConfig 内）
FecConfig fec;                       // 新：分组形态
std::string fec_scheme_name;         // 保留：扁平形态（兼容）
```

**但两个形态共存 = 两个真源 = 漂移。** 这正是 ZD-069 教训的核心。
所以规则必须是**单向的、可判定的**：

> **扁平字段是真源**；分组字段是**派生视图**，由引擎在 `open()` 时
> **从扁平字段构造**并**缓存**。扁平字段被写时，分组视图**失效并重建**；
> 分组字段**只读**（写它会被忽略并记录一次诊断）。

**这条规则可执行**，因为「扁平是真源」是**单向**的 ——
不需要判断「谁是最新」，只需要判断「扁平字段有没有被改过」。
实现上：引擎缓存分组视图 + 一个扁平字段的**快照**，
`open()` / 每次读分组前比对快照，不一致就重建。

**代价**：每个特性多一个分组结构 + 一份重建逻辑。
**收益**：`engine.hpp` 里该特性的**读路径**不再需要改 ——
后续切片改 FEC 的**行为**（比如 `FecState` 的预算逻辑）时，
它改的是 `fec_config.hpp` + `engine_fec_state.hpp`，**不再碰 `engine.hpp`**。

**本片只做这件事**：把分组视图建起来、把归属结构搬出去。
**不改任何配置键的值与默认**。

### 为什么不把 `EngineConfig` 整体拆成多个配置结构

因为 `EngineConfig` 是**一个**被构造、被拷贝、被比较的公共结构。
拆它会：

- 破坏 `EngineConfig cfg = {...}` 的聚合初始化用法；
- 让 `EngineConfig` 的大小与布局变化（虽然 additive 允许**加**字段，
  但改字段**归属**会让旧调用方的**聚合初始化顺序**失效）；
- 触碰 ADR-015 的 S8「stable field set」规则的边缘。

**结论**：本片**不拆 `EngineConfig`**，只加**只读分组视图**。
这是「恢复并行」与「不破坏公共表面」之间的最小交点。

## 验收标准

1. **`engine.hpp` 不再包含 R1/R2/R4/R6 各自的配置键定义**，
   且这些键**仍然可从 `engine.hpp` 见到**（经由 include）：
   验证方式：验收脚本断言 `engine.hpp` 中**不再**出现
   `std::string fec_scheme_name;`、`std::string redundancy_codec_name;`、
   `bool simulcast_enabled`、
   `bool svc_receive_enabled` 这几个**字面声明**，
   同时断言 `engine.hpp` **include** 了四个归属头。
2. **归属头存在且各自持有自己的键**：
   验证方式：验收脚本逐个断言归属头文件存在，
   且在对应头里找到该键的声明。
3. **公共表面 additive，未破坏兼容**：
   验证方式：验收脚本断言 `engine.hpp` 仍然 `#include` 四个归属头；
   且 `tests/test_api_classification.cpp` 通过（CI 门禁）。
4. **manifest 与基线同步**：
   验证方式：验收脚本断言 `docs/api/public_headers.manifest` 列出
   四个新增头，且 `count:` 注释与实际行数一致
   （`scripts/check_api_manifest.py` 通过）。
5. **CI 派生的统计字段表未破**：
   验证方式：验收脚本跑 `python tools/dump_stats_fields.py --check
   docs/api/stats_field_reference.md`，断言退出 0。
6. **运行时行为零改变**：
   验证方式：验收脚本断言 `EngineConfig` 的
   `fec_scheme_name` / `redundancy_codec_name` / `simulcast_enabled` /
   `svc_receive_enabled` 四个字段的**默认值**与本片基线一致
   （空串 / 空串 / false / false）；且
   `tests/test_r1_redundancy_engine.cpp`、`tests/test_r2_fec_budget.cpp`、
   `tests/test_r3_layering_model.cpp`、`tests/test_r4_layer_selection.cpp`、
   `tests/test_r5_ladder_split.cpp`、`tests/test_r6_svc_receive.cpp`
   全部**通过**。
7. **写集可分的证据**：验收脚本断言「四个归属头的声明互不相交」——
   即每个配置键**只**出现在它自己的归属头里，
   同样的键**不**出现在另一个归属头里。
8. **验收文件每条断言 `pass > 0`**：
   验证方式：`node --test` 输出。

## Checklists

- [x] 四个配置归属头落地（redundancy / fec / simulcast / svc）
- [x] `engine.hpp` **不再声明**那四组配置键，改为 **include** 四个归属头
- [x] `EngineConfig` 的扁平字段**保留**（调用方写法不变）—— 通过继承
- [x] 归属头提供**只读分组视图**，以扁平字段为**唯一真源**
- [x] `Stats` 的**直接字段**一个都不动（`dump_stats_fields.py` 不受影响）
- [x] 公共表面全部 additive，manifest（205 → 209）与分类基线同步
- [x] `docs/api/stats_field_reference.md` 与派生器一致（179 字段）
- [x] Track R 的**七个**引擎测试**全绿**（基线已清空 —— 引擎接线修好后重测）
- [x] 切片验收 `tests/acceptance/v1-4x-parallel-enablement/` 全绿（10/10）
- [x] 计划的 §4 写集表与 §10 探针行与落地状态一致

## 落地实现的两处偏离（与规格初稿不同，已订正）

**一、扁平键用「继承」而不是「分组 + 视图」。**
规格初稿设想的是「扁平字段是真源 + 一个派生的分组视图」。实现时改成了
**`EngineConfig` 直接继承四个归属头的 keys 结构** —— 扁平字段因此**仍然
是唯一可写副本**（没有第二个真源），而分组视图（`FecConfig` 等）作为
**纯只读**的分组类型提供。

**为什么这样更好**：继承方案下，键的**声明**在归属头里、**可达性**由
`EngineConfig` 的继承提供，两者是**同一份数据**，不可能漂移；而
「派生视图」方案需要引擎侧维护一份快照与重建逻辑 —— 那本身就是第二个
真源，正是 ZD-069 教训指向的失效模式。

**二、统计字段本片不下沉**（规格初稿曾列 `encoding_stats.hpp` /
`layer_stats.hpp`）。理由见 §「统计字段为什么本片不动」。

**三、验收判据 6 起初用「基线对照」，基线后来清空，判据随之升级为
「全绿」。**
Track R 的**引擎级**测试在本片落地时**就已经失败**（pristine tree
实测：七个二进制全部以 SEH 异常 / exit 3 结束，而它们的**单元**用例
全绿）—— 那是引擎自身接线的问题，由另一处在途的改动负责。所以判据起初
写成「**本片没有让它们变得更糟**」，基线记录的是**失败的用例名**
（不是退出码 —— 退出码不稳定：pristine tree 是崩溃 3，带上在途改动后
变成断言失败 1，是**同一个缺陷的不同报法**）。

后来引擎的接线修好了（`4cff5be1`），七个二进制**现在全绿**，基线因此
**清空**。判据随之升级为**两道闸**：

1. **回归检测** —— 不在基线里的失败 = 本片引入的回归 → 判红；
2. **全绿断言** —— 基线为空，于是「没有回归」就等于「全绿」，引擎的
   接线再坏一次这里必须变红。

两道闸都留着：基线对照能区分「本片弄坏的」与「别人弄坏的」，全绿断言
要求**现在**就是好的。**基线机制没有因为清空就删掉** —— 空的基线不等于
没有基线：留着它，将来任何一例失败都是**回归**（fail closed），而不是被
默默当作「早就坏了」放过去。删掉基线等于把这条判据当初要堵的洞重新打开。

**四、本片顺带修了 `tools/check_v14x_plan_status.py` 的一个盲点。**
该探针用 `git grep` 搜索，而 `git grep` **只看已跟踪的文件** —— 一片
切片的新文件在提交之前都是 untracked 的，于是「东西落地了吗」这一问
在整片生命周期里都答「没有」。现在探针**同时扫描 untracked 文件**，
所以 V5 的探针在切片**进行中**就能给出真答案，而不是在提交之后才变绿
—— 探针应该报告**工作**，不是报告**提交**。

## 归属

`version/v8`（1.4.x Lane V 波次；本片是**使能片**，为后续切片的并行开路）。
下游：任何 1.4.x 后续切片 —— 本片落地后，它们的写集可不再包含
`engine.hpp`，因而可与彼此并行。
