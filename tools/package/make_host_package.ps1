# ============================================================================
#  tools/package/make_host_package.ps1 —— 打 Windows 便携发行包
#
#  用法（在仓库根、Release 构建完成之后）：
#    powershell -NoProfile -ExecutionPolicy Bypass -File tools/package/make_host_package.ps1
#    powershell ... -Version 0.3.0 -BinDir build\Windows\bin -OutDir dist [-Notes "发行说明"]
#
#  产物：dist\PlugFoundry-<版本>-win64.zip、同目录 .sha256（sha256sum 格式）与
#  update.json（自动更新更新源的版本清单：version/published_at/notes/assets.win64）。
#
#  只打包宿主运行必需的东西（对齐 0.2.0 发布包；静态混合布局）：
#    PlugFoundry.exe / PlugFoundry.ico / PlugFoundryUpdater.exe（必需更新助手）
#    files\（内置语言包目录结构，含外部包与 README）
#    scripts\（只带时间水印脚本示例；SDK/仓库仍保留全部 5 个示例）
#    plugins\<name>.dll（平铺插件：自身静态链接依赖；不打包 example_processor.dll 开发示例）
#    plugins\<pkg>\（包目录插件：DLL + 私有 runtime\ 动态依赖，例如 opencv_provider）
#    README.md / README.en.md / LICENSE / NOTICE / THIRD_PARTY_LICENSES\
#
#  静态混合布局下 bin 根目录【不允许任何第三方 DLL】：宿主与普通插件全静态链接，
#  唯一的动态库在 plugins\opencv_provider\runtime\ 里。脚本会显式校验，防止把
#  旧动态布局（根目录一堆 vcpkg DLL）的产物误打进去。
#
#  明确不打包：*.pdb、*.ilk、*.lib、host.log、config.json、verify 产物。
#
#  说明：PowerShell 5.1 读 UTF-8 脚本需要 BOM（AGENTS.md §7.11），本文件为
#  UTF-8 BOM + CRLF；路径一律用 Join-Path 拼，避免中文路径下字符串拼接出错。
# ============================================================================
param(
    [string]$Version = '0.3.0',
    [string]$BinDir = 'build\Windows\bin',
    [string]$OutDir = 'dist',
    [string]$Notes = '',
    [switch]$KeepStage
)

$ErrorActionPreference = 'Stop'

# 仓库根：本脚本位于 tools\package\ 下，向上一级是 tools，再上一级是仓库根。
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
function Resolve-Under([string]$Path) {
    if ([System.IO.Path]::IsPathRooted($Path)) { return $Path }
    return [System.IO.Path]::GetFullPath((Join-Path $RepoRoot $Path))
}

$BinFull = Resolve-Under $BinDir
$OutFull = Resolve-Under $OutDir
$Exe = Join-Path $BinFull 'PlugFoundry.exe'
if (-not (Test-Path -LiteralPath $Exe)) {
    throw "找不到宿主产物：$Exe（先做 Release 构建：见 AGENTS.md §6）"
}
$UpdaterExe = Join-Path $BinFull 'PlugFoundryUpdater.exe'
if (-not (Test-Path -LiteralPath $UpdaterExe)) {
    throw ("找不到更新助手：$UpdaterExe（先构建 PlugFoundryUpdater 目标：" +
           "cmake --build build\Windows --target PlugFoundryUpdater；便携包缺少它时无法安装后续更新）")
}

$PackageName = "PlugFoundry-$Version-win64"
$StageRoot = Join-Path $OutFull 'staging'
$Stage = Join-Path $StageRoot $PackageName
$ZipPath = Join-Path $OutFull "$PackageName.zip"
$ShaPath = "$ZipPath.sha256"

if (Test-Path -LiteralPath $StageRoot) { Remove-Item -LiteralPath $StageRoot -Recurse -Force }
New-Item -ItemType Directory -Path $Stage -Force | Out-Null
New-Item -ItemType Directory -Path $OutFull -Force | Out-Null

function Copy-Required([string]$Path, [string]$Destination) {
    if (-not (Test-Path -LiteralPath $Path)) {
        throw "发行包缺少必需文件：$Path"
    }
    Copy-Item -LiteralPath $Path -Destination $Destination -Force
}

# --- 1. 宿主 exe / 图标 ------------------------------------------------------
Copy-Required $Exe $Stage
Copy-Required $UpdaterExe $Stage
$Icon = Join-Path $BinFull 'PlugFoundry.ico'
if (Test-Path -LiteralPath $Icon) { Copy-Item -LiteralPath $Icon -Destination $Stage -Force }

# 静态混合布局：bin 根目录必须零第三方 DLL（旧动态布局会在这里有一堆 vcpkg DLL）。
# 打进去会把"全静态"退化成"半动态"，而且和包目录 runtime\ 里的版本可能撞车。
$rootDlls = @(Get-ChildItem -LiteralPath $BinFull -Filter '*.dll' -File)
if ($rootDlls.Count -gt 0) {
    throw ("bin 根目录出现 $($rootDlls.Count) 个 DLL，静态混合布局要求根目录零 DLL：" +
           (($rootDlls | ForEach-Object { $_.Name }) -join ', ') +
           "（先确认构建用的是 static hybrid 布局且 copy_dlls 自检通过）")
}

# --- 2. files\（语言包目录）---------------------------------------------------
$FilesDir = Join-Path $BinFull 'files'
if (Test-Path -LiteralPath $FilesDir) {
    Copy-Item -LiteralPath $FilesDir -Destination $Stage -Recurse -Force
} else {
    Write-Warning "bin 下没有 files\，发行包不含外部语言包目录"
}

# --- 2b. scripts\（0.3.0 Lua 示例脚本，取权威源 tools\plugin_sdk\scripts）--------
# 不能从 build\...\bin\scripts 取：那是开发期手工拷贝，可能遗留旧命名；发布包脚本须取自
# 仓库 tools\plugin_sdk\scripts（与 SDK scripts/ 同源）。
$ScriptsDir = Join-Path $RepoRoot 'tools\plugin_sdk\scripts'
if (-not (Test-Path -LiteralPath $ScriptsDir)) {
    throw "找不到 tools\plugin_sdk\scripts\，无法打入 Lua 示例脚本，拒绝打包"
}
# 便携包只保留一个脚本示例：时间水印。其余示例仍在仓库/SDK 供开发者取用。
$PortableScripts = @('example.timestamp_watermark')
$ScriptsStage = Join-Path $Stage 'scripts'
New-Item -ItemType Directory -Path $ScriptsStage -Force | Out-Null
foreach ($scriptName in $PortableScripts) {
    $scriptSrc = Join-Path $ScriptsDir $scriptName
    if (-not (Test-Path -LiteralPath $scriptSrc -PathType Container)) {
        throw "找不到脚本示例 $scriptName（$scriptSrc），拒绝打包"
    }
    Copy-Item -LiteralPath $scriptSrc -Destination $ScriptsStage -Recurse -Force
}

# --- 3. plugins\（平铺插件 DLL + 包目录插件）----------------------------------
$PluginsDir = Join-Path $BinFull 'plugins'
if (-not (Test-Path -LiteralPath $PluginsDir)) {
    throw "bin 下没有 plugins\：宿主无法加载任何能力，拒绝打包"
}
$PluginStage = Join-Path $Stage 'plugins'
New-Item -ItemType Directory -Path $PluginStage -Force | Out-Null

# 3.1 平铺插件：plugins\<name>.dll（example_processor.dll 是开发示例，不进便携包）
$ExcludedPluginFiles = @('example_processor.dll')
$pluginCount = 0
Get-ChildItem -LiteralPath $PluginsDir -Filter '*.dll' -File | Where-Object { $ExcludedPluginFiles -notcontains $_.Name } | ForEach-Object {
    Copy-Item -LiteralPath $_.FullName -Destination $PluginStage -Force
    $pluginCount++
}
foreach ($excludedName in $ExcludedPluginFiles) {
    if (Test-Path -LiteralPath (Join-Path $PluginStage $excludedName)) {
        throw "不应打包的开发示例 $excludedName 被复制进了包，拒绝打包"
    }
}

# 3.2 包目录插件：plugins\<pkg>\<name>.dll + plugins\<pkg>\runtime\*.dll
#     包目录的 runtime\ 是插件私有的动态依赖（静态混合布局下只有 opencv_provider
#     会有），宿主加载时用 AddDllDirectory 解析；只拷 DLL，调试符号/中间产物不进包。
$packageCount = 0
$runtimeDllCount = 0
Get-ChildItem -LiteralPath $PluginsDir -Directory | ForEach-Object {
    $pkgDir = $_.FullName
    $pkgDlls = @(Get-ChildItem -LiteralPath $pkgDir -Filter '*.dll' -File)
    if ($pkgDlls.Count -eq 0) {
        Write-Warning "插件包目录 $($_.Name) 里没有 DLL，已跳过"
        return
    }
    $destPkg = Join-Path $PluginStage $_.Name
    New-Item -ItemType Directory -Path $destPkg -Force | Out-Null
    foreach ($pkgDll in $pkgDlls) {
        Copy-Item -LiteralPath $pkgDll.FullName -Destination $destPkg -Force
        $pluginCount++
    }
    $runtimeDir = Join-Path $pkgDir 'runtime'
    if (Test-Path -LiteralPath $runtimeDir) {
        $runtimeDlls = @(Get-ChildItem -LiteralPath $runtimeDir -Filter '*.dll' -File)
        if ($runtimeDlls.Count -eq 0) {
            throw "包目录 $($_.Name) 的 runtime\ 为空：动态依赖没有布置（检查 copy_opencv_runtime）"
        }
        $destRuntime = Join-Path $destPkg 'runtime'
        New-Item -ItemType Directory -Path $destRuntime -Force | Out-Null
        foreach ($runtimeDll in $runtimeDlls) {
            Copy-Item -LiteralPath $runtimeDll.FullName -Destination $destRuntime -Force
            $runtimeDllCount++
        }
    }
    $packageCount++
}
if ($pluginCount -eq 0) { throw "plugins\ 里没有任何 DLL，拒绝打包" }

# --- 4. 许可证 -----------------------------------------------------------------
Copy-Required (Join-Path $RepoRoot 'LICENSE') $Stage
Copy-Required (Join-Path $RepoRoot 'NOTICE') $Stage
foreach ($readmeName in @('README.md', 'README.en.md')) {
    $readmePath = Join-Path $RepoRoot $readmeName
    if (Test-Path -LiteralPath $readmePath) {
        Copy-Item -LiteralPath $readmePath -Destination $Stage -Force
    }
}
# 第三方许可证：优先用 SDK 导出的 THIRD_PARTY_LICENSES（tools/plugin_sdk/licenses 全量），
# 没有导出过时退到 tools\plugin_sdk\licenses\（同一批文件的源）。
$Licenses = Join-Path $RepoRoot 'sdk\THIRD_PARTY_LICENSES'
if (-not (Test-Path -LiteralPath $Licenses)) {
    $Licenses = Join-Path $RepoRoot 'tools\plugin_sdk\licenses'
}
if (Test-Path -LiteralPath $Licenses) {
    Copy-Item -LiteralPath $Licenses -Destination (Join-Path $Stage 'THIRD_PARTY_LICENSES') -Recurse -Force
} else {
    Write-Warning "找不到第三方许可证目录，发行包不含 THIRD_PARTY_LICENSES"
}

# 简短的包内说明：用户解压后第一眼知道怎么打开。
$QuickStart = @"
PlugFoundry $Version（Windows x64 便携版）
1. 解压到任意目录（不要只把 exe 拖出来，插件与语言包在子目录里）。
2. 运行 PlugFoundry.exe。默认在托盘里，右键托盘图标截屏/设置。
3. 插件在 plugins\ 目录（opencv_provider 在自己包目录里带 runtime\）；Lua 时间水印示例脚本在 scripts\；
   语言包在 files\lang\。插件与脚本说明见 README.md（完整文档见 GitHub 仓库）。
4. PlugFoundryUpdater.exe 是自动更新的独立安装助手，必须与 PlugFoundry.exe 同目录，请勿单独删除。
许可证：Apache-2.0（LICENSE）；第三方组件见 NOTICE 与 THIRD_PARTY_LICENSES\。
"@
Set-Content -LiteralPath (Join-Path $Stage 'QUICKSTART.txt') -Value $QuickStart -Encoding UTF8

# --- 5. 压缩 + sha256 ----------------------------------------------------------
if (Test-Path -LiteralPath $ZipPath) { Remove-Item -LiteralPath $ZipPath -Force }
Add-Type -AssemblyName System.IO.Compression.FileSystem
[System.IO.Compression.ZipFile]::CreateFromDirectory(
    $Stage, $ZipPath, [System.IO.Compression.CompressionLevel]::Optimal, $true)

$hash = (Get-FileHash -LiteralPath $ZipPath -Algorithm SHA256).Hash.ToLowerInvariant()
$zipName = Split-Path -Leaf $ZipPath
# 与 `sha256sum -c` 兼容的格式：<hash>  <文件名>
Set-Content -LiteralPath $ShaPath -Value "$hash  $zipName" -Encoding ASCII

# 自动更新更新源清单（放到版本目录，与 zip/.sha256 同级；assets.win64.url 是 zip
# 文件名，auto_update 通过 Alist/OpenList 的 fs/get raw_url 下载）。UTF-8 无 BOM，
# 键顺序固定便于人工比对。
$publishedAt = [DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ')
$zipLength = (Get-Item -LiteralPath $ZipPath).Length
$updateDoc = [ordered]@{
    schema       = 1
    version      = $Version
    published_at = $publishedAt
    notes        = $Notes
    assets       = [ordered]@{
        win64 = [ordered]@{
            url    = $zipName
            size   = [int64]$zipLength
            sha256 = $hash
        }
    }
}
$UpdateJsonPath = Join-Path $OutFull 'update.json'
$updateJsonText = ($updateDoc | ConvertTo-Json -Depth 5) + "`n"
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
[System.IO.File]::WriteAllText($UpdateJsonPath, $updateJsonText, $utf8NoBom)

if (-not $KeepStage) { Remove-Item -LiteralPath $StageRoot -Recurse -Force -ErrorAction SilentlyContinue }

$sizeMb = [math]::Round((Get-Item -LiteralPath $ZipPath).Length / 1MB, 2)
Write-Host ""
Write-Host "发行包：$ZipPath"
Write-Host ("  大小：{0} MB，插件 {1} 个（包目录 {2} 个，私有 runtime DLL {3} 个）" -f
            $sizeMb, $pluginCount, $packageCount, $runtimeDllCount)
Write-Host "  sha256：$hash"
Write-Host "  校验文件：$ShaPath"
Write-Host "  更新清单：$UpdateJsonPath"
