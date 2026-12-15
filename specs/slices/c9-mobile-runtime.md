# Slice: c9-mobile-runtime

## Spec

**C7 / C8 之后移动端剩下的两行（`docs/plan/mobile-platform.md`
「Done when」的最后两条）：iOS 的交叉编译与产物，以及真机/模拟器上的
运行时验证。**

C7 把 Android 变成了「能配置、能编译、有 CI」的一条腿，C8 补上
MediaCodec 的实现；两片都明确把「运行时验证」划在边界外（没有设备）。
本片用一台可 ssh 的 macOS 主机补上这条证据链：iOS 静态库 → XCFramework →
模拟器上真的 `open()` 一次，Android 侧用同一台机器的 AVD 跑一次原生
二进制。它验证的不是「能编译」，而是「链接进去的引擎在移动平台上
真的建得起 ICE/DTLS/SRTP 管道」。

来源：只读 `docs/plan/mobile-platform.md`、只读
`docs/plan/v1.4x-base-capabilities-plan.md` §1 C6。

## Summary

iOS 工具链 + preset + 八处平台守卫，两个切片合成
`NimRTC.xcframework`，模拟器上的冒烟应用 8/8 通过；Android 侧同一套
冒烟检查在 AVD 上 8/8 通过。

## 目标

1. `cmake/toolchains/ios-arm64.cmake`（新）：一条工具链覆盖 device /
   simulator 两个 SDK。simulator 必须显式给 `-target
   arm64-apple-ios16.0-simulator` —— 只换 `-isysroot` 会让产物保留
   platform 2（iOS 设备）的 `LC_BUILD_VERSION`，装不进模拟器。
   `try_compile()` 起的嵌套工程继承 `NIMRTC_IOS_SDK` 走环境变量，
   否则探测 `pthread.h` 时会去链设备 SDK 的 `.tbd`。
2. `CMakePresets.json`：新增 `ios-arm64` 配置与 build preset。
3. 平台守卫（每一处都是 iOS SDK 里**根本不存在**的符号，不是警告）：
   - `videotoolbox_encoder.cpp` / `videotoolbox_decoder.cpp`：
     `kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder`
     一族在 `#if !TARGET_OS_IPHONE` 之内 —— iOS 只有硬件通路，没有软件
     兜底，键不导出，空字典才是正确的请求。
   - `avfoundation_camera.mm`：`AVCaptureDeviceTypeExternalUnknown` 带
     `API_UNAVAILABLE(ios)`；iOS 改用内建广角/超广角/长焦/双摄/三摄。
   - `video_capture/CMakeLists.txt`：`ScreenCaptureKit` 框架 iOS SDK
     没有，`-framework ScreenCaptureKit` 是硬链接错误；iOS 上不定义
     `NIMRTC_HAS_SCREEN_CAPTURE_KIT`（ReplayKit 才是 iOS 的屏幕采集）。
   - `metal_renderer.cpp` / `video_sink/CMakeLists.txt`：宿主表面在
     macOS 是 `NSView`、iOS 是 `UIView`；引擎自建的预览窗口是 macOS
     专属（iOS 的窗口属于 `UIScene`），`create_self_window()` 在 iOS 上
     返回 false 并让宿主通过 `native_window` 提供视图。
   - `goog_cc_bwe.cpp`：补 `<cmath>`（`std::pow`，clang 的 libc++ 头文件
     包含关系与 MSVC 不同）。
   - `portaudio_backend.cpp` / `aaudio_backend.cpp`：把只在对应平台
     分支里被调用的静态常量与辅助函数也挪进同一个 `#if` ——
     否则「未使用的静态函数」在 `-Werror` 下是错误。
4. `pal_default_registrars.cpp` / `src/core/CMakeLists.txt` /
   `src/engine/CMakeLists.txt`：DataChannel 登记项一直是**唯一没有
   守卫**的一项，而引擎从不链接该模块。这个缺口只在「只链引擎」的
   链接行上暴露 —— 引擎测试都自己列了 `nimrtc::datachannel`，所以
   从来没红过。加 `NIMRTC_HAS_DATACHANNEL` 守卫，并让引擎在模块开启
   时私有链接它。
5. 产物：`nimrtc_engine` 静态库（device 与 simulator 两个 slice，
   Mach-O platform 2 / 7）→ `xcrun xcodebuild -create-xcframework`
   合成 `NimRTC.xcframework`。`lipo` 在这里不适用：device 与
   simulator 的 slice 架构名都是 `arm64`，`lipo` 会认为它们重复。
6. 运行时证据：两个冒烟程序跑同一组检查
   （`register_all_default_plugins()` → `EngineConfig` → `open()` →
   `create_offer()` → `close()`）。
   - iOS：`ios_smoke.app` 装进 iPhone 14 Pro 模拟器（iOS 16.0），
     报告写进 app 自己的 Documents（`simctl launch --console` 在没有
     TTY 时不回传 stdout，这是模拟器的行为，不是引擎的）。
   - Android：`android_smoke` 原生 arm64 可执行文件推到 AVD
     （Pixel_4，arm64-v8a / API 35）跑。

## 与其它片的边界（本片**不做**）

- **不做** APK/AAR 打包（需要 JDK + Gradle，本机没有 JDK）。
  原生可执行文件足以证明「引擎在这个平台上是通的」。
- **不做** `AMediaCodec` 的解码通路修复：模拟器上
  `AMediaCodec_configure(decode)` 返回 `-10000`，是模拟器没有真实
  解码器实例的环境限制，不是链接或 ABI 问题（同一次运行里编码器
  正常打开 640x480）。
- **不做** iOS 真机（需要签名与设备）。
- **不做** ReplayKit 屏幕采集。
- **不做** 把冒烟程序收进 `tests/`（它们依赖外部主机与模拟器，
  不是可重复的 CTest 用例）。

> **只读清单**（分开成条）：
>
> - 只读 `docs/plan/mobile-platform.md` —— 计划文档，本片只补「Done when」
> - 只读 `docs/plan/v1.4x-base-capabilities-plan.md` §1 C6 —— 计划不改
> - 只读 `tests/acceptance/c6-mobile-platform/**` —— 旧片的验收不改；
>   它的第 4 条断言（「不应出现 ios/android preset」）由 C7 / C9 各自
>   按当时的事实更新，属于新的切片，不是把旧断言改绿

## 范围

- `cmake/toolchains/ios-arm64.cmake`（新）
- `CMakePresets.json`
- `src/core/CMakeLists.txt`
- `src/core/src/pal_default_registrars.cpp`
- `src/engine/CMakeLists.txt`
- `src/modules/audio_device/src/aaudio_backend.cpp`
- `src/modules/audio_device/src/portaudio_backend.cpp`
- `src/modules/bwe/src/goog_cc_bwe.cpp`
- `src/modules/nvcodec/src/videotoolbox_encoder.cpp`
- `src/modules/nvcodec/src/videotoolbox_decoder.cpp`
- `src/modules/video_capture/CMakeLists.txt`
- `src/modules/video_capture/src/platform/macos/avfoundation_camera.mm`
- `src/modules/video_capture/src/platform/macos/screencapturekit_capture.mm`
- `src/modules/video_sink/CMakeLists.txt`
- `src/modules/video_sink/src/metal_renderer.cpp`
- `docs/plan/mobile-platform.md`
- `tests/acceptance/c9-mobile-runtime/**`（新）

## 设计

移动端的真正难点不在引擎架构 —— `device` / 编解码器 / 渲染都已经在
插件接缝后面 —— 而在**平台 SDK 的边界**：iOS SDK 比 macOS SDK 少了
三类东西，每一类都不能靠运行时探测绕过。

1. **键不导出**。VideoToolbox 的「要求硬件加速」两个键在 iOS SDK 里
   被 `#if !TARGET_OS_IPHONE` 包住。不是「运行时返回失败」，是编译期
   没有这个符号。守卫的语义也不是「关掉硬件加速」，而是
   「iOS 上这个请求恒真，所以不需要表达」。
2. **框架不存在**。`ScreenCaptureKit.framework` 在 iOS SDK 里没有，
   命名它是链接期硬错误。守卫放在 CMake 里而不是 `#if` 里，因为
   `-framework` 是链接参数，源码里的 `#if` 管不到它。
3. **类型不可用**。`AVCaptureDeviceTypeExternalUnknown` 带
   `API_UNAVAILABLE(ios)`；`UIView.layer` 只读，不能像 `NSView` 那样
   `setLayer:` 换掉。

第四类问题是链接期的：`kDefaultRegistrars[]` 里唯一没有守卫的
DataChannel 项。它在仓库内所有链接行上都能解析（因为引擎测试自己列了
那个模块），只在「只链 `nimrtc::engine`」的链接行上暴露 —— 而移动端的
静态库正是这种链接行。这条是本片唯一一处改了**非 Apple** 代码的地方，
也是它值得单独写下来的原因：它不是 iOS 问题，是一个一直没有被
覆盖到的链接行形态。

## 验收标准

1. `cmake/toolchains/ios-arm64.cmake` 存在，且 simulator 分支给出
   `-simulator` 的 target triple。
   验证方式：验收脚本读文件断言。
2. `CMakePresets.json` 有 `ios-arm64` 配置 preset，指向该工具链，
   且 `NIMRTC_IOS_SDK` 有值。
   验证方式：验收脚本解析 JSON 断言。
3. 四处 iOS 平台守卫都在（VideoToolbox 键、AVFoundation 设备类型、
   ScreenCaptureKit 链接、Metal 的 `UIView`/`NSView` 别名）。
   验证方式：验收脚本读源码断言。
4. DataChannel 登记项有 `NIMRTC_HAS_DATACHANNEL` 守卫，且引擎在模块
   开启时私有链接 `nimrtc::datachannel`。
   验证方式：验收脚本读源码断言。
5. `docs/plan/mobile-platform.md` 的「Done when」把运行时验证与 iOS
   两条勾上，并写明各自的证据来源（模拟器 / AVD）。
   验证方式：验收脚本读文件断言。
6. 验收文件没有遗留 `test.todo`。

## Checklists

- [x] `cmake/toolchains/ios-arm64.cmake` + `ios-arm64` preset
- [x] 两片 iOS slice 交叉编译 + `NimRTC.xcframework`
- [x] 八处平台守卫
- [x] DataChannel 登记项守卫 + 引擎链接
- [x] iOS 模拟器冒烟（8/8）
- [x] AVD 冒烟（8/8）
- [x] Windows 本地回验证（`nimrtc_engine` 等目标重建 +
      `Engine|engine` 680/680；全量 `ctest` 2998/2998）
- [x] 验收套件绿（c6 / c7 / c9 共 20/20）

## 归属

**`1.4.x` Track C**（`docs/plan/v1.4x-base-capabilities-plan.md` C6 的
实施尾巴；`docs/plan/mobile-platform.md` 的最后两行）。
