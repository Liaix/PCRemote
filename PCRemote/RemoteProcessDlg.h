#pragma once

#include <vector>

class CHPSocketServer;

class CRemoteProcessDlg : public CDialogEx
{
public:
	CRemoteProcessDlg(const CString& address, ULONG_PTR connectionId,
		CHPSocketServer* server, CWnd* parent = NULL);

protected:
	enum { IDD = IDD_DIALOG_PROCESS };

	void DoDataExchange(CDataExchange* dataExchange) override;
	BOOL OnInitDialog() override;
	afx_msg void OnDestroy();
	afx_msg void OnSize(UINT type, int width, int height);
	afx_msg void OnRefresh();
	afx_msg void OnTerminate();
	afx_msg LRESULT OnSocketData(WPARAM wParam, LPARAM lParam);

	DECLARE_MESSAGE_MAP()

private:
	bool SendRequest(UINT command, const void* payload = NULL,
		UINT payloadLength = 0);
	void ProcessReceiveBuffer();
	bool ParseProcessList(const BYTE* payload, size_t length);
	void SetStatus(const CString& text);
	void LayoutControls(int width, int height);

	CString m_Address;
	ULONG_PTR m_ConnectionId;
	CHPSocketServer* m_Server;
	UINT m_NextRequestId;
	std::vector<BYTE> m_ReceiveBuffer;
	::CListCtrl m_ProcessList;
};
