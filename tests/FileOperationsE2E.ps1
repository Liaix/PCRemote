$ErrorActionPreference = 'Stop'

$Magic = [uint32]0x47414944
$Version = [uint16]1
$RequestType = [uint16]1
$ResponseType = [uint16]2
$ListDrives = [uint32]18
$ListDirectory = [uint32]19
$CreateDirectory = [uint32]20
$DeletePath = [uint32]21
$RenamePath = [uint32]22
$ReadFile = [uint32]23
$WriteFile = [uint32]24
$ChunkLength = 256 * 1024
$FlagFirst = [uint32]1
$FlagLast = [uint32]2
$Port = 20003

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
    if ($null -eq $Payload) { $Payload = [byte[]]::new(0) }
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
    $status = [BitConverter]::ToUInt32($header, 20)
    $responsePayload = Read-Exact $Stream $payloadLength
    return [pscustomobject]@{
        Status = $status
        Payload = $responsePayload
        Text = if ($payloadLength) {
            [Text.Encoding]::UTF8.GetString($responsePayload)
        } else { '' }
    }
}

function Assert-Success($Response, [string]$Operation) {
    if ($Response.Status -ne 0) {
        throw "$Operation 失败：status=$($Response.Status), $($Response.Text)"
    }
}

function New-PathPayload([string]$Path) {
    $pathBytes = [Text.Encoding]::UTF8.GetBytes($Path)
    $memory = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($memory)
    $writer.Write([uint32]$pathBytes.Length)
    $writer.Write($pathBytes)
    $writer.Flush()
    return $memory.ToArray()
}

function New-RenamePayload([string]$Source, [string]$Destination) {
    $sourceBytes = [Text.Encoding]::UTF8.GetBytes($Source)
    $destinationBytes = [Text.Encoding]::UTF8.GetBytes($Destination)
    $memory = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($memory)
    $writer.Write([uint32]$sourceBytes.Length)
    $writer.Write([uint32]$destinationBytes.Length)
    $writer.Write($sourceBytes)
    $writer.Write($destinationBytes)
    $writer.Flush()
    return $memory.ToArray()
}

function New-WritePayload(
    [string]$Path,
    [uint64]$TotalSize,
    [uint64]$Offset,
    [uint32]$Flags,
    [byte[]]$Data
) {
    $pathBytes = [Text.Encoding]::UTF8.GetBytes($Path)
    $memory = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($memory)
    $writer.Write($TotalSize)
    $writer.Write($Offset)
    $writer.Write([uint32]$Data.Length)
    $writer.Write($Flags)
    $writer.Write([uint32]$pathBytes.Length)
    $writer.Write($pathBytes)
    $writer.Write($Data)
    $writer.Flush()
    return $memory.ToArray()
}

function New-ReadPayload(
    [string]$Path,
    [uint64]$Offset,
    [uint32]$MaximumLength
) {
    $pathBytes = [Text.Encoding]::UTF8.GetBytes($Path)
    $memory = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($memory)
    $writer.Write($Offset)
    $writer.Write($MaximumLength)
    $writer.Write([uint32]$pathBytes.Length)
    $writer.Write($pathBytes)
    $writer.Flush()
    return $memory.ToArray()
}

function Read-DirectoryList([byte[]]$Payload) {
    if ($Payload.Length -lt 4) { throw '目录列表响应过短' }
    $count = [BitConverter]::ToUInt32($Payload, 0)
    $offset = 4
    $entries = @()
    for ($index = 0; $index -lt $count; $index++) {
        if ($Payload.Length - $offset -lt 24) { throw '目录条目头不完整' }
        $attributes = [BitConverter]::ToUInt32($Payload, $offset)
        $size = [BitConverter]::ToUInt64($Payload, $offset + 4)
        $lastWriteTime = [BitConverter]::ToUInt64($Payload, $offset + 12)
        $nameLength = [BitConverter]::ToUInt32($Payload, $offset + 20)
        $offset += 24
        if ($nameLength -gt $Payload.Length - $offset) { throw '目录条目名称越界' }
        $name = [Text.Encoding]::UTF8.GetString($Payload, $offset, $nameLength)
        $offset += $nameLength
        $entries += [pscustomobject]@{
            Name = $name
            Attributes = $attributes
            Size = $size
            LastWriteTime = $lastWriteTime
        }
    }
    if ($offset -ne $Payload.Length) { throw '目录列表存在尾随数据' }
    return $entries
}

$root = Split-Path -Parent $PSScriptRoot
$hostExe = Join-Path $root 'Release\MainDllHost.exe'
$testDirectory = Join-Path $env:TEMP "PCRemoteFileE2E_$PID"
$sourcePath = Join-Path $testDirectory 'source.bin'
$renamedPath = Join-Path $testDirectory 'renamed.bin'
$listener = $null
$client = $null
$hostProcess = $null

try {
    if (Test-Path -LiteralPath $testDirectory) {
        throw "测试目录已存在，拒绝覆盖：$testDirectory"
    }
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
    [uint32]$requestId = 1

    $response = Invoke-Diagnostic $stream $requestId $ListDrives ([byte[]]::new(0))
    Assert-Success $response '枚举磁盘'
    $driveCount = [BitConverter]::ToUInt32($response.Payload, 0)
    if ($driveCount -le 0) { throw '磁盘列表为空' }
    $requestId++

    $response = Invoke-Diagnostic $stream $requestId $CreateDirectory `
        (New-PathPayload $testDirectory)
    Assert-Success $response '创建测试目录'
    $requestId++

    $sourceData = [byte[]]::new(700000)
    [Random]::new(20260815).NextBytes($sourceData)
    [uint64]$offset = 0
    $writeChunks = 0
    while ($offset -lt $sourceData.Length) {
        $length = [Math]::Min($ChunkLength, $sourceData.Length - $offset)
        $chunk = [byte[]]::new($length)
        [Array]::Copy($sourceData, [long]$offset, $chunk, 0, $length)
        [uint32]$flags = 0
        if ($offset -eq 0) { $flags = $flags -bor $FlagFirst }
        if ($offset + $length -eq $sourceData.Length) { $flags = $flags -bor $FlagLast }
        $response = Invoke-Diagnostic $stream $requestId $WriteFile `
            (New-WritePayload $sourcePath $sourceData.Length $offset $flags $chunk)
        Assert-Success $response "写入块 $writeChunks"
        if ($response.Payload.Length -ne 16) { throw '写入确认格式无效' }
        $nextOffset = [BitConverter]::ToUInt64($response.Payload, 0)
        if ($nextOffset -ne $offset + $length) { throw '写入确认偏移不一致' }
        $offset = $nextOffset
        $requestId++
        $writeChunks++
    }

    $response = Invoke-Diagnostic $stream $requestId $ListDirectory `
        (New-PathPayload $testDirectory)
    Assert-Success $response '枚举测试目录'
    $entries = Read-DirectoryList $response.Payload
    $sourceEntry = $entries | Where-Object Name -eq 'source.bin'
    if (!$sourceEntry -or $sourceEntry.Size -ne $sourceData.Length) {
        throw '上传文件未出现在目录列表或大小不正确'
    }
    $requestId++

    $response = Invoke-Diagnostic $stream $requestId $RenamePath `
        (New-RenamePayload $sourcePath $renamedPath)
    Assert-Success $response '重命名文件'
    $requestId++

    $download = [IO.MemoryStream]::new()
    [uint64]$offset = 0
    $readChunks = 0
    do {
        $response = Invoke-Diagnostic $stream $requestId $ReadFile `
            (New-ReadPayload $renamedPath $offset $ChunkLength)
        Assert-Success $response "读取块 $readChunks"
        if ($response.Payload.Length -lt 24) { throw '读取响应格式无效' }
        $totalSize = [BitConverter]::ToUInt64($response.Payload, 0)
        $responseOffset = [BitConverter]::ToUInt64($response.Payload, 8)
        $dataLength = [BitConverter]::ToUInt32($response.Payload, 16)
        $flags = [BitConverter]::ToUInt32($response.Payload, 20)
        if ($responseOffset -ne $offset -or
            $dataLength -ne $response.Payload.Length - 24) {
            throw '读取响应偏移或长度不一致'
        }
        $download.Write($response.Payload, 24, $dataLength)
        $offset += $dataLength
        $requestId++
        $readChunks++
    } while (($flags -band $FlagLast) -eq 0)
    $downloadData = $download.ToArray()
    $sha = [Security.Cryptography.SHA256]::Create()
    try {
        $sourceHash = [Convert]::ToHexString($sha.ComputeHash($sourceData))
        $downloadHash = [Convert]::ToHexString($sha.ComputeHash($downloadData))
    } finally { $sha.Dispose() }
    if ($totalSize -ne $sourceData.Length -or $sourceHash -ne $downloadHash) {
        throw '下载文件大小或 SHA-256 不一致'
    }

    $response = Invoke-Diagnostic $stream $requestId $DeletePath `
        (New-PathPayload $renamedPath)
    Assert-Success $response '删除文件'
    $requestId++
    $response = Invoke-Diagnostic $stream $requestId $DeletePath `
        (New-PathPayload $testDirectory)
    Assert-Success $response '删除测试目录'

    [pscustomobject]@{
        DriveCount = $driveCount
        UploadedBytes = $sourceData.Length
        UploadChunks = $writeChunks
        DownloadChunks = $readChunks
        Sha256Match = $sourceHash -eq $downloadHash
        RenameVerified = $true
        CleanupVerified = !(Test-Path -LiteralPath $testDirectory)
    }
}
finally {
    if (Test-Path -LiteralPath $testDirectory) {
        $resolved = (Resolve-Path -LiteralPath $testDirectory).Path
        $tempRoot = (Resolve-Path -LiteralPath $env:TEMP).Path
        if ($resolved.StartsWith($tempRoot, [StringComparison]::OrdinalIgnoreCase) -and
            (Split-Path -Leaf $resolved) -like 'PCRemoteFileE2E_*') {
            Remove-Item -LiteralPath $resolved -Recurse -Force
        }
    }
    if ($client) { $client.Dispose() }
    if ($listener) { $listener.Stop() }
    if ($hostProcess -and !$hostProcess.HasExited) {
        Stop-Process -Id $hostProcess.Id -Force -ErrorAction SilentlyContinue
    }
}
