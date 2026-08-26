$ErrorActionPreference = 'Stop'

Add-Type @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class RuntimeWindowProbe {
    public delegate bool EnumWindowsProc(IntPtr window, IntPtr context);
    [DllImport("user32.dll")]
    public static extern bool EnumWindows(EnumWindowsProc callback, IntPtr context);
    [DllImport("user32.dll")]
    public static extern uint GetWindowThreadProcessId(IntPtr window, out uint processId);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    public static extern int GetWindowText(IntPtr window, StringBuilder text, int maximum);

    public static IntPtr Find(int processId, string title) {
        IntPtr result = IntPtr.Zero;
        EnumWindows(delegate(IntPtr window, IntPtr context) {
            uint owner;
            GetWindowThreadProcessId(window, out owner);
            if (owner != processId) return true;
            StringBuilder text = new StringBuilder(512);
            GetWindowText(window, text, text.Capacity);
            if (text.ToString() == title) {
                result = window;
                return false;
            }
            return true;
        }, IntPtr.Zero);
        return result;
    }
}
'@

function Test-Launch([string]$Executable) {
    $process = $null
    try {
        $process = Start-Process -FilePath $Executable `
            -WorkingDirectory (Split-Path -Parent $Executable) -PassThru
        $deadline = [Environment]::TickCount64 + 5000
        do {
            $window = [RuntimeWindowProbe]::Find(
                $process.Id, '远程协助管理端')
            if ($window -ne [IntPtr]::Zero) { return $true }
            if ($process.HasExited) { return $false }
            [Threading.Thread]::Sleep(50)
        } while ([Environment]::TickCount64 -lt $deadline)
        return $false
    }
    finally {
        if ($process -and !$process.HasExited) {
            $process.CloseMainWindow() | Out-Null
            $process | Wait-Process -Timeout 3 -ErrorAction SilentlyContinue
            $process.Refresh()
            if (!$process.HasExited) {
                Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
            }
        }
    }
}

$root = Split-Path -Parent $PSScriptRoot
$debug = Join-Path $root 'Debug'
$release = Join-Path $root 'Release'
$balloonBin = Join-Path $root 'balloonui-main\balloonui-main\Bin'
$required = @(
    (Join-Path $debug 'PCRemote.exe'),
    (Join-Path $release 'PCRemote.exe'),
    (Join-Path $balloonBin 'Debug\balloonui.lib'),
    (Join-Path $balloonBin 'Release\balloonui.lib')
)
foreach ($path in $required) {
    if (!(Test-Path -LiteralPath $path -PathType Leaf)) {
        throw "运行依赖缺失：$path"
    }
}

$legacySidecarRuntimes = @(
    (Join-Path $debug 'HPSocket_U.dll'),
    (Join-Path $debug 'HPSocket_UD.dll'),
    (Join-Path $debug 'balloonui.dll'),
    (Join-Path $release 'HPSocket_U.dll'),
    (Join-Path $release 'HPSocket_UD.dll'),
    (Join-Path $release 'balloonui.dll')
)
foreach ($path in $legacySidecarRuntimes) {
    if (Test-Path -LiteralPath $path -PathType Leaf) {
        throw "输出目录仍包含已静态化的运行库：$path"
    }
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} `
    'Microsoft Visual Studio\Installer\vswhere.exe'
if (!(Test-Path -LiteralPath $vswhere -PathType Leaf)) {
    throw '未找到 vswhere.exe，无法验证 PE 导入表'
}
$vsInstall = & $vswhere -latest -products * `
    -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
    -property installationPath
$msvcRoot = Join-Path $vsInstall 'VC\Tools\MSVC'
$toolset = Get-ChildItem -LiteralPath $msvcRoot -Directory |
    Sort-Object Name -Descending | Select-Object -First 1
$dumpbin = Join-Path $toolset.FullName 'bin\Hostx86\x86\dumpbin.exe'
if (!(Test-Path -LiteralPath $dumpbin -PathType Leaf)) {
    throw "未找到 dumpbin.exe：$dumpbin"
}
foreach ($executable in @(
    (Join-Path $debug 'PCRemote.exe'),
    (Join-Path $release 'PCRemote.exe'))) {
    $dependencies = (& $dumpbin /NOLOGO /DEPENDENTS $executable) -join "`n"
    if ($LASTEXITCODE -ne 0) {
        throw "dumpbin 无法读取：$executable"
    }
    if ($dependencies -match '(?im)^\s*(?:HPSocket_(?:U|UD)|balloonui)\.dll\s*$') {
        throw "PE 导入表仍依赖已静态化的 DLL：$executable"
    }
}

$debugBalloonHash = (Get-FileHash (
    Join-Path $balloonBin 'Debug\balloonui.lib')).Hash
$releaseBalloonHash = (Get-FileHash (
    Join-Path $balloonBin 'Release\balloonui.lib')).Hash
if ($debugBalloonHash -eq $releaseBalloonHash) {
    throw 'Debug/Release balloonui.lib 未按配置隔离'
}
if (!(Test-Launch (Join-Path $debug 'PCRemote.exe'))) {
    throw 'Debug PCRemote.exe 未创建主窗口'
}
if (!(Test-Launch (Join-Path $release 'PCRemote.exe'))) {
    throw 'Release PCRemote.exe 未创建主窗口'
}

[pscustomobject]@{
    HPSocketRuntimeAbsent = $true
    HPSocketImportAbsent = $true
    BalloonUiRuntimeAbsent = $true
    BalloonUiImportAbsent = $true
    BalloonUiStaticConfigurationsSeparated = $true
    DebugLaunchVerified = $true
    ReleaseLaunchVerified = $true
}
