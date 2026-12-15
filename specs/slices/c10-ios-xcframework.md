# Slice: c10-ios-xcframework

## Spec

**C9 的尾巴：把 `NimRTC.xcframework` 从「合成出来的文件」变成「能交付的产物」。**

C9 的验收标准里写着「`NimRTC.xcframework`（device + simulator slices）
并跑在模拟器上」，它确实做到了：两片交叉编译成功、`xcodebuild
-create-xcframework` 合成成功、模拟器上的冒烟应用 8/8 通过。但那次合成
只是把两个 `libnimrtc_engine.a` 放进一个目录——**每个 slice 只有引擎自己
的 36 个 object，没有任何头文件，`Info.plist` 里也没有 `HeadersPath`**。

真正的缺口是：C9 的冒烟应用**从来没有用这个 xcframework 链接过**。它由
CMake 用 56 行 archive 的完整链接命令行编出来（`build.ninja` 的
`LINK_LIBRARIES`）。用 xcframework 单独链接一个消费者时有 **110 个
undefined symbols**，分布在 `rtp`(42) / `srtp`(11) / `video_frame`(8) /
`sdp`(5) / `video_sdp_attributes`(2) / `ice`(2) / `dtls`(2) … —— 这些
符号都在引擎 PRIVATE 链接的模块里，而「只链 `nimrtc::engine`」正是
Xcode 目标消费 XCFramework 时的链接行形态。

本片补的正是这条证据链：产物要能被**别人**用，不是只能被 CMake 用。

来源：只读 `docs/plan/mobile-platform.md`、只读
`specs/slices/c9-mobile-runtime.md`。

## Summary

新增 `scripts/package_ios_xcframework.sh`：按 slice 执行
「构建 + `NIMRTC_INSTALL=ON` 安装 → `libtool -static` 合并 56 个 archive →
符号并集校验 → `create-xcframework`（带 `Headers/`）→ 消费者探针链接」。
同时修掉两个会阻断**完整** iOS 构建的平台守卫（C9 只构建了 `ios_smoke`
目标，绕过了它们）。

## 目标

1. **`scripts/package_ios_xcframework.sh`（新）**：一条命令产出可交付的
   `NimRTC.xcframework`。
   - 每片用 `NIMRTC_INSTALL=ON` 安装，复用
     `cmake/NimRTCInstall.cmake` 已有的头文件与 archive 清单（56 个
     archive + 359 个头文件），而不是另建一套清单。
   - `libtool -static` 把 56 个 archive 合成一个 `libnimrtc.a`（487 个
     成员）。**必须**合并而不是把 archive 平铺进 slice：XCFramework 的
     `-library` 接口只收一个 `.a`，而且消费者不该自己去猜链接顺序。
   - `xcrun xcodebuild -create-xcframework -library … -headers …`：头文件
     跟着 slice 走，这是「只给一个 bundle 就能编译」的前提。
   - **符号并集校验**：输入 archive 的定义符号并集必须等于合并后的定义
     符号集合（实测 10248 = 10248，丢失 0）。`libtool` 会对 15 个同名
     object basename（`aes.c.o` 在 wolfSSL 与 libsrtp 里、`hash.c.o` 在
     wolfSSL 与 libjuice 里、`decoder.cpp.o` 在四个编解码模块里 …）打出
     `warning same member name`，但它**保留全部成员**——这个校验把「大概
     没事」变成可证的性质。
   - **消费者探针链接**：用 slice 里的 `Headers/` + 合并后的 `libnimrtc.a`
     + 一组系统框架编一个 `EngineConfig` / `open()` 的小程序。这是 C9 漏掉
     的那次链接。

2. **`src/modules/rd_input_inject`**：`__APPLE__` 不足以命名 macOS 后端。
   iOS 也是 Apple 平台，但 `CGEventRef` / `kCGHIDEventTap` /
   `AXIsProcessTrusted()` 与整个 `ApplicationServices` 框架都不在 iOS SDK
   里。用 `TARGET_OS_IPHONE`（配 `TargetConditionals.h`）区分，与 C9 在
   VideoToolbox / AVFoundation / Metal 用的是同一个惯用法。CMake 侧同理：
   iOS 不编译 `macos_input.cpp`、不链 macOS 框架。

3. **`src/third_party/portaudio/CMakeLists.txt`**：上游的 `APPLE` 分支是
   macOS Core Audio **HAL**（`AudioObjectGetPropertyData` /
   `AudioObjectPropertyAddress` / `AudioDeviceID` / `AudioStreamID`），
   iOS SDK 的 AudioToolbox 暴露的是另一套（`AVAudioSession` /
   `AudioServices*`）。iOS 走「仅可移植内核」分支：archive 仍然构建、
   `Pa_GetVersion()` 可用，但**没有 host API**，`portaudio_available()`
   如实返回 false，合成后端接管——这正是
   `docs/guides/building-on-mobile.md` 已经写下的 iOS 音频故事。

## 与其它片的边界（本片**不做**）

- **不做** iOS 音频 I/O（`AVAudioSession` + RemoteIO）。本片只是让
  PortAudio 在 iOS 上**不再阻断构建**，音频仍然是合成通路。
- **不做** CocoaPods / SPM 打包（需要 Podspec / Package.swift 与发布流程）。
- **不做** iOS CI job（需要 macOS runner 与 Xcode 许可；本片用可 ssh 的
  Mac 手工验证）。
- **不做** 真机（需要签名与设备）。
- **不改** C9 的验收断言。C9 验的是「模拟器上跑得起来」，那仍然成立；
  本片新增自己的断言，不改旧片。

> **只读清单**：
>
> - 只读 `docs/plan/mobile-platform.md` —— 计划文档，本片只补事实
> - 只读 `specs/slices/c9-mobile-runtime.md` —— 旧片规格不改
> - 只读 `tests/acceptance/c9-mobile-runtime/**` —— 旧片断言不改

## 范围

- `scripts/package_ios_xcframework.sh`（新）
- `src/modules/rd_input_inject/CMakeLists.txt`
- `src/modules/rd_input_inject/src/input_injector.cpp`
- `src/modules/rd_input_inject/src/platform/macos/macos_input.hpp`
- `src/modules/rd_input_inject/src/platform/macos/macos_input.cpp`
- `src/third_party/portaudio/CMakeLists.txt`
- `docs/plan/mobile-platform.md`
- `docs/guides/building-on-mobile.md`
- `tests/acceptance/c10-ios-xcframework/**`（新）

## 设计

C9 的教训不是「少做了一步打包」，而是**证据链断在最后一环**：引擎在
模拟器上跑通了，但那次运行用的链接行不是消费者会有的链接行。一个
「能跑」的产物和一个「能用」的产物之间，隔着一次真实的消费者链接。

三个决定值得写下来：

1. **合并，而不是平铺。** XCFramework 的 `-library` 接口收一个 `.a`。
   把 56 个 archive 平铺进 slice 目录也不会让 Xcode 找到它们——工程要
   自己维护链接顺序，而顺序是 `cmake/NimRTCInstall.cmake` 里那张
   topologically-sorted 清单的知识。合并把这份知识封进产物。

2. **符号并集校验，而不是相信 `libtool`。** 15 个 object basename 在
   不同 archive 里重名，`libtool` 会对每一个打警告。它的实际行为是保留
   全部成员（实测 487/487，符号 10248/10248），但这是**未文档化的行为
   细节**——把「输入并集 == 输出集合」写成断言，才有资格忽略那些警告。

3. **探针链接是验收标准，不是冒烟测试。** 它测的是产物本身：
   `-I <slice>/Headers` + `<slice>/libnimrtc.a` + 系统框架。任何一条
   `undefined symbol` 都是产物不合格，不是「环境问题」。C9 的
   `-framework` 集合也因此被写进脚本：新增一个会拉进新框架的模块，会在
   探针处失败，而不是变成一张支持工单。

## 验收标准

1. `scripts/package_ios_xcframework.sh` 存在，且包含三个必要步骤：
   用 `NIMRTC_INSTALL=ON` 安装、`libtool -static` 合并、
   `create-xcframework -headers`。
   验证方式：验收脚本读文件断言。
2. 脚本把消费者探针链接当作失败条件（`undefined symbol` → 非零退出），
   且 `--skip-verify` 是显式的跳过开关而不是默认行为。
   验证方式：验收脚本读文件断言。
3. 符号并集校验存在：输入 archive 的定义符号并集对比合并后的集合，
   丢失数必须为 0。
   验证方式：验收脚本读文件断言。
4. `rd_input_inject` 的 macOS 后端被 `TARGET_OS_IPHONE` 守卫，且 CMake
   在 iOS 上不编译它、不链 `ApplicationServices`。
   验证方式：验收脚本读源码断言。
5. PortAudio 的 vendor wrapper 有 iOS 分支，且该分支不包含
   `pa_mac_core*.c`。
   验证方式：验收脚本读源码断言。
6. `docs/guides/building-on-mobile.md` 写明 XCFramework 的生成方式与
   「消费者只链 xcframework」这条要求。
   验证方式：验收脚本读文件断言。
7. 验收文件没有遗留 `test.todo`。

## Checklists

- [x] `scripts/package_ios_xcframework.sh`（构建 + 安装 + 合并 + 校验 +
      探针链接 + `create-xcframework`）
- [x] `rd_input_inject` 的 `!TARGET_OS_IPHONE` 守卫（hpp / cpp / factory /
      CMake）
- [x] PortAudio vendor wrapper 的 iOS 分支
- [x] 两个 slice 各 56 个 archive + 359 个头文件 → 合并成 487 个成员、
      9.0 MB 的 `libnimrtc.a`
- [x] 符号并集校验：10248 == 10248，丢失 0（两片各一次）
- [x] `NimRTC.xcframework` 带 `Headers/`（359 个头文件/片）
- [x] 消费者探针链接：只链 xcframework + 11 个系统框架，成功产出 4.7 MB
- [x] 消费者在 iPhone 14 Pro 模拟器（iOS 16.0）上跑通 **8/8**
      （`open()` → `0x0000`、`create_offer()` → 1424 字节 SDP）
- [x] Windows 本地回归：`nimrtc_rd_input_inject` / `nimrtc_audio_device` /
      `nimrtc_engine` 重建；定向 7/7；`Engine|engine` 680/680
- [x] 验收套件绿

## 归属

**`1.4.x` Track C**（`docs/plan/mobile-platform.md` 的交付尾巴；
C9 之后的产物可用性收口）。
