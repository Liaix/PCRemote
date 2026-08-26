param(
    [string]$HostExecutable = 'MainDllHost.exe'
)

$ErrorActionPreference = 'Stop'

Add-Type @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class NavigationModulesProbe {
    public delegate bool EnumWindowsProc(IntPtr window, IntPtr context);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumWindowsProc callback, IntPtr context);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr window, out uint processId);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowText(IntPtr window, StringBuilder text, int maximum);
    [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr window, int id);
    [DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll", CharSet=CharSet.Unicode, EntryPoint="SendMessageW")]
    public static extern IntPtr SendMessageText(IntPtr window, uint message, IntPtr wParam, StringBuilder text);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll")] public static extern bool IsWindowEnabled(IntPtr window);
    [DllImport("user32.dll")] public static extern void keybd_event(byte virtualKey, byte scanCode, uint flags, UIntPtr extraInfo);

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

    public static string Text(IntPtr window) {
        StringBuilder text = new StringBuilder(8192);
        SendMessageText(window, 0x000D, (IntPtr)text.Capacity, text);
        return text.ToString();
    }
}
'@

function Wait-Window([int]$ProcessId, [string]$Prefix, [int]$Milliseconds) {
    $deadline = [Environment]::TickCount64 + $Milliseconds
    do {
        $window = [NavigationModulesProbe]::Find($ProcessId, $Prefix)
        if ($window -ne [IntPtr]::Zero) { return $window }
        [Threading.Thread]::Sleep(50)
    } while ([Environment]::TickCount64 -lt $deadline)
    return [IntPtr]::Zero
}

function Wait-ControlText([IntPtr]$Window, [int]$Id,
    [string]$Pattern, [int]$Milliseconds) {
    $control = [NavigationModulesProbe]::GetDlgItem($Window, $Id)
    if ($control -eq [IntPtr]::Zero) { throw "控件不存在：$Id" }
    $deadline = [Environment]::TickCount64 + $Milliseconds
    do {
        $text = [NavigationModulesProbe]::Text($control)
        if ($text -match $Pattern) { return $text }
        [Threading.Thread]::Sleep(50)
    } while ([Environment]::TickCount64 -lt $deadline)
    throw "控件 $Id 未出现预期文本：$Pattern；当前：$text"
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
    $hostPath = Join-Path $release $HostExecutable
    $hostProcess = Start-Process -FilePath $hostPath `
        -WorkingDirectory (Split-Path -Parent $hostPath) `
        -WindowStyle Hidden -PassThru
    $onlineList = [NavigationModulesProbe]::GetDlgItem($main, 1002)
    $deadline = [Environment]::TickCount64 + 7000
    do {
        $onlineCount = [NavigationModulesProbe]::SendMessage(
            $onlineList, 0x1004, [IntPtr]::Zero, [IntPtr]::Zero).ToInt32()
        if ($onlineCount -gt 0) { break }
        [Threading.Thread]::Sleep(50)
    } while ([Environment]::TickCount64 -lt $deadline)
    if ($onlineCount -le 0) { throw "$HostExecutable 未出现在上线列表" }

    [NavigationModulesProbe]::PostMessage($main, 0x0111,
        [IntPtr]2000, [IntPtr]::Zero) | Out-Null
    $system = Wait-Window $manager.Id '系统信息 -' 5000
    if ($system -eq [IntPtr]::Zero) { throw '系统信息窗口未打开' }
    $systemText = Wait-ControlText $system 1117 '计算机名：' 5000
    if ($systemText -notmatch 'Windows IP Configuration') {
        throw '系统信息窗口缺少网络配置'
    }
    [NavigationModulesProbe]::PostMessage($system, 0x0111,
        [IntPtr]2, [IntPtr]::Zero) | Out-Null
    [Threading.Thread]::Sleep(200)

    [NavigationModulesProbe]::PostMessage($main, 0x0111,
        [IntPtr]2002, [IntPtr]::Zero) | Out-Null
    $downloads = Wait-Window $manager.Id '下载管理' 3000
    if ($downloads -eq [IntPtr]::Zero) { throw '下载管理窗口未打开' }
    foreach ($id in 1120,1121,1122,1123,1124,1125) {
        $deadline = [Environment]::TickCount64 + 2000
        do {
            $control = [NavigationModulesProbe]::GetDlgItem($downloads, $id)
            if ($control -ne [IntPtr]::Zero) { break }
            [Threading.Thread]::Sleep(25)
        } while ([Environment]::TickCount64 -lt $deadline)
        if ($control -eq [IntPtr]::Zero) { throw "下载管理控件缺失：$id" }
    }
    if (![NavigationModulesProbe]::IsWindowEnabled($main)) {
        throw '下载管理窗口错误地阻塞了主界面'
    }
    [NavigationModulesProbe]::PostMessage($main, 0x0111,
        [IntPtr]2001, [IntPtr]::Zero) | Out-Null
    $fileDialog = Wait-Window $manager.Id '文件管理 -' 5000
    if ($fileDialog -eq [IntPtr]::Zero) {
        throw '下载管理打开时无法进入文件管理'
    }
    [NavigationModulesProbe]::PostMessage($fileDialog, 0x0111,
        [IntPtr]2, [IntPtr]::Zero) | Out-Null
    [Threading.Thread]::Sleep(200)
    [NavigationModulesProbe]::PostMessage($downloads, 0x0111,
        [IntPtr]2, [IntPtr]::Zero) | Out-Null
    [Threading.Thread]::Sleep(200)

    [NavigationModulesProbe]::PostMessage($main, 0x0111,
        [IntPtr]2005, [IntPtr]::Zero) | Out-Null
    $keyboard = Wait-Window $manager.Id '键盘活动记录 -' 5000
    if ($keyboard -eq [IntPtr]::Zero) { throw '键盘活动记录窗口未打开' }
    Wait-ControlText $keyboard 1127 '尚无键盘活动记录' 5000 | Out-Null
    [NavigationModulesProbe]::PostMessage($keyboard, 0x0111,
        [IntPtr]1128, [IntPtr]::Zero) | Out-Null
    $startStatus = Wait-ControlText $keyboard 1133 '已启动' 5000
    [NavigationModulesProbe]::keybd_event(0x87, 0, 0, [UIntPtr]::Zero)
    [NavigationModulesProbe]::keybd_event(0x87, 0, 2, [UIntPtr]::Zero)
    [Threading.Thread]::Sleep(150)
    [NavigationModulesProbe]::PostMessage($keyboard, 0x0111,
        [IntPtr]1130, [IntPtr]::Zero) | Out-Null
    $capturedLog = Wait-ControlText $keyboard 1127 '(F24|VK_87)' 5000
    [NavigationModulesProbe]::PostMessage($keyboard, 0x0111,
        [IntPtr]1129, [IntPtr]::Zero) | Out-Null
    $stopStatus = Wait-ControlText $keyboard 1133 '已停止' 5000

    [pscustomobject]@{
        ManagerOnlineCount = $onlineCount
        SystemInfoDialogOpened = $true
        SystemIdentityLoaded = $true
        NetworkInfoLoaded = $true
        DownloadManagerOpened = $true
        DownloadControlsPresent = $true
        DownloadManagerModeless = $true
        KeyboardLogDialogOpened = $true
        KeyboardLogStartVerified = $startStatus -match '已启动'
        KeyboardEventCaptured = $capturedLog -match '(F24|VK_87)'
        KeyboardLogStopVerified = $stopStatus -match '已停止'
        ToolbarCommandIds = '2000,2002,2005'
    }
    [NavigationModulesProbe]::PostMessage($keyboard, 0x0111,
        [IntPtr]2, [IntPtr]::Zero) | Out-Null
}
finally {
    if ($hostProcess -and !$hostProcess.HasExited) {
        Stop-Process -Id $hostProcess.Id -Force -ErrorAction SilentlyContinue
    }
    if ($manager -and !$manager.HasExited) {
        Stop-Process -Id $manager.Id -Force -ErrorAction SilentlyContinue
    }
}
