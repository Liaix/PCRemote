param([string]$HostExecutable = 'MainDllHost.exe')

$ErrorActionPreference = 'Stop'

Add-Type @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class BackgroundDesktopUiProbe {
    public delegate bool EnumWindowsProc(IntPtr window, IntPtr context);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumWindowsProc callback, IntPtr context);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr window, out uint processId);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowText(IntPtr window, StringBuilder text, int maximum);
    [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr window, int id);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll", CharSet=CharSet.Unicode, EntryPoint="SendMessageW")]
    public static extern IntPtr SendMessageText(IntPtr window, uint message, IntPtr wParam, StringBuilder text);
    [DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);

    public static IntPtr Find(int processId, string prefix) {
        IntPtr result = IntPtr.Zero;
        EnumWindows(delegate(IntPtr window, IntPtr context) {
            uint owner;
            GetWindowThreadProcessId(window, out owner);
            if (processId != 0 && owner != processId) return true;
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

    public static string Text(IntPtr window) {
        StringBuilder text = new StringBuilder(2048);
        SendMessageText(window, 0x000D, (IntPtr)text.Capacity, text);
        return text.ToString();
    }
}
'@

function Wait-Window([int]$ProcessId, [string]$Prefix, [int]$Milliseconds) {
    $deadline = [Environment]::TickCount64 + $Milliseconds
    do {
        $window = [BackgroundDesktopUiProbe]::Find($ProcessId, $Prefix)
        if ($window -ne [IntPtr]::Zero) { return $window }
        [Threading.Thread]::Sleep(50)
    } while ([Environment]::TickCount64 -lt $deadline)
    return [IntPtr]::Zero
}

$root = Split-Path -Parent $PSScriptRoot
$release = Join-Path $root 'Release'
$manager = $null
$hostProcess = $null
$oldOverride = $env:PCREMOTE_TEST_ALLOW_BACKGROUND_DESKTOP
try {
    $manager = Start-Process -FilePath (Join-Path $release 'PCRemote.exe') `
        -WorkingDirectory $release -PassThru
    $main = Wait-Window $manager.Id '远程协助管理端' 5000
    if ($main -eq [IntPtr]::Zero) { throw '未找到管理端窗口' }
    $env:PCREMOTE_TEST_ALLOW_BACKGROUND_DESKTOP = '1'
    $hostProcess = Start-Process -FilePath (Join-Path $release $HostExecutable) `
        -WorkingDirectory $release -WindowStyle Hidden -PassThru
    $online = [BackgroundDesktopUiProbe]::GetDlgItem($main, 1002)
    $deadline = [Environment]::TickCount64 + 7000
    do {
        $count = [BackgroundDesktopUiProbe]::SendMessage($online, 0x1004,
            [IntPtr]::Zero, [IntPtr]::Zero).ToInt32()
        if ($count -gt 0) { break }
        [Threading.Thread]::Sleep(50)
    } while ([Environment]::TickCount64 -lt $deadline)
    if ($count -le 0) { throw '服务端未出现在上线列表' }

    [BackgroundDesktopUiProbe]::PostMessage($main, 0x0111,
        [IntPtr]2014, [IntPtr]::Zero) | Out-Null
    $dialog = Wait-Window $manager.Id '隔离协助桌面 -' 7000
    if ($dialog -eq [IntPtr]::Zero) { throw '导航栏后台屏幕按钮未打开窗口' }
    foreach ($id in 1135,1136,1137,1138,1139,1068,1069,1070,1071,1076,
        1077,1080,1082,1083,1084,1086,1088,1089,1073) {
        if ([BackgroundDesktopUiProbe]::GetDlgItem($dialog, $id) -eq
            [IntPtr]::Zero) { throw "隔离桌面控件缺失：$id" }
    }
    $statusControl = [BackgroundDesktopUiProbe]::GetDlgItem($dialog, 1073)
    $deadline = [Environment]::TickCount64 + 12000
    do {
        $status = [BackgroundDesktopUiProbe]::Text($statusControl)
        if ($status -match '(画面|FPS|已获本机授权)') { break }
        [Threading.Thread]::Sleep(100)
    } while ([Environment]::TickCount64 -lt $deadline)
    if ($status -notmatch '(画面|FPS|已获本机授权)') {
        throw "隔离桌面未进入已授权预览状态：$status"
    }
    $indicator = [BackgroundDesktopUiProbe]::Find(0, 'PCRemote')
    if ($indicator -eq [IntPtr]::Zero) { throw '本机授权提示窗不可见' }

    [BackgroundDesktopUiProbe]::PostMessage($dialog, 0x0111,
        [IntPtr]2, [IntPtr]::Zero) | Out-Null
    [Threading.Thread]::Sleep(1000)
    $indicatorAfterClose = [BackgroundDesktopUiProbe]::Find(0, 'PCRemote')
    if ($indicatorAfterClose -ne [IntPtr]::Zero) {
        throw '关闭隔离桌面窗口后本机会话提示仍然存在'
    }
    [pscustomobject]@{
        NavigationCommand = 2014
        BackgroundDialogOpened = $true
        AllControlsPresent = $true
        AuthorizedPreview = $true
        LocalIndicatorVisible = $true
        CleanupAfterDialogClose = $true
        Status = $status
    }
}
finally {
    if ($null -eq $oldOverride) {
        Remove-Item Env:PCREMOTE_TEST_ALLOW_BACKGROUND_DESKTOP `
            -ErrorAction SilentlyContinue
    } else {
        $env:PCREMOTE_TEST_ALLOW_BACKGROUND_DESKTOP = $oldOverride
    }
    if ($hostProcess -and !$hostProcess.HasExited) {
        Stop-Process -Id $hostProcess.Id -Force -ErrorAction SilentlyContinue
    }
    if ($manager -and !$manager.HasExited) {
        Stop-Process -Id $manager.Id -Force -ErrorAction SilentlyContinue
    }
}
