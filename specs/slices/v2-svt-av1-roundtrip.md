# Slice: v2-svt-av1-roundtrip

## Spec

**V2 的软件 AV1 编码器代码已经落在树里（`src/modules/av1/src/svt_av1_encoder.cpp`，
一个真实的 SVT-AV1 后端，默认 OFF），但 `README.md` 与验收记录还停在「没有 bundled
AV1 software encoder」的旧状态，且没有任何往返证据。**
本片把 V2（计划 §2「the software AV1 encoder」）**收到可交付**：证明
`NIMRTC_VENDORED_SVT_AV1=ON` 时 SVT-AV1 软件编码 + dav1d 软件解码能走一次
真实的 AV1 往返；证明选项 OFF 的默认构建仍能配置、且插件缺席；把 `README.md`
的功能表与 vendored 表改成与树一致；在 `tools/check_v14x_plan_status.py`
加 V2 的探针行（按计划 §10 的规则，落地后立即翻成 `present`）。

来源：只读 `docs/plan/v1.4x-loss-layers-plan.md` §2 V2、§5 V2 DoD 行、§6
M4-1；计划 §8 gap-map 的 `§2.4.2 AV1 software encoder → V2`。

## Summary

V2 收口：选项 ON 的 AV1 软件编码↔解码往返 + 选项 OFF 的默认构建 + `README.md`
与 checker 与树一致。

## 目标

1. `NIMRTC_VENDORED_SVT_AV1=ON` 且 `NIMRTC_PLUGINS_DAV1D=ON` 的构建里，
   SVT-AV1 后端（`backend_id = "svt-av1"`）能编码一帧，dav1d 解码后
   像素到达 sink；往返证据落成可复跑的测试或脚本。
2. 选项 OFF 的默认构建**仍能配置**，且 `"svt-av1"` 后端在 registry 里
   缺席（`svt_av1_available()` 为 false）。
3. `README.md` 的 AV1 功能行与 vendored 依赖表反映真实情况：
   SVT-AV1 软件编码器已 vendored、默认 OFF；dav1d 软件解码默认 OFF。
4. `tools/check_v14x_plan_status.py` 的 `PROBES` 表新增 V2 行：
   检查器对树报告 `ok`、`--self-test` 通过，无 STALE。

## 与其它片的边界（本片**不做**）

- **不做** AMF AV1 编码器的 body —— 它需要 AMD VCN 3.0 机器（计划 §9）。
- **不做** AV1 SVC（计划 §7 明确 out of scope）。
- **不做** Engine 的路由 / 协商改动 —— 本片只碰 av1 模块、`README.md`、
  计划文档与检查器。
- **不做** V3 的 dav1d 默认姿态决策（那是另一个切片）。

> **只读清单**（分开成条，避免只读作用域扩散）：
>
> - 只读 `src/modules/av1/src/svt_av1_encoder.cpp` —— 本片验证它，不修改实现
> - 只读 `src/modules/av1/include/nimrtc/av1/hw_backends.hpp` —— 后端缝已定
> - 只读 `cmake/NimRTCVendored.cmake` —— 选项与 vendored 目标已就位
> - 只读 `cmake/NimRTHwPlugins.cmake` —— 注册桥已就位
> - 只读 `src/third_party/svt-av1/**` —— vendored 代码，不修改
> - 只读 `src/third_party/dav1d/**` —— vendored 代码，不修改
> - 只读 `src/engine/**` —— 引擎不改
> - 只读 `docs/plan/v1.4-plan.md` —— 上一条线已冻结

## 范围

- `src/modules/av1/tests/**`（往返测试）
- `src/modules/av1/src/dav1d_decoder.cpp`（**往返暴露出来的真实缺陷**，见下）
- `tests/acceptance/v2-svt-av1-roundtrip/**`（验收脚本）
- `README.md`（功能表 / 选项表 / vendored 表同步）
- `docs/plan/v1.4x-loss-layers-plan.md`（§10 的 V2 行标注 CLOSED）
- `tools/check_v14x_plan_status.py`（V2 探针行）
- `CHANGELOG.md`（V2 交付记录）

### 为什么 `dav1d_decoder.cpp` 从「只读」升为「可改」

本片最初的假设是「只读验证，不改实现」。**这个假设被往返实测推翻了。**

dav1d 解析的是**低开销 OBU 流**（每个 OBU 自带 `obu_size` leb128 长度）；
NimRTC 在线路上走的是 **Annex-B**（`00 00 00 01` 分隔，AV1 规范要求
`obu_has_size_field == 0`，长度由下一个起始码隐含）。插件原先只做
「去掉起始码」，交给 dav1d 的 OBU **没有长度字段** —— dav1d 因此找不到
OBU 边界，永远只回 `EAGAIN`，**一张图都出不来**。

这不是「环境问题」，是一个真实的实现缺陷，且**只在真正的往返里才暴露**：
既有的 `test_dav1d_software` 用的是自带 size field 的 fixture（另一种
Annex-B 方言），所以一直是绿的；而 SVT-AV1 产出的 Annex-B 不带 size
field，撞上缺陷。

修复方式（`annex_b_to_low_overhead`）：两种 Annex-B 方言都支持 ——
OBU 已带 size field 的原样透传；不带的补上 `obu_has_size_field` 与
`obu_size` leb128。既有 `test_dav1d_software` 不回归。

## 设计

### 往返测试的形状

av1 模块的测试里增加一个选项门控的用例：当 `NIMRTC_PLUGINS_SVT_AV1_ON` 与
`NIMRTC_PLUGINS_DAV1D_ON` 同时定义时，构造 `VideoFrameBuffer`，调用
`make_svt_av1_encoder()` 编码，再用 dav1d 后端解码，断言 payload 非空、
keyframe 标记正确、解码产物到达；选项未开时用例以 GTEST_SKIP 报「option
off」而不是失败。默认构建（选项 OFF）因此始终绿。

### checker 探针

`PROBES` 表新增 V2 行，检查 `make_svt_av1_encoder` 与
`src/modules/av1/src/svt_av1_encoder.cpp` 的存在；因代码已在树上，行首日就是 `present` 且
`ok`（这符合 §10「a row flips when its item lands」—— 本片是收口，
代码先于记录落地，记录追上）。

## 验收标准

1. 默认构建（`NIMRTC_VENDORED_SVT_AV1=OFF`）：`cmake` 配置成功，
   `svt_av1_available()` 为 false，av1 registry 无 `"svt-av1"` 行。
   验证方式：跑 `cmake` 配置 + 验收脚本断言 unavailable reason 与 registry 状态。
2. 选项 ON 的构建存在且往返测试用例通过（或有明确的硬件/环境跳过理由）。
   验证方式：`node --test tests/acceptance/v2-svt-av1-roundtrip/acceptance.test.cjs`
   检查构建日志与测试输出。
3. `README.md` 不再声称「没有 bundled AV1 software encoder」，并标出默认 OFF。
   验证方式：验收脚本 grep `README.md` 的功能行与选项表。
4. `python tools/check_v14x_plan_status.py` 无 STALE、`--self-test` exit 0。
   验证方式：验收脚本跑两个命令并断言输出。
5. 验收文件对每一条都有自己的 `pass > 0` 断言，不只是 TODO 骨架。
   验证方式：`node --test` 输出中有通过计数。

## Checklists

- [ ] 往返测试用例写好并在选项 ON 下通过（或明确记录跳过原因）
- [ ] 默认构建配置通过
- [ ] `README.md` 同步完成
- [ ] checker V2 行 + 计划 §10 同步
- [ ] 验收套件绿
- [ ] `CHANGELOG.md` 有 V2 条目

## 归属

**`version/v8`**（1.4.x Lane V 波次；V2 是其中的代码片）。
