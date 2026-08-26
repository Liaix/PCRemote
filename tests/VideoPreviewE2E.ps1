$ErrorActionPreference = 'Stop'

Add-Type @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class VideoPreviewProbe {
    public delegate bool EnumWindowsProc(IntPtr window, IntPtr context);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumWindowsProc callback, IntPtr context);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr window, out uint processId);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowText(IntPtr window, StringBuilder text, int maximum);
    [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr window, int id);
    [DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);
    public static IntPtr Find(int processId, string prefix) {
        IntPtr result = IntPtr.Zero;
        EnumWindows(delegate(IntPtr window, IntPtr context) {
            uint owner; GetWindowThreadProcessId(window, out owner);
            if (owner != processId) return true;
            StringBuilder text = new StringBuilder(512);
            GetWindowText(window, text, text.Capacity);
            if (text.ToString().StartsWith(prefix, StringComparison.Ordinal)) {
                result = window; return false;
            }
            return true;
        }, IntPtr.Zero);
        return result;
    }
    public static string Text(IntPtr window) {
        StringBuilder text = new StringBuilder(1024);
        GetWindowText(window, text, text.Capacity);
        return text.ToString();
    }
}
'@

function Wait-Window([int]$ProcessId, [string]$Prefix, [int]$Milliseconds) {
    $deadline = [Environment]::TickCount64 + $Milliseconds
    do {
        $window = [VideoPreviewProbe]::Find($ProcessId, $Prefix)
        if ($window -ne [IntPtr]::Zero) { return $window }
        [Threading.Thread]::Sleep(50)
    } while ([Environment]::TickCount64 -lt $deadline)
    return [IntPtr]::Zero
}

$root = Split-Path -Parent $PSScriptRoot
$release = Join-Path $root 'Release'
$manager = $null
$server = $null
try {
    $manager = Start-Process (Join-Path $release 'PCRemote.exe') `
        -WorkingDirectory $release -PassThru
    $main = Wait-Window $manager.Id '远程协助管理端' 5000
    if ($main -eq [IntPtr]::Zero) { throw '未找到管理端窗口' }
    $serverPath = Join-Path $release 'GeneratedServer\server\server.exe'
    $server = Start-Process $serverPath `
        -WorkingDirectory (Split-Path -Parent $serverPath) `
        -WindowStyle Hidden -PassThru
    $online = [VideoPreviewProbe]::GetDlgItem($main, 1002)
    $deadline = [Environment]::TickCount64 + 7000
    do {
        $count = [VideoPreviewProbe]::SendMessage(
            $online, 0x1004, [IntPtr]::Zero, [IntPtr]::Zero).ToInt32()
        if ($count -gt 0) { break }
        [Threading.Thread]::Sleep(50)
    } while ([Environment]::TickCount64 -lt $deadline)
    if ($count -le 0) { throw '生成服务端未上线' }
    [VideoPreviewProbe]::PostMessage($main, 0x0111,
        [IntPtr]2011, [IntPtr]::Zero) | Out-Null
    $video = Wait-Window $manager.Id '视频监控 -' 5000
    if ($video -eq [IntPtr]::Zero) { throw '视频监控窗口未打开' }
    $statusControl = [VideoPreviewProbe]::GetDlgItem($video, 1113)
    $deadline = [Environment]::TickCount64 + 10000
    do {
        $status = [VideoPreviewProbe]::Text($statusControl)
        if ($status -like '预览中*') { break }
        if ($status -like '预览失败*') { throw $status }
        [Threading.Thread]::Sleep(50)
    } while ([Environment]::TickCount64 -lt $deadline)
    if ($status -notlike '预览中*') {
        throw "摄像头画面未进入预览状态：$status"
    }
    [pscustomobject]@{
        GeneratedServerOnline = $true
        VideoDialogOpened = $true
        PreviewFrameDisplayed = $true
        Status = $status
    }
    [VideoPreviewProbe]::PostMessage($video, 0x0111,
        [IntPtr]2, [IntPtr]::Zero) | Out-Null
}
finally {
    if ($server -and !$server.HasExited) {
        Stop-Process $server -Force -ErrorAction SilentlyContinue
    }
    if ($manager -and !$manager.HasExited) {
        Stop-Process $manager -Force -ErrorAction SilentlyContinue
    }
}
