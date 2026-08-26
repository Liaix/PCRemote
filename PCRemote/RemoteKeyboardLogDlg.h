#pragma once

#include <vector>

class CHPSocketServer;

class CRemoteKeyboardLogDlg : public CDialogEx
{
public:
	CRemoteKeyboardLogDlg(const CString& address, ULONG_PTR connectionId,
		CHPSocketServer* server, CWnd* parent = NULL);

protected:
	enum { IDD = IDD_DIALOG_KEYBOARD_LOG };
	BOOL OnInitDialog() override;
	afx_msg void OnDestroy();
	afx_msg void OnSize(UINT type, int width, int height);
	afx_msg void OnStart();
	afx_msg void OnStop();
	afx_msg void OnRefresh();
	afx_msg void OnClear();
	afx_msg void OnSave();
	afx_msg LRESULT OnSocketData(WPARAM wParam, LPARAM lParam);
	DECLARE_MESSAGE_MAP()

private:
	bool SendRequest(UINT command);
	void ProcessReceiveBuffer();
	void LayoutControls(int width, int height);
	CString m_Address;
	ULONG_PTR m_ConnectionId;
	CHPSocketServer* m_Server;
	UINT m_NextRequestId;
	std::vector<BYTE> m_ReceiveBuffer;
};
