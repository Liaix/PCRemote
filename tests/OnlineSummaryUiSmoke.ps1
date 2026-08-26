$ErrorActionPreference = 'Stop'

Add-Type @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class OnlineSummaryProbe {
    public delegate bool EnumWindowsProc(IntPtr window, IntPtr context);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumWindowsProc callback, IntPtr context);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr window, out uint processId);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowText(IntPtr window, StringBuilder text, int maximum);
    [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr window, int id);
    [DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);
    [DllImport("kernel32.dll")] public static extern IntPtr OpenProcess(uint access, bool inherit, int processId);
    [DllImport("kernel32.dll")] public static extern IntPtr VirtualAllocEx(IntPtr process, IntPtr address, UIntPtr size, uint allocationType, uint protect);
    [DllImport("kernel32.dll")] public static extern bool VirtualFreeEx(IntPtr process, IntPtr address, UIntPtr size, uint freeType);
    [DllImport("kernel32.dll")] public static extern bool WriteProcessMemory(IntPtr process, IntPtr address, byte[] data, int size, out IntPtr written);
    [DllImport("kernel32.dll")] public static extern bool ReadProcessMemory(IntPtr process, IntPtr address, byte[] data, int size, out IntPtr read);
    [DllImport("kernel32.dll")] public static extern bool CloseHandle(IntPtr handle);

    public static IntPtr Find(int processId, string prefix) {
        IntPtr result = IntPtr.Zero;
        EnumWindows(delegate(IntPtr window, IntPtr context) {
            uint owner;
            GetWindowThreadProcessId(window, out owner);
            if (owner != processId) return true;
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

    static void PutInt32(byte[] buffer, int offset, int value) {
        Array.Copy(BitConverter.GetBytes(value), 0, buffer, offset, 4);
    }

    public static string ListText32(IntPtr list, int processId, int row, int column) {
        const uint PROCESS_ACCESS = 0x0008 | 0x0010 | 0x0020 | 0x0400;
        IntPtr process = OpenProcess(PROCESS_ACCESS, false, processId);
        if (process == IntPtr.Zero) throw new InvalidOperationException("OpenProcess failed");
        IntPtr remoteText = IntPtr.Zero;
        IntPtr remoteItem = IntPtr.Zero;
        try {
            remoteText = VirtualAllocEx(process, IntPtr.Zero, (UIntPtr)2048, 0x3000, 0x04);
            remoteItem = VirtualAllocEx(process, IntPtr.Zero, (UIntPtr)60, 0x3000, 0x04);
            if (remoteText == IntPtr.Zero || remoteItem == IntPtr.Zero)
                throw new InvalidOperationException("VirtualAllocEx failed");
            byte[] item = new byte[60];
            PutInt32(item, 0, 0x0001); // LVIF_TEXT
            PutInt32(item, 4, row);
            PutInt32(item, 8, column);
            PutInt32(item, 20, remoteText.ToInt32());
            PutInt32(item, 24, 1024);
            IntPtr transferred;
            if (!WriteProcessMemory(process, remoteItem, item, item.Length, out transferred))
                throw new InvalidOperationException("WriteProcessMemory failed");
            SendMessage(list, 0x1073, (IntPtr)row, remoteItem); // LVM_GETITEMTEXTW
            byte[] text = new byte[2048];
            if (!ReadProcessMemory(process, remoteText, text, text.Length, out transferred))
                throw new InvalidOperationException("ReadProcessMemory failed");
            string value = Encoding.Unicode.GetString(text);
            int terminator = value.IndexOf('\0');
            return terminator >= 0 ? value.Substring(0, terminator) : value;
        }
        finally {
            if (remoteItem != IntPtr.Zero) VirtualFreeEx(process, remoteItem, UIntPtr.Zero, 0x8000);
            if (remoteText != IntPtr.Zero) VirtualFreeEx(process, remoteText, UIntPtr.Zero, 0x8000);
            CloseHandle(process);
        }
    }
}
'@

function Wait-Window([int]$ProcessId, [string]$Prefix, [int]$Milliseconds) {
    $deadline = [Environment]::TickCount64 + $Milliseconds
    do {
        $window = [OnlineSummaryProbe]::Find($ProcessId, $Prefix)
        if ($window -ne [IntPtr]::Zero) { return $window }
        [Threading.Thread]::Sleep(50)
    } while ([Environment]::TickCount64 -lt $deadline)
    return [IntPtr]::Zero
}

$root = Split-Path -Parent $PSScriptRoot
$release = Join-Path $root 'Release'
$manager = $null
$server = $null
try {
    $manager = Start-Process -FilePath (Join-Path $release 'PCRemote.exe') `
        -WorkingDirectory $release -PassThru
    $main = Wait-Window $manager.Id '远程协助管理端' 5000
    if ($main -eq [IntPtr]::Zero) { throw '未找到管理端窗口' }
    $serverPath = Join-Path $release 'GeneratedServer\server\server.exe'
    $server = Start-Process -FilePath $serverPath `
        -WorkingDirectory (Split-Path -Parent $serverPath) `
        -WindowStyle Hidden -PassThru
    $list = [OnlineSummaryProbe]::GetDlgItem($main, 1002)
    $deadline = [Environment]::TickCount64 + 8000
    do {
        $count = [OnlineSummaryProbe]::SendMessage(
            $list, 0x1004, [IntPtr]::Zero, [IntPtr]::Zero).ToInt32()
        if ($count -gt 0) {
            $values = for ($column = 1; $column -le 11; $column++) {
                [OnlineSummaryProbe]::ListText32(
                    $list, $manager.Id, 0, $column)
            }
            $ready = @($values | Where-Object {
                [string]::IsNullOrWhiteSpace($_) -or $_ -match '^正在'
            }).Count -eq 0
            if ($ready) { break }
        }
        [Threading.Thread]::Sleep(100)
    } while ([Environment]::TickCount64 -lt $deadline)
    if ($count -le 0) { throw '生成服务端未出现在上线列表' }
    if (!$ready) {
        throw "上线摘要列未填满：$($values -join ' | ')"
    }
    $extendedStyle = [OnlineSummaryProbe]::SendMessage(
        $list, 0x1037, [IntPtr]::Zero, [IntPtr]::Zero).ToInt64()
    if (($extendedStyle -band 0x00000004) -eq 0) {
        throw '选择列未启用 checkbox'
    }
    [pscustomobject]@{
        SelectionCheckbox = $true
        IpAddress = $values[0]
        Region = $values[1]
        SoftwareVersion = $values[2]
        ComputerName = $values[3]
        OperatingSystem = $values[4]
        Cpu = $values[5]
        Memory = $values[6]
        Disk = $values[7]
        Camera = $values[8]
        Network = $values[9]
        Remark = $values[10]
        AllColumnsPopulated = $true
    }
}
finally {
    if ($server -and !$server.HasExited) {
        Stop-Process -Id $server.Id -Force -ErrorAction SilentlyContinue
    }
    if ($manager -and !$manager.HasExited) {
        Stop-Process -Id $manager.Id -Force -ErrorAction SilentlyContinue
    }
}
