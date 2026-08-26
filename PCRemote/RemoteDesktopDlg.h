#pragma once

#include <vector>
#include <memory>

class CHPSocketServer;
class CRemoteDesktopDlg;

class CRemoteDesktopView : public ::CStatic
{
public:
	CRemoteDesktopView();
	~CRemoteDesktopView();
	void SetOwner(CRemoteDesktopDlg* owner);
	void SetFrame(HBITMAP bitmap, LONG screenLeft, LONG screenTop,
		DWORD screenWidth, DWORD screenHeight);
	bool ApplyFramePatch(HBITMAP bitmap, LONG left, LONG top, DWORD width,
		DWORD height);
	void SetOverlayText(const CString& text);
	void ClearFrame();
	bool MapToRemote(CPoint point, LONG& x, LONG& y) const;

protected:
	afx_msg void OnPaint();
	afx_msg LRESULT OnEraseBackground(WPARAM wParam, LPARAM lParam);
	afx_msg void OnMouseMove(UINT flags, CPoint point);
	afx_msg void OnLButtonDown(UINT flags, CPoint point);
	afx_msg void OnLButtonUp(UINT flags, CPoint point);
	afx_msg void OnRButtonDown(UINT flags, CPoint point);
	afx_msg void OnRButtonUp(UINT flags, CPoint point);
	afx_msg BOOL OnMouseWheel(UINT flags, short delta, CPoint point);
	afx_msg void OnKeyDown(UINT character, UINT repeatCount, UINT flags);
	afx_msg void OnKeyUp(UINT character, UINT repeatCount, UINT flags);
	afx_msg UINT OnGetDlgCode();

	DECLARE_MESSAGE_MAP()

private:
	CRect ImageRect() const;
	bool EnsureBackBuffer(::CDC& target, int width, int height);
	void ReleaseBackBuffer();
	void DrawView(::CDC& dc, CRect client);
	void SendMouse(UINT inputType, CPoint point, LONG data = 0);

	CRemoteDesktopDlg* m_Owner;
	HBITMAP m_Bitmap;
	LONG m_ScreenLeft;
	LONG m_ScreenTop;
	DWORD m_ScreenWidth;
	DWORD m_ScreenHeight;
	CString m_OverlayText;
	HDC m_BackBufferDC;
	HBITMAP m_BackBufferBitmap;
	HGDIOBJ m_BackBufferPrevious;
	CSize m_BackBufferSize;
};

struct RemoteDesktopDisplayInfo
{
	DWORD displayId;
	LONG screenLeft;
	LONG screenTop;
	DWORD screenWidth;
	DWORD screenHeight;
	DWORD flags;
	CString name;
};

class CRemoteDesktopDlg : public CDialogEx
{
public:
	CRemoteDesktopDlg(const CString& hostName, const CString& address,
		ULONG_PTR connectionId, CHPSocketServer* server, CWnd* parent = NULL,
		bool backgroundMode = false);
	void SendInputFromView(UINT inputType, LONG x, LONG y, LONG data);
	bool IsMouseControlEnabled() const;
	bool IsKeyboardControlEnabled() const;

protected:
	enum { IDD = IDD_DIALOG_DESKTOP };

	void DoDataExchange(CDataExchange* dataExchange) override;
	BOOL OnInitDialog() override;
	afx_msg void OnDestroy();
	afx_msg void OnShowWindow(BOOL show, UINT status);
	afx_msg void OnSize(UINT type, int width, int height);
	afx_msg void OnTimer(UINT_PTR timerId);
	afx_msg void OnRefresh();
	afx_msg void OnRecord();
	afx_msg void OnFullscreen();
	afx_msg void OnOptionsChanged();
	afx_msg void OnBackgroundStart();
	afx_msg void OnBackgroundStop();
	afx_msg void OnBackgroundLaunch();
	afx_msg LRESULT OnSocketData(WPARAM wParam, LPARAM lParam);

	DECLARE_MESSAGE_MAP()

private:
	UINT SendRequest(UINT command, const void* payload, UINT payloadLength);
	void RequestDisplayList();
	void RequestNewFrame();
	void RequestFrameChunk(ULONGLONG frameId, ULONGLONG offset);
	void ProcessReceiveBuffer();
	bool ProcessFrameChunk(const BYTE* payload, size_t length);
	bool ProcessDisplayList(const BYTE* payload, size_t length);
	bool DecodeAndDisplayFrame();
	bool DecodeDeltaFrame();
	DWORD SelectedQuality() const;
	DWORD SelectedDisplayId() const;
	DWORD SelectedCaptureBackend() const;
	bool UseQuickDeltaMode() const;
	DWORD RefreshInterval() const;
	bool IsLoopbackAddress() const;
	void ResetRefreshTimer();
	void UpdatePerformance(size_t frameBytes);
	void SaveSnapshot();
	void ToggleRecording();
	void RecordCurrentFrame();
	void SynchronizeClipboard();
	void ApplyRemoteSessionOptions();
	UINT FrameCommand() const;
	UINT InputCommand() const;
	UINT DisplayListCommand() const;
	UINT ClipboardGetCommand() const;
	UINT ClipboardSetCommand() const;
	void SetBackgroundSessionReady(bool ready);
	CString ReadLocalClipboardText() const;
	void WriteLocalClipboardText(const CString& text);
	void SetStatus(const CString& text);
	void LayoutControls(int width, int height);

	CString m_HostName;
	CString m_Address;
	ULONG_PTR m_ConnectionId;
	CHPSocketServer* m_Server;
	UINT m_NextRequestId;
	std::vector<BYTE> m_ReceiveBuffer;
	std::vector<BYTE> m_FrameBytes;
	ULONGLONG m_FrameId;
	ULONGLONG m_FrameTotal;
	LONG m_ScreenLeft;
	LONG m_ScreenTop;
	DWORD m_ScreenWidth;
	DWORD m_ScreenHeight;
	DWORD m_ActualCaptureBackend;
	DWORD m_FrameFlags;
	bool m_FrameInProgress;
	bool m_ForceKeyFrame;
	ULONGLONG m_LastMouseMoveTick;
	ULONGLONG m_FrameRequestTick;
	ULONGLONG m_LastFrameTick;
	ULONGLONG m_FpsWindowTick;
	ULONGLONG m_LastClipboardTick;
	ULONGLONG m_LastInputRenewTick;
	DWORD m_FpsFrameCount;
	double m_CurrentFps;
	bool m_SnapshotPending;
	bool m_Recording;
	bool m_Fullscreen;
	bool m_LoopbackPreview;
	bool m_BackgroundMode;
	bool m_BackgroundSessionReady;
	UINT m_RecordedFrames;
	CString m_RecordPath;
	CString m_LastClipboardText;
	std::unique_ptr<CFile> m_RecordFile;
	WINDOWPLACEMENT m_PreFullscreenPlacement;
	std::vector<RemoteDesktopDisplayInfo> m_Displays;
	ULONG_PTR m_GdiPlusToken;
	CRemoteDesktopView m_DesktopView;
};
