param(
    [Parameter(Mandatory = $true)]
    [string]$ServerHost,

    [Parameter(Mandatory = $true)]
    [ValidateRange(1, 65535)]
    [int]$Port,

    [string]$OutputDirectory,
    [string]$TemplateDirectory
)

$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $OutputDirectory = Join-Path $root 'Release\GeneratedServer'
}
if ([string]::IsNullOrWhiteSpace($TemplateDirectory)) {
    $TemplateDirectory = Join-Path $root 'Release'
}

$templateDll = Join-Path $TemplateDirectory 'PCRemoteServer.dll'
$stubPath = Join-Path $root 'scripts\shellcode\server_shellcode_x86.bin'
$serverDll = Join-Path $OutputDirectory 'server.dll'
$serverBin = Join-Path $OutputDirectory 'server.bin'

if (!(Test-Path -LiteralPath $templateDll -PathType Leaf)) {
    throw "缺少 DLL 模板：$templateDll"
}
if (!(Test-Path -LiteralPath $stubPath -PathType Leaf)) {
    throw "缺少 BIN stub：$stubPath"
}

$hostBytes = [Text.Encoding]::UTF8.GetBytes($ServerHost.Trim())
if ($hostBytes.Count -eq 0 -or $hostBytes.Count -ge 256) {
    throw 'ServerHost 的 UTF-8 长度必须介于 1 到 255 bytes'
}

# EmbeddedServerConfig: magic/version/port/host[256]/FNV-1a checksum.
$config = [byte[]]::new(268)
[Array]::Copy([BitConverter]::GetBytes([uint32]0x47464350), 0,
    $config, 0, 4)
[Array]::Copy([BitConverter]::GetBytes([uint16]1), 0, $config, 4, 2)
[Array]::Copy([BitConverter]::GetBytes([uint16]$Port), 0, $config, 6, 2)
[Array]::Copy($hostBytes, 0, $config, 8, $hostBytes.Count)

$checksum = [uint32]2166136261
for ($index = 0; $index -lt 264; ++$index) {
    $checksum = $checksum -bxor $config[$index]
    $checksum = [uint32](([uint64]$checksum * 16777619) -band
        [uint64]4294967295)
}
[Array]::Copy([BitConverter]::GetBytes($checksum), 0, $config, 264, 4)

$templateBytes = [IO.File]::ReadAllBytes($templateDll)
if ($templateBytes.Count -lt 2 -or $templateBytes[0] -ne 0x4D -or
    $templateBytes[1] -ne 0x5A) {
    throw "DLL 模板不是有效 PE：$templateDll"
}
$dllBytes = [byte[]]::new($templateBytes.Count + $config.Count)
[Array]::Copy($templateBytes, 0, $dllBytes, 0, $templateBytes.Count)
[Array]::Copy($config, 0, $dllBytes, $templateBytes.Count, $config.Count)

$stub = [IO.File]::ReadAllBytes($stubPath)
$marker = [byte[]](0x50, 0x52, 0x43, 0x53) # 0x53435250 / "PRCS"
$markerOffset = -1
for ($index = 0; $index -le $stub.Count - $marker.Count; ++$index) {
    if ($stub[$index] -eq $marker[0] -and
        $stub[$index + 1] -eq $marker[1] -and
        $stub[$index + 2] -eq $marker[2] -and
        $stub[$index + 3] -eq $marker[3]) {
        if ($markerOffset -ne -1) {
            throw 'BIN stub 中存在多个载荷大小标记'
        }
        $markerOffset = $index
    }
}
if ($markerOffset -eq -1) {
    throw 'BIN stub 缺少载荷大小标记'
}
if ($dllBytes.Count -gt [uint32]::MaxValue) {
    throw 'DLL 载荷过大'
}
[Array]::Copy([BitConverter]::GetBytes([uint32]$dllBytes.Count), 0,
    $stub, $markerOffset, 4)

$binBytes = [byte[]]::new($stub.Count + $dllBytes.Count)
[Array]::Copy($stub, 0, $binBytes, 0, $stub.Count)
[Array]::Copy($dllBytes, 0, $binBytes, $stub.Count, $dllBytes.Count)

[IO.Directory]::CreateDirectory($OutputDirectory) | Out-Null
[IO.File]::WriteAllBytes($serverDll, $dllBytes)
[IO.File]::WriteAllBytes($serverBin, $binBytes)

# Read back both artifacts; this also catches partial or redirected writes.
$writtenDll = [IO.File]::ReadAllBytes($serverDll)
$writtenBin = [IO.File]::ReadAllBytes($serverBin)
if ($writtenDll.Count -ne $dllBytes.Count -or
    $writtenBin.Count -ne $binBytes.Count) {
    throw '同步后的 DLL/BIN 长度校验失败'
}
for ($index = 0; $index -lt $config.Count; ++$index) {
    if ($writtenDll[$writtenDll.Count - $config.Count + $index] -ne
        $config[$index]) {
        throw "DLL 内嵌配置校验失败，偏移：$index"
    }
}
for ($index = 0; $index -lt $writtenDll.Count; ++$index) {
    if ($writtenBin[$stub.Count + $index] -ne $writtenDll[$index]) {
        throw "BIN 内嵌 DLL 校验失败，偏移：$index"
    }
}

[pscustomobject]@{
    ServerHost = $ServerHost.Trim()
    Port = $Port
    DllPath = (Resolve-Path -LiteralPath $serverDll).Path
    DllBytes = $writtenDll.Count
    DllSha256 = (Get-FileHash -LiteralPath $serverDll -Algorithm SHA256).Hash
    BinPath = (Resolve-Path -LiteralPath $serverBin).Path
    BinBytes = $writtenBin.Count
    BinSha256 = (Get-FileHash -LiteralPath $serverBin -Algorithm SHA256).Hash
    StubBytes = $stub.Count
    EmbeddedDllMatches = $true
    EmbeddedConfigMatches = $true
}
