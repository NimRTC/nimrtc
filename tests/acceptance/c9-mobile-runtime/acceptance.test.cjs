// 验收测试 —— 切片 c9-mobile-runtime
//
// 本片交付的是「移动端真的能建起管道」这条证据，外加为它做的平台守卫。
// 证据本身（模拟器 / AVD 的运行输出）依赖外部主机，不能进 CTest，所以
// 这里验的是**证据所依赖的那些事实**：工具链、preset、四处平台守卫、
// 链接期缺口、以及文档最后两行的状态。
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..', '..', '..');

function read(rel) {
  const abs = path.join(ROOT, rel);
  assert.ok(fs.existsSync(abs), `文件不存在: ${rel}`);
  return fs.readFileSync(abs, 'utf8').replace(/\r\n/g, '\n');
}

// ---------------------------------------------------------------------------
// 验收标准 1：iOS 工具链存在，且 simulator 分支给出 -simulator triple。
//
// 这条断言锁的是一个具体的错误：只换 -isysroot 会让产物保留 platform 2
// （iOS 设备）的 LC_BUILD_VERSION，模拟器拒绝安装，而链接和运行时都不会
// 报错 —— 唯一的症状是 `simctl install` 说 "not a simulator binary"。
// ---------------------------------------------------------------------------
test('iOS 工具链存在，且 simulator 用 -simulator 的 target triple', () => {
  const tc = read('cmake/toolchains/ios-arm64.cmake');
  assert.match(tc, /arm64-apple-ios/, '工具链必须设置目标三元组');
  assert.match(tc, /-simulator/,
    'simulator Slice 必须用 arm64-apple-ios<ver>-simulator，否则产物是设备二进制');
  // `try_compile()` 起的嵌套工程不会继承父工程的 cache 变量。
  assert.match(tc, /ENV\{NIMRTC_IOS_SDK\}|CMAKE_OSX_SYSROOT/,
    '嵌套工程要能从环境变量或 sysroot 推断出 SDK，否则探测会去链设备 tbd');
});

// ---------------------------------------------------------------------------
// 验收标准 2：preset 指向该工具链，且 SDK 有值。
// ---------------------------------------------------------------------------
test('CMakePresets.json 有 ios-arm64 preset', () => {
  const presets = JSON.parse(read('CMakePresets.json'));
  const cfg = presets.configurePresets.find((p) => p.name === 'ios-arm64');
  assert.ok(cfg, 'configurePresets 里必须有 ios-arm64');
  assert.match(String(cfg.toolchainFile), /ios-arm64\.cmake$/,
    'preset 必须使用本片的工具链');
  assert.ok(cfg.cacheVariables && cfg.cacheVariables.NIMRTC_IOS_SDK,
    'preset 必须显式选 device / simulator');

  const build = presets.buildPresets.find((p) => p.name === 'ios-arm64');
  assert.ok(build, 'buildPresets 里必须有 ios-arm64');
  assert.equal(build.configurePreset, 'ios-arm64');
});

// ---------------------------------------------------------------------------
// 验收标准 3：四处 iOS 平台守卫。
// ---------------------------------------------------------------------------
test('VideoToolbox 的硬件加速键在 iOS 上被守卫', () => {
  for (const f of ['src/modules/nvcodec/src/videotoolbox_encoder.cpp',
                   'src/modules/nvcodec/src/videotoolbox_decoder.cpp']) {
    const src = read(f);
    assert.match(src, /TargetConditionals\.h/, `${f} 必须包含 TargetConditionals.h`);
    assert.match(src, /#if\s*!TARGET_OS_IPHONE/,
      `${f}: 加速键在 iOS SDK 里不导出，必须被 #if !TARGET_OS_IPHONE 包住`);
  }
});

test('AVFoundation 不用 iOS 上不存在的设备类型', () => {
  const src = read('src/modules/video_capture/src/platform/macos/avfoundation_camera.mm');
  assert.match(src, /AVCaptureDeviceTypeExternalUnknown/,
    'macOS 分支仍需要 ExternalUnknown（外接相机在 macOS 上是未知类型）');
  assert.match(src, /#if\s*TARGET_OS_IPHONE[\s\S]{0,600}?BuiltInWideAngleCamera/,
    'iOS 分支改用内建相机类型，且不能命名 ExternalUnknown');
});

test('ScreenCaptureKit 只在 macOS 上被链接与启用', () => {
  const src = read('src/modules/video_capture/CMakeLists.txt');
  assert.match(src, /ScreenCaptureKit/);
  assert.match(src, /NOT CMAKE_SYSTEM_NAME STREQUAL "iOS"/,
    'iOS SDK 没有 ScreenCaptureKit，-framework 必须是硬链接错误，所以要条件化');
});

test('Metal 渲染器在 iOS 上用 UIView，且不自建窗口', () => {
  const src = read('src/modules/video_sink/src/metal_renderer.cpp');
  assert.match(src, /UIKit\/UIKit\.h/, 'iOS 分支必须 import UIKit');
  assert.match(src, /using NimView\s*=\s*UIView/);
  assert.match(src, /using NimView\s*=\s*NSView/);
  // Assert the *semantics* rather than a character budget: take the
  // function body, then the iOS branch of its `#if TARGET_OS_IPHONE` /
  // `#else` / `#endif`, and require that branch to return false without
  // touching any AppKit type.
  const def = src.indexOf('MetalRenderer::Impl::create_self_window()');
  assert.ok(def > 0, 'create_self_window 必须存在');
  const body = src.slice(def, src.indexOf('\n}\n', def));
  const guard = /#if\s*TARGET_OS_IPHONE([\s\S]*?)#else([\s\S]*?)#endif/.exec(body);
  assert.ok(guard, 'create_self_window 必须有 #if TARGET_OS_IPHONE / #else 分支');
  const ios_branch = guard[1];
  const mac_branch = guard[2];
  assert.match(ios_branch, /return false;/,
    'iOS 分支必须直接返回 false（窗口属于 UIScene，引擎不能自建）');
  // Comments name `NSWindow` on purpose (that is where the rationale
  // lives), so the "no AppKit type" check runs on code only.
  const code_of = (s) => s.replace(/\/\/[^\n]*/g, '');
  assert.doesNotMatch(code_of(ios_branch), /\bNS(Window|View|Rect)\b/,
    'iOS 分支的代码不得触碰 AppKit 类型');
  assert.match(mac_branch, /NSWindow/, 'macOS 分支才是自建 NSWindow 的那一段');

  const cmake = read('src/modules/video_sink/CMakeLists.txt');
  assert.match(cmake, /"-framework UIKit"/);
  assert.match(cmake, /"-framework AppKit"/);
});

// ---------------------------------------------------------------------------
// 验收标准 4：链接期缺口 —— DataChannel 登记项。
//
// 这条不是 iOS 特有的：它是「只链 nimrtc::engine」这一种链接行一直没被
// 覆盖到的符号。移动端的静态库正是这种链接行，所以缺口在这里显形。
// ---------------------------------------------------------------------------
test('DataChannel 登记项有守卫，且引擎在模块开启时链接它', () => {
  const regs = read('src/core/src/pal_default_registrars.cpp');
  assert.match(regs, /#ifdef NIMRTC_HAS_DATACHANNEL\s*\n\s*&nimrtc::datachannel/,
    'kDefaultRegistrars 的 datachannel 项必须被 NIMRTC_HAS_DATACHANNEL 包住');

  const core = read('src/core/CMakeLists.txt');
  assert.match(core, /NIMRTC_MODULE_DATACHANNEL[\s\S]{0,200}NIMRTC_HAS_DATACHANNEL=1/,
    'core 必须把模块开关镜像成编译期宏（PUBLIC 定义在引擎侧不可见）');

  const engine = read('src/engine/CMakeLists.txt');
  assert.match(engine, /NIMRTC_MODULE_DATACHANNEL[\s\S]{0,200}nimrtc::datachannel/,
    '引擎必须私有链接 datachannel，否则登记表里的符号无法解析');
});

// ---------------------------------------------------------------------------
// 验收标准 5：文档最后两行勾上，且写明证据来源。
// ---------------------------------------------------------------------------
test('mobile-platform.md 记下运行时验证与 iOS 的证据', () => {
  const doc = read('docs/plan/mobile-platform.md');
  assert.match(doc, /- \[x\][^\n]*(Real-device )?runtime verification|\[x\][^\n]*运行/,
    '运行时验证必须勾上，并写明证据来源');
  assert.match(doc, /emulator|AVD|simulator|模拟器/,
    '文档要点名证据来自哪个模拟器 / AVD');
  assert.match(doc, /- \[x\][^\n]*iOS/,
    'iOS 一条也必须勾上（交叉编译 + 模拟器运行）');
  assert.match(doc, /xcframework|XCFramework/);
});

// ---------------------------------------------------------------------------
// 验收标准 6：没有遗留 test.todo。
// ---------------------------------------------------------------------------
test('验收文件没有遗留的 test.todo', () => {
  const self = fs.readFileSync(__filename, 'utf8');
  assert.doesNotMatch(self, /test\.todo\s*\(/);
});
