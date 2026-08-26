$ErrorActionPreference = 'Stop'

Add-Type @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class MediaUiProbe {
    public delegate bool EnumWindowsProc(IntPtr window, IntPtr context);
    [DllImport("user32.dll")]
    public static extern bool EnumWindows(EnumWindowsProc callback, IntPtr context);
    [DllImport("user32.dll")]
    public static extern uint GetWindowThreadProcessId(IntPtr window, out uint processId);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    public static extern int GetWindowText(IntPtr window, StringBuilder text, int maximum);
    [DllImport("user32.dll")]
    public static extern IntPtr GetDlgItem(IntPtr window, int id);
    [DllImport("user32.dll")]
    public static extern IntPtr SendMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll")]
    public static extern bool PostMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);

    public static IntPtr Find(int processId, string prefix) {
        IntPtr result = IntPtr.Zero;
        EnumWindows(delegate(IntPtr window, IntPtr context) {
            uint owner;
            GetWindowThreadProcessId(window, out owner);
            if (owner != processId) return true;
            StringBuilder text = new StringBuilder(512);
            GetWindowText(window, text, text.Capacity);
            if (text.ToString().StartsWith(prefix, StringComparison.Ordinal)) {
                result = window;
                return false;
            }
            return true;
        }, IntPtr.Zero);
        return result;
    }
}
'@

function Wait-Window([int]$ProcessId, [string]$Prefix, [int]$Milliseconds) {
    $deadline = [Environment]::TickCount64 + $Milliseconds
    do {
        $window = [MediaUiProbe]::Find($ProcessId, $Prefix)
        if ($window -ne [IntPtr]::Zero) { return $window }
        [Threading.Thread]::Sleep(50)
    } while ([Environment]::TickCount64 -lt $deadline)
    return [IntPtr]::Zero
}

$root = Split-Path -Parent $PSScriptRoot
$release = Join-Path $root 'Release'
$manager = $null
$hostProcess = $null

try {
    $manager = Start-Process -FilePath (Join-Path $release 'PCRemote.exe') `
        -WorkingDirectory $release -PassThru
    $main = Wait-Window $manager.Id '远程协助管理端' 5000
    if ($main -eq [IntPtr]::Zero) { throw '未找到管理端窗口' }

    $hostProcess = Start-Process -FilePath (Join-Path $release 'MainDllHost.exe') `
        -WorkingDirectory $release -WindowStyle Hidden -PassThru
    $onlineList = [MediaUiProbe]::GetDlgItem($main, 1002)
    $deadline = [Environment]::TickCount64 + 7000
    do {
        $onlineCount = [MediaUiProbe]::SendMessage(
            $onlineList, 0x1004, [IntPtr]::Zero, [IntPtr]::Zero).ToInt32()
        if ($onlineCount -gt 0) { break }
        [Threading.Thread]::Sleep(50)
    } while ([Environment]::TickCount64 -lt $deadline)
    if ($onlineCount -le 0) { throw 'MainDllHost 未出现在上线列表' }

    [MediaUiProbe]::PostMessage(
        $main, 0x0111, [IntPtr]2010, [IntPtr]::Zero) | Out-Null
    $audio = Wait-Window $manager.Id '音频监控 -' 5000
    if ($audio -eq [IntPtr]::Zero) { throw '音频监控窗口未打开' }
    foreach ($id in 1100, 1101, 1102, 1103, 1105) {
        if ([MediaUiProbe]::GetDlgItem($audio, $id) -eq [IntPtr]::Zero) {
            throw "音频监控控件缺失：$id"
        }
    }
    [MediaUiProbe]::PostMessage(
        $audio, 0x0111, [IntPtr]2, [IntPtr]::Zero) | Out-Null
    [Threading.Thread]::Sleep(250)

    [MediaUiProbe]::PostMessage(
        $main, 0x0111, [IntPtr]2011, [IntPtr]::Zero) | Out-Null
    $video = Wait-Window $manager.Id '视频监控 -' 5000
    if ($video -eq [IntPtr]::Zero) { throw '视频监控窗口未打开' }
    foreach ($id in 1107, 1108, 1109, 1110, 1111, 1113) {
        if ([MediaUiProbe]::GetDlgItem($video, $id) -eq [IntPtr]::Zero) {
            throw "视频监控控件缺失：$id"
        }
    }

    [pscustomobject]@{
        ManagerOnlineCount = $onlineCount
        AudioDialogOpened = $true
        AudioControlsPresent = $true
        VideoDialogOpened = $true
        VideoControlsPresent = $true
        ToolbarCommandIds = '2010,2011'
    }
    [MediaUiProbe]::PostMessage(
        $video, 0x0111, [IntPtr]2, [IntPtr]::Zero) | Out-Null
}
finally {
    if ($hostProcess -and !$hostProcess.HasExited) {
        Stop-Process -Id $hostProcess.Id -Force -ErrorAction SilentlyContinue
    }
    if ($manager -and !$manager.HasExited) {
        Stop-Process -Id $manager.Id -Force -ErrorAction SilentlyContinue
    }
}
