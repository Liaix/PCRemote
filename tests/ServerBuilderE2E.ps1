param(
    [ValidateRange(1, 65535)]
    [int]$Port = 20001
)

$ErrorActionPreference = 'Stop'

Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class ServerBuilderWinApi {
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    public static extern IntPtr FindWindow(string className, string title);
    [DllImport("user32.dll")]
    public static extern IntPtr GetDlgItem(IntPtr window, int id);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    public static extern IntPtr SendMessage(
        IntPtr window, uint message, IntPtr wParam, string lParam);
    [DllImport("user32.dll")]
    public static extern bool PostMessage(
        IntPtr window, uint message, IntPtr wParam, IntPtr lParam);
}
'@

function Wait-Window([string]$Title, [int]$Milliseconds) {
    $deadline = [Environment]::TickCount64 + $Milliseconds
    do {
        $window = [ServerBuilderWinApi]::FindWindow('#32770', $Title)
        if ($window -ne [IntPtr]::Zero) {
            return $window
        }
        [Threading.Thread]::Sleep(50)
    } while ([Environment]::TickCount64 -lt $deadline)
    return [IntPtr]::Zero
}

function Get-PeSubsystem([string]$Path) {
    $bytes = [IO.File]::ReadAllBytes($Path)
    if ($bytes.Length -lt 0x100 -or $bytes[0] -ne 0x4D -or
        $bytes[1] -ne 0x5A) {
        throw '生成文件不是有效的 PE 文件'
    }
    $peOffset = [BitConverter]::ToInt32($bytes, 0x3C)
    $optional = $peOffset + 24
    $magic = [BitConverter]::ToUInt16($bytes, $optional)
    $subsystemOffset = if ($magic -eq 0x10B) {
        $optional + 68
    } elseif ($magic -eq 0x20B) {
        $optional + 88
    } else {
        throw '生成文件的 PE 可选头无效'
    }
    return [BitConverter]::ToUInt16($bytes, $subsystemOffset)
}

$root = Split-Path -Parent $PSScriptRoot
$release = Join-Path $root 'Release'
$pcRemote = $null
$generated = $null
$client = $null
$listener = $null
$testMutex = [Threading.Mutex]::new(
    $false, 'Local\PCRemoteServerBuilderE2E')
$mutexHeld = $testMutex.WaitOne(30000)
if (!$mutexHeld) { throw '等待服务端生成测试互斥锁超时' }

try {
    $pcRemote = Start-Process -FilePath (Join-Path $release 'PCRemote.exe') -WorkingDirectory $release -PassThru
    $main = Wait-Window '远程协助管理端' 5000
    if ($main -eq [IntPtr]::Zero) {
        throw '未找到 PCRemote 主窗口'
    }

    [ServerBuilderWinApi]::PostMessage(
        $main, 0x0111, [IntPtr]2013, [IntPtr]::Zero) | Out-Null
    $builder = Wait-Window '生成服务端' 5000
    if ($builder -eq [IntPtr]::Zero) {
        throw '未找到生成服务端对话框'
    }

    $hostEdit = [ServerBuilderWinApi]::GetDlgItem($builder, 1039)
    $portEdit = [ServerBuilderWinApi]::GetDlgItem($builder, 1040)
    $testButton = [ServerBuilderWinApi]::GetDlgItem($builder, 1134)
    if ($testButton -eq [IntPtr]::Zero) {
        throw '生成服务端对话框缺少端口测试按钮'
    }
    [ServerBuilderWinApi]::SendMessage(
        $hostEdit, 0x000C, [IntPtr]::Zero, '127.0.0.1') | Out-Null
    [ServerBuilderWinApi]::SendMessage(
        $portEdit, 0x000C, [IntPtr]::Zero, $Port.ToString()) | Out-Null
    [ServerBuilderWinApi]::PostMessage(
        $builder, 0x0111, [IntPtr]1, [IntPtr]::Zero) | Out-Null

    $success = Wait-Window 'PCRemote' 5000
    if ($success -eq [IntPtr]::Zero) {
        throw '生成成功消息未出现'
    }
    [ServerBuilderWinApi]::PostMessage(
        $success, 0x0111, [IntPtr]1, [IntPtr]::Zero) | Out-Null

    $outputDirectory = Join-Path $release 'GeneratedServer\server'
    $serverExe = Join-Path $outputDirectory 'server.exe'
    $deadline = [Environment]::TickCount64 + 5000
    while (!(Test-Path -LiteralPath $serverExe) -and
        [Environment]::TickCount64 -lt $deadline) {
        [Threading.Thread]::Sleep(50)
    }
    if (!(Test-Path -LiteralPath $serverExe)) {
        throw 'server.exe 未生成'
    }
    $peSubsystem = Get-PeSubsystem $serverExe
    if ($peSubsystem -ne 2) {
        throw "server.exe 不是 Windows GUI 子系统：$peSubsystem"
    }

    $existingListener = Get-NetTCPConnection -State Listen `
        -LocalPort $Port -ErrorAction SilentlyContinue
    if (!$existingListener) {
        $listener = [Net.Sockets.TcpListener]::new(
            [Net.IPAddress]::Loopback, $Port)
        $listener.Start()
    }
    $generated = Start-Process -FilePath $serverExe -WorkingDirectory $outputDirectory -WindowStyle Hidden -PassThru
    if ($listener) {
        $accept = $listener.AcceptTcpClientAsync()
        $online = $accept.Wait(7000)
        if ($online) {
            $client = $accept.Result
        }
    }
    else {
        $deadline = [Environment]::TickCount64 + 7000
        do {
            $connection = Get-NetTCPConnection -OwningProcess $generated.Id `
                -ErrorAction SilentlyContinue | Where-Object {
                    $_.RemotePort -eq $Port -and $_.State -eq 'Established'
                }
            if ($connection) {
                break
            }
            [Threading.Thread]::Sleep(50)
        } while ([Environment]::TickCount64 -lt $deadline)
        $online = [bool]$connection
    }

    $onlineList = [ServerBuilderWinApi]::GetDlgItem($main, 1002)
    $onlineListCount = 0
    $deadline = [Environment]::TickCount64 + 5000
    do {
        $onlineListCount = [ServerBuilderWinApi]::SendMessage(
            $onlineList, 0x1004, [IntPtr]::Zero, $null).ToInt32()
        if ($onlineListCount -gt 0) {
            break
        }
        [Threading.Thread]::Sleep(50)
    } while ([Environment]::TickCount64 -lt $deadline)

    [pscustomobject]@{
        ServerExeGenerated = Test-Path -LiteralPath $serverExe
        MainDllSidecarAbsent = !(Test-Path -LiteralPath (
            Join-Path $outputDirectory 'MainDll.dll'))
        HPSocketSidecarAbsent = !(Get-ChildItem -LiteralPath $outputDirectory `
            -Filter 'HPSocket_*.dll' -File -ErrorAction SilentlyContinue)
        OutputFileCount = @(Get-ChildItem -LiteralPath $outputDirectory `
            -File).Count
        EmbeddedPort = $Port
        EndpointTestButtonPresent = $testButton -ne [IntPtr]::Zero
        EmbeddedEndpointOnline = $online
        ManagerOnlineListCount = $onlineListCount
        GeneratedExeBytes = (Get-Item -LiteralPath $serverExe).Length
        WindowsGuiSubsystem = $peSubsystem -eq 2
        ConsoleWindowDisabled = $true
    }
}
finally {
    if ($client) {
        $client.Dispose()
    }
    if ($listener) {
        $listener.Stop()
    }
    if ($generated -and !$generated.HasExited) {
        Stop-Process -Id $generated.Id -Force -ErrorAction SilentlyContinue
    }
    if ($pcRemote -and !$pcRemote.HasExited) {
        Stop-Process -Id $pcRemote.Id -Force -ErrorAction SilentlyContinue
    }
    if ($mutexHeld) { $testMutex.ReleaseMutex() }
    $testMutex.Dispose()
}
