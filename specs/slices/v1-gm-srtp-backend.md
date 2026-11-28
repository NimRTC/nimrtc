# Slice: v1-gm-srtp-backend

## Summary

**实现 SM4-GCM 的 SRTP 后端（A6），并给出可复现的测试向量与互通证明（A7）。**

v1.4 补充项 A6 + A7（`docs/plan/v1.4-plan.md` §11.4.1；
`docs/plan/post-v1.4-gap-inventory.md` §6.3.2 / §6.3.3）。
A5 已交付的只是 `CryptoSuite::Sm4Gcm` 这个**枚举值**——
`src/modules/srtp/src/srtp.cpp:64` 至今仍把它映射到
`srtp_profile_aes128_cm_sha1_80`，也就是**用 AES-128-CM 保护**。
**树里没有任何 SM4-GCM 行为**，本片是把它变成真能力的唯一一片。

**本片的全部密码学语义由 `docs/adr/ADR-081-sm4-gcm-srtp-profile.md` 决定。**
规格不重复推导，只引用；凡 ADR-081 里有定义的（PRF 结构、tag 长度、
nonce 构造、seam id、wire profile 名），本片**按 ADR-081 实现**，
实现与 ADR 不一致时**以 ADR 为准并回头修 ADR**（不得就地问「哪个对」）。

### 现状核实（写规格时的树状态，2026-11-28，`feat/v14-turn-tls` @ `d537e0ff`）

| 事实 | 位置 |
|---|---|
| `CryptoSuite::Sm4Gcm` 存在 | `src/modules/srtp/include/nimrtc/srtp/srtp.hpp:66` |
| `Sm4Gcm` → AES-128-CM 的 fail-open | `src/modules/srtp/src/srtp.cpp:64` |
| seam 枚举只有 4 个 AES 套件 | `src/plugins/include/nimrtc/plugins/srtp_backend.hpp:75` |
| 后端注册只有 `"libsrtp"` | `src/modules/srtp/src/srtp_plugin.cpp` |
| GmSSL 有 `sm4_gcm_encrypt/decrypt` | `src/third_party/gmssl/src/include/gmssl/sm4.h` |
| GmSSL 的 SM4-CTR **全 128 位递增**（不合 SRTP 语义） | `src/third_party/gmssl/src/src/sm4.c:211` |
| GmSSL DTLS 侧已能导出 60 字节 SRTP 密钥材料 | `src/modules/dtls/backends/gmssl/src/dtls_gmssl_session.cpp:220` |
| SRTP 侧**没有**任何 KDF 代码 | `src/modules/srtp/` 下 `grep -i kdf` 无命中 |

### 为什么 A6 与 A7 同一片

gap inventory §6.3.3 的原话：**「与 6.3.2 同一个 PR」**——
「a backend without vectors is not evidence」（v1.4-plan.md §11.4.1 A7 行）。
A6 单独交付只会得到一个**没人验证过**的国密后端，
而本项目的第一条硬约束就是「可追溯」：没有向量的密码学实现没有证据。

### 为什么是这个顺序（与 A1/A2 的关系）

本片写集 `src/modules/srtp/**` + `src/plugins/include/nimrtc/plugins/srtp_backend.hpp`，
与 A1/A2（`src/engine/src/engine_media.cpp` / `engine_impl.hpp`）**完全不相交**，
两组可并行。与 A8（`v1-gm-srtp-profile`）**共享** `srtp_backend.hpp`
与 `engine.hpp` 的配置面语义——见 §边界。

## 目标

1. **`plugins::SrtpCryptoSuite` 增加 `kSm4Gcm = 4`**（追加在末尾，已有四个值
   的名字、顺序、底层值不变）。该枚举是 `NIMRTC_API_UNSTABLE`，加值允许。
2. **新增 SM4-GCM SRTP 后端**（`srtp::Sm4GcmBackend` + `srtp::Sm4GcmBackendFactory`），
   实现 `plugins::ISrtpSessionBackend`，注册 id = `"gmssl-sm4"`。
3. **实现 RFC 3711 §4.3 的 SM4-CTR PRF**（ADR-081 §2）：
   计数器**只递增低 16 位**（mod 2^16），高 96 位固定为 IV。
   **不得**直接用 GmSSL 的 `sm4_ctr_encrypt_blocks` 当 PRF 用
   （它全 128 位递增，`sm4.c:211`）。
4. **实现 SM4-GCM 的 RTP / RTCP protect / unprotect**：
   nonce 构造按 ADR-081 §4（`salt XOR (SSRC‖index)`，96-bit）；
   tag 128 bit；AAD 为 RTP 头（含 CSRC）。
5. **消灭 fail-open**：`to_libsrtp_profile(CryptoSuite::Sm4Gcm)`
   返回保留值 `UINT32_MAX`（ADR-081 §6 方案 3），
   且该保留值**不得**漏进 libsrtp 后端 `to_lib_profile` 的 `default:` 分支。
   libsrtp 后端**已经**因 `suite_id_is_valid` 的 `≤3` 而拒绝 id 4，
   本片要钉住这个行为、并把错误信息改得能区分
   「不是 seam id」与「是 seam id 但本后端装不了」。
6. **测试向量（A7）**：
   - PRF 向量：用 **AES-CM PRF** 对照验证 ADR-081 §2 的结构
     （label / salt 排布 / key_id XOR master_salt 的取位），
     证明「结构」与 RFC 3711 一致，只是算法换成 SM4；
   - SM4-GCM 往返向量：protect → unprotect 恒等；
   - **显式的计数器回绕用例**：跨过第 65536 个包，
     断言计数器低 16 位回绕而高 96 位不变（ADR-081「Negative / risks」第二条）；
   - 错误 tag 被拒；RTCP 侧（SRTCP index / E 域）单独用例；
   - 全部向量**可复现**：规格写清生成规则，测试里的常量是钉死的。

## 与其它片的边界（本片**不做**）

- **不做** 引擎侧的 `srtp_profile` 配置面（A8 / `v1-gm-srtp-profile`）。
  本片**不碰** `src/engine/**` 的任何文件。引擎怎么选到本后端，
  由 A8 负责。A8 需要知道本后端的 id（`"gmssl-sm4"`），
  规格里已写死这个 id（§设计 三）。
- **不做** DTLS 侧 `use_srtp` 的 profile 协商（A8 的范围，
  见 ADR-081 §5 与「Open questions」第 2 条）。
  本片**只读** GmSSL DTLS 侧，不改它。
- **不做** `to_libsrtp_profile()` 的签名变更（ADR-081 §6 方案 3 是
  **保留值**，不改签名——改签名要升 `MAJOR`）。
- **不做** 与第三方国密产品的实际互通验证（ADR-081「Negative / risks」第一条）。
  本片交付的是**自洽的、可复现的**向量，不是与外部产品的互通证明。
  「互通证明」在本片的含义是：**本实现的两个实例之间互通**，
  且向量可被第三方按规格复现。

## 范围

写集（与版本计划 `versions/plan-1795166129234.json` 的 v6 一致）：

- `src/modules/srtp/**`
- `src/plugins/include/nimrtc/plugins/srtp_backend.hpp`
- `tests/acceptance/v1-gm-srtp-backend/**`
- `specs/slices/v1-gm-srtp-backend.md`
- `docs/adr/ADR-081-sm4-gcm-srtp-profile.md`
- `CHANGELOG.md`

只读参考（本片不改）：

- 只读 `docs/adr/ADR-081-sm4-gcm-srtp-profile.md` —— **本片的语义真源**。
  （它在写集里是因为若实施中发现 ADR 有错，要**先改 ADR 再改代码**。）
- 只读 `src/third_party/gmssl/src/include/gmssl/sm4.h` —— `sm4_gcm_encrypt/decrypt`、
  `sm4_ctr_encrypt_blocks`、`SM4_KEY`。
- 只读 `src/third_party/gmssl/src/src/sm4.c` —— 确认计数器语义（§目标.3 的依据）。
- 只读 `src/modules/dtls/backends/gmssl/src/dtls_gmssl_session.cpp` ——
  `derive_srtp_keys()`，master key/salt 的来源。
- 只读 `src/modules/srtp/src/libsrtp_backend.cpp` —— 现有后端的形状参考。
- 只读 `src/plugins/include/nimrtc/plugins/srtp_backend.hpp` 的**接口**部分 ——
  本片**只加枚举值**，不改任何虚函数签名。
- 只读 `src/engine/**` —— A1/A2/A8 的写集。
- 只读 `RELEASING.md` §1.1、`scripts/api_freeze_scan.js`、
  `scripts/check_api_manifest.py`。

> 若实施中发现必须改 `src/engine/**` 或 `src/modules/dtls/**`，
> **停下来**写 ADR，或把该部分挪到 A8。不得借机扩范围。

## 设计

### 一、目录与命名

沿用 DTLS 侧 GmSSL 后端的形状（`src/modules/dtls/backends/gmssl/`）：

```
src/modules/srtp/
  include/nimrtc/srtp/
    sm4gcm_backend.hpp      # 新增：Sm4GcmBackend + Sm4GcmBackendFactory
    libsrtp_backend.hpp     # 不改
  src/
    sm4gcm_backend.cpp      # 新增：后端实现（PRF + protect/unprotect）
    srtp_plugin.cpp         # 改：条件注册 "gmssl-sm4" 工厂
    srtp.cpp                # 改：SM4-GCM 的 libsrtp 映射改为显式失败
    CMakeLists.txt          # 改：条件源文件 + GmSSL 链接
```

**后端 id = `"gmssl-sm4"`**（不是 `"gmssl"`）。理由：`"gmssl"` 已被
DTLS 后端占用，且 SRTP 与 DTLS 的「gmssl」含义不同
（一个是国密 SRTP 后端，一个是 TLCP 握手）。A8 按这个名字选。

**构建开关**：新增 `option(NIMRTC_ENABLE_SRTP_SM4_GCM ... OFF)`，
与 DTLS 侧的 `NIMRTC_ENABLE_DTLS_GMSSL`（默认 OFF）同构。
默认构建产物不变——这是 ADR-013 决策 3 的同一条纪律。
启用时定义 `NIMRTC_HAS_SRTP_SM4_GCM=1`，链接 vendored GmSSL
（`src/third_party/gmssl/src`，`nimrtc_link_gmssl()` helper 已存在于
`cmake/NimRTCVendored.cmake`）。

> **GmSSL 是 submodule**：实施前先确认 `src/third_party/gmssl/src`
> 已 checkout（当前是 populated 的，pin v3.2.0）。若 CI 上是空的，
> 本片的编译腿需要 `git submodule update --init`。

### 二、seam 枚举与 fail-open 的处理

`src/plugins/include/nimrtc/plugins/srtp_backend.hpp:75`：

```cpp
enum class NIMRTC_API_UNSTABLE SrtpCryptoSuite : std::uint32_t {
    kAes128CmSha1_80 = 0,
    kAes128CmSha1_32 = 1,
    kAes128Gcm_128   = 2,
    kAes256CmSha1_80 = 3,
    kSm4Gcm          = 4,   // 新增，追加在末尾
};
```

**The libsrtp side already has the fail-closed mechanism, and it already
rejects id 4.** `src/modules/srtp/src/libsrtp_backend.cpp:64`:

```cpp
bool suite_id_is_valid(std::uint32_t suite_id) noexcept {
    return suite_id <= 3u;
}
```

So once `kSm4Gcm = 4` exists, `suite_id_is_valid(4)` is **false** and
`create_context()` returns `InvalidArgument`
("SRTP backend: invalid suite id 4 (expected a plugins::SrtpCryptoSuite
value 0..3)"). **The libsrtp backend does not need a new SM4 branch to be
safe** — it is fail-closed by construction.

**But three things still must change**, because "rejected by the range check"
is not the same as "rejected for the right reason":

1. **The range check's error message** says "expected a value 0..3" —
   after this slice, 4 is a *valid seam value* that this particular
   backend cannot install. The message must distinguish
   "not a seam id" from "a seam id libsrtp cannot install"
   (compare `suite_is_supported()`, which already exists at
   `libsrtp_backend.cpp:71` for exactly this reason — it distinguishes
   "recognised but not installable" for AES-128-GCM).
2. **`to_libsrtp_profile(CryptoSuite::Sm4Gcm)`** currently returns
   `srtp_profile_aes128_cm_sha1_80` (`src/modules/srtp/src/srtp.cpp:64`) —
   **the fail-open still exists on this public API**, even though the
   backend itself is safe. It must return the **reserved value**
   `UINT32_MAX` (ADR-081 §6 option 3), named by a `constexpr` in the
   header so callers can check it. **The signature does not change**
   (changing it = `MAJOR`).
3. **`to_lib_profile`** in `libsrtp_backend.cpp:84` has
   `default: return srtp_profile_aes128_cm_sha1_80;` —
   if the reserved-value check is done *after* this call rather than
   *before* it, id 4 lands in `default:` and gets AES-128-CM.
   **The check must come first.**

> **This distinction matters.** The backend path is already fail-closed;
> what this slice removes is the *public-API* fail-open
> (`to_libsrtp_profile` returning AES for SM4) and the possibility of
> the reserved value leaking into `to_lib_profile`'s `default:` branch.

**这条是本片最重要的安全性要求。** 今天「声明 SM4-GCM 但实际保护 AES」
的路径必须消失。理由见 ADR-081 §3。

### 三、PRF 实现（ADR-081 §2）

RFC 3711 §4.3.3 的 AES-CM PRF 结构，算法换成 SM4：

```
x = key_id XOR master_salt          # key_id = <label> || r
PRF_n(k_master, x) = 前 n 字节 of
    SM4-CTR(k_master, IV = x 的低 16 位当作计数器起点, 高 96 位固定)
```

**计数器语义（必须自己实现）**：

```
输入：master_key[16], master_salt[14], label(8bit), key_derivation_rate r,
      输出长度 n
步骤：
  key_id = (label << 48) | (r & 0xFFFFFFFFFFFF)      // 56 bit
  x      = key_id XOR master_salt                     // 右对齐
  IV     = x 的低 16 位作为计数器初值，其余 96 位固定
  产出：反复 SM4-encrypt(IV)，每次之后 IV 的低 16 位 ++（mod 2^16），
        拼接直到 n 字节
```

**为什么不能直接用 GmSSL 的 `sm4_ctr_encrypt_blocks`**：
它的 `ctr_incr`（`sm4.c:211`）是**全 128 位递增**。
RFC 3711 要的是**只有低 16 位 mod 2^16 递增**，高 96 位固定为 IV。
两者在第 65536 个包之后分道扬镳——见 ADR-081 §1.3。
所以：可以用 GmSSL 的 `sm4_encrypt` 做**单块加密**，
但**计数器递增必须自己写**。

> **这是本片最容易写错、且错了最难发现的地方。**
> 症状是「互通失败」而不是「报错」，且要到第 65536 个包才暴露
> （即几分钟后才断流）。§验收标准 三.3 要求有**显式的回绕用例**。

**label 分配**（RFC 3711 §4.3.3）：

| 用途 | label | n |
|---|---|---|
| 加密密钥 `k_e` | `0x00` | 16 |
| 认证密钥 `k_a` | `0x01` | 16（AEAD 下不需要单独派生，但保留定义） |
| 加盐密钥 `k_s` | `0x02` | 14 |

AEAD 套件下 `k_a` 不参与（GCM 自带认证），但 `k_s` 需要。

### 四、GCM nonce 与 AAD（ADR-081 §4）

```
nonce（12 字节）= k_s XOR (SSRC << 64) XOR (packet_index << 16)
```
其中 `packet_index` 是 48 位的 `ROC || SEQ`（RFC 3711 §3.3.1）。
结构与 RFC 7714 §9.1 的 AES-128-GCM 一致。

- **AAD**：RTP 头（含 CSRC 列表，但不含加密部分）——RFC 7714 §9.1。
- **RTCP**：按 RFC 7714 §9.2，SRTCP 的 `E || SRTCP index` 参与 nonce/AAD 构造。
- **tag**：128 bit。

**ROC / rollover**：SRTP 的 48 位包索引含 ROC（rollover counter）。
libsrtp 后端已经处理了 ROC（`current_roc()` 在 seam 上），
本后端必须**同样处理**：包索引跨过 `2^16` 时 ROC 加一。
本片**不实现** rekey（key_derivation_rate 固定 0，ADR-081 §1）。

### 五、测试向量（A7）的生成规则

**要求：向量可被第三方按本规格复现。** 因此规格里写清规则，
测试里的常量是钉死的期望值。

| 向量 | 内容 | 断言 |
|---|---|---|
| V1 PRF 结构 | 用 **AES-CM PRF**（RFC 3711 §4.3.3）跑同一组输入，与 §三 的取位规则逐字节比对 | 证明「结构」与 RFC 一致 |
| V2 SM4 PRF | 上述输入换成 SM4-CTR PRF，钉死期望输出 | 证明 SM4 侧实现符合本规格 |
| V3 计数器回绕 | 连续派生跨越第 65536 个计数器值，断言低 16 位回绕、高 96 位不变 | **显式回绕用例** |
| V4 RTP 往返 | SM4-GCM protect → unprotect 恒等；改一个 tag 字节 → unprotect 失败 | 往返 + 拒错 tag |
| V5 nonce 构造 | 已知 SSRC / index → 钉死 nonce 字节 | nonce 构造正确 |
| V6 RTCP | SRTCP index / E 域参与构造 | RTCP 路径独立 |
| V7 fail-open 已死 | `to_libsrtp_profile(Sm4Gcm) == UINT32_MAX`，且 libsrtp 后端对 id 4 返回失败 | fail-open 消失 |
| V8 保留值 | `to_libsrtp_profile(CryptoSuite::Sm4Gcm) == UINT32_MAX` | 契约一致 |

**V1 是关键**：因为没有 SM4-GCM 的现成标准向量（ADR-081 §1.1），
所以「结构正确性」只能靠**与 AES-CM PRF 同构对照**来证明。
如果 V1 失败，说明取位规则错了，V2 也就没有意义。

> **互通的诚实表述**：V4 证明的是**本实现自洽**（两个实例之间）。
> 它**不**证明与第三方国密产品互通——那取决于对方是否实现了
> ADR-081 的同一套语义（ADR-081「Open questions」第 1 条）。
> 规格与 `CHANGELOG` 都**不得**把它写成「国密 SRTP 互通已验证」。

### 六、验收测试的落法

`tests/acceptance/v1-gm-srtp-backend/acceptance.test.cjs`，
沿用 `tests/acceptance/v1-gm-srtp-suite/acceptance.test.cjs` 的形状：

- 静态断言：枚举值存在、`Sm4Gcm` 的 fail-open 分支已被显式失败取代
  （扫 `src/modules/srtp/src/` 的代码，找 `Sm4Gcm` 的 case 里
  **不得**出现 `srtp_profile_aes128_cm_sha1_80`）、
  `gmssl-sm4` 的工厂被注册、`CHANGELOG` 有条目、规格的实施发现已填。
- 真跑：`scripts/api_freeze_scan.js`、`scripts/check_api_manifest.py`、
  `ctest -R 'Srtp|srtp|sm4'`。
- 判据 4（编译无新告警）与全量 `build + ctest` 由门禁②的腿覆盖，
  验收文件断言结构与注册。

## 验收标准

### 一、seam 契约

1. `plugins::SrtpCryptoSuite` 含 `kSm4Gcm`，底层值 **4**；
   已有四个值的名字、顺序、底层值不变。
2. `scripts/api_freeze_scan.js` 通过，`kSm4Gcm` 被正确分类
   （**新增**符号，非破坏性）。
3. `scripts/check_api_manifest.py` 通过。
4. `plugins::ISrtpSessionBackend` 的**虚函数签名一个都没改**
   （`git diff` 该头文件只有枚举体新增）。

### 二、fail-open 已死（最高优先级）

5. libsrtp 后端收到 `suite_id == kSm4Gcm` 时**返回失败**，
   不得返回成功、不得保护成 AES-128-CM。
   （现状核实：libsrtp 后端**已经**因 `suite_id_is_valid` 的 `≤3`
   而拒绝 id 4 —— 判据 5 要钉住的是**这个行为不被回归**，
   并把错误信息改得能区分「不是 seam id」与「是 seam id 但本后端装不了」。）
6. `to_libsrtp_profile(CryptoSuite::Sm4Gcm)` 返回保留值 `UINT32_MAX`。
7. **`grep` 断言**：`src/modules/srtp/src/` 里 `Sm4Gcm` 的
   `case` 分支**不含** `srtp_profile_aes128_cm_sha1_80`。
8. 有单元测试钉住判据 5–7（不是只有 grep）。
9. **保留值不得漏进 `to_lib_profile` 的 `default:` 分支**——
   即 libsrtp 后端对 id 4 的拒绝发生在**转 profile 之前**，
   错误信息指向「不支持」而不是「profile 转换」。

### 三、PRF 正确性

10. **V1**：PRF 的取位规则与 RFC 3711 §4.3.3 的 AES-CM PRF
    **逐字节同构**（用 AES 跑同一组输入作对照）。
11. **V2**：SM4 PRF 的钉死向量通过。
12. **V3**：**显式的计数器回绕用例**通过——
    低 16 位回绕、高 96 位不变。
13. PRF **不使用** GmSSL 的 `sm4_ctr_encrypt_blocks` 作为
    「带 SRTP 语义」的调用（计数器递增自己写）；
    单元测试能区分「全 128 位递增」与「mod 2^16 递增」两种实现。

### 四、加解密行为

14. V4：RTP protect → unprotect 恒等；篡改 tag 后 unprotect **失败**。
15. V5：nonce 构造的钉死向量通过。
16. V6：RTCP / SRTCP 路径有独立用例通过。
17. tag 长度为 **128 bit**。
18. ROC 跨 `2^16` 时包索引正确递增（有跨界的用例）。

### 五、构建与集成

19. `NIMRTC_ENABLE_SRTP_SM4_GCM` **默认 OFF**；默认构建产物
    **不含** SM4-GCM 后端（`ctest` 默认腿不跑 SM4 用例）。
20. `NIMRTC_ENABLE_SRTP_SM4_GCM=ON` 时构建通过，
    `"gmssl-sm4"` 工厂出现在 `PluginRegistry::list_srtp_backends()` 里。
21. **默认配置（不设任何新字段）行为逐字节不变**——
    全量 `ctest` 绿，且现有 AES 套件的向量测试不受影响。

### 六、文档

22. `CHANGELOG.md` 有条目，且**如实**描述：
    写「新增 SM4-GCM SRTP 后端（自有 profile `SRTP_SM4_GCM`，
    见 ADR-081）」，
    **不得**写成「国密 SRTP 互通已验证」或「符合 GM/T 标准」。
23. `docs/adr/ADR-081-sm4-gcm-srtp-profile.md` 的
    「Open questions」第 1 条（互通对象是谁）**已由 owner 回答**
    或**已记为未决**——若未决，`CHANGELOG` 与本规格必须显式说明
    「互通对象未定，向量仅证明实现自洽」。
24. 本规格的「实施发现」章节已填。

## 归属

**`version/v6`**（v6 定位：Gate A 收尾，dependsOn `v5`）。
`v5` 已于 2026-11-28 交付（tag `plan-1795166129234/v5`）。

**前置**：
- A5（`v1-gm-srtp-suite`）已交付于 `v5` —— 提供了 `CryptoSuite::Sm4Gcm`。
- A3/A4（`RtcpProcessor` / `TransportManager` 协作类）已交付于 `v5`。

**并行关系**：
- 与 **A1 / A2**（`v1-video-pipeline-collaborator` /
  `v1-audio-pipeline-collaborator`）：写集**完全不相交**，
  可并行（A1/A2 内部因共享 `engine_media.cpp` 而串行）。
- 与 **A8**（`v1-gm-srtp-profile`）：**有交集**
  （`src/plugins/include/nimrtc/plugins/srtp_backend.hpp`）。
  **A8 的实现依赖本片的枚举值与后端 id**，故本片与 A8
  **应串行或由同一片承载**；若并行，必须约定 A8 先于 A8 起跑。
  最省事的排法：**本片先落，A8 后落**。
  详见 `docs/plan/v1.4-plan.md` §11.4.4。

**交接给 A8 的三样东西**（A8 规格直接引用）：
1. 后端 id = `"gmssl-sm4"`；
2. wire profile 名 = `"SRTP_SM4_GCM"`；
3. `EngineConfig::srtp_profile` 的取值语义见 ADR-081 §5。

## 实施发现

（实施结束时填写。）
