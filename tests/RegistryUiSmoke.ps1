$ErrorActionPreference = 'Stop'

Add-Type @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class RegistryUiProbe {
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
        $window = [RegistryUiProbe]::Find($ProcessId, $Prefix)
        if ($window -ne [IntPtr]::Zero) {
            return $window
        }
        [Threading.Thread]::Sleep(50)
    } while ([Environment]::TickCount64 -lt $deadline)
    return [IntPtr]::Zero
}

$root = Split-Path -Parent $PSScriptRoot
$release = Join-Path $root 'Release'
$manager = $null
$server = $null
$uiKeyName = "PCRemoteRegistryUiSmoke_$PID"
$uiKeyPath = "HKCU:\$uiKeyName"
$uiValueName = "PCRemoteRegistryUiValue_$PID"

try {
    $manager = Start-Process -FilePath (Join-Path $release 'PCRemote.exe') `
        -WorkingDirectory $release -PassThru
    $main = Wait-Window $manager.Id '远程协助管理端' 5000
    if ($main -eq [IntPtr]::Zero) {
        throw '未找到管理端窗口'
    }

    $serverPath = Join-Path $release 'GeneratedServer\server\server.exe'
    $server = Start-Process -FilePath $serverPath `
        -WorkingDirectory (Split-Path -Parent $serverPath) `
        -WindowStyle Hidden -PassThru
    $onlineList = [RegistryUiProbe]::GetDlgItem($main, 1002)
    $deadline = [Environment]::TickCount64 + 7000
    do {
        $onlineCount = [RegistryUiProbe]::SendMessage(
            $onlineList, 0x1004, [IntPtr]::Zero, [IntPtr]::Zero).ToInt32()
        if ($onlineCount -gt 0) {
            break
        }
        [Threading.Thread]::Sleep(50)
    } while ([Environment]::TickCount64 -lt $deadline)
    if ($onlineCount -le 0) {
        throw '生成服务端未出现在上线列表'
    }

    [RegistryUiProbe]::PostMessage(
        $main, 0x0111, [IntPtr]2008, [IntPtr]::Zero) | Out-Null
    $dialog = Wait-Window $manager.Id '注册表管理 -' 5000
    if ($dialog -eq [IntPtr]::Zero) {
        throw '注册表管理窗口未打开'
    }

    $tree = [RegistryUiProbe]::GetDlgItem($dialog, 1042)
    $list = [RegistryUiProbe]::GetDlgItem($dialog, 1043)
    $status = [RegistryUiProbe]::GetDlgItem($dialog, 1050)
    $deadline = [Environment]::TickCount64 + 7000
    do {
        $treeCount = [RegistryUiProbe]::SendMessage(
            $tree, 0x1105, [IntPtr]::Zero, [IntPtr]::Zero).ToInt32()
        $statusText = [RegistryUiProbe]::Text($status)
        if ($treeCount -gt 5 -and $statusText -like '共 *') {
            break
        }
        [Threading.Thread]::Sleep(50)
    } while ([Environment]::TickCount64 -lt $deadline)
    $valueCount = [RegistryUiProbe]::SendMessage(
        $list, 0x1004, [IntPtr]::Zero, [IntPtr]::Zero).ToInt32()

    [RegistryUiProbe]::PostMessage(
        $dialog, 0x0111, [IntPtr]1045, [IntPtr]::Zero) | Out-Null
    $nameDialog = Wait-Window $manager.Id '新建注册表键' 3000
    if ($nameDialog -eq [IntPtr]::Zero) {
        throw '新建注册表键对话框未打开'
    }
    [RegistryUiProbe]::SendMessageText(
        [RegistryUiProbe]::GetDlgItem($nameDialog, 1051),
        0x000C, [IntPtr]::Zero, $uiKeyName) | Out-Null
    [RegistryUiProbe]::PostMessage(
        $nameDialog, 0x0111, [IntPtr]1, [IntPtr]::Zero) | Out-Null
    $deadline = [Environment]::TickCount64 + 5000
    while (!(Test-Path -LiteralPath $uiKeyPath) -and
        [Environment]::TickCount64 -lt $deadline) {
        [Threading.Thread]::Sleep(50)
    }
    if (!(Test-Path -LiteralPath $uiKeyPath)) {
        throw 'UI 新建注册表键未生效'
    }

    [RegistryUiProbe]::PostMessage(
        $dialog, 0x0111, [IntPtr]1047, [IntPtr]::Zero) | Out-Null
    $valueDialog = Wait-Window $manager.Id '注册表值' 3000
    if ($valueDialog -eq [IntPtr]::Zero) {
        throw '新建注册表值对话框未打开'
    }
    [RegistryUiProbe]::SendMessageText(
        [RegistryUiProbe]::GetDlgItem($valueDialog, 1051),
        0x000C, [IntPtr]::Zero, $uiValueName) | Out-Null
    [RegistryUiProbe]::SendMessageText(
        [RegistryUiProbe]::GetDlgItem($valueDialog, 1054),
        0x000C, [IntPtr]::Zero, 'UI migration test') | Out-Null
    [RegistryUiProbe]::PostMessage(
        $valueDialog, 0x0111, [IntPtr]1, [IntPtr]::Zero) | Out-Null
    $deadline = [Environment]::TickCount64 + 5000
    do {
        $uiValue = (Get-ItemProperty -LiteralPath 'HKCU:\' `
            -Name $uiValueName -ErrorAction SilentlyContinue).$uiValueName
        if ($uiValue -eq 'UI migration test') {
            break
        }
        [Threading.Thread]::Sleep(50)
    } while ([Environment]::TickCount64 -lt $deadline)
    if ($uiValue -ne 'UI migration test') {
        throw 'UI 新建注册表值未生效'
    }

    [pscustomobject]@{
        ManagerOnlineCount = $onlineCount
        RegistryDialogOpened = $true
        TreeItemCount = $treeCount
        ValueCount = $valueCount
        Status = $statusText
        UiCreateKey = $true
        UiCreateValue = $true
    }

    [RegistryUiProbe]::PostMessage(
        $dialog, 0x0111, [IntPtr]2, [IntPtr]::Zero) | Out-Null
}
finally {
    Remove-ItemProperty -LiteralPath 'HKCU:\' -Name $uiValueName `
        -Force -ErrorAction SilentlyContinue
    if (Test-Path -LiteralPath $uiKeyPath) {
        Remove-Item -LiteralPath $uiKeyPath -Recurse -Force
    }
    if ($server -and !$server.HasExited) {
        Stop-Process -Id $server.Id -Force -ErrorAction SilentlyContinue
    }
    if ($manager -and !$manager.HasExited) {
        Stop-Process -Id $manager.Id -Force -ErrorAction SilentlyContinue
    }
}
