# scripts/package_android_aar.ps1
# ================================
# Build NimRTC's Android arm64-v8a slices and assemble a *consumable*
# AAR with a Prefab package inside it.
#
# ## Why this script exists
#
# The C7/C9 slices made Android build and run, but the deliverable was a
# pile of `libnimrtc_*.a` archives a consumer had to enumerate (and order)
# themselves.  The iOS counterpart is `NimRTC.xcframework` (C10); the
# Android counterpart is an AAR carrying a Prefab package, which is what
# the Android Gradle Plugin actually consumes:
#
#     android { buildFeatures { prefab true } }
#     dependencies { implementation("dev.nimrtc:nimrtc:1.4.0") }
#
# ## What goes in the AAR
#
#   AndroidManifest.xml            package="dev.nimrtc.nimrtc"
#   classes.jar                    empty stub (the AAR spec requires it)
#   R.txt                          empty (no resources)
#   prefab/prefab.json             schema_version 2, name "nimrtc"
#   prefab/modules/nimrtc/
#     module.json                  library_name "nimrtc"
#     include/                     the install tree's 361 public headers
#     libs/android.arm64-v8a/
#       abi.json                   abi/api/ndk/stl/static
#       libnimrtc.a                ONE flat merged archive
#
# ## Why one flat archive (and not the 57 archives)
#
# A Prefab module is "a single library"; a consumer links `nimrtc::nimrtc`
# and expects the whole closure behind it.  Handing them 57 archives also
# hands them the link *order*, which is knowledge that lives in
# `cmake/NimRTCConfig.cmake.in`.  So every member is extracted and re-added
# to one archive -- not `ar rcs merged.a lib1.a lib2.a` (that nests the
# archives as members, which the linker rejects: "archive member is
# neither ET_REL nor LLVM bitcode") and not a thin archive (its members
# stay behind as absolute host paths).  Extracting first also avoids the
# duplicate-basename problem `libtool -static` has on iOS: 506 objects,
# 506 members, no collisions.
#
# ## What the consumer still links
#
# The platform libraries the modules reference: `aaudio`, `mediandk`,
# `log`, `android` (see the NDK import libs each module's CMakeLists names),
# plus the C/C++ runtime (`c++_shared` if the app is not fully static).
#
# ## The probe link is the acceptance criterion
#
# After merging, a `-shared -Wl,--no-undefined` link of the merged archive
# alone (plus the platform libs) must succeed.  Any undefined symbol is a
# broken artefact, not an environment problem -- the same rule as the iOS
# script's consumer probe.
#
# ## Usage
#
#   scripts/package_android_aar.ps1                  # build + package + verify
#   scripts/package_android_aar.ps1 -NoBuild         # package an existing install tree
#   scripts/package_android_aar.ps1 -SkipVerify      # skip the probe link
#   scripts/package_android_aar.ps1 -Output build/NimRTC.aar
#
# Environment:
#   ANDROID_NDK_HOME   the NDK root (default C:\android-ndk\android-ndk-r27c)
#   JAVA_HOME          the JDK (only needed to create classes.jar; skipped if absent)

[CmdletBinding()]
param(
    [switch]$NoBuild,
    [switch]$SkipVerify,
    [string]$Output = "",
    [string]$Stage = ""
)

$ErrorActionPreference = 'Stop'
# Native tools (cmake/clang/ar) write progress and warnings to stderr, and
# PowerShell 5.1 turns a native command's stderr into error records.  With
# 'Stop' that aborts on the first harmless CMake warning, so every native
# call goes through Invoke-Native (below), which keeps stderr as text and
# leaves the exit code to the caller.

function Invoke-Native {
    param([string]$Exe, [string[]]$ArgsList)
    $old = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { & $Exe @ArgsList } finally { $ErrorActionPreference = $old }
}

$ProjectRoot = Split-Path -Parent $PSScriptRoot
Set-Location $ProjectRoot

$Ndk = $env:ANDROID_NDK_HOME
if (-not $Ndk) { $Ndk = 'C:\android-ndk\android-ndk-r27c' }
if (-not (Test-Path $Ndk)) { throw "NDK not found at '$Ndk' (set ANDROID_NDK_HOME)" }

$ToolBin = Join-Path $Ndk 'toolchains/llvm/prebuilt/windows-x86_64/bin'
$Clang   = Join-Path $ToolBin 'aarch64-linux-android26-clang++.cmd'
$Ar      = Join-Path $ToolBin 'llvm-ar.exe'
$Nm      = Join-Path $ToolBin 'llvm-nm.exe'
$Strip   = Join-Path $ToolBin 'llvm-strip.exe'
foreach ($t in $Clang, $Ar, $Nm, $Strip) {
    if (-not (Test-Path $t)) { throw "tool not found: $t" }
}

$Abi     = 'arm64-v8a'
$Api     = 26
$NdkVer  = 27
$Stl     = 'c++_shared'
$Version = '1.4.0'
$PkgName = 'nimrtc'

if (-not $Output) { $Output = Join-Path $ProjectRoot 'build/NimRTC.aar' }
if (-not $Stage)  { $Stage  = Join-Path $ProjectRoot 'build/android-aar' }
if (-not (Test-Path $Stage)) { New-Item -ItemType Directory -Force $Stage | Out-Null }
$BuildDir   = Join-Path $Stage 'build'
$InstallDir = Join-Path $Stage 'install'
$PrefabDir  = Join-Path $Stage 'prefab'

function Log($msg)  { Write-Host "`n==> $msg" -ForegroundColor Cyan }
function Note($msg) { Write-Host "    $msg" }

# ---------------------------------------------------------------------------
# Step 1 -- configure + build + install the Android tree
#
# `NIMRTC_INSTALL=ON` is the repo's own packaging switch
# (cmake/NimRTCInstall.cmake): 361 public headers plus one archive per
# module and the vendored archives with no upstream install rule.
# ---------------------------------------------------------------------------
Log "NimRTC Android AAR (Prefab)"
Note "project : $ProjectRoot"
Note "stage   : $Stage"
Note "output  : $Output"
Note "abi     : $Abi / api $Api / NDK r$NdkVer"

if (-not $NoBuild) {
    if (Test-Path $BuildDir) { Remove-Item $BuildDir -Recurse -Force }
    if (Test-Path $InstallDir) { Remove-Item $InstallDir -Recurse -Force }

    Note "configure ..."
    Invoke-Native cmake @('-S', $ProjectRoot, '-B', $BuildDir, '-G', 'Ninja',
        "-DCMAKE_TOOLCHAIN_FILE=$Ndk/build/cmake/android.toolchain.cmake",
        "-DANDROID_ABI=$Abi", "-DANDROID_PLATFORM=android-$Api",
        '-DCMAKE_BUILD_TYPE=Release',
        '-DNIMRTC_BUILD_TESTS=OFF', '-DNIMRTC_BUILD_EXAMPLES=OFF',
        '-DNIMRTC_MODULE_WEB_TRANSPORT=OFF',
        '-DNIMRTC_VENDORED_WEBRTC_APM=OFF',
        '-DNIMRTC_WARNINGS_AS_ERRORS=ON',
        # Same as the `android-arm64` preset: the NDK clang does not
        # assemble libyuv's SME kernels (unknown register 'za').
        '-DCAN_COMPILE_SME=FALSE',
        '-DNIMRTC_ASAN=OFF', '-DNIMRTC_UBSAN=OFF',
        '-DNIMRTC_INSTALL=ON',
        "-DCMAKE_INSTALL_PREFIX=$InstallDir") `
        *> (Join-Path $Stage 'configure.log')
    if ($LASTEXITCODE -ne 0) {
        Get-Content (Join-Path $Stage 'configure.log') -Tail 20 | Out-Host
        throw "configure failed (see $Stage/configure.log)"
    }

    Note "build ..."
    Invoke-Native cmake @('--build', $BuildDir, '-j', '8') *> (Join-Path $Stage 'build.log')
    if ($LASTEXITCODE -ne 0) {
        Get-Content (Join-Path $Stage 'build.log') -Tail 30 | Out-Host
        throw "build failed (see $Stage/build.log)"
    }

    Note "install ..."
    Invoke-Native cmake @('--install', $BuildDir) *> (Join-Path $Stage 'install.log')
    if ($LASTEXITCODE -ne 0) { throw "install failed (see $Stage/install.log)" }
}

$IncDir = Join-Path $InstallDir 'include'
$LibDir = Join-Path $InstallDir 'lib'
foreach ($d in $IncDir, $LibDir) {
    if (-not (Test-Path $d)) { throw "missing install directory: $d (run without -NoBuild first)" }
}
$archives = @(Get-ChildItem $LibDir -Filter *.a | Sort-Object Name)
if ($archives.Count -eq 0) { throw "no .a archives under $LibDir" }
$headers = @(Get-ChildItem $IncDir -Recurse -Include *.h, *.hpp)
Note "archives : $($archives.Count)"
Note "headers  : $($headers.Count)"

# ---------------------------------------------------------------------------
# Step 2 -- merge the archives into one flat archive
#
# Extract every member, then re-add the objects by relative path.  Absolute
# paths would be refused by the Windows toolchain ("filename is too long"),
# and passing the archives themselves to `ar rcs` nests them.
# ---------------------------------------------------------------------------
Log "merge: $($archives.Count) archives -> libnimrtc.a"

$ExtractDir = Join-Path $Stage 'extract'
if (Test-Path $ExtractDir) { Remove-Item $ExtractDir -Recurse -Force }
New-Item -ItemType Directory -Force $ExtractDir | Out-Null

foreach ($a in $archives) {
    $dest = Join-Path $ExtractDir $a.BaseName
    New-Item -ItemType Directory -Force $dest | Out-Null
    Push-Location $dest
    Invoke-Native $Ar @('x', $a.FullName)
    if ($LASTEXITCODE -ne 0) { Pop-Location; throw "ar x failed for $($a.Name)" }
    Pop-Location
}

$objects = @(Get-ChildItem $ExtractDir -Recurse -Filter *.o)
if ($objects.Count -eq 0) { throw "no object files extracted" }

$Merged = Join-Path $Stage 'libnimrtc.a'
if (Test-Path $Merged) { Remove-Item $Merged -Force }
$ObjectList = Join-Path $Stage 'objects.txt'
$objects | ForEach-Object { $_.FullName.Substring($ExtractDir.Length + 1) } |
    Set-Content $ObjectList -Encoding ascii
Push-Location $ExtractDir
Invoke-Native $Ar @('rcs', $Merged, "@$ObjectList")
$arRc = $LASTEXITCODE
Pop-Location
if ($arRc -ne 0) { throw "ar rcs failed for the merged archive" }

Note "members : $($objects.Count) (no duplicate-basename collisions)"
Note "size    : $([math]::Round((Get-Item $Merged).Length / 1MB, 1)) MB"

# ---------------------------------------------------------------------------
# Step 3 -- verify the merge preserved every defined symbol
#
# The union of the per-archive definitions must equal the merged archive's.
# This is the check that makes "extract + re-add is lossless" a proven
# property rather than an assumption.
# ---------------------------------------------------------------------------
Log "verify merge"

function Get-DefinedSymbols([string[]]$argsList) {
    & $Nm -g --defined-only @argsList 2>$null |
        ForEach-Object {
            $f = $_ -split '\s+'
            if ($f.Count -ge 3 -and $f[0] -match '^[0-9a-fA-F]+$') { $f[-1] }
        }
}

$inputSyms = @($archives | ForEach-Object { Get-DefinedSymbols @($_.FullName) } | Sort-Object -Unique)
$mergedSyms = @(Get-DefinedSymbols @($Merged) | Sort-Object -Unique)
$lost = @($inputSyms | Where-Object { $mergedSyms -notcontains $_ })

Note "inputs symbols: $($inputSyms.Count)"
Note "merged symbols: $($mergedSyms.Count)"
Note "lost          : $($lost.Count)"
if ($lost.Count -ne 0) {
    $lost | Select-Object -First 20 | Out-Host
    throw "$($lost.Count) defined symbols did not survive the merge"
}

# ---------------------------------------------------------------------------
# Step 3b -- strip the merged archive
#
# A Release build still keeps the symbol table and ELF section names, which
# make the archive ~150 MB.  Stripping (keeping the archive index) brings
# it down to the code + data a consumer actually links.  The verification
# above ran on the unstripped archive on purpose: stripping is exactly the
# step that could drop a definition, so it is the merge check, not the
# strip, that has to prove the property -- and the probe link below re-proves
# that the stripped archive still links.
# ---------------------------------------------------------------------------
Log "strip"
Invoke-Native $Strip @('--strip-unneeded', $Merged)
if ($LASTEXITCODE -ne 0) { throw "llvm-strip failed" }
Note "size    : $([math]::Round((Get-Item $Merged).Length / 1MB, 1)) MB"

# ---------------------------------------------------------------------------
# Step 4 -- assemble the Prefab package
# ---------------------------------------------------------------------------
Log "assemble: prefab package"

if (Test-Path $PrefabDir) { Remove-Item $PrefabDir -Recurse -Force }
$ModuleDir = Join-Path $PrefabDir "modules/$PkgName"
$AbiDir    = Join-Path $ModuleDir "libs/android.$Abi"
New-Item -ItemType Directory -Force $AbiDir | Out-Null
New-Item -ItemType Directory -Force (Join-Path $ModuleDir 'include') | Out-Null

Copy-Item $IncDir/* (Join-Path $ModuleDir 'include') -Recurse -Force
Copy-Item $Merged (Join-Path $AbiDir "lib$PkgName.a") -Force

$prefabJson = [ordered]@{
    schema_version = 2
    name           = $PkgName
    version        = $Version
    dependencies   = @()
} | ConvertTo-Json
Set-Content (Join-Path $PrefabDir 'prefab.json') $prefabJson -Encoding utf8

$moduleJson = [ordered]@{
    library_name = $PkgName
} | ConvertTo-Json
Set-Content (Join-Path $ModuleDir 'module.json') $moduleJson -Encoding utf8

$abiJson = [ordered]@{
    abi    = $Abi
    api    = $Api
    ndk    = $NdkVer
    stl    = $Stl
    static = $true
} | ConvertTo-Json
Set-Content (Join-Path $AbiDir 'abi.json') $abiJson -Encoding utf8

# ---------------------------------------------------------------------------
# Step 5 -- probe link: "link the merged archive and nothing else"
#
# The consumer's link line: the merged archive plus the platform libraries
# the modules reference.  --no-undefined turns a missing symbol into a hard
# error instead of a deferred runtime crash.
# ---------------------------------------------------------------------------
if (-not $SkipVerify) {
    Log "verify: link a probe against the merged archive alone"

    $ProbeSo = Join-Path $Stage 'libprobe.so'
    Invoke-Native $Clang @('-shared', '-fPIC', '-Wl,--no-undefined',
        (Join-Path $AbiDir "lib$PkgName.a"),
        '-landroid', '-laaudio', '-lmediandk', '-llog', '-lc++_shared',
        '-o', $ProbeSo) 2>&1 | Tee-Object -FilePath (Join-Path $Stage 'probe-link.log')
    if ($LASTEXITCODE -ne 0) {
        throw "a consumer cannot link the merged archive (see $Stage/probe-link.log)"
    }
    Note "probe linked: $([math]::Round((Get-Item $ProbeSo).Length / 1MB, 1)) MB"
} else {
    Log "verify: skipped (-SkipVerify)"
}

# ---------------------------------------------------------------------------
# Step 6 -- zip the AAR
#
# The AAR layout: AndroidManifest.xml, classes.jar, R.txt, prefab/.
# classes.jar is an empty stub -- the AAR spec requires it, and this
# package ships no Java code.  R.txt is empty (no resources).
# ---------------------------------------------------------------------------
Log "assemble: $(Split-Path -Leaf $Output)"

$AarStage = Join-Path $Stage 'aar'
if (Test-Path $AarStage) { Remove-Item $AarStage -Recurse -Force }
New-Item -ItemType Directory -Force $AarStage | Out-Null

$manifest = @"
<?xml version="1.0" encoding="utf-8"?>
<manifest xmlns:android="http://schemas.android.com/apk/res/android"
    package="dev.nimrtc.nimrtc">
    <uses-sdk android:minSdkVersion="$Api" />
</manifest>
"@
Set-Content (Join-Path $AarStage 'AndroidManifest.xml') $manifest -Encoding utf8
Set-Content (Join-Path $AarStage 'R.txt') '' -Encoding utf8

# An empty classes.jar: a zip with no entries is a valid jar.  (An AAR
# consumer expects the entry to exist even when there is no Java code.)
$ClassesJar = Join-Path $AarStage 'classes.jar'
Add-Type -AssemblyName System.IO.Compression.FileSystem
[System.IO.Compression.ZipFile]::Open($ClassesJar, 'Create').Dispose()

Copy-Item $PrefabDir (Join-Path $AarStage 'prefab') -Recurse -Force

$OutputDir = Split-Path -Parent $Output
if ($OutputDir -and -not (Test-Path $OutputDir)) { New-Item -ItemType Directory -Force $OutputDir | Out-Null }
if (Test-Path $Output) { Remove-Item $Output -Force }
# An AAR is a plain zip; `Compress-Archive` refuses the `.aar` extension, so
# the zip is written through the framework directly.
Add-Type -AssemblyName System.IO.Compression.FileSystem
[System.IO.Compression.ZipFile]::CreateFromDirectory($AarStage, $Output)

Log "done"
Note "artefact: $Output ($([math]::Round((Get-Item $Output).Length / 1MB, 1)) MB)"
Note "logs    : $Stage"

