$ErrorActionPreference = 'Stop'

$Magic = [uint32]0x47414944
$Version = [uint16]1
$RequestType = [uint16]1
$ResponseType = [uint16]2
$CommandList = [uint32]13
$CommandCreateKey = [uint32]14
$CommandDeleteKey = [uint32]15
$CommandSetValue = [uint32]16
$CommandDeleteValue = [uint32]17
$RootCurrentUser = [uint32]2
$Port = 20002

function Read-Exact([IO.Stream]$Stream, [int]$Length) {
    $buffer = [byte[]]::new($Length)
    $offset = 0
    while ($offset -lt $Length) {
        $read = $Stream.Read($buffer, $offset, $Length - $offset)
        if ($read -le 0) {
            throw '连接在响应完整返回前关闭'
        }
        $offset += $read
    }
    return $buffer
}

function New-KeyPayload([string]$Path) {
    $pathBytes = [Text.Encoding]::UTF8.GetBytes($Path)
    $memory = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($memory)
    $writer.Write($RootCurrentUser)
    $writer.Write([uint32]$pathBytes.Length)
    $writer.Write($pathBytes)
    $writer.Flush()
    return $memory.ToArray()
}

function New-ValuePayload(
    [string]$Path,
    [string]$Name,
    [uint32]$Type,
    [byte[]]$Data
) {
    $pathBytes = [Text.Encoding]::UTF8.GetBytes($Path)
    $nameBytes = [Text.Encoding]::UTF8.GetBytes($Name)
    if ($null -eq $Data) {
        $Data = [byte[]]::new(0)
    }
    $memory = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($memory)
    $writer.Write($RootCurrentUser)
    $writer.Write($Type)
    $writer.Write([uint32]$pathBytes.Length)
    $writer.Write([uint32]$nameBytes.Length)
    $writer.Write([uint32]$Data.Length)
    $writer.Write($pathBytes)
    $writer.Write($nameBytes)
    $writer.Write($Data)
    $writer.Flush()
    return $memory.ToArray()
}

function Invoke-Diagnostic(
    [IO.Stream]$Stream,
    [uint32]$RequestId,
    [uint32]$Command,
    [byte[]]$Payload
) {
    if ($null -eq $Payload) {
        $Payload = [byte[]]::new(0)
    }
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
    $responseMagic = [BitConverter]::ToUInt32($header, 0)
    $responseVersion = [BitConverter]::ToUInt16($header, 4)
    $responseType = [BitConverter]::ToUInt16($header, 6)
    $responseId = [BitConverter]::ToUInt32($header, 8)
    $responseCommand = [BitConverter]::ToUInt32($header, 12)
    $payloadLength = [BitConverter]::ToUInt32($header, 16)
    $status = [BitConverter]::ToUInt32($header, 20)
    if ($responseMagic -ne $Magic -or $responseVersion -ne $Version -or
        $responseType -ne $ResponseType -or $responseId -ne $RequestId -or
        $responseCommand -ne $Command) {
        throw '响应头与请求不匹配'
    }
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

function Read-RegistryList([byte[]]$Payload) {
    if ($Payload.Length -lt 8) {
        throw '注册表列表响应过短'
    }
    $offset = 0
    $subKeyCount = [BitConverter]::ToUInt32($Payload, $offset)
    $offset += 4
    $valueCount = [BitConverter]::ToUInt32($Payload, $offset)
    $offset += 4
    $subKeys = @()
    for ($index = 0; $index -lt $subKeyCount; $index++) {
        $nameLength = [BitConverter]::ToUInt32($Payload, $offset)
        $offset += 4
        $subKeys += [Text.Encoding]::UTF8.GetString(
            $Payload, $offset, $nameLength)
        $offset += $nameLength
    }
    $values = @{}
    for ($index = 0; $index -lt $valueCount; $index++) {
        $type = [BitConverter]::ToUInt32($Payload, $offset)
        $nameLength = [BitConverter]::ToUInt32($Payload, $offset + 4)
        $dataLength = [BitConverter]::ToUInt32($Payload, $offset + 8)
        $offset += 12
        $name = [Text.Encoding]::UTF8.GetString(
            $Payload, $offset, $nameLength)
        $offset += $nameLength
        $data = [byte[]]::new($dataLength)
        [Array]::Copy($Payload, $offset, $data, 0, $dataLength)
        $offset += $dataLength
        $values[$name] = [pscustomobject]@{ Type = $type; Data = $data }
    }
    if ($offset -ne $Payload.Length) {
        throw '注册表列表响应存在尾随数据'
    }
    return [pscustomobject]@{
        SubKeys = $subKeys
        Values = $values
    }
}

$root = Split-Path -Parent $PSScriptRoot
$hostExe = Join-Path $root 'Release\MainDllHost.exe'
$testName = "PCRemoteRegistryE2E_$PID"
$testPath = "Software\$testName"
$registryPath = "HKCU:\$testPath"
$listener = $null
$client = $null
$hostProcess = $null

try {
    $listener = [Net.Sockets.TcpListener]::new(
        [Net.IPAddress]::Loopback, $Port)
    $listener.Start()
    $hostProcess = Start-Process -FilePath $hostExe `
        -ArgumentList '127.0.0.1', $Port, 15000 `
        -WorkingDirectory (Split-Path -Parent $hostExe) `
        -WindowStyle Hidden -PassThru
    $accept = $listener.AcceptTcpClientAsync()
    if (!$accept.Wait(7000)) {
        throw 'MainDllHost 未连接测试监听端口'
    }
    $client = $accept.Result
    $stream = $client.GetStream()
    $stream.ReadTimeout = 7000
    $stream.WriteTimeout = 7000
    [uint32]$requestId = 1

    $response = Invoke-Diagnostic $stream $requestId $CommandCreateKey `
        (New-KeyPayload $testPath)
    Assert-Success $response '创建测试键'
    $requestId++

    $stringData = [Text.Encoding]::Unicode.GetBytes("迁移测试`0")
    $dwordData = [BitConverter]::GetBytes([uint32]0x12345678)
    $qwordData = [BitConverter]::GetBytes([uint64]0x1122334455667788)
    $binaryData = [byte[]](0x01, 0xA5, 0xFF, 0x20)
    $multiData = [Text.Encoding]::Unicode.GetBytes("第一行`0第二行`0`0")
    $testValues = @(
        @{ Name = 'StringValue'; Type = [uint32]1; Data = $stringData },
        @{ Name = 'ExpandValue'; Type = [uint32]2; Data = $stringData },
        @{ Name = 'BinaryValue'; Type = [uint32]3; Data = $binaryData },
        @{ Name = 'DwordValue'; Type = [uint32]4; Data = $dwordData },
        @{ Name = 'MultiValue'; Type = [uint32]7; Data = $multiData },
        @{ Name = 'QwordValue'; Type = [uint32]11; Data = $qwordData }
    )
    foreach ($value in $testValues) {
        $response = Invoke-Diagnostic $stream $requestId $CommandSetValue `
            (New-ValuePayload $testPath $value.Name $value.Type $value.Data)
        Assert-Success $response "设置 $($value.Name)"
        $requestId++
    }

    $response = Invoke-Diagnostic $stream $requestId $CommandList `
        (New-KeyPayload $testPath)
    Assert-Success $response '枚举测试键'
    $list = Read-RegistryList $response.Payload
    $requestId++
    foreach ($value in $testValues) {
        if (!$list.Values.ContainsKey($value.Name) -or
            $list.Values[$value.Name].Type -ne $value.Type -or
            ![Linq.Enumerable]::SequenceEqual(
                [byte[]]$list.Values[$value.Name].Data,
                [byte[]]$value.Data)) {
            throw "枚举结果与写入值不一致：$($value.Name)"
        }
    }

    foreach ($value in $testValues) {
        $response = Invoke-Diagnostic $stream $requestId $CommandDeleteValue `
            (New-ValuePayload $testPath $value.Name 0 ([byte[]]::new(0)))
        Assert-Success $response "删除 $($value.Name)"
        $requestId++
    }
    $response = Invoke-Diagnostic $stream $requestId $CommandDeleteKey `
        (New-KeyPayload $testPath)
    Assert-Success $response '删除测试键'
    $requestId++

    $response = Invoke-Diagnostic $stream $requestId $CommandList `
        (New-KeyPayload $testPath)
    if ($response.Status -ne 2) {
        throw "删除后错误码不正确：$($response.Status)"
    }

    [pscustomobject]@{
        KeyCreated = $true
        ValueTypesVerified = $testValues.Count
        ValuesDeleted = $true
        KeyDeleted = !(Test-Path -LiteralPath $registryPath)
        MissingKeyStatus = $response.Status
    }
}
finally {
    if (Test-Path -LiteralPath $registryPath) {
        Remove-Item -LiteralPath $registryPath -Recurse -Force
    }
    if ($client) {
        $client.Dispose()
    }
    if ($listener) {
        $listener.Stop()
    }
    if ($hostProcess -and !$hostProcess.HasExited) {
        Stop-Process -Id $hostProcess.Id -Force -ErrorAction SilentlyContinue
    }
}
