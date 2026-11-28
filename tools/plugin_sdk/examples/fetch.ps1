<#
.SYNOPSIS
    按需获取 PlugFoundry 离线 SDK 的示例工程或 Lua 脚本示例（单个或全部）。

.DESCRIPTION
    让 AI/用户不必下载完整宿主源码或 SDK，也能拿到"按类型参考"的示例：
      默认 -Source release：从 GitHub Release 下载
        plugfoundry-sdk-<ver>-win64.zip，解压出 examples/<name>（C++ 工程）
        或 scripts/<name>（Lua 脚本插件，零编译）；0.3.0 起的 release 用新资产名，
        更早的 release 只有旧名 plugin-shot-sdk-*，脚本会在新名下载失败时自动回退；
      -Source repo：从 codeload 下载 main 分支 tar.gz，只抽
        <repo>/tools/plugin_sdk/examples/<name>/ 或 tools/plugin_sdk/scripts/<name>/
        （tar.exe 不可用时回退 zip）。

    Lua 脚本示例没有 CMake 工程：拷进宿主 <exe>/scripts/ 即可，详见 SDK
    docs/SCRIPTING.md 与 docs/PLUGIN_TYPES.md。

.PARAMETER Name
    示例名（examples/index.json 的 name，如 action_archive、example.timestamp_watermark），
    或 "all" 取全部。

.PARAMETER Dest
    目标目录；每个示例复制到 <Dest>/<name>。默认当前目录。

.PARAMETER Version
    SDK 版本（默认从同级 manifest.json / 仓库 CMakeLists.txt 推断，再回退 0.3.0）。

.PARAMETER Source
    release（默认）或 repo。

.PARAMETER Repo
    GitHub 仓库 owner/name，默认 explorer-exe-bilibili/PlugFoundry。

.PARAMETER Ref
    Source=repo 时的 git ref，默认 main。

.PARAMETER Force
    目标目录已存在且非空时覆盖。

.EXAMPLE
    .\fetch.ps1 -Name action_archive -Dest .\examples

.EXAMPLE
    .\fetch.ps1 -Name example.timestamp_watermark -Dest .\scripts

.EXAMPLE
    .\fetch.ps1 -Name all -Dest .\examples -Source repo
#>
[CmdletBinding()]
param(
    [string]$Name = "all",
    [string]$Dest = ".",
    [string]$Version = "",
    [ValidateSet("release", "repo")]
    [string]$Source = "release",
    [string]$Repo = "explorer-exe-bilibili/PlugFoundry",
    [string]$Ref = "main",
    [switch]$Force
)

$ErrorActionPreference = "Stop"

$scriptDir = $PSScriptRoot

# 下载基址：默认官方 GitHub；测试/内网镜像可用环境变量覆盖（行为与线上一致）。
$ReleaseBase = "https://github.com"
if ($env:PLUGFOUNDRY_FETCH_RELEASE_BASE) {
    $ReleaseBase = $env:PLUGFOUNDRY_FETCH_RELEASE_BASE.TrimEnd("/")
} elseif ($env:PLUGIN_SHOT_FETCH_RELEASE_BASE) {
    # 旧环境变量名（0.3.0 改名前的镜像配置）只做兼容回退；新代码一律用 PLUGFOUNDRY_*。
    $ReleaseBase = $env:PLUGIN_SHOT_FETCH_RELEASE_BASE.TrimEnd("/")
}
$CodeloadBase = "https://codeload.github.com"
if ($env:PLUGFOUNDRY_FETCH_CODELOAD_BASE) {
    $CodeloadBase = $env:PLUGFOUNDRY_FETCH_CODELOAD_BASE.TrimEnd("/")
} elseif ($env:PLUGIN_SHOT_FETCH_CODELOAD_BASE) {
    # 旧环境变量名（0.3.0 改名前的镜像配置）只做兼容回退；新代码一律用 PLUGFOUNDRY_*。
    $CodeloadBase = $env:PLUGIN_SHOT_FETCH_CODELOAD_BASE.TrimEnd("/")
}
if ([string]::IsNullOrEmpty($scriptDir)) {
    $scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
}
# SDK / 仓库布局里 scripts/ 是 examples/ 的兄弟目录（Lua 脚本示例库）。
$scriptsDir = [IO.Path]::GetFullPath((Join-Path (Join-Path $scriptDir "..") "scripts"))

# ---------------------------------------------------------------------------
# 小工具
# ---------------------------------------------------------------------------

function Resolve-SdkVersion {
    # SDK 布局：<SDK>/examples/fetch.ps1 -> <SDK>/manifest.json
    $manifest = Join-Path (Join-Path $scriptDir "..") "manifest.json"
    $manifest = [IO.Path]::GetFullPath($manifest)
    if (Test-Path -LiteralPath $manifest) {
        try {
            $json = Get-Content -LiteralPath $manifest -Raw | ConvertFrom-Json
            if ($json.sdk_version) { return [string]$json.sdk_version }
        } catch { }
    }
    # 仓库布局：<repo>/tools/plugin_sdk/examples/fetch.ps1 -> <repo>/CMakeLists.txt
    $cmake = [IO.Path]::GetFullPath((Join-Path (Join-Path (Join-Path $scriptDir "..") "..") "..\CMakeLists.txt"))
    if (Test-Path -LiteralPath $cmake) {
        $text = Get-Content -LiteralPath $cmake -Raw
        if ($text -match 'VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)') { return $Matches[1] }
    }
    return "0.3.0"
}

function Get-TargetNames {
    # 可取的示例名 = examples/<name>（C++ 工程，有 metadata.json）+ scripts/<name>
    # （Lua 脚本，有 metadata.json + main.lua）。两类都复制到 <Dest>/<name>。
    $names = @()
    foreach ($dir in Get-ChildItem -LiteralPath $scriptDir -Directory) {
        if (Test-Path -LiteralPath (Join-Path $dir.FullName "metadata.json")) {
            $names += $dir.Name
        }
    }
    if (Test-Path -LiteralPath $scriptsDir) {
        foreach ($dir in Get-ChildItem -LiteralPath $scriptsDir -Directory) {
            if ((Test-Path -LiteralPath (Join-Path $dir.FullName "metadata.json")) -and
                (Test-Path -LiteralPath (Join-Path $dir.FullName "main.lua"))) {
                $names += $dir.Name
            }
        }
    }
    return ($names | Sort-Object -Unique)
}

function Resolve-Targets {
    param([string]$Requested)
    $all = @(Get-TargetNames)
    if ($all.Count -eq 0) {
        throw "示例目录 $scriptDir 与脚本目录 $scriptsDir 里没有可用的示例。"
    }
    if ($Requested.Trim().ToLowerInvariant() -eq "all") {
        return $all
    }
    $targets = @()
    foreach ($part in $Requested.Split(",")) {
        $candidate = $part.Trim()
        if ([string]::IsNullOrEmpty($candidate)) { continue }
        if (-not ($all -contains $candidate)) {
            throw "未知示例 '$candidate'。可用示例：$($all -join ', ')"
        }
        $targets += $candidate
    }
    if ($targets.Count -eq 0) {
        throw "-Name 为空；可用示例：$($all -join ', ')"
    }
    return $targets
}

function Resolve-DestDir {
    param([string]$Path)
    if (-not [IO.Path]::IsPathRooted($Path)) {
        $Path = Join-Path (Get-Location).Path $Path
    }
    $full = [IO.Path]::GetFullPath($Path)
    if (-not (Test-Path -LiteralPath $full)) {
        New-Item -ItemType Directory -Path $full -Force | Out-Null
    }
    return $full
}

function Copy-ExampleDir {
    param([string]$SourceDir, [string]$ExampleName, [string]$DestDir)
    $target = Join-Path $DestDir $ExampleName
    if (Test-Path -LiteralPath $target) {
        $entries = @(Get-ChildItem -LiteralPath $target -Force)
        if ($entries.Count -gt 0 -and -not $Force) {
            throw "目标已存在且非空：$target（确认覆盖请加 -Force）"
        }
        Remove-Item -LiteralPath $target -Recurse -Force
    }
    Copy-Item -LiteralPath $SourceDir -Destination $target -Recurse -Force
    Write-Host "  -> $target"
}

function Get-TargetSource {
    # SDK 根下按名字找源目录：examples/<name>（C++ 工程）或 scripts/<name>（Lua 脚本）。
    param([string]$SdkDir, [string]$Example)
    $candidate = Join-Path (Join-Path $SdkDir "examples") $Example
    if (Test-Path -LiteralPath $candidate) { return $candidate }
    $candidate = Join-Path (Join-Path $SdkDir "scripts") $Example
    if (Test-Path -LiteralPath $candidate) { return $candidate }
    return $null
}

function Find-RepoTargetSource {
    # repo tar/zip 解压树里找 tools/plugin_sdk/{examples,scripts}/<name>。
    param([string]$Root, [string]$Example)
    $probe = @(Get-ChildItem -LiteralPath $Root -Recurse -Directory -Filter $Example `
                   -ErrorAction SilentlyContinue |
               Where-Object {
                   $_.FullName -match ('[\\/]tools[\\/]plugin_sdk[\\/](examples|scripts)[\\/]' +
                                       [regex]::Escape($Example) + '$')
               })
    if ($probe.Count -gt 0) { return $probe[0].FullName }
    return $null
}

function Invoke-Download {
    param([string]$Uri, [string]$OutFile)
    # 优先用 gh（若有、且仓库是 GitHub 时），失败回退 Invoke-WebRequest。
    if ($VersionTag -and $ReleaseBase -eq "https://github.com" -and (Get-Command gh -ErrorAction SilentlyContinue)) {
        try {
            $dir = Split-Path -Parent $OutFile
            $file = Split-Path -Leaf $OutFile
            & gh release download $VersionTag --repo $Repo --pattern $file --dir $dir --clobber 2>$null
            if (Test-Path -LiteralPath $OutFile) { return }
        } catch { }
    }
    $probe = Get-Command Invoke-WebRequest -ErrorAction SilentlyContinue
    if ($null -eq $probe) { throw "当前环境没有 Invoke-WebRequest，无法下载 $Uri" }
    Invoke-WebRequest -Uri $Uri -OutFile $OutFile -UseBasicParsing
}

function Test-Sha256 {
    param([string]$File, [string]$ShaFile)
    if (-not (Test-Path -LiteralPath $ShaFile)) {
        Write-Warning "没有找到 .sha256 校验文件，跳过校验：$ShaFile"
        return
    }
    $text = (Get-Content -LiteralPath $ShaFile -Raw).Trim()
    if ($text -match '([0-9a-fA-F]{64})') {
        $expected = $Matches[1].ToLowerInvariant()
        $actual = (Get-FileHash -LiteralPath $File -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($expected -ne $actual) {
            throw "sha256 校验失败：期望 $expected，实际 $actual（删包重试或检查下载源）"
        }
        Write-Host "  sha256 校验通过"
    }
}

# ---------------------------------------------------------------------------
# release 源：下载 SDK 核心包，解压出 examples/<name>
# ---------------------------------------------------------------------------

function Get-FromRelease {
    param([string]$VersionText, [string[]]$Targets, [string]$DestDir, [string]$TempDir)

    # 资产名迁移：0.3.0 起是 plugfoundry-sdk-*；更早的 release（<= 0.2.0）只有旧名
    # plugin-shot-sdk-*。先试新名，下载失败再回退旧名，并在输出里写明用的是旧资产。
    $zipName = "plugfoundry-sdk-$VersionText-win64.zip"
    $baseUrl = "$ReleaseBase/$Repo/releases/download/v$VersionText/$zipName"
    $zipPath = Join-Path $TempDir $zipName
    $shaPath = Join-Path $TempDir "$zipName.sha256"

    $script:VersionTag = "v$VersionText"
    Write-Host "[fetch] 下载 $baseUrl"
    try {
        Invoke-Download -Uri $baseUrl -OutFile $zipPath
    } catch {
        $legacyName = "plugin-shot-sdk-$VersionText-win64.zip"
        $legacyUrl = "$ReleaseBase/$Repo/releases/download/v$VersionText/$legacyName"
        Write-Host "[fetch] 新资产名不可用，回退旧资产名 $legacyName（0.2.0 及更早的 release 用旧名）"
        Write-Host "[fetch] 下载 $legacyUrl"
        $zipName = $legacyName
        $baseUrl = $legacyUrl
        $zipPath = Join-Path $TempDir $zipName
        $shaPath = Join-Path $TempDir "$zipName.sha256"
        try {
            Invoke-Download -Uri $baseUrl -OutFile $zipPath
        } catch {
            throw ("无法下载 SDK 核心包：$($_.Exception.Message)`n" +
                   "  当前离线/无网络时不能用 -Source release；" +
                   "请改用 -Source repo（需要能访问 codeload.github.com），" +
                   "或直接复制本机已解压 SDK 的 examples/<name> 目录。")
        }
    }
    try {
        Invoke-Download -Uri "$baseUrl.sha256" -OutFile $shaPath
    } catch {
        Write-Warning "没有下载到 $zipName.sha256（继续，但无法校验哈希）"
    }
    if (-not (Test-Path -LiteralPath $zipPath)) {
        throw "下载后没有找到 $zipPath"
    }
    Test-Sha256 -File $zipPath -ShaFile $shaPath

    $extractDir = Join-Path $TempDir "release"
    New-Item -ItemType Directory -Path $extractDir -Force | Out-Null
    Write-Host "[fetch] 解压 $zipName"
    Expand-Archive -LiteralPath $zipPath -DestinationPath $extractDir -Force

    # 找 SDK 根：release zip 是单根目录（含 manifest.json）；老 SDK 退而找 examples/index.json。
    $sdkDir = $null
    foreach ($candidate in Get-ChildItem -LiteralPath $extractDir -Directory) {
        if (Test-Path -LiteralPath (Join-Path $candidate.FullName "manifest.json")) {
            $sdkDir = $candidate.FullName
            break
        }
    }
    if ($null -eq $sdkDir) {
        $probeFiles = @(Get-ChildItem -LiteralPath $extractDir -Recurse -Filter "manifest.json" -File)
        if ($probeFiles.Count -gt 0) { $sdkDir = $probeFiles[0].DirectoryName }
    }
    if ($null -eq $sdkDir) {
        $probeFiles = @(Get-ChildItem -LiteralPath $extractDir -Recurse -Filter "index.json" -File |
                        Where-Object { $_.DirectoryName -match '[\\/]examples$' })
        if ($probeFiles.Count -gt 0) { $sdkDir = Split-Path -Parent $probeFiles[0].DirectoryName }
    }
    if ($null -eq $sdkDir) {
        throw ("这个 release 资产里的 SDK 不含示例库（$zipName）。`n" +
               "  SDK 版本 $VersionText 的 release 可能早于示例库发布；" +
               "请改用 -Source repo 直接取仓库 main 的 examples/ 与 scripts/。")
    }

    foreach ($example in $Targets) {
        $source = Get-TargetSource -SdkDir $sdkDir -Example $example
        if ($null -eq $source) {
            throw "release 里的 SDK 不含示例 '$example'（$sdkDir 下 examples/ 与 scripts/ 都没有）。请改用 -Source repo。"
        }
        Copy-ExampleDir -SourceDir $source -ExampleName $example -DestDir $DestDir
    }
}

# ---------------------------------------------------------------------------
# repo 源：codeload tar.gz 只抽 tools/plugin_sdk/{examples,scripts}/<name>/
# ---------------------------------------------------------------------------

function Get-FromRepo {
    param([string[]]$Targets, [string]$DestDir, [string]$TempDir)

    $tarball = Join-Path $TempDir "repo.tar.gz"
    $tarUrl = "$CodeloadBase/$Repo/tar.gz/refs/heads/$Ref"
    Write-Host "[fetch] 下载 $tarUrl"
    try {
        Invoke-Download -Uri $tarUrl -OutFile $tarball
    } catch {
        throw ("无法下载仓库 tar.gz：$($_.Exception.Message)`n" +
               "  当前离线/无网络时请直接复制本机 SDK 的 examples/<name> 目录，或手动下载：`n" +
               "  $tarUrl")
    }

    $extractDir = Join-Path $TempDir "repo"
    New-Item -ItemType Directory -Path $extractDir -Force | Out-Null

    $tarExe = $null
    $tarCommand = Get-Command tar.exe -ErrorAction SilentlyContinue
    if ($null -ne $tarCommand) { $tarExe = $tarCommand.Source }
    if ($null -eq $tarExe) {
        $tarCommand = Get-Command tar -ErrorAction SilentlyContinue
        if ($null -ne $tarCommand) { $tarExe = $tarCommand.Source }
    }

    $usedTar = $false
    if ($null -ne $tarExe) {
        Write-Host "[fetch] 用 tar 只抽取 tools/plugin_sdk/{examples,scripts}/<name>/（$tarExe）"
        # bsdtar / GNU tar 都把位置参数当"要抽取的成员模式"；抽不到时不要依赖
        # 退出码或 stderr（NativeCommandError 在 Stop 模式下会终止脚本），
        # 下面统一按目录/文件是否存在判断，必要时回退 zip。
        $previousEap = $ErrorActionPreference
        $ErrorActionPreference = "Continue"
        try {
            foreach ($example in $Targets) {
                & $tarExe -xzf $tarball -C $extractDir `
                    "*/tools/plugin_sdk/examples/$example/*" `
                    "*/tools/plugin_sdk/scripts/$example/*" 2>$null | Out-Null
            }
        } catch {
        } finally {
            $ErrorActionPreference = $previousEap
        }
        $usedTar = $true
    }

    $missingSource = $false
    foreach ($example in $Targets) {
        if ($null -eq (Find-RepoTargetSource -Root $extractDir -Example $example)) {
            $missingSource = $true
            break
        }
    }

    if ($missingSource) {
        # tar 不可用（或 bsdtar 不支持多模式）：回退下载 zip 再解压。
        if ($usedTar) {
            Write-Warning "tar 没能抽出全部目标示例，回退 zip 解压"
        }
        $zipPath = Join-Path $TempDir "repo.zip"
        $zipUrl = "$CodeloadBase/$Repo/zip/refs/heads/$Ref"
        Write-Host "[fetch] 下载 $zipUrl"
        try {
            Invoke-Download -Uri $zipUrl -OutFile $zipPath
        } catch {
            throw ("无法下载仓库 zip：$($_.Exception.Message)`n" +
                   "  当前离线/无网络时请直接复制本机 SDK 的 examples/<name> 或 scripts/<name> 目录。")
        }
        Expand-Archive -LiteralPath $zipPath -DestinationPath $extractDir -Force
    }

    foreach ($example in $Targets) {
        $source = Find-RepoTargetSource -Root $extractDir -Example $example
        if ($null -eq $source) {
            throw ("仓库里没有示例 '$example'（检查 -Repo/-Ref：$Repo@$Ref）。`n" +
                   "  https://github.com/$Repo/tree/$Ref/tools/plugin_sdk/examples 或 .../scripts")
        }
        Copy-ExampleDir -SourceDir $source -ExampleName $example -DestDir $DestDir
    }
}

# ---------------------------------------------------------------------------
# 主流程
# ---------------------------------------------------------------------------

if ([string]::IsNullOrEmpty($Version)) {
    $Version = Resolve-SdkVersion
}
$targets = @(Resolve-Targets -Requested $Name)
$destDir = Resolve-DestDir -Path $Dest

Write-Host "[fetch] 示例：$($targets -join ', ')"
Write-Host "[fetch] 来源：$Source（SDK 版本 $Version）"
Write-Host "[fetch] 目标：$destDir"

$tempRoot = Join-Path ([IO.Path]::GetTempPath()) ("plugfoundry-examples-" + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $tempRoot -Force | Out-Null
try {
    if ($Source -eq "release") {
        Get-FromRelease -VersionText $Version -Targets $targets -DestDir $destDir -TempDir $tempRoot
    } else {
        Get-FromRepo -Targets $targets -DestDir $destDir -TempDir $tempRoot
    }
} finally {
    Remove-Item -LiteralPath $tempRoot -Recurse -Force -ErrorAction SilentlyContinue
}

Write-Host ""
Write-Host "[fetch] 完成：$($targets.Count) 个示例已复制到 $destDir"
foreach ($example in $targets) {
    Write-Host ("  {0} -> {1}" -f $example, (Join-Path $destDir $example))
    if (Test-Path -LiteralPath (Join-Path (Join-Path $destDir $example) "main.lua")) {
        Write-Host "      （Lua 脚本：拷进宿主 <exe 目录>/scripts/，重启宿主或 --publish script_host.reload；不用编译）"
    }
}
Write-Host "下一步：C++ 示例用 cmake -S <示例目录> -B <构建目录> -G Ninja -DCMAKE_BUILD_TYPE=Release -DSHOT_SDK_ROOT=<SDK 根> 构建；Lua 脚本示例不需要编译。"
