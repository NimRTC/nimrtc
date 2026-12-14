// 验收测试 —— 切片 c12-android-aar
//
// 本片交付的是 Android 的「产物可用性」：C7/C9 之后消费者拿到的是一堆
// libnimrtc_*.a，要自己枚举、自己排链接顺序。这里验的是把它们变成一个
// 带 Prefab 包的 AAR 的那些事实：打包脚本的步骤、元数据、以及文档里写
// 下的消费契约。
//
// 运行出来的证据（10944 个符号 0 丢失、探针链接通过）依赖 NDK 与构建树，
// 不能进 CTest，所以断言落在「产生证据的机制」上，与 c10 对 iOS 的做法一致。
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

const SCRIPT = 'scripts/package_android_aar.ps1';

// ---------------------------------------------------------------------------
// 验收标准 1：打包脚本存在，且四个必要步骤都在。
//
// 「安装」决定产物有没有头文件与全部模块 archive；「取出再合并」决定合并
// 出来的 archive 的成员是不是 ET_REL；「符号校验」把合并的无损变成可证的
// 性质；「探针链接」是不再退回 C9 那种「能跑不能用」的产物。
// ---------------------------------------------------------------------------
test('打包脚本用 NIMRTC_INSTALL=ON 安装', () => {
  const src = read(SCRIPT);
  assert.match(src, /-DNIMRTC_INSTALL=ON|'-DNIMRTC_INSTALL=ON'/,
    '必须走 install 规则拿头文件 + 全部模块 archive');
  assert.match(src, /cmake.*--install|@\('--install'/,
    '构建之后必须真的执行 install');
  assert.doesNotMatch(src, /Get-ChildItem[^\n]*build[^\n]*\.a/,
    '不得直接从 build/ 里捞 archive —— 那份集合不含头文件');
});

test('打包脚本取出成员再重加，而不是嵌套 archive', () => {
  const src = read(SCRIPT);
  assert.match(src, /\[string\]\$argsList|Invoke-Native/);
  // ar x 取出，ar rcs 重加。
  assert.match(src, /@\('x',/, '必须先 ar x 取出成员');
  assert.match(src, /@\('rcs',/, '再 ar rcs 重加成一个 archive');
  assert.match(src, /libnimrtc\.a/);
  assert.doesNotMatch(src, /lipo/, 'Android 不用 lipo');
});

test('打包脚本校验合并前后的定义符号并集，丢失必须为 0', () => {
  const src = read(SCRIPT);
  assert.match(src, /--defined-only/, '要用 nm 的定义符号');
  assert.match(src, /lost\s*:/, '要报告丢失数量');
  assert.match(src, /-ne 0/, '丢失非 0 必须失败');
});

test('打包脚本在合并后 strip，且校验在 strip 之前', () => {
  const src = read(SCRIPT);
  const verify = src.indexOf('did not survive the merge');
  const strip = src.indexOf("Log \"strip\"");
  assert.ok(verify > 0 && strip > verify,
    'strip 必须在校验之后：strip 正是可能丢定义的那一步');
  assert.match(src, /--strip-unneeded/);
});

// ---------------------------------------------------------------------------
// 验收标准 2：Prefab 元数据。
// ---------------------------------------------------------------------------
test('打包脚本写 Prefab 的包/模块/ABI 元数据', () => {
  const src = read(SCRIPT);
  assert.match(src, /schema_version\s*=\s*2/, '包元数据要 schema 2');
  assert.match(src, /name\s*=\s*\$PkgName|name\s+=\s+\$PkgName/,
    '包名要有');
  assert.match(src, /library_name/, '模块元数据要有 library_name');
  assert.match(src, /abi\s*=\s*\$Abi/, 'abi.json 要写 ABI');
  assert.match(src, /static\s*=\s*\$true/, '静态库要标 static');
  assert.match(src, /modules\/\$PkgName|modules\/nimrtc/,
    'Prefab 布局是 prefab/modules/<module>');
  assert.match(src, /android\.\$Abi/, 'libs 目录名是 android.<abi>');
});

// ---------------------------------------------------------------------------
// 验收标准 3：探针链接是失败条件。
// ---------------------------------------------------------------------------
test('探针链接失败时脚本必须失败', () => {
  const src = read(SCRIPT);
  assert.match(src, /--no-undefined/,
    '探针要开 --no-undefined，缺符号才是硬错误');
  assert.match(src, /cannot link the merged archive/,
    '探针失败必须是硬失败，不是警告');
  assert.match(src, /-SkipVerify/, '跳过探针要有显式开关');
});

// ---------------------------------------------------------------------------
// 验收标准 4：文档写下交付契约。
// ---------------------------------------------------------------------------
test('building-on-mobile.md 写明 AAR 的生成与消费方式', () => {
  const doc = read('docs/guides/building-on-mobile.md');
  assert.match(doc, /package_android_aar\.ps1/,
    '文档要指向本片的打包脚本');
  assert.match(doc, /find_package\(nimrtc/,
    '文档要给出 CMake 的消费入口');
  assert.match(doc, /nimrtc::nimrtc/,
    '文档要给出消费者链接的目标名');
  assert.match(doc, /prefab/i, '文档要说明这是 Prefab 包');
});

test('mobile-platform.md 记下 Android AAR 是可交付产物', () => {
  const doc = read('docs/plan/mobile-platform.md');
  assert.match(doc, /- \[x\][^\n]*AAR|\[x\][^\n]*AAR/,
    '交付一条要勾上');
  assert.match(doc, /Prefab|prefab/, '要写明产物形态');
});

// ---------------------------------------------------------------------------
// 验收标准 6：没有遗留 test.todo。
// ---------------------------------------------------------------------------
test('验收文件没有遗留的 test.todo', () => {
  const self = fs.readFileSync(__filename, 'utf8');
  assert.doesNotMatch(self, /test\.todo\s*\(/);
});
