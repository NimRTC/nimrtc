# 修订记录 —— `v3-dav1d-default-posture` 验收套件

**修订对象**：`tests/acceptance/v3-dav1d-default-posture/acceptance.test.cjs`
**触发原因**：v2（`7d910b7c`）改写了 README 的 AV1 段落，导致本片的验收套件失效
**性质**：验收实现与现实脱节；**规格本身未变**

---

## 1. 背景

`v3-dav1d-default-posture` 是一片**决策被记录下来**的切片：dav1d 这个
软件 AV1 解码器**默认 OFF**，作为「已决定的 opt-in 变体」交付。它不写
C++ 代码，它写 README 的一行姿态、CMake 的默认值、CHANGELOG 的决策记录，
并留下一个会红的探针守着它们。

它留下的是三样东西：

1. `README.md` 选项表里 `NIMRTC_PLUGINS_DAV1D` 那一行 —— 默认值单元格
   写 **OFF**（default），描述点明这是 **software** AV1 **decoder**；
2. `CMakeLists.txt` 里 `option(NIMRTC_PLUGINS_DAV1D ... OFF)`；
3. `tools/check_v14x_plan_status.py` 的 V3 探针行。

**规格（`specs/slices/v3-dav1d-default-posture.md` 验收标准 1）的措辞是
「`README.md` 准确描述 dav1d 的 posture（默认 OFF）」** —— 规格要的是
「**准确**」，不是「某一句具体的英文措辞」。本次修订动的是**实现**，
规格没动。

---

## 2. 两处失效

### 2.1 行定位失效（探针取错了行）

`tableRowFor(text, name)` 原来用 `includes` 找行：

```js
const line = text
  .split('\n')
  .find((l) => l.startsWith('|') && l.includes(needle));
```

v2 把 README 的 AV1 特性总览行改写后，那一行**内联提到了**
`NIMRTC_PLUGINS_DAV1D=ON`：

```
第 731 行 | AV1 video codec — end to end | ... the vendored **dav1d software decoder** (`NIMRTC_PLUGINS_DAV1D=ON`) ... |
第 856 行 | `NIMRTC_PLUGINS_DAV1D` | **OFF** (default) | dav1d **software** AV1 **decoder** ... |
```

`find` 取**第一个**匹配 → 拿到的是**特性总览行**，不是选项行。

后果是断言的单元格编号全部错位：特性行只有 3 格，且第 1 格塞的是整段
描述。于是「默认值单元格」读到的是那段描述，`assert.match(defaultCell,
/OFF/)` 失败，错误信息是：

```
默认值单元格必须写 OFF: ⚠️ **implemented — hardware, real software codecs, or stub** — ...
```

这个报错**指向了错误的方向** —— 它看起来像「README 的姿态写坏了」，
而实际上姿态那一行（856 行）完全正确。**探针红了，但红得不对。**

**修法**：按**首格**匹配 —— 选项表的第 0 格永远是 `` `选项名` `` 本身，
特性行的第 0 格是特性标题。

```js
.find((l) => l.startsWith('|') && l.includes(needle) &&
  cells(l)[0] === needle);
```

这不只是修 bug：它让「找的是哪一行」变成**由表格结构决定的**，而不是
由「谁先出现」决定的。README 里再加一行内联提到某个选项名的散文，
不会再让这个探针指错地方。

### 2.2 措辞断言过期（守的是一句已经不成立的话）

原断言：

```js
assert.match(rest, /no bundled AV1 software \*?\*?encoder/i,
  `描述必须保留「没有捆绑 AV1 软件编码器」这句: ${rest}`);
```

它守的是 README 第 856 行末尾那句 **「there is no bundled AV1 software
*encoder*」**。

**v2 把 vendored SVT-AV1 软件编码器接进来了**，所以这句话**在事实上已经
不成立** —— 树里现在**有**捆绑的 AV1 软件编码器
（`NIMRTC_VENDORED_SVT_AV1=ON`，默认 OFF）。

本片要守的**实质**是：「读者不能以为打开 dav1d 开关 = 得到软件 AV1
**编码**」。这个实质**没有变**，变的是正确的说法方式：

> dav1d 是**解码器**；AV1 软件**编码**在**另一个**开关
> （`NIMRTC_VENDORED_SVT_AV1`）后面。

**修法**：断言改成要求这一行把编码那半**指向 SVT-AV1**：

```js
assert.match(rest, /SVT-AV1/i,
  `描述必须把 AV1 软件编码的那一半指向 SVT-AV1: ${rest}`);
```

对比两者的守护强度：

| | 旧断言 | 新断言 |
|---|---|---|
| 守「dav1d ≠ 编码器」 | ✅ | ✅ |
| 要求把编码器归属说清楚 | ❌（只需**否认**树里有编码器） | ✅ |
| 与现实一致 | ❌（树里**有**编码器） | ✅ |

新断言**更强**：它不再允许含糊地否认，而是要求这行明确指出编码器在
SVT-AV1 后面。

---

## 3. 为什么没有改 README 去迎合旧断言

另一个方向的修法是「把 README 第 856 行改回
『there is no bundled AV1 software encoder』」。**没做**，理由：

1. **那是假的**。树里**有** vendored SVT-AV1 软件编码器，写一句
   「没有捆绑的 AV1 软件编码器」是**不实陈述** —— 而 README 是产品的
   面向用户的文档，谎报功能比漏报功能更糟。
2. **与 v2 的规格冲突**。v2 的切片规格明确写着
   「SVT-AV1 软件编码器 + dav1d 软件解码器」是这一版的交付物。
3. **规格没要求那句话**。v3 的验收标准 1 要的是「准确描述 dav1d 的
   posture」，不是「保留某一句英文」。

---

## 4. 影响面

- **只改** `tests/acceptance/v3-dav1d-default-posture/acceptance.test.cjs`
  —— 一个文件，一个测试文件。
- **不改** `specs/slices/v3-dav1d-default-posture.md` —— 规格未变。
- **不改** `README.md` —— 姿态本身是对的。
- **不改** `tools/check_v14x_plan_status.py` —— V3 探针行本来就是
  `ok`，它守的是「默认 OFF」这个姿态，不受本次改动影响。
- **不改** `CMakeLists.txt` —— `option(NIMRTC_PLUGINS_DAV1D ... OFF)`
  一直是对的。

本片的**实质**（默认 OFF + opt-in 变体 + 探针真的会红）全部保留。验收
标准 7（探针在 README 漂移时变红、在 CMake 漂移时也变红）**未改动**，
它证明探针仍然守得住。

---

## 5. 验证

```
node --test tests/acceptance/v3-dav1d-default-posture/acceptance.test.cjs
→ tests 7 / pass 7 / fail 0
```

九个关键套件合计 **71/71 pass**：

```
v1-4x-r1-redundancy          v1-4x-r2-fec              v1-4x-r4-simulcast
v1-4x-r5-ladder              v1-4x-r6-svc               v1-4x-r7-measurement
v1-4x-parallel-enablement    v2-svt-av1-roundtrip       v3-dav1d-default-posture
```

门禁：

```
tools/check_v14x_plan_status.py            exit 0（21 行全 ok）
tools/check_v14x_plan_status.py --self-test PASS
tools/check_version_addresses.py            4 address(es) checked, 0 bad
tools/check_engine_layering.py              exit 0
tools/fix_gbk_mojibake.py --check           no damage found
tools/fix_lost_characters.py --check        exit 0
```

---

## 6. 附带发现：`build/` 的 CMakeCache 是一次性本地状态

排查过程中发现 v2 的验收套件（`v2-svt-av1-roundtrip`）一度报：

```
默认构建的 NIMRTC_PLUGINS_DAV1D 必须是 OFF（本片的验收 1）
'ON' !== 'OFF'
```

**这不是代码缺陷**。`CMakeLists.txt` 里的默认值一直是 `OFF`（全新
configure 验证过：`NIMRTC_PLUGINS_DAV1D:BOOL=OFF`）。是本地 `build/`
目录的 `CMakeCache.txt` 里残留着 `DAV1D=ON` —— 那是并行会话做 DXVA
崩溃探测时留下的构建树状态。

**处理**：`cmake -S . -B build -DNIMRTC_PLUGINS_DAV1D=OFF
-DNIMRTC_VENDORED_SVT_AV1=OFF` 把缓存复位到源码默认值，v2 随即 6/6。

**记录在此的理由**：这条断言**读构建缓存**，因此它的红绿**取决于本地
构建树状态**，而不只取决于源码。这不是 v2 的 bug，但值得后来者知道：
**v2 套件红了，先看 `build/CMakeCache.txt`，别急着改代码。**
