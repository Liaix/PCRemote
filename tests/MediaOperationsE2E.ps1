$ErrorActionPreference = 'Stop'

$Magic = [uint32]0x47414944
$Version = [uint16]1
$RequestType = [uint16]1
$ResponseType = [uint16]2
$AudioCapture = [uint32]31
$VideoFrame = [uint32]32
$Port = 20009

function Read-Exact([IO.Stream]$Stream, [int]$Length) {
    $buffer = [byte[]]::new($Length)
    $offset = 0
    while ($offset -lt $Length) {
        $read = $Stream.Read($buffer, $offset, $Length - $offset)
        if ($read -le 0) { throw '连接在媒体响应完整返回前关闭' }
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
        throw '媒体响应头与请求不匹配'
    }
    $payloadLength = [BitConverter]::ToUInt32($header, 16)
    return [pscustomobject]@{
        Status = [BitConverter]::ToUInt32($header, 20)
        Payload = Read-Exact $Stream $payloadLength
    }
}

function New-AudioRequest {
    $memory = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($memory)
    $writer.Write([uint32]16000)
    $writer.Write([uint32]100)
    $writer.Flush()
    return $memory.ToArray()
}

function New-VideoRequest {
    $memory = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($memory)
    $writer.Write([uint32]0)
    $writer.Write([uint32]320)
    $writer.Write([uint32]240)
    $writer.Write([uint32]60)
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
    $stream.ReadTimeout = 7000
    $stream.WriteTimeout = 7000

    $audio = Invoke-Diagnostic $stream 1 $AudioCapture (New-AudioRequest)
    $audioAvailable = $audio.Status -eq 0
    if ($audioAvailable) {
        if ($audio.Payload.Length -lt 12) { throw '音频响应过短' }
        $audioBytes = [BitConverter]::ToUInt32($audio.Payload, 8)
        if ($audioBytes -ne $audio.Payload.Length - 12 -or
            [BitConverter]::ToUInt32($audio.Payload, 0) -ne 16000 -or
            [BitConverter]::ToUInt16($audio.Payload, 4) -ne 1 -or
            [BitConverter]::ToUInt16($audio.Payload, 6) -ne 16) {
            throw 'PCM 音频响应字段不一致'
        }
    } else {
        $audioText = [Text.Encoding]::UTF8.GetString($audio.Payload)
        if ($audioText -like '*不支持的诊断命令*') {
            throw '宿主未路由 AudioCapture 命令'
        }
        $audioBytes = 0
    }

    $video = Invoke-Diagnostic $stream 2 $VideoFrame (New-VideoRequest)
    $videoAvailable = $video.Status -eq 0
    if ($videoAvailable) {
        if ($video.Payload.Length -lt 16) { throw '视频响应过短' }
        $jpegBytes = [BitConverter]::ToUInt32($video.Payload, 12)
        if ($jpegBytes -ne $video.Payload.Length - 16 -or
            $jpegBytes -lt 4 -or
            $video.Payload[16] -ne 0xFF -or
            $video.Payload[17] -ne 0xD8 -or
            $video.Payload[-2] -ne 0xFF -or
            $video.Payload[-1] -ne 0xD9) {
            throw '摄像头 JPEG 响应字段或标记无效'
        }
    } else {
        $videoText = [Text.Encoding]::UTF8.GetString($video.Payload)
        if ($videoText -like '*不支持的诊断命令*') {
            throw '宿主未路由 VideoFrame 命令'
        }
        $jpegBytes = 0
    }

    [pscustomobject]@{
        AudioCommandRouted = $true
        AudioDeviceAvailable = $audioAvailable
        AudioStatus = $audio.Status
        PcmBytes = $audioBytes
        VideoCommandRouted = $true
        VideoDeviceAvailable = $videoAvailable
        VideoStatus = $video.Status
        JpegBytes = $jpegBytes
    }
}
finally {
    if ($client) { $client.Dispose() }
    if ($listener) { $listener.Stop() }
    if ($hostProcess -and !$hostProcess.HasExited) {
        Stop-Process -Id $hostProcess.Id -Force -ErrorAction SilentlyContinue
    }
}
