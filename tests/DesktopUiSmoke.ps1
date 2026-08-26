param(
    [string]$ScreenshotPath = '',
    [int]$CaptureBackendSelection = -1,
    [switch]$SkipRecording,
    [switch]$FrameAndLayoutOnly
)

$ErrorActionPreference = 'Stop'

Add-Type @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class DesktopUiProbe {
    [StructLayout(LayoutKind.Sequential)]
    public struct RECT { public int Left, Top, Right, Bottom; }
    public delegate bool EnumWindowsProc(IntPtr window, IntPtr context);
    [DllImport("user32.dll")]
    public static extern bool EnumWindows(EnumWindowsProc callback, IntPtr context);
    [DllImport("user32.dll")]
    public static extern uint GetWindowThreadProcessId(IntPtr window, out uint processId);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    public static extern int GetWindowText(IntPtr window, StringBuilder text, int maximum);
    [DllImport("user32.dll")]
    public static extern IntPtr GetDlgItem(IntPtr window, int id);
    [DllImport("user32.dll")]
    public static extern IntPtr SendMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll")]
    public static extern bool PostMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll")]
    public static extern bool GetWindowRect(IntPtr window, out RECT rect);
    [DllImport("user32.dll")]
    public static extern bool IsWindowVisible(IntPtr window);

    public static IntPtr Find(int processId, string titlePrefix) {
        IntPtr result = IntPtr.Zero;
        EnumWindows(delegate(IntPtr window, IntPtr context) {
            uint owner;
            GetWindowThreadProcessId(window, out owner);
            if (owner != processId)
                return true;
            StringBuilder text = new StringBuilder(512);
            GetWindowText(window, text, text.Capacity);
            if (text.ToString().StartsWith(titlePrefix, StringComparison.Ordinal)) {
                result = window;
                return false;
            }
            return true;
        }, IntPtr.Zero);
        return result;
    }

    public static string Text(IntPtr window) {
        StringBuilder text = new StringBuilder(1024);
        GetWindowText(window, text, text.Capacity);
        return text.ToString();
    }
}
'@

function Wait-Window([int]$ProcessId, [string]$Prefix, [int]$Milliseconds) {
    $deadline = [Environment]::TickCount64 + $Milliseconds
    do {
        $window = [DesktopUiProbe]::Find($ProcessId, $Prefix)
        if ($window -ne [IntPtr]::Zero) { return $window }
        [Threading.Thread]::Sleep(50)
    } while ([Environment]::TickCount64 -lt $deadline)
    return [IntPtr]::Zero
}

$root = Split-Path -Parent $PSScriptRoot
$release = Join-Path $root 'Release'
$manager = $null
$server = $null
$createdSnapshot = $null
$createdRecording = $null

try {
    $manager = Start-Process -FilePath (Join-Path $release 'PCRemote.exe') `
        -WorkingDirectory $release -PassThru
    $main = Wait-Window $manager.Id '远程协助管理端' 5000
    if ($main -eq [IntPtr]::Zero) { throw '未找到管理端窗口' }

    $serverPath = Join-Path $release 'GeneratedServer\server\server.exe'
    $server = Start-Process -FilePath $serverPath `
        -WorkingDirectory (Split-Path -Parent $serverPath) `
        -WindowStyle Hidden -PassThru
    $onlineList = [DesktopUiProbe]::GetDlgItem($main, 1002)
    $deadline = [Environment]::TickCount64 + 7000
    do {
        $onlineCount = [DesktopUiProbe]::SendMessage(
            $onlineList, 0x1004, [IntPtr]::Zero, [IntPtr]::Zero).ToInt32()
        if ($onlineCount -gt 0) { break }
        [Threading.Thread]::Sleep(50)
    } while ([Environment]::TickCount64 -lt $deadline)
    if ($onlineCount -le 0) { throw '生成服务端未出现在上线列表' }

    [DesktopUiProbe]::PostMessage(
        $main, 0x0111, [IntPtr]2003, [IntPtr]::Zero) | Out-Null
    $dialog = Wait-Window $manager.Id '远程桌面 -' 5000
    if ($dialog -eq [IntPtr]::Zero) { throw '桌面管理窗口未打开' }

    $view = [DesktopUiProbe]::GetDlgItem($dialog, 1068)
    $autoRefresh = [DesktopUiProbe]::GetDlgItem($dialog, 1070)
    $remoteControl = [DesktopUiProbe]::GetDlgItem($dialog, 1071)
    $captureBackend = [DesktopUiProbe]::GetDlgItem($dialog, 1081)
    $recordButton = [DesktopUiProbe]::GetDlgItem($dialog, 1088)
    $status = [DesktopUiProbe]::GetDlgItem($dialog, 1073)
    if ($view -eq [IntPtr]::Zero -or $status -eq [IntPtr]::Zero) {
        throw '桌面视图或状态控件不存在'
    }
    if ($CaptureBackendSelection -ge 0) {
        [DesktopUiProbe]::SendMessage($captureBackend, 0x014E,
            [IntPtr]$CaptureBackendSelection, [IntPtr]::Zero) | Out-Null
        $command = [IntPtr](1081 -bor (1 -shl 16))
        [DesktopUiProbe]::PostMessage(
            $dialog, 0x0111, $command, $captureBackend) | Out-Null
    }

    $deadline = [Environment]::TickCount64 + 10000
    do {
        $statusText = [DesktopUiProbe]::Text($status)
        if ($statusText -match '^画面 \d+x\d+ · (完整 JPEG|高速差分)') { break }
        [Threading.Thread]::Sleep(50)
    } while ([Environment]::TickCount64 -lt $deadline)
    if ($statusText -notmatch '^画面 \d+x\d+ · (完整 JPEG|高速差分)') {
        throw "桌面 JPEG 未显示，当前状态：$statusText"
    }

    $autoChecked = [DesktopUiProbe]::SendMessage(
        $autoRefresh, 0x00F0, [IntPtr]::Zero, [IntPtr]::Zero).ToInt32()
    $controlChecked = [DesktopUiProbe]::SendMessage(
        $remoteControl, 0x00F0, [IntPtr]::Zero, [IntPtr]::Zero).ToInt32()
    if ($autoChecked -eq 0) { throw 'FRP/回环连接必须默认启用自动刷新' }
    if ($controlChecked -ne 0) { throw '远程控制必须默认关闭' }
    $keyboardChecked = [DesktopUiProbe]::SendMessage(
        [DesktopUiProbe]::GetDlgItem($dialog, 1076), 0x00F0,
        [IntPtr]::Zero, [IntPtr]::Zero).ToInt32()
    if ($keyboardChecked -ne 0) { throw '键盘控制必须默认关闭' }

    if (-not $FrameAndLayoutOnly) {
        $captureDirectory = Join-Path $release 'Captures'
        $beforeSnapshots = @(Get-ChildItem -LiteralPath $captureDirectory `
            -Filter '*.jpg' -File -ErrorAction SilentlyContinue).FullName
        [DesktopUiProbe]::PostMessage(
            $dialog, 0x0111, [IntPtr]1069, [IntPtr]::Zero) | Out-Null
        # A key frame may traverse the public FRP hop after the in-flight delta.
        $deadline = [Environment]::TickCount64 + 15000
        do {
            $createdSnapshot = Get-ChildItem -LiteralPath $captureDirectory `
                -Filter '*.jpg' -File -ErrorAction SilentlyContinue |
                Where-Object FullName -notin $beforeSnapshots |
                Sort-Object LastWriteTime -Descending | Select-Object -First 1
            if ($createdSnapshot) { break }
            [Threading.Thread]::Sleep(50)
        } while ([Environment]::TickCount64 -lt $deadline)
        if (!$createdSnapshot -or $createdSnapshot.Length -lt 4) {
            throw '立即截屏按钮未生成有效 JPEG'
        }
    }

	if (-not $SkipRecording -and -not $FrameAndLayoutOnly) {
        $recordDirectory = Join-Path $release 'Recordings'
        $beforeRecordings = @(Get-ChildItem -LiteralPath $recordDirectory `
            -Filter '*.mjpeg' -File -ErrorAction SilentlyContinue).FullName
		$deadline = [Environment]::TickCount64 + 5000
		do {
			$quickStatus = [DesktopUiProbe]::Text($status)
			if ($quickStatus -match '^画面 \d+x\d+ · 高速差分') { break }
			[Threading.Thread]::Sleep(50)
		} while ([Environment]::TickCount64 -lt $deadline)
		if ($quickStatus -notmatch '^画面 \d+x\d+ · 高速差分') {
			throw "高速差分帧未显示，当前状态：$quickStatus"
		}
        [DesktopUiProbe]::PostMessage(
            $dialog, 0x0111, [IntPtr]1088, [IntPtr]::Zero) | Out-Null
        [Threading.Thread]::Sleep(5000)
        [DesktopUiProbe]::PostMessage(
            $dialog, 0x0111, [IntPtr]1088, [IntPtr]::Zero) | Out-Null
        $deadline = [Environment]::TickCount64 + 10000
        do {
            $createdRecording = Get-ChildItem -LiteralPath $recordDirectory `
                -Filter '*.mjpeg' -File -ErrorAction SilentlyContinue |
                Where-Object FullName -notin $beforeRecordings |
                Sort-Object LastWriteTime -Descending | Select-Object -First 1
            if ($createdRecording -and $createdRecording.Length -gt 4) { break }
            [Threading.Thread]::Sleep(50)
        } while ([Environment]::TickCount64 -lt $deadline)
        if (!$createdRecording -or $createdRecording.Length -le 4) {
            throw '录制按钮未生成有效 MJPEG'
        }
    }
    $captureRect = [DesktopUiProbe+RECT]::new()
    $recordRect = [DesktopUiProbe+RECT]::new()
    $viewRect = [DesktopUiProbe+RECT]::new()
    $dialogRect = [DesktopUiProbe+RECT]::new()
    [DesktopUiProbe]::GetWindowRect($dialog, [ref]$dialogRect) | Out-Null
    [DesktopUiProbe]::GetWindowRect($captureBackend, [ref]$captureRect) | Out-Null
    [DesktopUiProbe]::GetWindowRect($recordButton, [ref]$recordRect) | Out-Null
    [DesktopUiProbe]::GetWindowRect($view, [ref]$viewRect) | Out-Null
    if ($captureRect.Bottom -gt $viewRect.Top -or
        $recordRect.Bottom -gt $viewRect.Top) {
        throw "桌面画布覆盖了工具栏控件：dialogTop=$($dialogRect.Top), captureBottom=$($captureRect.Bottom), recordBottom=$($recordRect.Bottom), viewTop=$($viewRect.Top)"
    }

    if ($ScreenshotPath) {
        [Threading.Thread]::Sleep(1500)
        Add-Type -AssemblyName System.Drawing
        $rect = [DesktopUiProbe+RECT]::new()
        if (![DesktopUiProbe]::GetWindowRect($dialog, [ref]$rect)) {
            throw '无法读取桌面管理窗口位置'
        }
        $bitmap = [Drawing.Bitmap]::new(
            $rect.Right - $rect.Left, $rect.Bottom - $rect.Top)
        $graphics = [Drawing.Graphics]::FromImage($bitmap)
        $graphics.CopyFromScreen($rect.Left, $rect.Top, 0, 0, $bitmap.Size)
        $graphics.Dispose()
        $bitmap.Save($ScreenshotPath, [Drawing.Imaging.ImageFormat]::Png)
        $bitmap.Dispose()
    }

    [pscustomobject]@{
        ManagerOnlineCount = $onlineCount
        DesktopDialogOpened = $true
        DesktopFrameDisplayed = $true
		DeltaFrameDisplayed = $true
        Status = $statusText
        LoopbackAutoRefreshEnabled = $true
        RemoteControlOptIn = $true
        SnapshotSaved = -not $FrameAndLayoutOnly
        RecordingSaved = -not $SkipRecording -and -not $FrameAndLayoutOnly
        CaptureBackendVisible = [DesktopUiProbe]::IsWindowVisible($captureBackend)
        RecordButtonVisible = [DesktopUiProbe]::IsWindowVisible($recordButton)
        CaptureBackendRect = "$($captureRect.Left),$($captureRect.Top),$($captureRect.Right),$($captureRect.Bottom)"
        RecordButtonRect = "$($recordRect.Left),$($recordRect.Top),$($recordRect.Right),$($recordRect.Bottom)"
        ViewRect = "$($viewRect.Left),$($viewRect.Top),$($viewRect.Right),$($viewRect.Bottom)"
        DialogRect = "$($dialogRect.Left),$($dialogRect.Top),$($dialogRect.Right),$($dialogRect.Bottom)"
    }

    [DesktopUiProbe]::PostMessage(
        $dialog, 0x0111, [IntPtr]2, [IntPtr]::Zero) | Out-Null
}
finally {
    if ($server -and !$server.HasExited) {
        Stop-Process -Id $server.Id -Force -ErrorAction SilentlyContinue
    }
    if ($manager -and !$manager.HasExited) {
        Stop-Process -Id $manager.Id -Force -ErrorAction SilentlyContinue
    }
    if ($createdSnapshot) {
        Remove-Item -LiteralPath $createdSnapshot.FullName -Force `
            -ErrorAction SilentlyContinue
    }
    if ($createdRecording) {
        Remove-Item -LiteralPath $createdRecording.FullName -Force `
            -ErrorAction SilentlyContinue
    }
}
