# ============================================================================
#  smoke_capture.ps1 —— 一次性截屏冒烟（0.2.0 通用 CLI）
#
#  0.2.0 起 `--capture` 是插件贡献的别名，宿主只保留通用
#  `--publish <topic> --expect <topic> --fail <topic>`：命中 expect 时把该事件的
#  payload 原样打印到 stdout。本脚本用显式 --publish 形式验证"宿主零截图知识"的
#  通用链路，并解析 stdout 的 capture.done JSON：
#    · 宿主 exit 0、stdout 最后一行是合法 JSON；
#    · path / width / height 字段齐全，path 指向的文件存在、是 PNG；
#    · PNG 尺寸 = JSON 里的 width/height = 物理虚拟桌面（双屏时 3584x1600 这类）。
#
#  用法： powershell -NoProfile -ExecutionPolicy Bypass -File tools/verify/smoke_capture.ps1
#  前提： 已构建（tools/verify/build.sh）；会先杀掉已有宿主进程并备份 config.json。
# ============================================================================
. (Join-Path $PSScriptRoot "common.ps1")
Initialize-PmAwareness

Write-Step "一次性截屏冒烟（--publish capture.request）"
Stop-Host
Backup-Config

$virtual = Get-VirtualDesktopRect
Write-Host ("物理虚拟桌面：{0}x{1} @ ({2},{3})" -f $virtual.Width, $virtual.Height, $virtual.X, $virtual.Y)

$stdoutPath = Join-Path $script:OutDir "smoke_capture.stdout.json"
$arguments = @(
    "--publish", "capture.request",
    "--expect", "capture.done",
    "--fail", "capture.failed",
    "--timeout-ms", "60000"
)
$process = Start-Host $arguments -WarmupSeconds 0 -StandardOutputPath $stdoutPath
$finished = $process.WaitForExit(90000)
Check "宿主在 90s 内退出" $finished
$exitCode = if ($finished) { $process.ExitCode } else { -1 }
if (-not $finished) { Stop-Host }
# 宿主已退出：把异步读到的 stdout 落盘（--publish 的成功结果就是那一行 JSON）。
Complete-HostStandardOutput $process
Check "退出码 = 0" ($exitCode -eq 0) ("实际 {0}" -f $exitCode)

# 机器可读模式 stdout 只有 payload 一行；容错地取最后一个以 "{" 开头的非空行。
$payloadLine = $null
if (Test-Path $stdoutPath) {
    $raw = Get-Content $stdoutPath -Raw -Encoding UTF8 -ErrorAction SilentlyContinue
    if ($raw) {
        foreach ($line in ($raw -split "`r?`n")) {
            $trimmed = $line.Trim()
            if ($trimmed.StartsWith("{")) { $payloadLine = $trimmed }
        }
    }
}
Check "stdout 有 capture.done JSON" ($null -ne $payloadLine) $(if ($payloadLine) { $payloadLine } else { "文件：$stdoutPath" })

$done = $null
if ($payloadLine) {
    try { $done = $payloadLine | ConvertFrom-Json } catch { $done = $null }
}
Check "capture.done 是合法 JSON 对象" ($null -ne $done) $(if ($done) { "" } else { "解析失败" })

if ($done) {
    $hasPath = ($null -ne $done.path -and [string]$done.path -ne "")
    $hasSize = ($null -ne $done.width -and $null -ne $done.height -and
        [int]$done.width -gt 0 -and [int]$done.height -gt 0)
    Check "capture.done 带 path / width / height" ($hasPath -and $hasSize) `
        ("path={0} {1}x{2}" -f $done.path, $done.width, $done.height)

    $imagePath = [string]$done.path
    if ($imagePath -and -not [System.IO.Path]::IsPathRooted($imagePath)) {
        $imagePath = Join-Path (Split-Path $script:HostExe) $imagePath
    }
    Check "截图文件存在" ($imagePath -and (Test-Path $imagePath)) $imagePath
    if ($imagePath -and (Test-Path $imagePath)) {
        $size = Get-ImageSize $imagePath
        Check "截图尺寸 = capture.done 里的 width/height" `
            ($size.Width -eq [int]$done.width -and $size.Height -eq [int]$done.height) `
            ("{0}x{1}，JSON {2}x{3}" -f $size.Width, $size.Height, $done.width, $done.height)
        Check "截图尺寸 = 物理虚拟桌面" `
            ($size.Width -eq $virtual.Width -and $size.Height -eq $virtual.Height) `
            ("{0}x{1}，期望 {2}x{3}" -f $size.Width, $size.Height, $virtual.Width, $virtual.Height)
    }
}

Restore-Config
Stop-Host
Complete-Verification
