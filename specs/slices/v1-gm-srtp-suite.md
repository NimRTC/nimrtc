# Slice: v1-gm-srtp-suite

## Summary

**给 `CryptoSuite` 加一个 `Sm4Gcm` 枚举值 —— 国密 SRTP 的套件标识先落地，行为实现留给 A6。**

v1.4 补充项 A5（`docs/plan/v1.4-plan.md` §11.4.1；`docs/plan/post-v1.4-gap-inventory.md`
§6.3.1）。这是"国密 SRTP"故事的第一步：先让套件枚举有名字，后端的实现由
A6（`v1-gm-srtp-backend`）承接，引擎配置面（profile）由 A8（`v1-gm-srtp-profile`）承接。

### 现状核实（写规格时的树状态，2026-11-27，`version/v5` @ `54263683`）

`src/modules/srtp/include/nimrtc/srtp/srtp.hpp:61-66`：

```cpp
enum class NIMRTC_API_STABLE CryptoSuite {
    Aes128CmSha1_80,   // AES-128-CM, HMAC-SHA1-80 auth (default)
    Aes128CmSha1_32,   // AES-128-CM, HMAC-SHA1-32 auth
    Aes128Gcm_128,     // AES-128-GCM, no auth tag (AEAD)
    Aes256CmSha1_80,   // AES-256-CM, HMAC-SHA1-80 auth
};
```

**没有 SM4-GCM 值。** 文件顶部注释（L133）已经预告了"e.g. an SM4-GCM
national-crypto backend"这个未来方向，但枚举本身没有对应项。

> **命名勘误**：规划文档（详见 `docs/plan/post-v1.4-gap-inventory.md` §6.3.1）称该枚举为
> `SecuritySuite`，**实际类型名是 `CryptoSuite`**。本规格以树为准。

### 为什么是独立切片，而不是并进 A6

- **`CryptoSuite` 是公共头里 `NIMRTC_API_STABLE` 的枚举** —— 加值是 `MINOR`
  增量（`RELEASING.md` §1.1：加枚举值不是破坏性改动），但它是**公共契约**，
  要单独过 `scripts/api_freeze_scan.js` 的逐符号分类门禁。把它和 A6 的私有后端实现
  放一个切片，会让"公共面变更"和"内部实现"混在一次评审里。
- **A6 依赖 A5**：后端实现必须用得来 `CryptoSuite::Sm4Gcm` 这个值。A5 先行，
  A6 才能在编译期引用它。
- A5 的写集**只有 `srtp.hpp` 一个文件**（外加 `CHANGELOG.md` 与本规格），与 A4
  （详见 `src/engine/src/engine_transport.cpp`）**完全不相交** —— 所以它能与 A4 并行。

## 目标

**`CryptoSuite` 增加 `Sm4Gcm` 枚举值；除此之外不改任何行为。**

1. 在 `enum class CryptoSuite` 末尾追加：
   ```cpp
   Sm4Gcm,            // SM4-GCM, AEAD (national-crypto); backend in v1-gm-srtp-backend
   ```
   追加在**末尾**，不改动已有四个值的名字与顺序（ABI/序列化兼容：已有值的
   底层整数值不变）。
2. `CryptoSuite` 的 `NIMRTC_API_STABLE` 标记保持在枚举类型上（不动）。
3. 若存在把 `CryptoSuite` 映射到字符串 / 名称的 `switch` 或查表函数，
   为 `Sm4Gcm` 补一个分支（例如 `suite_name()` 返回 `"SM4-GCM"`）；
   若该映射函数对未知值已有 `default` 兜底，则**不为它新增行为**，只确保编译无
   `-Wswitch` 告警。**本片不实现 SRTP 加密 / 解密行为。**

### 与其它片的边界（本片**不做**）

- **不做** SM4-GCM 的 SRTP 后端实现（A6 / `v1-gm-srtp-backend`）。
- **不做** 引擎侧国密 profile 配置面（A8 / `v1-gm-srtp-profile`）。
- **不做** 任何 `SecuritySuite`/`CryptoSuite` 的 wire 协商变更 —— 本片只是让枚举
  有个名字，不改变任何握手 / 协商行为。
- **不改** `src/modules/srtp/` 下除公共头以外的任何实现文件（除非上面 §目标.3
  的编译无告警确实需要一个 `switch` 分支；那种情况也只在已有映射函数里加一个
  `case`，不新增逻辑）。

## 范围

- `src/modules/srtp/include/nimrtc/srtp/srtp.hpp`
- `CHANGELOG.md`
- `specs/slices/v1-gm-srtp-suite.md`

上面之外若发现**必须**改只读 `src/modules/srtp/include/nimrtc/srtp/libsrtp_backend.hpp` 或其它实现文件才能编译通过
（例如某处 `switch` 无 `default` 且开了 `-Werror=switch`），**在 §实施发现里
记录**并**只加最小 `case`**；不得借机实现任何 SM4 行为。

只读参考（本片不改）：

- 只读 `src/modules/srtp/include/nimrtc/srtp/libsrtp_backend.hpp` —— 现有 AES 套件的后端映射，仅作命名参考。
- 只读 `docs/plan/post-v1.4-gap-inventory.md` §6.3.1 —— 规划出处。
- 只读 `docs/plan/v1.4-plan.md` §11.4.1 —— 规划出处。
- 只读 `src/engine/src/engine_impl.hpp` —— A4 的写集对象，本片只读。
- 只读 `src/engine/src/engine_transport.cpp` —— A4 的写集对象，本片只读。
- 只读 `CHANGELOG.md` —— 本片会追加条目，但只允许追加，不改已有内容。
- 只读 `RELEASING.md` §1.1 —— 「加枚举值 = MINOR 」的依据。
- 只读 `scripts/api_freeze_scan.js` —— 公共头冻结校验脚本。
- 只读 `scripts/check_api_manifest.py` —— 公共头清单校验脚本。

> 若实施中发现必须改其它公共头，**停下来**写 ADR。

## 设计

### 一、枚举追加的位置与 ABI

`CryptoSuite` 已有四个值，底层整数 0–3。新值 `Sm4Gcm` 追加为 **4**，
已有值的整数值**不变**。任何把 `CryptoSuite` 序列化到字节或网络的地方，
都不会因新值改变已有值的编码。

### 二、名称映射

若 `srtp.hpp` 或其实现里有 `suite_name(CryptoSuite)` / `to_string` 一类函数，
追加：

```cpp
case CryptoSuite::Sm4Gcm: return "SM4-GCM";
```

不新建映射函数、不改其它映射的返回值。

## 验收标准

### 一、枚举值存在且兼容

1. `src/modules/srtp/include/nimrtc/srtp/srtp.hpp` 的 `enum class CryptoSuite`
   含 `Sm4Gcm`。
2. 已有四个值（`Aes128CmSha1_80` / `Aes128CmSha1_32` / `Aes128Gcm_128` /
   `Aes256CmSha1_80`）的**名字、顺序、底层值不变**（`static_assert` 或
   单元测试钉住 `static_cast<int>(Aes128CmSha1_80) == 0` 等）。
3. 若存在名称映射函数，`Sm4Gcm` 有对应返回值（如 `"SM4-GCM"`）；
   方法用单元测试断言。

### 二、编译无告警

4. 该公共头被包含的所有 TU 在 `-Wswitch`（或 MSVC 等价）下**无新告警**：
   `cmake --build` 的告警计数不比基线多。

### 三、公共面门禁

5. `scripts/api_freeze_scan.js` 通过，且 `CryptoSuite::Sm4Gcm` 被正确分类
   为 **新增 STABLE 符号**（不是破坏性）。
6. `scripts/check_api_manifest.py` 通过（`srtp.hpp` 已在清单里，本片不新增公共头）。

### 四、没有行为变更

7. `git diff` 中 `src/modules/srtp/` 的实现文件（非公共头）**为空**，除非
   §实施发现记录了"必须加的最小 `case`"。
8. `ctest -R 'Srtp|srtp'` 全绿（现有 AES 套件测试不受影响）。

### 五、文档

9. `CHANGELOG.md` 有对应条目：「`CryptoSuite` 增加 `Sm4Gcm` 枚举值（国密后端见后续切片）」。
10. `specs/slices/v1-gm-srtp-suite.md` 在实施结束时补「实施发现」（若有）。

## 归属

**`version/v5`**（v5 定位在 2026-11-27 由 owner 扩为「引擎协作类拆分 + 国密 SRTP」）。

**前置**：`v1-rtcp-processor-collaborator`（A3）已合入 `version/v5`（`54263683`）。

**并行关系**：本片写集 `srtp.hpp` 与 A4（`v1-transport-manager-collaborator`，
写集详见 `src/engine/src/engine_transport.cpp` / `src/engine/src/engine_impl.hpp`）**完全不相交**，二者可并行。
详见 `docs/plan/v1.4-plan.md` §11.4.4 原文："A3, A4, A5–A7, A8 touch disjoint files and can run together."

**与 A6 的交接**：A6（`v1-gm-srtp-backend`）依赖本片提供的 `CryptoSuite::Sm4Gcm`
编译期符号；本片不预先设计后端接口。

## 实施发现

（2026-11-27 实施结束填写。）

1. **`CryptoSuite` 追加 `Sm4Gcm`**：按 §目标.1 追加在枚举末尾（底层值 4），
   已有四个值未动，`NIMRTC_API_STABLE` 标记保留在枚举类型上。改动仅在
   `srtp.hpp` 一个文件。

2. **未改任何实现文件——§范围 的"最小 case"例外未触发。** 对
   `CryptoSuite` 做 `switch` 的唯一实现是 `srtp.cpp` 的
   `to_lib_profile()`（公共 API `to_libsrtp_profile()` 的 libsrtp profile 映射，
   非名称映射函数）。它没有 `default:` 标签但有 switch 后的兜底 `return`。
   实测：在该公共头被包含的 TU 上以 MSVC `/W4 /WX` 编译 `nimrtc_srtp`，
   `srtp.cpp` 重新编译零告警（MSVC 未对未覆盖的 `Sm4Gcm` 报 C4062），
   因此按 §目标.3 的"已有兜底则不为它新增行为"，没有为 `Sm4Gcm`
   增加任何 `case`。`to_libsrtp_profile(CryptoSuite::Sm4Gcm)` 因此仍走
   原有兜底路径（返回 `srtp_profile_aes128_cm_sha1_80`），与改动前
   对未知枚举值的行为完全一致——本片没有实现任何 SM4 行为。

3. **验收二（底层值钉住）采用"单元测试"一侧，而非 header 内 `static_assert`。**
   实施中曾尝试在 `srtp.hpp` 内加 `static_assert(static_cast<int>(...)==N)` 钉住
   底层值，但 `scripts/api_freeze_scan.js` 把命名空间作用域的 `static_assert(...);`
   误解析为一个无标记的 `function` 符号，导致公共面门禁（验收五）失败
   （Missing=1，exit 1）。按验收二「static_assert **或** 单元测试」的任选表述，
   移除 header 内 `static_assert`，改由验收测试套件的单元测试钉住
   `static_cast<int>(Aes128CmSha1_80)==0` 等。`srtp.hpp` 最终只含
   §目标.1 的枚举追加，无其它改动。

4. **公共面门禁实测通过**：`node scripts/api_freeze_scan.js` 退出码 0
   （Missing=0，`CryptoSuite` 保持 STABLE 分类，新增枚举值属加法变更）；
   `python scripts/check_api_manifest.py` 通过（198 个公共头与清单一致，
   本片未新增 / 删除公共头）。

5. **名称映射**：全树没有把 `CryptoSuite` 映射到字符串 / 名称的 `switch` 或
   查表函数（`suite_name()` / `to_string` 均不存在），§目标.3 的可选分支
   不适用，无需为 `Sm4Gcm` 增加字符串返回值。

6. **行为无变更**：`git diff` 中 `src/modules/srtp/` 除公共头外为空；
   `ctest -R 'Srtp|srtp'` 全绿（现有 AES 套件测试不受影响，见门禁实测）。
