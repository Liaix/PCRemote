param(
    [ValidateRange(1, 65535)]
    [int]$Port = 20002
)

$ErrorActionPreference = 'Stop'

Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class ServerDllBuilderWinApi {
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    public static extern IntPtr FindWindow(string className, string title);
    [DllImport("user32.dll")]
    public static extern IntPtr GetDlgItem(IntPtr window, int id);
    [DllImport("user32.dll", CharSet=CharSet.Unicode, EntryPoint="SendMessageW")]
    public static extern IntPtr SendText(
        IntPtr window, uint message, IntPtr wParam, string lParam);
    [DllImport("user32.dll", EntryPoint="SendMessageW")]
    public static extern IntPtr SendValue(
        IntPtr window, uint message, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll")]
    public static extern bool PostMessage(
        IntPtr window, uint message, IntPtr wParam, IntPtr lParam);
}
'@

function Wait-Window([string]$Title, [int]$Milliseconds) {
    $deadline = [Environment]::TickCount64 + $Milliseconds
    do {
        $window = [ServerDllBuilderWinApi]::FindWindow('#32770', $Title)
        if ($window -ne [IntPtr]::Zero) { return $window }
        [Threading.Thread]::Sleep(50)
    } while ([Environment]::TickCount64 -lt $deadline)
    return [IntPtr]::Zero
}

$root = Split-Path -Parent $PSScriptRoot
$release = Join-Path $root 'Release'
$pcRemote = $null
$hostProcess = $null
$listener = $null
$client = $null
$testMutex = [Threading.Mutex]::new(
    $false, 'Local\PCRemoteServerBuilderE2E')
$mutexHeld = $testMutex.WaitOne(30000)
if (!$mutexHeld) { throw '等待服务端生成测试互斥锁超时' }

try {
    $pcRemote = Start-Process -FilePath (Join-Path $release 'PCRemote.exe') `
        -WorkingDirectory $release -PassThru
    $main = Wait-Window '远程协助管理端' 5000
    if ($main -eq [IntPtr]::Zero) { throw '未找到 PCRemote 主窗口' }

    [ServerDllBuilderWinApi]::PostMessage(
        $main, 0x0111, [IntPtr]2013, [IntPtr]::Zero) | Out-Null
    $builder = Wait-Window '生成服务端' 5000
    if ($builder -eq [IntPtr]::Zero) { throw '未找到生成服务端对话框' }

    $hostEdit = [ServerDllBuilderWinApi]::GetDlgItem($builder, 1039)
    $portEdit = [ServerDllBuilderWinApi]::GetDlgItem($builder, 1040)
    $typeCombo = [ServerDllBuilderWinApi]::GetDlgItem($builder, 1098)
    if ($typeCombo -eq [IntPtr]::Zero) { throw '生成类型控件不存在' }
    [ServerDllBuilderWinApi]::SendText(
        $hostEdit, 0x000C, [IntPtr]::Zero, '127.0.0.1') | Out-Null
    [ServerDllBuilderWinApi]::SendText(
        $portEdit, 0x000C, [IntPtr]::Zero, $Port.ToString()) | Out-Null
    $selected = [ServerDllBuilderWinApi]::SendValue(
        $typeCombo, 0x014E, [IntPtr]1, [IntPtr]::Zero).ToInt32()
    if ($selected -ne 1) { throw '无法选择 DLL 生成类型' }
    [ServerDllBuilderWinApi]::PostMessage(
        $builder, 0x0111, [IntPtr]1, [IntPtr]::Zero) | Out-Null

    $success = Wait-Window 'PCRemote' 5000
    if ($success -eq [IntPtr]::Zero) { throw 'DLL 生成成功消息未出现' }
    [ServerDllBuilderWinApi]::PostMessage(
        $success, 0x0111, [IntPtr]1, [IntPtr]::Zero) | Out-Null

    $outputDirectory = Join-Path $release 'GeneratedServer\server'
    $serverDll = Join-Path $outputDirectory 'server.dll'
    $deadline = [Environment]::TickCount64 + 5000
    while (!(Test-Path -LiteralPath $serverDll) -and
        [Environment]::TickCount64 -lt $deadline) {
        [Threading.Thread]::Sleep(50)
    }
    if (!(Test-Path -LiteralPath $serverDll)) { throw 'server.dll 未生成' }
    if (Test-Path -LiteralPath (Join-Path $outputDirectory 'server.exe')) {
        throw '切换为 DLL 后遗留了旧 server.exe'
    }

    $listener = [Net.Sockets.TcpListener]::new(
        [Net.IPAddress]::Loopback, $Port)
    $listener.Start()
    $smokeHost = Join-Path $root 'tests\bin\Release\ServerDllSmokeHost.exe'
    if (!(Test-Path -LiteralPath $smokeHost)) {
        throw '缺少 ServerDllSmokeHost.exe，请先构建 native 测试宿主'
    }
    $hostProcess = Start-Process -FilePath $smokeHost `
        -ArgumentList @("`"$serverDll`"", '1200') `
        -WorkingDirectory $outputDirectory -WindowStyle Hidden -PassThru
    $accept = $listener.AcceptTcpClientAsync()
    if (!$accept.Wait(7000)) { throw 'DLL Start 未连接内嵌端点' }
    $client = $accept.Result
    if (!$hostProcess.WaitForExit(12000)) {
        throw 'DLL Stop 未在超时内结束工作线程'
    }
    if ($hostProcess.ExitCode -ne 0) {
        throw "DLL 测试宿主退出码异常：$($hostProcess.ExitCode)"
    }

    [pscustomobject]@{
        ServerDllGenerated = $true
        ServerExeSidecarAbsent = $true
        OutputFileCount = @(Get-ChildItem -LiteralPath $outputDirectory `
            -File).Count
        EmbeddedPort = $Port
        ExplicitStartConnected = $true
        ExplicitStopCompleted = $true
        DllMainAutoStartDisabled = $true
        GeneratedDllBytes = (Get-Item -LiteralPath $serverDll).Length
    }
}
finally {
    if ($client) { $client.Dispose() }
    if ($listener) { $listener.Stop() }
    if ($hostProcess -and !$hostProcess.HasExited) {
        Stop-Process -Id $hostProcess.Id -Force -ErrorAction SilentlyContinue
    }
    if ($pcRemote -and !$pcRemote.HasExited) {
        Stop-Process -Id $pcRemote.Id -Force -ErrorAction SilentlyContinue
    }
    if ($mutexHeld) { $testMutex.ReleaseMutex() }
    $testMutex.Dispose()
}
