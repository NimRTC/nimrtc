// 验收测试 —— 切片 c10-ios-xcframework
//
// 本片交付的是「产物可用性」：C9 合成出来的 NimRTC.xcframework 只有引擎
// 自己的 object、没有头文件，消费者单独链它会有 110 个 undefined symbol。
// 这里验的是把那个产物变成可交付物的那些事实：打包脚本的四个步骤、两个
// 阻断完整 iOS 构建的平台守卫、以及文档里写下的交付契约。
//
// 运行出来的证据（模拟器 8/8、符号 10248/10248）依赖外部 Mac 主机，不能进
// CTest，所以断言落在「产生证据的机制」上。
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

const SCRIPT = 'scripts/package_ios_xcframework.sh';

// ---------------------------------------------------------------------------
// 验收标准 1：打包脚本存在，且三个必要步骤都在。
//
// 「安装」这一步决定了产物有没有头文件与全部模块 archive；少了它，
// xcframework 又退回到 C9 那个只有 36 个 object 的形态。
// ---------------------------------------------------------------------------
test('打包脚本用 NIMRTC_INSTALL=ON 安装，而不是直接拿 build 目录', () => {
  const src = read(SCRIPT);
  assert.match(src, /-DNIMRTC_INSTALL=ON/,
    '必须走 install 规则拿头文件 + 全部模块 archive');
  assert.match(src, /(-DCMAKE_INSTALL_PREFIX|\$?\{?CMAKE\}?\s*--install)/,
    '必须真的把 install 规则跑一遍（--install + 前缀）');
  assert.match(src, /--install/,
    '构建之后必须真的执行 install');
  assert.doesNotMatch(src, /find "\$\{PROJECT_ROOT\}\/build"[^\n]*\.a/,
    '不得直接从 build/ 里捞 archive —— 那份集合不含头文件');
});

test('打包脚本用 libtool -static 把每个 slice 合并成一个 archive', () => {
  const src = read(SCRIPT);
  assert.match(src, /libtool\s+-static/,
    'XCFramework 的 -library 只收一个 .a，必须合并');
  assert.match(src, /libnimrtc\.a/,
    '合并后的产物名要有意义，消费者直接从 slice 里取');
});

test('打包脚本用 create-xcframework 且带 -headers', () => {
  const src = read(SCRIPT);
  assert.match(src, /xcodebuild\s+-create-xcframework/);
  const headers = src.match(/-headers/g) || [];
  assert.ok(headers.length >= 2,
    'device 与 simulator 两片都必须带 -headers，否则消费者无法编译');
  // lipo 不能合并这两片：架构名都是 arm64，只有 Mach-O platform 不同。
  assert.doesNotMatch(src, /lipo\s+-create/,
    '两片架构名相同，lipo 会当成重复输入拒绝');
});

// ---------------------------------------------------------------------------
// 验收标准 2：消费者探针链接是失败条件。
//
// 这条是 C9 漏掉的那次链接。它必须让脚本在 undefined symbol 时失败，
// 而不是打一行警告继续产出 xcframework。
// ---------------------------------------------------------------------------
test('消费者探针链接失败时脚本必须失败', () => {
  const src = read(SCRIPT);
  assert.match(src, /undefined symbol/,
    '探针要把 undefined symbol 认出来');
  assert.match(src, /die\s+"a consumer cannot link/,
    '探针失败必须是硬失败，不是警告');
  // 跳过必须是显式开关，否则「绿」可能来自从未运行的检查。
  assert.match(src, /--skip-verify/, '跳过探针要有显式开关');
  assert.match(src, /DO_VERIFY=1/,
    '默认必须校验，--skip-verify 才置 0');
});

test('消费者探针用的是 slice 自带的 Headers，不是源码树', () => {
  const src = read(SCRIPT);
  assert.match(src, /-I\s+"\$\{sim_slice\}\/Headers"/,
    '探针必须从 xcframework 内部取头文件 —— 那才是消费者的 include 路径');
  assert.match(src, /libnimrtc\.a/);
});

// ---------------------------------------------------------------------------
// 验收标准 3：符号并集校验。
//
// libtool 对 15 个重名 object basename 打警告，但它保留全部成员。这个
// 性质必须被断言，否则那 15 行警告就变成了「大概是好的」。
// ---------------------------------------------------------------------------
test('脚本校验合并前后定义符号的并集，丢失必须为 0', () => {
  const src = read(SCRIPT);
  assert.match(src, /comm\s+-23/,
    '要用 comm -23 求出「输入有、合并后没有」的符号');
  assert.match(src, /lost\s*:/, '要报告丢失数量');
  assert.match(src, /-ne\s+0/, '丢失非 0 必须失败');
  assert.match(src, /same member name/,
    '脚本要意识到 libtool 的重名成员警告，并把它当成已验证而非可疑');
});

// ---------------------------------------------------------------------------
// 验收标准 4：rd_input_inject 的 iOS 守卫。
//
// CGEventRef / ApplicationServices 在 iOS SDK 里不存在，这和 C9 修的
// VideoToolbox 键、AVCaptureDeviceType 是同一类问题。
// ---------------------------------------------------------------------------
test('rd_input_inject 的 macOS 后端被 TARGET_OS_IPHONE 守卫', () => {
  for (const f of [
    'src/modules/rd_input_inject/src/platform/macos/macos_input.hpp',
    'src/modules/rd_input_inject/src/platform/macos/macos_input.cpp',
  ]) {
    const src = read(f);
    assert.match(src, /TargetConditionals\.h/, `${f} 必须包含 TargetConditionals.h`);
    assert.match(src, /#if\s*!TARGET_OS_IPHONE/,
      `${f}: CGEvent* 是 macOS 专属，必须被 #if !TARGET_OS_IPHONE 包住`);
  }
});

test('rd_input_inject 的工厂在 iOS 上落到 stub', () => {
  const src = read('src/modules/rd_input_inject/src/input_injector.cpp');
  // The macOS include and both dispatch arms must be iOS-aware.
  assert.doesNotMatch(src, /#elif\s+defined\(__APPLE__\)\s*\n\s*#include\s+"platform\/macos/,
    '只看 __APPLE__ 会把 macOS 后端带进 iOS 构建');
  const guards = src.match(/defined\(__APPLE__\)\s*&&\s*!TARGET_OS_IPHONE/g) || [];
  assert.ok(guards.length >= 2,
    'include 与 create_input_injector 两处都要排除 iOS');
});

test('rd_input_inject 的 CMake 在 iOS 上不编译 macOS 后端、不链 macOS 框架', () => {
  const cmake = read('src/modules/rd_input_inject/CMakeLists.txt');
  assert.match(cmake, /APPLE AND NOT CMAKE_SYSTEM_NAME STREQUAL "iOS"/,
    'macos_input.cpp 只在 macOS 编译');
  assert.match(cmake, /elseif\(UNIX AND NOT APPLE\)/,
    'Linux 分支要排除 APPLE，否则 macOS/iOS 会漏进 Linux 后端');
});

// ---------------------------------------------------------------------------
// 验收标准 5：PortAudio 的 iOS 分支。
// ---------------------------------------------------------------------------
test('PortAudio 的 vendor wrapper 有 iOS 分支，且不含 Core Audio HAL', () => {
  const cmake = read('src/third_party/portaudio/CMakeLists.txt');
  assert.match(cmake, /CMAKE_SYSTEM_NAME STREQUAL "iOS"/,
    'iOS 必须有自己的分支');
  assert.match(cmake, /elseif\(APPLE AND NOT CMAKE_SYSTEM_NAME STREQUAL "iOS"\)/,
    'Core Audio 分支必须排除 iOS');

  // The iOS branch must not list the HAL sources.  Slice the branch body
  // between its `elseif(...iOS...)` and the next `else()`/`endif()`.
  const start = cmake.indexOf('elseif(CMAKE_SYSTEM_NAME STREQUAL "iOS")');
  assert.ok(start > 0, 'iOS 分支必须存在');
  const rest = cmake.slice(start);
  const end = rest.search(/\nelse\(\)|\nendif\(\)/);
  const ios_branch = end > 0 ? rest.slice(0, end) : rest;
  assert.doesNotMatch(ios_branch, /pa_mac_core/,
    'iOS 分支不得编译 pa_mac_core*.c —— 那是 macOS HAL');
  assert.doesNotMatch(ios_branch, /PA_USE_COREAUDIO/,
    'iOS 分支不得声明 Core Audio host API');
});

// ---------------------------------------------------------------------------
// 验收标准 6：文档写下交付契约。
// ---------------------------------------------------------------------------
test('building-on-mobile.md 写明 xcframework 的生成与消费方式', () => {
  const doc = read('docs/guides/building-on-mobile.md');
  assert.match(doc, /package_ios_xcframework\.sh/,
    '文档要指向本片的打包脚本');
  assert.match(doc, /libtool|merged/i,
    '文档要说明合并这一步，否则读者会以为平铺 archive 也行');
  assert.match(doc, /Headers/,
    '文档要说明头文件在 slice 里');
});

test('mobile-platform.md 记下 xcframework 是可交付产物', () => {
  const doc = read('docs/plan/mobile-platform.md');
  assert.match(doc, /- \[x\][^\n]*XCFramework|\[x\][^\n]*xcframework/i,
    '交付一条要勾上');
  assert.match(doc, /merged|libtool|56|487/, '要写明产物形态');
});

// ---------------------------------------------------------------------------
// 验收标准 7：没有遗留 test.todo。
// ---------------------------------------------------------------------------
test('验收文件没有遗留的 test.todo', () => {
  const self = fs.readFileSync(__filename, 'utf8');
  assert.doesNotMatch(self, /test\.todo\s*\(/);
});
