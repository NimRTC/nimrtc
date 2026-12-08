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

本片已落地：只加了一个枚举值 `CryptoSuite::Sm4Gcm`，**没有**任何
SM4-GCM 加解密行为。国密后端在 A6（`v1-gm-srtp-backend`），引擎侧
profile 面在 A8（`v1-gm-srtp-profile`）。

### 实际改了哪些文件

本片由两个提交落地（都是 `Refs-Slice: v1-gm-srtp-suite`）：

| 提交 | 改动 |
|---|---|
| `4b1d0f53` | `srtp.hpp` 加一行枚举 + `CHANGELOG.md` + 本规格 |
| `83b25bbf` | `src/modules/srtp/src/srtp.cpp` 加一个 `case` + acceptance 套件 |

合计 **3 个源码/文档文件**，没有别的实现文件被碰过。

### 「必须加的最小 `case`」是什么、为什么必须加

§四 判据 7 留了口子：「`src/modules/srtp/` 的实现文件**为空**，除非
§实施发现记录了『必须加的最小 `case`』」。这里就是那个例外：

`src/modules/srtp/src/srtp.cpp` 的 `to_lib_profile()` 是一个
**无 `default` 分支**的 `switch`：

```cpp
srtp_profile_t to_lib_profile(CryptoSuite suite) noexcept {
    switch (suite) {
        case CryptoSuite::Aes128CmSha1_80: return srtp_profile_aes128_cm_sha1_80;
        ...
    }
}
```

往枚举里加一个值就让它**不再穷尽**，GCC/Clang 的 `-Wswitch` 会告警，
而本项目的 `NIMRTC_WARNINGS_AS_ERRORS` 默认为 ON（`-Werror` /
MSVC 的 `/WX`）—— **GCC/Clang 上直接构建失败**。MSVC 不把
`-Wswitch` 当错误，所以 Windows 构建当时保持绿；这是真实的差异，
不是侥幸。

所以本片在 `to_lib_profile()` 里加了一个 `case`，且它**不是** SM4-GCM
实现 —— 落到保留值 / 回退 profile。这个 `case` 就是判据 7 允许的
「最小 `case`」，没有第二个实现文件被改。

**后续演进**：A6（`2d8cbad0`）把该 `case` 的返回值从
`srtp_profile_aes128_cm_sha1_80`（回退到 AES）改成了
`kLibsrtpProfileUnsupported`（保留值）—— 因为那时真的 SM4-GCM 后端
已经在了，「静默回退到 AES-128-CM」会变成一个危险的错误默认值。
本片交付时（A5）还没有后端，所以只能先给一个不实现 SM4-GCM 的
落点。

### 判据 3（名称映射）在本树上是空的

规格写的是「**若**存在名称映射函数」。实测：`srtp.hpp` 与 `srtp.cpp`
里**没有** `suite_name(CryptoSuite)` / `to_string(CryptoSuite)` 这类
函数（只有 `std::to_string(static_cast<int>(suite))` 拼日志）。所以
判据 3 在本树上**无对应物**，不需要加映射，也不需要为它加单测。

### 判据 2 的实测（底层值）

四个 AES 套件的**名字、顺序、底层值**都没动 —— 枚举是**追加**在
末尾的，所以 `Aes128CmSha1_80` = 0、`Aes128CmSha1_32` = 1、
`Aes128Gcm_128` = 2、`Aes256CmSha1_80` = 3 原封不动，
`Sm4Gcm` = **4**。acceptance 套件的判据 2 直接断言
`members.indexOf('Sm4Gcm') === 4`。

### 公共面分类

`CryptoSuite::Sm4Gcm` 是**新增**符号，按 `RELEASING.md` §1.1 属
**MINOR** 增量（枚举尾部追加），不是破坏性变更。
`scripts/api_freeze_scan.js` 与 `scripts/check_api_manifest.py` 均通过，
`docs/api/public_headers.manifest` 无需改动（本片没新增公共头，
`srtp.hpp` 早就在清单里）。

### 与 A6/A7/A8 的边界

本片**只**交付编译期符号。A6（`v1-gm-srtp-backend`）交付后端与
`use_srtp` 扩展，A7 钉测试向量，A8 交付引擎侧 profile 面。三片合起来
才是完整的国密 SRTP 故事 —— 单看 A5 的 diff 是「一个枚举值」，
这是**刻意的**切片边界，不是漏做。

