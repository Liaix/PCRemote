$ErrorActionPreference = 'Stop'

Add-Type @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class FileUiProbe {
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
    [DllImport("user32.dll", CharSet=CharSet.Unicode, EntryPoint="SendMessageW")]
    public static extern IntPtr SendMessageText(IntPtr window, uint message, IntPtr wParam, string text);
    [DllImport("user32.dll")]
    public static extern bool PostMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);

    public static IntPtr Find(int processId, string titlePrefix) {
        IntPtr result = IntPtr.Zero;
        EnumWindows(delegate(IntPtr window, IntPtr context) {
            uint owner;
            GetWindowThreadProcessId(window, out owner);
            if (owner != processId)
                return true;
            StringBuilder text = new StringBuilder(512);
            GetWindowText(window, text, text.Capacity);
            if (text.ToString().StartsWith(titlePrefix, StringComparison.Ordinal)) {
                result = window;
                return false;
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
        $window = [FileUiProbe]::Find($ProcessId, $Prefix)
        if ($window -ne [IntPtr]::Zero) { return $window }
        [Threading.Thread]::Sleep(50)
    } while ([Environment]::TickCount64 -lt $deadline)
    return [IntPtr]::Zero
}

$root = Split-Path -Parent $PSScriptRoot
$release = Join-Path $root 'Release'
$testDirectory = Join-Path $env:TEMP "PCRemoteFileUiSmoke_$PID"
$testChild = Join-Path $testDirectory 'CreatedFromUi'
$manager = $null
$server = $null

try {
    if (Test-Path -LiteralPath $testDirectory) {
        throw "测试目录已存在，拒绝覆盖：$testDirectory"
    }
    [IO.Directory]::CreateDirectory($testDirectory) | Out-Null
    [IO.File]::WriteAllText(
        (Join-Path $testDirectory 'visible.txt'), 'file ui smoke')

    $manager = Start-Process -FilePath (Join-Path $release 'PCRemote.exe') `
        -WorkingDirectory $release -PassThru
    $main = Wait-Window $manager.Id '远程协助管理端' 5000
    if ($main -eq [IntPtr]::Zero) { throw '未找到管理端窗口' }

    $serverPath = Join-Path $release 'GeneratedServer\server\server.exe'
    $server = Start-Process -FilePath $serverPath `
        -WorkingDirectory (Split-Path -Parent $serverPath) `
        -WindowStyle Hidden -PassThru
    $onlineList = [FileUiProbe]::GetDlgItem($main, 1002)
    $deadline = [Environment]::TickCount64 + 7000
    do {
        $onlineCount = [FileUiProbe]::SendMessage(
            $onlineList, 0x1004, [IntPtr]::Zero, [IntPtr]::Zero).ToInt32()
        if ($onlineCount -gt 0) { break }
        [Threading.Thread]::Sleep(50)
    } while ([Environment]::TickCount64 -lt $deadline)
    if ($onlineCount -le 0) { throw '生成服务端未出现在上线列表' }

    [FileUiProbe]::PostMessage(
        $main, 0x0111, [IntPtr]2001, [IntPtr]::Zero) | Out-Null
    $dialog = Wait-Window $manager.Id '文件管理 -' 5000
    if ($dialog -eq [IntPtr]::Zero) { throw '文件管理窗口未打开' }

    $pathEdit = [FileUiProbe]::GetDlgItem($dialog, 1056)
    $fileList = [FileUiProbe]::GetDlgItem($dialog, 1060)
    $status = [FileUiProbe]::GetDlgItem($dialog, 1066)
    [FileUiProbe]::SendMessageText(
        $pathEdit, 0x000C, [IntPtr]::Zero, $testDirectory) | Out-Null
    [FileUiProbe]::PostMessage(
        $dialog, 0x0111, [IntPtr]1059, [IntPtr]::Zero) | Out-Null
    $deadline = [Environment]::TickCount64 + 5000
    do {
        $itemCount = [FileUiProbe]::SendMessage(
            $fileList, 0x1004, [IntPtr]::Zero, [IntPtr]::Zero).ToInt32()
        $statusText = [FileUiProbe]::Text($status)
        if ($itemCount -eq 1 -and $statusText -like '共 1 个项目*') { break }
        [Threading.Thread]::Sleep(50)
    } while ([Environment]::TickCount64 -lt $deadline)
    if ($itemCount -ne 1) { throw '文件列表未显示测试文件' }

    [FileUiProbe]::PostMessage(
        $dialog, 0x0111, [IntPtr]1061, [IntPtr]::Zero) | Out-Null
    $nameDialog = Wait-Window $manager.Id '新建目录' 3000
    if ($nameDialog -eq [IntPtr]::Zero) { throw '新建目录对话框未打开' }
    [FileUiProbe]::SendMessageText(
        [FileUiProbe]::GetDlgItem($nameDialog, 1051),
        0x000C, [IntPtr]::Zero, 'CreatedFromUi') | Out-Null
    [FileUiProbe]::PostMessage(
        $nameDialog, 0x0111, [IntPtr]1, [IntPtr]::Zero) | Out-Null
    $deadline = [Environment]::TickCount64 + 5000
    while (!(Test-Path -LiteralPath $testChild) -and
        [Environment]::TickCount64 -lt $deadline) {
        [Threading.Thread]::Sleep(50)
    }
    if (!(Test-Path -LiteralPath $testChild)) {
        throw 'UI 新建目录未生效'
    }

    [pscustomobject]@{
        ManagerOnlineCount = $onlineCount
        FileDialogOpened = $true
        InitialListCount = $itemCount
        Status = $statusText
        UiCreateDirectory = $true
    }
    [FileUiProbe]::PostMessage(
        $dialog, 0x0111, [IntPtr]2, [IntPtr]::Zero) | Out-Null
}
finally {
    if ($server -and !$server.HasExited) {
        Stop-Process -Id $server.Id -Force -ErrorAction SilentlyContinue
    }
    if ($manager -and !$manager.HasExited) {
        Stop-Process -Id $manager.Id -Force -ErrorAction SilentlyContinue
    }
    if (Test-Path -LiteralPath $testDirectory) {
        $resolved = (Resolve-Path -LiteralPath $testDirectory).Path
        $tempRoot = (Resolve-Path -LiteralPath $env:TEMP).Path
        if ($resolved.StartsWith($tempRoot, [StringComparison]::OrdinalIgnoreCase) -and
            (Split-Path -Leaf $resolved) -like 'PCRemoteFileUiSmoke_*') {
            Remove-Item -LiteralPath $resolved -Recurse -Force
        }
    }
}
