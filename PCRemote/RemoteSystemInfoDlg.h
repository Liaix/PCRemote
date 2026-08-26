#pragma once

#include <vector>

class CHPSocketServer;

class CRemoteSystemInfoDlg : public CDialogEx
{
public:
	CRemoteSystemInfoDlg(const CString& address, ULONG_PTR connectionId,
		CHPSocketServer* server, CWnd* parent = NULL);

protected:
	enum { IDD = IDD_DIALOG_SYSTEM_INFO };
	BOOL OnInitDialog() override;
	afx_msg void OnDestroy();
	afx_msg void OnSize(UINT type, int width, int height);
	afx_msg void OnRefresh();
	afx_msg LRESULT OnSocketData(WPARAM wParam, LPARAM lParam);
	DECLARE_MESSAGE_MAP()

private:
	bool SendRequest(UINT command);
	void ProcessReceiveBuffer();
	void Render();
	void LayoutControls(int width, int height);
	CString m_Address;
	ULONG_PTR m_ConnectionId;
	CHPSocketServer* m_Server;
	UINT m_NextRequestId;
	std::vector<BYTE> m_ReceiveBuffer;
	CString m_SystemInfo;
	CString m_NetworkInfo;
};
