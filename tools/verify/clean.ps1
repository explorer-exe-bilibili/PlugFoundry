<#
.SYNOPSIS
    清理 PlugFoundry 仓库里 gitignored 的构建 / 验证产物。

.DESCRIPTION
    默认清理：build/verify/、build_number.txt、仓库根 *.obj、sdk/、dist/sdk/。
    dist/ 下的 *.zip（宿主便携包 / SDK 发布资产）不会被删除。
    -All 额外清理 build/Windows 与 build/Linux（整目录，慎用：下次构建要全量重编）。
    所有目标路径先解析成绝对路径，并确认在仓库根之下才删除；不存在的项静默跳过。

.PARAMETER All
    额外清理 build/Windows、build/Linux。

.EXAMPLE
    powershell -NoProfile -ExecutionPolicy Bypass -File tools/verify/clean.ps1

.EXAMPLE
    powershell -NoProfile -ExecutionPolicy Bypass -File tools/verify/clean.ps1 -All
#>
[CmdletBinding()]
param(
    [switch]$All
)

$ErrorActionPreference = 'Stop'
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path.TrimEnd('\')
$Removed = 0

function Get-RelativeRepoPath {
    param([string]$FullPath)
    return $FullPath.Substring($RepoRoot.Length + 1).Replace('\', '/')
}

# 删除前的防呆：解析后的绝对路径必须在仓库根之下（不是仓库根本身、也不是盘符根）。
function Assert-InRepo {
    param([string]$Path)
    $full = [System.IO.Path]::GetFullPath($Path)
    $root = [System.IO.Path]::GetFullPath($RepoRoot)
    if ($full -eq $root -or
        -not $full.StartsWith($root + '\', [System.StringComparison]::OrdinalIgnoreCase)) {
        throw "拒绝清理仓库外路径: $full"
    }
    return $full
}

function Remove-RepoItem {
    param([string]$Path)
    $full = Assert-InRepo $Path
    if (-not (Test-Path -LiteralPath $full)) {
        return
    }
    $item = Get-Item -LiteralPath $full -Force
    if ($item.PSIsContainer) {
        Remove-Item -LiteralPath $full -Recurse -Force
    } else {
        Remove-Item -LiteralPath $full -Force
    }
    $script:Removed++
    Write-Host ('[clean] 删除 {0}' -f (Get-RelativeRepoPath $full))
}

Write-Host ('[clean] 仓库根: {0}' -f $RepoRoot)

# 1) 一次性验证产物：tools/verify 的冒烟脚本都往这里写（gitignored）。
Remove-RepoItem (Join-Path $RepoRoot 'build\verify')

# 2) 构建号：每次 configure 自动 +1，是构建脚本改的，不属于源码改动。
Remove-RepoItem (Join-Path $RepoRoot 'build_number.txt')

# 3) 仓库根散落的 *.obj（历史构建 / 手工编译遗留）。
Get-ChildItem -LiteralPath $RepoRoot -Filter '*.obj' -File -Force -ErrorAction SilentlyContinue |
    ForEach-Object { Remove-RepoItem $_.FullName }

# 4) export_sdk 导出的 SDK 中间目录（package_sdk 之后发布 zip 才在 dist/）。
Remove-RepoItem (Join-Path $RepoRoot 'sdk')

# 5) package_sdk 的 staging 目录 dist/sdk/；dist/*.zip 是发布资产，保留不动。
Remove-RepoItem (Join-Path $RepoRoot 'dist\sdk')

# 6) -All 才清构建目录：默认不动，避免每次清理后都要全量重编。
if ($All) {
    Remove-RepoItem (Join-Path $RepoRoot 'build\Windows')
    Remove-RepoItem (Join-Path $RepoRoot 'build\Linux')
} else {
    Write-Host '[clean] 构建目录保留（build/Windows、build/Linux）；需要时加 -All'
}

if ($Removed -eq 0) {
    Write-Host '[clean] 没有需要清理的内容（工作区已经是干净的）'
} else {
    Write-Host ('[clean] 完成：删除 {0} 项' -f $Removed)
}
