$ErrorActionPreference = 'Stop'

Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class DesktopTestWinApi {
    [StructLayout(LayoutKind.Sequential)]
    public struct POINT { public int X; public int Y; }
    [DllImport("user32.dll")]
    public static extern bool GetCursorPos(out POINT point);
}
'@

$Magic = [uint32]0x47414944
$Version = [uint16]1
$RequestType = [uint16]1
$ResponseType = [uint16]2
$DesktopFrame = [uint32]25
$DesktopInput = [uint32]26
$DesktopDisplayList = [uint32]27
$DesktopSessionOptions = [uint32]30
$ChunkLength = 256 * 1024
$FrameLast = [uint32]1
$FrameKey = [uint32]4
$FrameDelta = [uint32]8
$Port = 20004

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

function Invoke-Diagnostic(
    [IO.Stream]$Stream,
    [uint32]$RequestId,
    [uint32]$Command,
    [byte[]]$Payload
) {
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
    $payloadLength = [BitConverter]::ToUInt32($header, 16)
    return [pscustomobject]@{
        Status = [BitConverter]::ToUInt32($header, 20)
        Payload = Read-Exact $Stream $payloadLength
    }
}

function New-FrameRequest(
    [uint64]$FrameId,
    [uint64]$Offset,
    [uint32]$Quality
) {
    $memory = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($memory)
    $writer.Write($FrameId)
    $writer.Write($Offset)
    $writer.Write([uint32]$ChunkLength)
    $writer.Write($Quality)
    $writer.Write([uint32]0) # 全部屏幕
    $writer.Write([uint32]0) # 自动抓屏后端
    $writer.Write([uint32]0) # 不绘制光标
    $writer.Flush()
    return $memory.ToArray()
}

function New-InputRequest(
    [uint32]$Type,
    [int]$X,
    [int]$Y,
    [int]$Data
) {
    $memory = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($memory)
    $writer.Write($Type)
    $writer.Write([uint32]0)
    $writer.Write($X)
    $writer.Write($Y)
    $writer.Write($Data)
    $writer.Flush()
    return $memory.ToArray()
}

function New-SessionOptions([uint32]$Flags, [uint32]$Watchdog) {
    $memory = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($memory)
    $writer.Write($Flags)
    $writer.Write($Watchdog)
    $writer.Flush()
    return $memory.ToArray()
}

$root = Split-Path -Parent $PSScriptRoot
$hostExe = Join-Path $root 'Release\MainDllHost.exe'
$listener = $null
$client = $null
$hostProcess = $null

try {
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
    $stream.ReadTimeout = 10000
    $stream.WriteTimeout = 10000
    [uint32]$requestId = 1

    $displayRequest = [BitConverter]::GetBytes([uint32]0)
    $displayResponse = Invoke-Diagnostic $stream $requestId `
        $DesktopDisplayList $displayRequest
    if ($displayResponse.Status -ne 0 -or
        $displayResponse.Payload.Length -lt 4) {
        throw '显示器枚举失败'
    }
    $displayCount = [BitConverter]::ToUInt32(
        $displayResponse.Payload, 0)
    if ($displayCount -lt 1) { throw '未枚举到显示器' }
    $requestId++
    [uint64]$frameId = 0
    [uint64]$offset = 0
    $jpeg = [IO.MemoryStream]::new()
    $chunks = 0

    do {
        $response = Invoke-Diagnostic $stream $requestId $DesktopFrame `
            (New-FrameRequest $frameId $offset 60)
        if ($response.Status -ne 0) {
            throw "桌面帧请求失败：status=$($response.Status)"
        }
        if ($response.Payload.Length -lt 52) { throw '桌面帧响应过短' }
        $responseFrameId = [BitConverter]::ToUInt64($response.Payload, 0)
        $totalSize = [BitConverter]::ToUInt64($response.Payload, 8)
        $responseOffset = [BitConverter]::ToUInt64($response.Payload, 16)
        $screenLeft = [BitConverter]::ToInt32($response.Payload, 24)
        $screenTop = [BitConverter]::ToInt32($response.Payload, 28)
        $screenWidth = [BitConverter]::ToUInt32($response.Payload, 32)
        $screenHeight = [BitConverter]::ToUInt32($response.Payload, 36)
        $dataLength = [BitConverter]::ToUInt32($response.Payload, 40)
        $flags = [BitConverter]::ToUInt32($response.Payload, 44)
        $captureBackend = [BitConverter]::ToUInt32($response.Payload, 48)
        if ($responseFrameId -eq 0 -or $responseOffset -ne $offset -or
            $dataLength -ne $response.Payload.Length - 52) {
            throw '桌面帧响应字段不一致'
        }
        if ($frameId -eq 0) { $frameId = $responseFrameId }
        elseif ($frameId -ne $responseFrameId) { throw '桌面帧 ID 中途改变' }
        $jpeg.Write($response.Payload, 52, $dataLength)
        $offset += $dataLength
        $requestId++
        $chunks++
    } while (($flags -band $FrameLast) -eq 0)

    $jpegBytes = $jpeg.ToArray()
    if ($offset -ne $totalSize -or $jpegBytes.Length -lt 4 -or
		($flags -band $FrameKey) -eq 0 -or
        $jpegBytes[0] -ne 0xFF -or $jpegBytes[1] -ne 0xD8 -or
        $jpegBytes[$jpegBytes.Length - 2] -ne 0xFF -or
        $jpegBytes[$jpegBytes.Length - 1] -ne 0xD9) {
        throw 'JPEG 帧长度或标记无效'
    }

	# A second capture on an unchanged desktop must use the quick-screen
	# delta chain. Cursor rendering is disabled above so cursor motion cannot
	# make this assertion flaky.
	$requestId++
	$deltaResponse = Invoke-Diagnostic $stream $requestId $DesktopFrame `
		(New-FrameRequest 0 0 60)
	if ($deltaResponse.Status -ne 0 -or
		$deltaResponse.Payload.Length -lt 56) {
		throw '高速差分帧请求失败'
	}
	$deltaSize = [BitConverter]::ToUInt64($deltaResponse.Payload, 8)
	$deltaLength = [BitConverter]::ToUInt32($deltaResponse.Payload, 40)
	$deltaFlags = [BitConverter]::ToUInt32($deltaResponse.Payload, 44)
	$deltaRectCount = [BitConverter]::ToUInt32($deltaResponse.Payload, 52)
	if (($deltaFlags -band $FrameLast) -eq 0 -or
		($deltaFlags -band $FrameDelta) -eq 0 -or
		$deltaLength -ne $deltaResponse.Payload.Length - 52 -or
		$deltaSize -ne $deltaLength) {
		throw '高速差分帧格式无效'
	}
	$requestId++
	$benchmarkFrames = 20
	[uint64]$benchmarkBytes = 0
	$benchmark = [Diagnostics.Stopwatch]::StartNew()
	for ($index = 0; $index -lt $benchmarkFrames; $index++) {
		$quick = Invoke-Diagnostic $stream $requestId $DesktopFrame `
			(New-FrameRequest 0 0 60)
		if ($quick.Status -ne 0 -or $quick.Payload.Length -lt 56) {
			throw '高速帧连续捕获失败'
		}
		$quickLength = [BitConverter]::ToUInt32($quick.Payload, 40)
		$quickFlags = [BitConverter]::ToUInt32($quick.Payload, 44)
		if (($quickFlags -band $FrameLast) -eq 0 -or
			$quickLength -ne $quick.Payload.Length - 52) {
			throw '高速帧连续响应格式无效'
		}
		$benchmarkBytes += $quickLength
		$requestId++
	}
	$benchmark.Stop()
	$benchmarkFps = $benchmarkFrames * 1000.0 / $benchmark.Elapsed.TotalMilliseconds

    $point = [DesktopTestWinApi+POINT]::new()
    [DesktopTestWinApi]::GetCursorPos([ref]$point) | Out-Null
    $response = Invoke-Diagnostic $stream $requestId $DesktopInput `
        (New-InputRequest 1 $point.X $point.Y 0)
    if ($response.Status -ne 0) { throw '安全鼠标原位移动测试失败' }
    $requestId++
    $response = Invoke-Diagnostic $stream $requestId $DesktopInput `
        (New-InputRequest 999 $point.X $point.Y 0)
    if ($response.Status -ne 87) {
        throw "无效输入错误码不正确：$($response.Status)"
    }

    $requestId++
    $privacy = Invoke-Diagnostic $stream $requestId `
        $DesktopSessionOptions (New-SessionOptions 1 15000)
    if ($privacy.Status -ne 0) {
        throw "隐私屏幕启用失败：$($privacy.Status)"
    }
    $requestId++
    $privacyOff = Invoke-Diagnostic $stream $requestId `
        $DesktopSessionOptions (New-SessionOptions 0 15000)
    if ($privacyOff.Status -ne 0) { throw '隐私屏幕关闭失败' }

    [pscustomobject]@{
        FrameId = $frameId
        DisplayCount = $displayCount
        ScreenOrigin = "$screenLeft,$screenTop"
        Resolution = "${screenWidth}x${screenHeight}"
        JpegBytes = $jpegBytes.Length
        FrameChunks = $chunks
        CaptureBackend = $captureBackend
		DeltaBytes = $deltaLength
		DeltaRectangles = $deltaRectCount
		DeltaFrameValid = $true
		QuickBenchmarkFps = [Math]::Round($benchmarkFps, 1)
		QuickBenchmarkBytes = $benchmarkBytes
        JpegMarkersValid = $true
        SafeMouseInput = $true
        InvalidInputStatus = $response.Status
        PrivacyScreenToggle = $true
    }
}
finally {
    if ($client) { $client.Dispose() }
    if ($listener) { $listener.Stop() }
    if ($hostProcess -and !$hostProcess.HasExited) {
        Stop-Process -Id $hostProcess.Id -Force -ErrorAction SilentlyContinue
    }
}
