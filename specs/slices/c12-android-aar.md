# Slice: c12-android-aar

## Spec

**C7 / C8 / C9 之后 Android 的交付尾巴（`docs/plan/mobile-platform.md`
「Done when」最后一条里剩下的 AAR/prefab 部分）。**

C9 让引擎在 Android 上真的跑起来，C8 补上 MediaCodec；但 Android 的
    10|交付物一直是一堆 `libnimrtc_*.a`，消费者得自己枚举、自己排链接顺序。
iOS 的对应物是 `NimRTC.xcframework`（C10）；Android 的对应物是带 Prefab
包的 AAR，也就是 Android Gradle Plugin 真正消费的形态。

来源：只读 `docs/plan/mobile-platform.md`、只读 `docs/plan/v1.4x-base-capabilities-plan.md` §1 C6。

## Summary

新增 `scripts/package_android_aar.ps1`：构建 + `NIMRTC_INSTALL=ON` 安装 →
把 57 个 archive 的成员全部取出再合并成一个扁平 `libnimrtc.a` →
符号并集校验 → strip → 探针链接 → 打包成带 Prefab 包的 `NimRTC.aar`。
    20|Prefab 包名 `nimrtc`，模块名 `nimrtc`，`abis` 为 `arm64-v8a`。

## 目标

1. **`scripts/package_android_aar.ps1`（新）**：一条命令产出可交付的
   `NimRTC.aar`。
   - 复用 `cmake/NimRTCInstall.cmake` 的安装清单（361 个头文件 + 57 个
     archive），而不是另建一套。
   - 合并必须是**取出再重加**：`ar rcs merged.a lib1.a lib2.a` 会把 archive
     当成成员嵌套进去，链接器报 `archive member is neither ET_REL nor LLVM
     bitcode`；thin archive 的成员仍是宿主绝对路径。取出后 506 个对象、
     506 个成员，没有 iOS 上 `libtool` 遇到的重名问题。
   - 符号并集校验：输入 archive 的定义符号并集必须等于合并后的集合
     （实测 10944 = 10944，丢失 0）。
   - strip：Release 仍保留符号表与 ELF 段名，153 MB 的合并 archive strip
     后是 15 MB；校验在 strip 之前做，探针链接在 strip 之后做。
   - 消费者探针链接：`-shared -Wl,--no-undefined` + 合并后的 archive +
     四个平台库（`aaudio mediandk log android`）。
2. `docs/guides/building-on-mobile.md`：Android 从「一堆静态库」改写成
   AAR/Prefab 的生成与消费方式（`find_package(nimrtc)` +
   `nimrtc::nimrtc`）。
3. `docs/plan/mobile-platform.md`：把「AAR/prefab for Android」这条勾上。

## 与其它片的边界（本片**不做**）

- **不做** 把 AAR 发布到 Maven Central / 本地仓库：本片只产出文件。
- **不做** 其它 ABI（`armeabi-v7a` / `x86` / `x86_64`）：C7 起 Android 腿
  就是 `arm64-v8a`。
- **不做** 真机/模拟器运行时验证：C9 已经做过引擎运行时冒烟，P2.4 已经
  在真机上验证过 MediaCodec 编解码。本片的证据是产物本身（符号校验 +
  探针链接 + 消费者链接）。
- **不做** Gradle 工程：AGP 消费 AAR 是消费者的事，不是本仓库的事。

> **只读清单**：
>
> - 只读 `docs/plan/mobile-platform.md` —— 计划文档，本片只补事实
> - 只读 `specs/slices/c7-android-enablement.md` / `c8-mediacodec.md` /
>   `c9-mobile-runtime.md` —— 旧片规格不改
> - 只读 `tests/acceptance/c7-android-enablement/**` /
>   `c8-mediacodec/**` / `c9-mobile-runtime/**` —— 旧片断言不改

## 范围

- `scripts/package_android_aar.ps1`（新）
- `docs/guides/building-on-mobile.md`
- `docs/plan/mobile-platform.md`
- `tests/acceptance/c12-android-aar/acceptance.test.cjs`（新）

## 设计

iOS 的教训是「能跑的产物」不等于「能用的产物」，中间隔着一次真实的
消费者链接。Android 的同一个缺口有两层：

1. **消费者不想要 57 个 archive。** Prefab 的模块定义就是「一个库」，
   `nimrtc::nimrtc` 这个名字背后必须是整个闭包。把 57 个 archive 交给
   消费者，也把链接顺序这份知识交给了他们——而那份知识在
   `cmake/NimRTCConfig.cmake.in` 的拓扑序里。
2. **合并的方式有讲究。** Apple 用 `libtool -static`，GNU/LLVM 的 `ar`
   没有等价物：直接把 archive 当参数会嵌套，thin archive 会留下宿主路径。
   取出成员再重加是唯一同时满足「成员是 ET_REL」和「产物自包含」的做法，
   而且顺带消除了重名问题。

strip 是产物的一部分而不是美化：一个 153 MB 的调试符号表对消费者没有
价值，但校验必须在 strip 之前做，因为 strip 正是可能丢定义的那一步。

## 验收标准

1. `scripts/package_android_aar.ps1` 存在，且包含四个必要步骤：
   用 `NIMRTC_INSTALL=ON` 安装、取出再合并、符号并集校验、探针链接。
   验证方式：验收脚本读文件断言。
2. 脚本写 Prefab 元数据：`prefab.json`（schema 2、包名 nimrtc）、
   `module.json`、`abi.json`（`arm64-v8a`、static）。
   验证方式：验收脚本读文件断言。
3. 探针链接是失败条件（`--no-undefined` → 非零退出），`-SkipVerify`
   是显式的跳过开关而不是默认行为。
   验证方式：验收脚本读文件断言。
4. `docs/guides/building-on-mobile.md` 写明 AAR 的生成方式与
   `find_package(nimrtc)` / `nimrtc::nimrtc` 的消费方式。
   验证方式：验收脚本读文件断言。
5. `docs/plan/mobile-platform.md` 把 AAR/prefab 勾上，并写明产物形态。
   验证方式：验收脚本读文件断言。
6. 验收文件没有遗留 `test.todo`。

## Checklists

- [x] `scripts/package_android_aar.ps1`（构建 + 安装 + 合并 + 校验 +
      strip + 探针链接 + 打包）
- [x] `NimRTC.aar`（5.5 MB）：Prefab 包 `dev.nimrtc:nimrtc`，模块 `nimrtc`，
      506 成员 / 15.1 MB 的 `libnimrtc.a`，361 个头文件
- [x] 符号并集校验：10944 == 10944，丢失 0
- [x] 探针链接：合并后的 archive + 四个平台库，`--no-undefined` 通过
- [x] 消费者链接：只用 Prefab 的头文件与 `libnimrtc.a`，链接成功
- [x] 文档更新
- [x] 验收套件绿

## 归属

**`1.4.x` Track C**（`docs/plan/mobile-platform.md` 的交付尾巴；
C10 之后的 Android 对应物）。
