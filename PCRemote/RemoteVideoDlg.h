#pragma once

#include <vector>

class CHPSocketServer;

class CRemoteVideoView : public ::CStatic
{
public:
	CRemoteVideoView();
	~CRemoteVideoView();
	void SetFrame(HBITMAP bitmap, DWORD width, DWORD height);
	void ClearFrame();

protected:
	afx_msg void OnPaint();
	afx_msg LRESULT OnEraseBackground(WPARAM wParam, LPARAM lParam);
	DECLARE_MESSAGE_MAP()

private:
	HBITMAP m_Bitmap;
	DWORD m_Width;
	DWORD m_Height;
};

class CRemoteVideoDlg : public CDialogEx
{
public:
	CRemoteVideoDlg(const CString& address, ULONG_PTR connectionId,
		CHPSocketServer* server, CWnd* parent = NULL);

protected:
	enum { IDD = IDD_DIALOG_VIDEO };

	void DoDataExchange(CDataExchange* dataExchange) override;
	BOOL OnInitDialog() override;
	afx_msg void OnDestroy();
	afx_msg void OnSize(UINT type, int width, int height);
	afx_msg void OnTimer(UINT_PTR timerId);
	afx_msg void OnStartStop();
	afx_msg void OnSnapshot();
	afx_msg void OnOptionsChanged();
	afx_msg LRESULT OnSocketData(WPARAM wParam, LPARAM lParam);

	DECLARE_MESSAGE_MAP()

private:
	bool SendFrameRequest();
	void ProcessReceiveBuffer();
	bool ProcessVideoFrame(const BYTE* payload, size_t length);
	bool DecodeFrame(const BYTE* data, size_t length, DWORD width,
		DWORD height);
	void SaveSnapshot(const BYTE* data, size_t length);
	DWORD SelectedWidth() const;
	DWORD SelectedHeight() const;
	DWORD SelectedQuality() const;
	void SetStatus(const CString& text);
	void LayoutControls(int width, int height);

	CString m_Address;
	ULONG_PTR m_ConnectionId;
	CHPSocketServer* m_Server;
	UINT m_NextRequestId;
	std::vector<BYTE> m_ReceiveBuffer;
	bool m_Previewing;
	bool m_RequestPending;
	bool m_SnapshotPending;
	ULONGLONG m_FpsTick;
	DWORD m_FpsFrames;
	double m_Fps;
	ULONG_PTR m_GdiPlusToken;
	CRemoteVideoView m_VideoView;
};
