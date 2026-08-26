$ErrorActionPreference = 'Stop'

Add-Type @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class ListenFailureWinInspect {
    public delegate bool EnumProc(IntPtr hWnd, IntPtr lParam);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc p, IntPtr l);
    [DllImport("user32.dll")] public static extern bool EnumChildWindows(IntPtr h, EnumProc p, IntPtr l);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint p);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetClassName(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
    [DllImport("kernel32.dll")] public static extern IntPtr OpenProcess(uint access, bool inherit, uint pid);
    [DllImport("kernel32.dll")] public static extern IntPtr VirtualAllocEx(IntPtr process, IntPtr address, UIntPtr size, uint type, uint protect);
    [DllImport("kernel32.dll")] public static extern bool ReadProcessMemory(IntPtr process, IntPtr address, byte[] buffer, UIntPtr size, out UIntPtr read);
    [DllImport("kernel32.dll")] public static extern bool VirtualFreeEx(IntPtr process, IntPtr address, UIntPtr size, uint type);
    [DllImport("kernel32.dll")] public static extern bool CloseHandle(IntPtr handle);
}
'@

function Get-WindowsForPid([uint32] $PidValue) {
    $rows = [System.Collections.Generic.List[object]]::new()
    $top = [ListenFailureWinInspect+EnumProc] {
        param($handle, $unused)
        [uint32] $ownerPid = 0
        [void] [ListenFailureWinInspect]::GetWindowThreadProcessId($handle, [ref] $ownerPid)
        if ($ownerPid -eq $PidValue) {
            $text = [Text.StringBuilder]::new(4096)
            [void] [ListenFailureWinInspect]::GetWindowText($handle, $text, $text.Capacity)
            $class = [Text.StringBuilder]::new(256)
            [void] [ListenFailureWinInspect]::GetClassName($handle, $class, $class.Capacity)
            $rows.Add([pscustomobject]@{
                Handle = $handle; Parent = [IntPtr]::Zero
                Class = $class.ToString(); Text = $text.ToString()
            })
            $child = [ListenFailureWinInspect+EnumProc] {
                param($childHandle, $childUnused)
                $childText = [Text.StringBuilder]::new(4096)
                [void] [ListenFailureWinInspect]::GetWindowText($childHandle, $childText, $childText.Capacity)
                $childClass = [Text.StringBuilder]::new(256)
                [void] [ListenFailureWinInspect]::GetClassName($childHandle, $childClass, $childClass.Capacity)
                $rows.Add([pscustomobject]@{
                    Handle = $childHandle; Parent = $handle
                    Class = $childClass.ToString(); Text = $childText.ToString()
                })
                return $true
            }
            [void] [ListenFailureWinInspect]::EnumChildWindows($handle, $child, [IntPtr]::Zero)
        }
        return $true
    }
    [void] [ListenFailureWinInspect]::EnumWindows($top, [IntPtr]::Zero)
    return $rows
}

function Get-StatusBarText([IntPtr] $Handle, [uint32] $PidValue) {
    $lengthResult = [ListenFailureWinInspect]::SendMessage(
        $Handle, 0x040C, [IntPtr]::Zero, [IntPtr]::Zero).ToInt64()
    $length = [int] ($lengthResult -band 0xffff)
    if ($length -le 0) { return '' }
    $byteCount = ($length + 1) * 2
    $process = [ListenFailureWinInspect]::OpenProcess(0x0438, $false, $PidValue)
    if ($process -eq [IntPtr]::Zero) { throw 'OpenProcess failed while reading status bar' }
    $remote = [IntPtr]::Zero
    try {
        $remote = [ListenFailureWinInspect]::VirtualAllocEx(
            $process, [IntPtr]::Zero, [UIntPtr] $byteCount, 0x3000, 0x04)
        if ($remote -eq [IntPtr]::Zero) { throw 'VirtualAllocEx failed while reading status bar' }
        [void] [ListenFailureWinInspect]::SendMessage(
            $Handle, 0x040D, [IntPtr]::Zero, $remote)
        $buffer = [byte[]]::new($byteCount)
        [UIntPtr] $read = [UIntPtr]::Zero
        if (-not [ListenFailureWinInspect]::ReadProcessMemory(
            $process, $remote, $buffer, [UIntPtr] $byteCount, [ref] $read)) {
            throw 'ReadProcessMemory failed while reading status bar'
        }
        return [Text.Encoding]::Unicode.GetString($buffer).TrimEnd([char] 0)
    }
    finally {
        if ($remote -ne [IntPtr]::Zero) {
            [void] [ListenFailureWinInspect]::VirtualFreeEx(
                $process, $remote, [UIntPtr]::Zero, 0x8000)
        }
        [void] [ListenFailureWinInspect]::CloseHandle($process)
    }
}

$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$executable = Join-Path $root 'Release\PCRemote.exe'
$listener = $null
$application = $null

try {
    $listenerCode = '$l=[Net.Sockets.TcpListener]::new([Net.IPAddress]::Any,8080);$l.Start();Start-Sleep -Seconds 120'
    $encoded = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($listenerCode))
    $listener = Start-Process powershell.exe -ArgumentList '-NoProfile', '-EncodedCommand', $encoded `
        -WindowStyle Hidden -PassThru
    for ($attempt = 0; $attempt -lt 30; $attempt++) {
        $tcp = Get-NetTCPConnection -State Listen -LocalPort 8080 -ErrorAction SilentlyContinue |
            Where-Object OwningProcess -eq $listener.Id
        if ($tcp) { break }
        Start-Sleep -Milliseconds 200
    }
    if (-not $tcp) { throw 'Test listener failed to own TCP 8080' }

    $application = Start-Process -FilePath $executable -WorkingDirectory (Split-Path $executable) -PassThru
    Start-Sleep -Seconds 3
    $dialogRows = Get-WindowsForPid $application.Id
    $dialog = $dialogRows | Where-Object {
        $_.Class -eq '#32770' -and $_.Text -eq 'PCRemote 监听失败'
    } | Select-Object -First 1
    if (-not $dialog) { throw 'Listen failure dialog was not found' }

    $body = ($dialogRows | Where-Object {
        $_.Parent -eq $dialog.Handle -and $_.Class -eq 'Static' -and $_.Text
    }).Text -join "`n"
    if ($body -notmatch 'TCP 端口 8080') { throw 'Dialog does not name TCP 8080' }
    if ($body -notmatch ('PID ' + $listener.Id)) { throw "Dialog does not name owner PID $($listener.Id)" }
    if ($body -notmatch 'powershell.exe') { throw 'Dialog does not name powershell.exe owner' }

    [void] [ListenFailureWinInspect]::SendMessage($dialog.Handle, 0x0111, [IntPtr] 1, [IntPtr]::Zero)
    Start-Sleep -Seconds 1
    $main = Get-WindowsForPid $application.Id | Where-Object {
        $_.Text -eq '远程协助管理端'
    } | Select-Object -First 1
    if (-not $main) { throw 'Main window not found after dismissing dialog' }
    $statusHandle = (Get-WindowsForPid $application.Id | Where-Object {
        $_.Class -eq 'msctls_statusbar32'
    } | Select-Object -First 1).Handle
    if (-not $statusHandle) { throw 'Status-bar window was not found' }
    $statusText = Get-StatusBarText $statusHandle $application.Id
    if ($statusText -ne '监听失败：TCP 8080 未启动') {
        Write-Host "Observed status text: [$statusText]"
        throw 'Persistent status-bar failure text was not found'
    }

    Write-Host "PASS: dialog names TCP 8080, powershell.exe and PID $($listener.Id); status bar remains failed."
}
finally {
    if ($application -and -not $application.HasExited) {
        [void] $application.CloseMainWindow()
        Start-Sleep -Milliseconds 500
        if (-not $application.HasExited) {
            Stop-Process -Id $application.Id -Force -ErrorAction SilentlyContinue
        }
    }
    if ($listener -and -not $listener.HasExited) {
        Stop-Process -Id $listener.Id -Force -ErrorAction SilentlyContinue
    }
}
