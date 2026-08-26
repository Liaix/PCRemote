$ErrorActionPreference = 'Stop'

Add-Type @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class BackgroundDesktopProbe {
    public delegate bool EnumWindowsProc(IntPtr window, IntPtr context);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    public static extern IntPtr FindWindow(string className, string title);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumWindowsProc callback, IntPtr context);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowText(IntPtr window, StringBuilder text, int maximum);
    public static IntPtr FindPrefix(string prefix) {
        IntPtr result = IntPtr.Zero;
        EnumWindows(delegate(IntPtr window, IntPtr context) {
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

$Magic = [uint32]0x47414944
$Version = [uint16]1
$RequestType = [uint16]1
$ResponseType = [uint16]2
$SessionStart = [uint32]39
$SessionStop = [uint32]40
$SessionStatus = [uint32]41
$Frame = [uint32]42
$Input = [uint32]43
$Launch = [uint32]47
$FrameLast = [uint32]1
$FrameKey = [uint32]4
$FrameDelta = [uint32]8
$Port = 20008

function Read-Exact([IO.Stream]$Stream, [int]$Length) {
    $buffer = [byte[]]::new($Length)
    $offset = 0
    while ($offset -lt $Length) {
        $read = $Stream.Read($buffer, $offset, $Length - $offset)
        if ($read -le 0) { throw '连接在响应完整返回前关闭' }
        $offset += $read
    }
    return $buffer
}

function Invoke-Diagnostic([IO.Stream]$Stream, [uint32]$RequestId,
    [uint32]$Command, [byte[]]$Payload) {
    $memory = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($memory)
    $writer.Write($Magic)
    $writer.Write($Version)
    $writer.Write($RequestType)
    $writer.Write($RequestId)
    $writer.Write($Command)
    $writer.Write([uint32]$Payload.Length)
    $writer.Write([uint32]0)
    $writer.Write($Payload)
    $writer.Flush()
    $packet = $memory.ToArray()
    $Stream.Write($packet, 0, $packet.Length)
    $Stream.Flush()
    $header = Read-Exact $Stream 24
    if ([BitConverter]::ToUInt32($header, 0) -ne $Magic -or
        [BitConverter]::ToUInt16($header, 4) -ne $Version -or
        [BitConverter]::ToUInt16($header, 6) -ne $ResponseType -or
        [BitConverter]::ToUInt32($header, 8) -ne $RequestId -or
        [BitConverter]::ToUInt32($header, 12) -ne $Command) {
        throw '响应头与请求不匹配'
    }
    $length = [BitConverter]::ToUInt32($header, 16)
    return [pscustomobject]@{
        Status = [BitConverter]::ToUInt32($header, 20)
        Payload = Read-Exact $Stream $length
    }
}

function New-TwoDwords([uint32]$First, [uint32]$Second) {
    $memory = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($memory)
    $writer.Write($First)
    $writer.Write($Second)
    $writer.Flush()
    return $memory.ToArray()
}

function New-FrameRequest([uint64]$FrameId, [uint64]$Offset,
    [uint32]$Flags) {
    $memory = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($memory)
    $writer.Write($FrameId)
    $writer.Write($Offset)
    $writer.Write([uint32](256 * 1024))
    $writer.Write([uint32]55)
    $writer.Write([uint32]0)
    $writer.Write([uint32]0)
    $writer.Write($Flags)
    $writer.Flush()
    return $memory.ToArray()
}

function Read-Frame([IO.Stream]$Stream, [ref]$RequestId,
    [uint32]$RequestFlags) {
    [uint64]$frameId = 0
    [uint64]$offset = 0
    $bytes = [IO.MemoryStream]::new()
    do {
        $response = Invoke-Diagnostic $Stream $RequestId.Value $Frame `
            (New-FrameRequest $frameId $offset $RequestFlags)
        $RequestId.Value++
        if ($response.Status -ne 0 -or $response.Payload.Length -lt 52) {
            throw "隔离桌面帧请求失败：$($response.Status)"
        }
        $receivedId = [BitConverter]::ToUInt64($response.Payload, 0)
        $total = [BitConverter]::ToUInt64($response.Payload, 8)
        $receivedOffset = [BitConverter]::ToUInt64($response.Payload, 16)
        $dataLength = [BitConverter]::ToUInt32($response.Payload, 40)
        $flags = [BitConverter]::ToUInt32($response.Payload, 44)
        $backend = [BitConverter]::ToUInt32($response.Payload, 48)
        if ($receivedOffset -ne $offset -or
            $dataLength -ne $response.Payload.Length - 52) {
            throw '隔离桌面帧字段不一致'
        }
        if ($frameId -eq 0) { $frameId = $receivedId }
        $bytes.Write($response.Payload, 52, $dataLength)
        $offset += $dataLength
    } while (($flags -band $FrameLast) -eq 0)
    if ($offset -ne $total) { throw '隔离桌面帧长度不一致' }
    return [pscustomobject]@{
        Bytes = $bytes.ToArray()
        Flags = $flags
        Backend = $backend
        Width = [BitConverter]::ToUInt32($response.Payload, 32)
        Height = [BitConverter]::ToUInt32($response.Payload, 36)
    }
}

$root = Split-Path -Parent $PSScriptRoot
$hostExe = Join-Path $root 'Release\MainDllHost.exe'
$listener = $null
$client = $null
$hostProcess = $null
$oldOverride = $env:PCREMOTE_TEST_ALLOW_BACKGROUND_DESKTOP
try {
    $env:PCREMOTE_TEST_ALLOW_BACKGROUND_DESKTOP = '1'
    $listener = [Net.Sockets.TcpListener]::new(
        [Net.IPAddress]::Loopback, $Port)
    $listener.Start()
    $hostProcess = Start-Process -FilePath $hostExe `
        -ArgumentList '127.0.0.1', $Port, 30000 `
        -WorkingDirectory (Split-Path -Parent $hostExe) `
        -WindowStyle Hidden -PassThru
    $accept = $listener.AcceptTcpClientAsync()
    if (!$accept.Wait(7000)) { throw 'MainDllHost 未连接测试监听端口' }
    $client = $accept.Result
    $stream = $client.GetStream()
    $stream.ReadTimeout = 15000
    $stream.WriteTimeout = 15000
    [uint32]$requestId = 1

    $start = Invoke-Diagnostic $stream $requestId $SessionStart `
        (New-TwoDwords 0 0)
    $requestId++
    if ($start.Status -ne 0 -or $start.Payload.Length -lt 8) {
        throw "隔离桌面启动失败：$($start.Status)"
    }
    $sessionFlags = [BitConverter]::ToUInt32($start.Payload, 0)
    if (($sessionFlags -band 7) -ne 7) {
        throw "隔离桌面状态标志缺失：$sessionFlags"
    }
    $deadline = [Environment]::TickCount64 + 3000
    do {
        $indicator = [BackgroundDesktopProbe]::FindPrefix('PCRemote')
        if ($indicator -ne [IntPtr]::Zero) { break }
        [Threading.Thread]::Sleep(50)
    } while ([Environment]::TickCount64 -lt $deadline)
    if ($indicator -eq [IntPtr]::Zero) { throw '本机可见会话提示窗未出现' }

    $first = Read-Frame $stream ([ref]$requestId) $FrameKey
    if (($first.Flags -band $FrameKey) -eq 0 -or $first.Backend -ne 3 -or
        $first.Bytes.Length -lt 4 -or $first.Bytes[0] -ne 0xFF -or
        $first.Bytes[1] -ne 0xD8) {
        throw '隔离桌面首帧不是有效高速 JPEG 关键帧'
    }
    $second = Read-Frame $stream ([ref]$requestId) 0
    if (($second.Flags -band ($FrameKey -bor $FrameDelta)) -eq 0) {
        throw '隔离桌面后续帧未使用关键帧或差分帧格式'
    }
	$benchmarkFrames = 12
	[uint64]$benchmarkBytes = 0
	$benchmark = [Diagnostics.Stopwatch]::StartNew()
	for ($index = 0; $index -lt $benchmarkFrames; $index++) {
		$quick = Read-Frame $stream ([ref]$requestId) 0
		$benchmarkBytes += $quick.Bytes.Length
	}
	$benchmark.Stop()
	$benchmarkFps = $benchmarkFrames * 1000.0 /
		$benchmark.Elapsed.TotalMilliseconds
	if ($benchmarkFps -lt 5) {
		throw "隔离桌面高速帧率过低：$benchmarkFps FPS"
	}

    $launch = Invoke-Diagnostic $stream $requestId $Launch `
        (New-TwoDwords 2 0)
    $requestId++
    if ($launch.Status -ne 0) { throw '记事本未能在隔离桌面启动' }

    $inputPayload = [IO.MemoryStream]::new()
    $inputWriter = [IO.BinaryWriter]::new($inputPayload)
    $inputWriter.Write([uint32]1)
    $inputWriter.Write([uint32]0)
    $inputWriter.Write([int]100)
    $inputWriter.Write([int]100)
    $inputWriter.Write([int]0)
    $inputWriter.Flush()
    $input = Invoke-Diagnostic $stream $requestId $Input $inputPayload.ToArray()
    $requestId++
    if ($input.Status -ne 0) { throw '隔离桌面鼠标输入失败' }

    $stop = Invoke-Diagnostic $stream $requestId $SessionStop `
        (New-TwoDwords 0 0)
    if ($stop.Status -ne 0 -or $stop.Payload.Length -lt 8 -or
        ([BitConverter]::ToUInt32($stop.Payload, 0) -band 1) -ne 0) {
        throw '隔离桌面没有完整关闭'
    }

    [pscustomobject]@{
        ConsentOverrideTestOnly = $true
        LocalIndicatorVisible = $true
        SessionFlags = $sessionFlags
        Resolution = "$($first.Width)x$($first.Height)"
        FirstFrameBytes = $first.Bytes.Length
        FirstFrameJpeg = $true
        CaptureBackend = $first.Backend
        DeltaOrKeyFollowup = $true
		QuickBenchmarkFps = [Math]::Round($benchmarkFps, 1)
		QuickBenchmarkBytes = $benchmarkBytes
        SafeApplicationLaunch = $true
        MouseInput = $true
        SessionCleanup = $true
    }
}
finally {
    if ($null -eq $oldOverride) {
        Remove-Item Env:PCREMOTE_TEST_ALLOW_BACKGROUND_DESKTOP `
            -ErrorAction SilentlyContinue
    } else {
        $env:PCREMOTE_TEST_ALLOW_BACKGROUND_DESKTOP = $oldOverride
    }
    if ($client) { $client.Dispose() }
    if ($listener) { $listener.Stop() }
    if ($hostProcess -and !$hostProcess.HasExited) {
        Stop-Process -Id $hostProcess.Id -Force -ErrorAction SilentlyContinue
    }
}
