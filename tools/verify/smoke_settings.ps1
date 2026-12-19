# ============================================================================
#  smoke_settings.ps1 —— 设置页冒烟
#
#  断言：`--settings` 能启动、出现 GLFW 设置窗口、窗口可见、日志有"设置窗口已显示"、
#        能截到一张窗口截图（PNG 落 build\verify\settings_window.png）。
#        Windows 上另校对窗口图标（与托盘同源）：WM_GETICON 的 big / small 句柄非零
#        且相同；日志有「设置窗口图标已应用（来源 …）」；两个图标的像素哈希与日志
#        来源一致（tray.main/icon 的 .ico / 宿主 IDI_ICON1 / 系统默认 IDI_APPLICATION）。
#
#  用法： powershell -NoProfile -File tools/verify/smoke_settings.ps1
# ============================================================================
. (Join-Path $PSScriptRoot "common.ps1")
Initialize-PmAwareness

# Windows 窗口图标查询：WM_GETICON（ICON_BIG=1 / ICON_SMALL=0）+ 像素哈希。
# 跨进程拿到的 HICON 可以直接 Icon.FromHandle/ToBitmap 读取（探针实测），所以不只能看
# 句柄非零，还能证明真正设上去的图标就是日志里写的那种来源。只在本脚本用，放这里。
if (-not ("DshVerifySettingsIcon" -as [type])) {
    Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @"
using System;
using System.Drawing;
using System.Drawing.Imaging;
using System.Runtime.InteropServices;
using System.Security.Cryptography;

public static class DshVerifySettingsIcon {
    [DllImport("user32.dll")] private static extern IntPtr SendMessageW(IntPtr hwnd, uint msg, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll")] private static extern bool DestroyIcon(IntPtr hIcon);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern IntPtr LoadImageW(IntPtr hinst, string name, uint type, int cx, int cy, uint flags);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern IntPtr LoadIconW(IntPtr hinst, IntPtr name);
    [DllImport("shell32.dll", CharSet = CharSet.Unicode)] private static extern uint ExtractIconExW(string file, int nIconIndex, IntPtr[] phiconLarge, IntPtr[] phiconSmall, uint nIcons);

    public static long Big(IntPtr hwnd) {
        return SendMessageW(hwnd, 0x007F, new IntPtr(1), IntPtr.Zero).ToInt64();
    }
    public static long Small(IntPtr hwnd) {
        return SendMessageW(hwnd, 0x007F, IntPtr.Zero, IntPtr.Zero).ToInt64();
    }

    private static string Hash(IntPtr h) {
        if (h == IntPtr.Zero) return "<null>";
        try {
            using (Icon icon = Icon.FromHandle(h))
            using (Bitmap src = icon.ToBitmap())
            using (Bitmap bmp = new Bitmap(src.Width, src.Height, PixelFormat.Format32bppArgb)) {
                using (Graphics g = Graphics.FromImage(bmp)) { g.DrawImage(src, 0, 0, src.Width, src.Height); }
                Rectangle rect = new Rectangle(0, 0, bmp.Width, bmp.Height);
                BitmapData data = bmp.LockBits(rect, ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
                try {
                    byte[] buf = new byte[Math.Abs(data.Stride) * data.Height];
                    Marshal.Copy(data.Scan0, buf, 0, buf.Length);
                    using (SHA256 sha = SHA256.Create()) {
                        byte[] hash = sha.ComputeHash(buf);
                        return bmp.Width + "x" + bmp.Height + ":" + BitConverter.ToString(hash).Replace("-", "");
                    }
                } finally { bmp.UnlockBits(data); }
            }
        } catch (Exception e) { return "<error " + e.Message + ">"; }
    }

    public static string HashWindow(IntPtr hwnd, bool big) {
        return Hash(new IntPtr(big ? Big(hwnd) : Small(hwnd)));
    }
    public static string HashFileIcon(string path) {
        IntPtr h = LoadImageW(IntPtr.Zero, path, 1, 0, 0, 0x10 | 0x40);
        if (h == IntPtr.Zero) return "<load failed>";
        try { return Hash(h); } finally { DestroyIcon(h); }
    }
    public static string HashHostExeIcon(string exe) {
        IntPtr[] large = new IntPtr[1]; IntPtr[] small = new IntPtr[1];
        uint n = ExtractIconExW(exe, 0, large, small, 1);
        if (n == 0) return "<extract failed>";
        try { return Hash(large[0]); }
        finally {
            if (large[0] != IntPtr.Zero) DestroyIcon(large[0]);
            if (small[0] != IntPtr.Zero) DestroyIcon(small[0]);
        }
    }
    public static string HashSystemDefault() {
        return Hash(LoadIconW(IntPtr.Zero, new IntPtr(32512)));
    }
}
"@
}

Write-Step "设置页冒烟"
Stop-Host
Backup-Config
$logMark = Get-LogMark

$process = Start-Host @("--settings") -WarmupSeconds 6
Check "宿主进程仍在运行" (-not $process.HasExited)

$window = Find-SettingsWindow 20
Check "找到设置窗口（GLFW30）" ($window -ne [IntPtr]::Zero) ([string]$window)
if ($window -ne [IntPtr]::Zero) {
    Focus-Window $window
    $shot = Join-Path $script:OutDir "settings_window.png"
    Save-ScreenShot $shot | Out-Null
    Check "截到设置窗口画面" (Test-Path $shot) $shot

    $bigIcon = [DshVerifySettingsIcon]::Big($window)
    $smallIcon = [DshVerifySettingsIcon]::Small($window)
    Check "设置窗口已设置 big / small 图标（同一句柄、非零）" (($bigIcon -ne 0) -and ($bigIcon -eq $smallIcon)) ("big=0x{0:x} small=0x{1:x}" -f $bigIcon, $smallIcon)
}

$shownLine = Wait-LogPattern "设置窗口已显示" 10
Check "日志有「设置窗口已显示」" ($null -ne $shownLine) ([string]$shownLine)

$iconLine = Wait-LogPattern "设置窗口图标已应用（来源 " 10 $logMark
Check "日志有窗口图标来源（与托盘同源）" ($null -ne $iconLine) ([string]$iconLine)
if (($null -ne $iconLine) -and ($window -ne [IntPtr]::Zero)) {
    $expected = $null
    $sourceText = ""
    if ($iconLine -match "来源 文件 (.+)）") {
        $sourceText = "文件 " + $Matches[1]
        $expected = [DshVerifySettingsIcon]::HashFileIcon($Matches[1])
    } elseif ($iconLine -match "IDI_ICON1") {
        $sourceText = "宿主应用图标 IDI_ICON1"
        $expected = [DshVerifySettingsIcon]::HashHostExeIcon($script:HostExe)
    } elseif ($iconLine -match "IDI_APPLICATION") {
        $sourceText = "系统默认 IDI_APPLICATION"
        $expected = [DshVerifySettingsIcon]::HashSystemDefault()
    }
    if ($null -ne $expected) {
        $bigHash = [DshVerifySettingsIcon]::HashWindow($window, $true)
        $smallHash = [DshVerifySettingsIcon]::HashWindow($window, $false)
        Check "窗口图标像素与日志来源一致（$sourceText）" (($expected -notmatch '^<') -and ($bigHash -eq $expected) -and ($smallHash -eq $expected)) ("big=$bigHash small=$smallHash expected=$expected")
    } else {
        Check "窗口图标来源可识别" $false ([string]$iconLine)
    }
}

$errorLine = Get-LogTail 80 | Select-String -Pattern "\[error"
Check "近期日志无 error" ($null -eq $errorLine) ([string]$errorLine)

Stop-Host
Restore-Config
Complete-Verification
