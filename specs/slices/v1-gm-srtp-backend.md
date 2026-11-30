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
   PRF 的 **IV 固定为 `x * 2^16`**（低 16 位恒为 0），
   按 RFC 3711 §4.3.3 的 AES-CM 语义连续取块。
   **不得**把 GmSSL 的 `sm4_ctr_encrypt_blocks` 当 PRF 用
   （它接受任意初始 ctr，不区分「固定 IV + 计数器」）。
   **理由的修正说明见 ADR-081 §1.3 / §2 的「修正记录（2026-11-28）」**
   —— 原先写的「mod-2^16 计数器 / 第 65536 个包分道扬镳」**不适用于 PRF**。
4. **实现 SM4-GCM 的 RTP / RTCP protect / unprotect**：
   nonce 构造按 **RFC 7714 §8.1**（`salt[12] XOR (0x0000‖SSRC‖ROC‖SEQ)`，
   96-bit，salt 是 **12 字节**）；tag 128 bit；AAD 为 RTP 头（含 CSRC）。
   SRTCP 侧按 RFC 7714 §9.1（`0x0000‖SSRC‖0x0000‖E_bit‖SRTCP_index[31]`）。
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
   - **PRF 与包序号无关**：`key_derivation_rate = 0` → `r` 恒为 0 →
     派生只做一次 → **PRF 的计数器不受包序号影响**。
     这**取代**原先的「计数器回绕」用例（见 §三 的修正说明）；
   - **nonce 构造的钉死向量**：用 RFC 7714 §16.1 的官方测试向量
     （salt = `517569642070726f2071756f`，SSRC = `5501a0b2`，SEQ = `f17b`，
     期望 IV = `51753c6580c2726f20718414`）**做同构对照** ——
     把 AES-GCM 换成 SM4-GCM，其余完全一样；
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
- **不做** DTLS 侧 SRTP 密钥导出的**长度**改动 —— 但它**是本片的前置**。
  见下方「DTLS 侧密钥导出长度」一节。
- **不做** `to_libsrtp_profile()` 的签名变更（ADR-081 §6 方案 3 是
  **保留值**，不改签名——改签名要升 `MAJOR`）。
- **不做** 与第三方国密产品的实际互通验证（ADR-081「Negative / risks」第一条）。
  本片交付的是**自洽的、可复现的**向量，不是与外部产品的互通证明。
  「互通证明」在本片的含义是：**本实现的两个实例之间互通**，
  且向量可被第三方按规格复现。

### DTLS 侧密钥导出长度（本片的前置条件，写在 A8）

ADR-081 §1 原先决定「master salt 仍是 14 字节，DTLS 侧不用改」。
**核实后这条被推翻**（ADR-081 §附录 A.5）：
GCM 系的 SRTP profile 用 **12 字节** master salt
（RFC 7714 Table 2：`cipher_salt_length` = 96 bits），
所以 DTLS-SRTP 的导出长度是 `2 * (16 + 12) = 56` 字节，
**不是** AES-CM profile 的 60 字节。

- **本片的 SRTP 侧按 12 字节 master salt 实现**，
  并在 seam 上按 12 字节消费（`init_outbound` / `init_inbound`
  的 `master_salt` 长度由本后端校验：SM4-GCM 必须是 12，
  长度不对 → `InvalidArgument`，**不静默接受 14**）。
- **DTLS 侧的 60 → 56 改动** —— 原写在这里说「落在 A8」，
  **这一条已经被 A8a 做掉了**（2026-11-30 核实）：
  - `src/modules/dtls/include/nimrtc/dtls/dtls_types.hpp` 的
    `srtp_master_salt_len()` 现在**按 profile** 返回长度，
    `SrtpProfile::Sm4Gcm` → **12**（GCM 系 = RFC 7714 Table 2 的 96 bit）；
  - `src/modules/dtls/backends/gmssl/src/dtls_gmssl_session.cpp` 的
    `derive_srtp_keys()` 现在用 `srtp_master_salt_len(profile)` 取长度，
    **不再**固定 60 字节；`SrtpProfile::Sm4Gcm` → 导出 **56** 字节。
  所以**本片没有这个前置依赖了**，也不需要碰 `src/modules/dtls/**`
  （那仍然是 A8b 的写集）。
- **本片的测试不依赖 DTLS 侧**：
  seam 直接吃 master key/salt，
  所以 A6 可以独立交付、独立测试。

> **若 owner 决定不改 DTLS 侧**（例如「SM4-GCM 只在两侧都是 NimRTC
> 且配置一致」的部署里可用、且沿用 14 字节 salt），
> 那本片的 `n_s` 要改回 14、GCM 的 nonce 要另想办法凑到 12 字节 ——
> **那会与 RFC 7714 的结构脱钩**，需要重新走 ADR。
> **本片按 ADR-081 的修正后决定走 12 字节。**

## 范围

写集（与版本计划 `versions/plan-1795166129234.json` 的 v6 一致）：

- `src/modules/srtp/**`
- `src/plugins/include/nimrtc/plugins/srtp_backend.hpp`
- `tests/acceptance/v1-gm-srtp-backend/**`
- `tests/test_api_classification.cpp` —— **新增**（2026-11-30）：公共头
  数量基线从 198 抬到 199（本片新增了一个公共头
  `sm4gcm_backend.hpp`）。ADR-015 的分类扫描要求「新增公共头的
  **同一个 PR** 里抬基线」，否则 `test_api_classification` 会红。
  只改 `kBaselineHeaderCount` 一个常量。
- `docs/api/public_headers.manifest` —— **新增**（2026-11-30）：
  公共头清单，同理由 `scripts/check_api_manifest.py` 把关。
- `specs/slices/v1-gm-srtp-backend.md`
- `docs/adr/ADR-081-sm4-gcm-srtp-profile.md`
- `CHANGELOG.md`
- `CMakeLists.txt` —— **新增**（2026-11-30）：`NIMRTC_ENABLE_SRTP_SM4_GCM`
  选项的声明处。与 DTLS 侧的 `NIMRTC_ENABLE_DTLS_GMSSL` 同构 ——
  选项必须在根 `CMakeLists.txt` 里声明（**不是**在
  `src/modules/srtp/CMakeLists.txt` 里），因为
  `src/third_party` 的 GmSSL wrapper 要读它来决定
  「建 vendored 静态库还是留一个空 stub」。
  依据：`CMakeLists.txt:137`（`NIMRTC_ENABLE_DTLS_GMSSL` 的声明）
  与 `CMakeLists.txt:356`（`add_subdirectory(src/third_party)`）。

> **写集变更记录（2026-11-30，冻结前补齐）**
>
> 原写集漏了 `CMakeLists.txt` —— 本片要新增一个构建选项，
> 而选项的声明处就是根 `CMakeLists.txt`。
> **写集是「本片允许改动的边界」（C9），漏登记 = 真实改动落在边界之外。**
> 其余路径（`src/modules/srtp/**`）已覆盖 `src/modules/srtp/CMakeLists.txt`。

> **写集变更记录（2026-11-30，实施中追加）**
>
> 实施时发现两处**必须**改的 GmSSL 接线，原写集把它们当只读了：
>
> - `cmake/NimRTCVendored.cmake` —— `nimrtc_link_gmssl()` 原来
>   **无条件**设 `NIMRTC_HAS_DTLS_GMSSL=1`。本片是 SRTP-only 构建
>   （`NIMRTC_ENABLE_SRTP_SM4_GCM=ON`、`NIMRTC_ENABLE_DTLS_GMSSL=OFF`）时，
>   那个 define 会让 DTLS 模块注册一个**根本没被编译进去**的
>   DTLS 工厂。改法：define 由**选项**推导，不是由「有没有链 GmSSL」推导。
> - `src/third_party/gmssl/CMakeLists.txt` —— 同理：
>   wrapper 只看 `NIMRTC_ENABLE_DTLS_GMSSL` 决定「建 vendored 静态库
>   还是留一个空 stub」。SRTP-only 构建会链到空 stub，
>   编译报 `sm4_gcm_encrypt` 未定义。改法：两个选项**任一**为 ON
>   就建 vendored 库；`NIMRTC_HAS_DTLS_GMSSL` 同样由选项推导。
>
> 这两处**不是**「顺手改的」——不改就编不过（SRTP-only 构建），
> 或者会让 SRTP-only 构建注册不存在的 DTLS 后端。
>
> **第三处追加（2026-11-30，实施末尾）**：
>
> - `tests/test_api_classification.cpp` —— 本片新增了**一个公共头**
>   （`src/modules/srtp/include/nimrtc/srtp/sm4gcm_backend.hpp`），
>   公共头总数从 198 变成 199。ADR-015 的分类扫描钉死了基线，
>   不抬基线 `test_api_classification` 就红。**只改一个常量**
>   （`kBaselineHeaderCount`），不碰扫描逻辑。
> - `docs/api/public_headers.manifest` —— 同一件事的清单侧；
>   由 `scripts/check_api_manifest.py` 把关（用 `--write` 重新生成）。
>
> `src/third_party/gmssl/src/`（submodule 本体）**仍不进写集** ——
> 本片只**调用** GmSSL 的 SM4 / SM4-GCM 原语，不改它。
> A8a 已经通过 `src/third_party/gmssl/patches/**` 改过它，
> 那部分不在本片。

只读参考（本片不改）：

- 只读 `docs/adr/ADR-081-sm4-gcm-srtp-profile.md` —— **本片的语义真源**。
  （它在写集里是因为若实施中发现 ADR 有错，要**先改 ADR 再改代码**。）
- 只读 `src/third_party/gmssl/src/include/gmssl/sm4.h` —— `sm4_gcm_encrypt/decrypt`、
  `sm4_ctr_encrypt_blocks`、`SM4_KEY`。
- 只读 `src/third_party/gmssl/src/src/sm4.c` —— 确认计数器语义（§目标.3 的依据）。
- 只读 `src/third_party/gmssl/src/src/sm4_gcm.c` —— SM4-GCM 的一次性接口实现
  （`sm4_gcm_encrypt` / `sm4_gcm_decrypt` 的真实语义与参数顺序）。
- 只读 `src/third_party/gmssl/src/src/ghash.c` —— GHASH 的实现（SM4-GCM 依赖它）。
- 只读 `src/third_party/gmssl/src/include/gmssl/ghash.h` —— GHASH 的公开接口。
- 只读 `src/modules/dtls/backends/gmssl/src/dtls_gmssl_session.cpp` ——
  `derive_srtp_keys()`，master key/salt 的来源。
  **注意（2026-11-30 核实）**：它**已经**按 profile 取 salt 长度了
  （`srtp_master_salt_len(profile)`），A8a 已把 `Sm4Gcm` 的
  master salt 定为 12 字节（`src/modules/dtls/include/nimrtc/dtls/dtls_types.hpp`
  的 `srtp_master_salt_len()`），所以本片**不再**有 60→56 的前置依赖。
  见 §「DTLS 侧密钥导出长度」。
- 只读 `src/modules/dtls/include/nimrtc/dtls/dtls_types.hpp` ——
  `srtp_master_salt_len()` / `srtp_keying_material_len()`（12 字节 salt 的依据）。
- 只读 `src/modules/srtp/src/libsrtp_backend.cpp` —— 现有后端的形状参考。
- 只读 `src/modules/srtp/include/nimrtc/srtp/libsrtp_backend.hpp` ——
  现有后端的接口形状参考。
- 只读 `src/modules/srtp/include/nimrtc/srtp/srtp.hpp` ——
  `srtp::CryptoSuite`（**本片不改它**；A5 已加了 `Sm4Gcm` 这个枚举值）。
- 只读 `src/plugins/include/nimrtc/plugins/srtp_backend.hpp` 的**接口**部分 ——
  本片**只加枚举值**，不改任何虚函数签名。
- 只读 `src/engine/**` —— A1/A2/A8b 的写集。
  A8b 已经把 wire profile 名 `SRTP_SM4_GCM` ↔ 后端 id `"gmssl-sm4"`
  ↔ `srtp::CryptoSuite::Sm4Gcm` ↔ `dtls::SrtpProfile::Sm4Gcm` 的对照表
  落成代码了（`src/engine/src/engine_srtp_profile.cpp`），
  **本片必须与它对齐**（那个 id 与套件值必须真的可用）。
- 只读 `src/engine/src/engine_srtp_profile.cpp` —— 上面那份对照表的落点。
- 只读 `src/engine/src/engine_media.cpp` —— A1/A2 的写集，本片不碰。
- 只读 `docs/plan/post-v1.4-gap-inventory.md` —— A6/A7 的需求出处。
- 只读 `docs/plan/v1.4-plan.md` —— §11.4.4 的 Gate A 判据出处。
- 只读 `versions/plan-1795166129234.json` —— 版本计划（写集的出处）。
- 只读 `RELEASING.md` §1.1。
- 只读 `scripts/api_freeze_scan.js`。
- 只读 `scripts/check_api_manifest.py` —— 公开面扫描的只读工具。
- 只读 `cmake/NimRTCVendored.cmake` —— `nimrtc_link_gmssl()` helper 的位置
  （本片**只调用**它，不改它）。
- 只读 `CHANGELOG` —— 判据 22 里的**不带扩展名**的写法
  （全路径 `CHANGELOG.md` **在**本片写集里，本片要改它）。

> **只读参考（续）：正文里以裸文件名出现的路径**
>
> 门禁按**路径**判覆盖，裸名与全路径是两条不同的路径，所以裸名也要在这里
> 登记一次 —— 否则同一份文件会因为「写法不同」而被判成两件事。

- 只读 `engine_media.cpp` —— 正文里 A1/A2 写集的写法。
- 只读 `engine_impl.hpp` —— 正文里 A1/A2 写集的写法。
- 只读 `engine.hpp` —— 正文里 A8b 写集的写法。
- 只读 `v1.4-plan.md` —— 正文里的裸名写法（全路径在上面的只读清单里）。
- 只读 `check_api_manifest.py` —— 判据 3 里的裸名写法
  （全路径 `scripts/check_api_manifest.py` 在上面的只读清单里）。
- 只读 `sm4gcm_backend.hpp` —— §设计 一里**本片要新建**的文件名。
  它**在**本片写集里（`src/modules/srtp/**` 覆盖它），本片要改它。
- 只读 `sm4gcm_backend.cpp` —— 同上，**在**写集里，本片要改它。
- 只读 `tests/acceptance/v1-gm-srtp-suite/acceptance.test.cjs` ——
  §设计 六里「沿用的形状」那份参考（全路径在本片写集里的是
  `tests/acceptance/v1-gm-srtp-backend/**`，那是**另一个**目录）。
- 只读 `tests/acceptance/v1-gm-srtp-backend/acceptance.test.cjs` ——
  §设计 六里本片要**新建**的验收测试文件名。
  它**在**本片写集里（`tests/acceptance/v1-gm-srtp-backend/**` 覆盖它）。
- 只读 `srtp_backend.hpp` —— §设计 二里 seam 头文件的**裸名**写法
  （全路径 `src/plugins/include/nimrtc/plugins/srtp_backend.hpp`
  **在**本片写集里，本片要改它）。
- 只读 `libsrtp_backend.hpp` —— §设计 一里的**裸名**写法
  （全路径 `src/modules/srtp/include/nimrtc/srtp/libsrtp_backend.hpp`
  在上面的只读清单里）。
- 只读 `srtp_plugin.cpp` —— §设计 一里的**裸名**写法
  （全路径 `src/modules/srtp/src/srtp_plugin.cpp` 在本片写集里，
  本片要改它）。
- 只读 `srtp.cpp` —— §设计 一里的**裸名**写法
  （全路径 `src/modules/srtp/src/srtp.cpp` 在本片写集里，本片要改它）。
- 只读 `CMakeLists.txt` —— §设计 一里的**裸名**写法
  （全路径 `CMakeLists.txt` **在**本片写集里，本片要改它）。
- 只读 `specs/slices/v1-gm-srtp-backend.md` —— 本规格自己的路径写法
  （全路径**在**本片写集里，本片要改它）。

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
    SM4-CTR(k_master, IV = x * 2^16)
```

**PRF 语义（必须自己实现）**：

```
输入：master_key[16], master_salt[12], label(8bit), key_derivation_rate r,
      输出长度 n
步骤：
  key_id = (label << 48) | (r & 0xFFFFFFFFFFFF)      // 56 bit
  x      = key_id XOR master_salt                     // 右对齐
  IV     = x * 2^16                                   // 低 16 位恒为 0
  产出：反复 SM4-encrypt(IV)，每次之后 IV ++（128 位递增，RFC 3711 §4.1.1），
        拼接直到 n 字节
```

**为什么不能直接用 GmSSL 的 `sm4_ctr_encrypt_blocks`**：
RFC 3711 §4.3.3 规定 PRF 的 **IV 固定为 `x * 2^16`**（低 16 位恒为 0），
然后按 AES-CM 的语义连续取块。
GmSSL 的 `sm4_ctr_encrypt_blocks`（`sm4.c:219`）接受**任意初始 ctr**
并从它开始连续加密 —— 它**不区分**「固定 IV + 计数器」与「初始 ctr」。
所以：可以用 GmSSL 的 `sm4_encrypt` 做**单块加密**，
但**初始 counter 必须自己填成 `x * 2^16`**。

> **修正说明（2026-11-28）**：本节原先写「计数器只递增低 16 位（mod 2^16），
> 高 96 位固定为 IV」，并说「两者在第 65536 个包之后分道扬镳」，
> 还要求「显式的回绕用例」。**那三条都不成立**：
> - RFC 3711 §4.1.1 的 AES-CM 计数器**本来就是 128 位递增**
>   （`E(k,IV) || E(k,IV+1 mod 2^128) || ...`）；
> - 「mod 2^16」约束的是**同一 IV 下最多 2^16 块**（§4.1.1 的密钥流复用防护），
>   针对**加密 RTP 负载**，不是 PRF；
> - PRF 只派生 1~2 个块，且 `key_derivation_rate = 0` 时**只派生一次**，
>   计数器与包序号**无关**。
>
> 所以「回绕用例」**测不到它想测的东西** —— 它会永远通过，
> 却证明不了任何事。**已替换为「PRF 与包序号无关」用例**（见 §目标 6）。
> 详见 ADR-081 §附录 A.4。

**label 分配**（RFC 3711 §4.3.3）：

| 用途 | label | n |
|---|---|---|
| 加密密钥 `k_e` | `0x00` | 16 |
| 认证密钥 `k_a` | `0x01` | 16（AEAD 下不需要单独派生，但保留定义） |
| 加盐密钥 `k_s` | `0x02` | **12** |

AEAD 套件下 `k_a` 不参与（GCM 自带认证），但 `k_s` 需要。

> **`n_s` 从 14 改成 12 的原因**：master salt 是 **12 字节**（ADR-081 §1
> 的修正记录），而 `k_s` 是从 master salt 派生的**同长度**会话 salt。
> RFC 7714 Table 2：AEAD_AES_128_GCM 的 `cipher_salt_length` = 96 bits。
> GCM 的 12 字节 nonce 直接由 12 字节 salt 异或得到，
> **salt 必须是 12 字节**。
> 这同时意味着 **DTLS 侧的密钥导出长度要变**（见 §设计 五）。

### 四、GCM nonce 与 AAD（ADR-081 §4）

**SRTP nonce（RFC 7714 §8.1）**：

```
nonce（12 字节）= salt[12] XOR (0x0000 || SSRC[4] || ROC[4] || SEQ[2])
```

即：2 字节 0、4 字节 SSRC、4 字节 ROC、2 字节 SEQ，
逐字节 XOR 到 12 字节 salt 上。

> **修正说明（2026-11-28）**：本节原先写
> `nonce = k_s XOR (SSRC << 64) XOR (packet_index << 16)`，
> 并称「结构与 RFC 7714 §9.1 的 AES-128-GCM 一致」。
> **那个公式是 RFC 3711 §4.1.1 的 AES-CM IV 公式，不是 GCM 的。**
> 用错公式会让 **SEQ 不参与 nonce**（低 16 位恒为 0），
> 同一 ROC 下的 65536 个包只靠 32 bit 区分 nonce ——
> **GCM 的密钥流复用**，是静默削弱保护强度，不是互通问题。
>
> 用 RFC 7714 §16 的官方测试向量实算：
> salt = `517569642070726f2071756f`，SSRC = `5501a0b2`，SEQ = `f17b`
> - RFC 7714 §8.1 公式 → `51 75 3c 65 80 c2 72 6f 20 71 84 14` ✅ 与 RFC 印出的一致
> - 原公式 → `04 74 c9 d6 20 70 72 6f d1 0a 75 6f` ❌
>
> 详见 ADR-081 §附录 A.6。

**SRTCP nonce（RFC 7714 §9.1）**：

```
nonce（12 字节）= salt[12] XOR (0x0000 || SSRC[4] || 0x0000 || E_bit || SRTCP_index[31])
```

`E_bit` 是 SRTCP 的加密标志，**位于第 9 字节的最高位**。

- **AAD**：RTP 头（含 CSRC 列表，但不含加密部分）——RFC 7714 §8.1。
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
| V3 PRF 与包序号无关 | `key_derivation_rate = 0` → `r` 恒为 0 → 派生只做一次；连续 protect 多个包后，派生出的 session key 不变 | **取代原「计数器回绕」用例**（见 §三 的修正说明） |
| V4 RTP 往返 | SM4-GCM protect → unprotect 恒等；改一个 tag 字节 → unprotect 失败 | 往返 + 拒错 tag |
| V5 nonce 构造 | 用 RFC 7714 §16.1 的官方向量做**同构对照**（salt `517569642070726f2071756f`、SSRC `5501a0b2`、SEQ `f17b` → IV `51753c6580c2726f20718414`），把 AES-GCM 换成 SM4-GCM | nonce 构造正确（**与 RFC 向量同构**，不是自洽往返） |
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
12. **V3**：**「PRF 与包序号无关」用例**通过——
    `key_derivation_rate = 0` 时 `r` 恒为 0，连续多个包派生出的
    session key 完全相同。
13. PRF 的 **IV 固定为 `x * 2^16`**（低 16 位恒为 0），
    **不使用** GmSSL 的 `sm4_ctr_encrypt_blocks` 作为「带 SRTP 语义」的调用
    （初始 counter 自己填、块自己取）；
    单元测试能区分「IV = x * 2^16」与「IV = x」两种实现。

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

（2026-11-30，A6 + A7 已实施。）

### 一、结论

A6 与 A7 都做完了，24 条验收标准逐条落成断言，
`ctest -R srtp` 全绿（10/10），SM4 用例 20 条全过。

**fail-open 确实死了**：`to_libsrtp_profile(CryptoSuite::Sm4Gcm)`
现在返回保留值 `kLibsrtpProfileUnsupported`（`0xFFFFFFFF`），
libsrtp 后端收到 id 4 在 **profile 转换之前**就拒绝，
错误信息指名 `"gmssl-sm4"` 后端。

### 二、实施中改了三处规格/ADR 的表述（依据都写进了 ADR-081 §附录 A.9）

1. **SRTCP nonce 里的 E_bit**：ADR-081 §4 原先写
   `... || E_bit || SRTCP_index[31]`，说 E_bit 在第 9 字节最高位。
   **RFC 7714 §9.1 不是这样** —— nonce 第 8 字节最高位恒为 0，
   E_bit 只在线上 trailer 字与 AAD 里。
   **依据**：用 RFC 7714 §17.1 的官方 IV 实算比对，
   只有 E_bit 取 0 才对得上（详见 ADR-081 §A.9.1）。
   ADR-081 §4 已改。
2. **SRTCP 线上布局**：ADR-081 没写。RFC 7714 §9.2 的 AEAD 布局是
   `[头(8)][cipher][tag(16)][E|index(4)]`，
   **tag 在 cipher 之后、index 在最后** —— 与 AES-CM 的 SRTCP 布局不同。
   ADR-081 §4 已补。
3. **PRF 的「右对齐」落点**：ADR-081 §2 写了公式但没写清
   12/14 字节 salt 下的具体落点。已补取位表，
   并明确**不采用** libsrtp 那种「左对齐 / 右侧补零」的偏差
   （cisco/libsrtp#179 / #184）。ADR-081 §2 已补。

### 三、PRF 的对齐规则（V1 钉住的那条）

RFC 3711 §4.3.1 要求 `key_id` 与 `master_salt` **右对齐**
（最低位对齐）。所以在 128 位块里：

| salt 长度 | salt 占据 | key_id 占据 | label 落在 | 左移 16 位后 salt 落在 | label 落在 |
|---|---|---|---|---|---|
| 12（本 profile） | `x[4..15]` | `x[9..15]` | `x[9]` | `IV[0..11]` | `IV[5]` |
| 14（RFC 3711 B.3） | `x[2..15]` | `x[9..15]` | `x[9]` | `IV[0..13]` | `IV[7]` |

**RFC 3711 Appendix B.3 印的就是 14 字节那一行** ——
V1 直接拿 B.3 的两行（label 0x00 与 0x02）做断言，
所以取位规则错一个 bit 就会红。

### 四、两个**非语义**的坑（记下来免得复发）

| 坑 | 现象 | 处置 |
|---|---|---|
| 只读 `gmssl/mem.h` 没有 `extern "C"` | 从 C++ 翻译单元包含它，`gmssl_secure_clear` 被 mangle → LNK2019 | 把该头包在 `extern "C" { ... }` 里包含。（只读 `sm4.h` 反而**有** `extern "C"` 保护 —— GmSSL 的头文件保护不一致） |
| `prf_iv` 的 salt 长度被写死成 12 | V1 要用 B.3 的 **14 字节** salt，写死 12 就对不上 | `prf_iv` 改成显式收 salt 长度；后端内部仍传 12 |

### 五、构建与开关

- `NIMRTC_ENABLE_SRTP_SM4_GCM` **默认 OFF**，声明在**根** `CMakeLists.txt`
  （与 `NIMRTC_ENABLE_DTLS_GMSSL` 同构 —— `src/third_party` 的
  GmSSL wrapper 要读它来决定建 vendored 静态库还是留空 stub）。
- 开关 ON 时：后端被编进去、`"gmssl-sm4"` 工厂被注册、
  `test_srtp_sm4gcm` 参与 ctest。
- 开关 OFF 时：默认构建产物**逐字节不变**，
  默认 ctest **不跑** SM4 用例（判据 19/21）。

### 六、诚实边界

**V4 证明的是本实现自洽**（两个 NimRTC 实例之间），
**不**证明与第三方国密产品互通。
ADR-081 §Open questions 第 1 条已定「互通对象是同样跑 NimRTC 的对端」，
所以**不存在**与外部产品互通的要求 —— 向量证明的是
「实现符合本规格、且第三方可按本规格复现」。
`CHANGELOG` 里**没有**写「互通已验证」或「符合 GM/T 标准」。

### 七、留给后续的两件事

1. **A8b 已经把 `"gmssl-sm4"` 这个 id 写进引擎的 profile 对照表**，
   本片的实现与它对齐（后端 id、seam id、wire profile 名三者一致）。
   两片的写集有交集（`srtp_backend.hpp`），本片先落、A8 后落。
2. **本片没有碰 DTLS 侧**。A8a 已把 `SrtpProfile::Sm4Gcm` 的
   master salt 定为 12 字节、导出 56 字节，所以本片没有前置依赖。

