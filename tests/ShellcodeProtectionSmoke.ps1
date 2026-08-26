$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$assemblyPath = Join-Path $root 'scripts\shellcode\server_shellcode_x86.asm'
$binaryPath = Join-Path $root 'scripts\shellcode\server_shellcode_x86.bin'
$headerPath = Join-Path $root 'Server\Loder\ServerShellcodeStub.h'

$assembly = [IO.File]::ReadAllText($assemblyPath)
$requiredAssembly = @(
    'push 04h                        ; PAGE_READWRITE',
    "name_VirtualProtect db 'VirtualProtect',0",
    'call dword ptr [edi+4Ch]',
    'mov eax, 20h                    ; PAGE_EXECUTE_READ',
    "name_FlushInstructionCache db 'FlushInstructionCache',0"
)
foreach ($required in $requiredAssembly) {
    if (!$assembly.Contains($required)) {
        throw "shellcode 汇编缺少 W^X 片段：$required"
    }
}
if ($assembly.Contains('PAGE_EXECUTE_READWRITE')) {
    throw 'shellcode 汇编仍包含 PAGE_EXECUTE_READWRITE'
}

$binary = [IO.File]::ReadAllBytes($binaryPath)
$header = [IO.File]::ReadAllText($headerPath)
$arrayText = $header.Split(
    @('kServerShellcodePayloadSizeMarker'),
    [StringSplitOptions]::None)[0]
$matches = [regex]::Matches($arrayText, '0x([0-9A-Fa-f]{2})(?=,)')
$headerBytes = [byte[]]::new($matches.Count)
for ($index = 0; $index -lt $matches.Count; ++$index) {
    $headerBytes[$index] = [Convert]::ToByte(
        $matches[$index].Groups[1].Value, 16)
}
if ($headerBytes.Count -ne $binary.Count) {
    throw 'ServerShellcodeStub.h 的数组长度与 BIN 不一致'
}
for ($index = 0; $index -lt $binary.Count; ++$index) {
    if ($headerBytes[$index] -ne $binary[$index]) {
        throw "ServerShellcodeStub.h 与 BIN 在偏移 $index 不一致"
    }
}

$ascii = [Text.Encoding]::ASCII.GetString($binary)
foreach ($api in @('VirtualAlloc', 'VirtualProtect',
        'FlushInstructionCache')) {
    if (!$ascii.Contains($api)) {
        throw "BIN 缺少动态 API 名称：$api"
    }
}

$marker = [byte[]](0x50, 0x52, 0x43, 0x53)
$markerCount = 0
$markerOffset = -1
for ($index = 0; $index -le $binary.Count - $marker.Count; ++$index) {
    $matched = $true
    for ($byteIndex = 0; $byteIndex -lt $marker.Count; ++$byteIndex) {
        if ($binary[$index + $byteIndex] -ne $marker[$byteIndex]) {
            $matched = $false
            break
        }
    }
    if ($matched) {
        ++$markerCount
        $markerOffset = $index
    }
}
if ($markerCount -ne 1) {
    throw "载荷大小标记数量异常：$markerCount"
}

[pscustomobject]@{
    InitialMappingIsReadWrite = $true
    FinalExecutablePagesAreReadExecute = $true
    ReadWriteExecuteConstantAbsent = $true
    VirtualProtectResolvedDynamically = $true
    InstructionCacheFlushed = $true
    StubBytes = $binary.Count
    PayloadMarkerOffset = $markerOffset
    HeaderMatchesBinary = $true
}
