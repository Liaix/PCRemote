#pragma once

#include <vector>

class CHPSocketServer;

class CRemoteServiceDlg : public CDialogEx
{
public:
	CRemoteServiceDlg(const CString& address, ULONG_PTR connectionId,
		CHPSocketServer* server, CWnd* parent = NULL);

protected:
	enum { IDD = IDD_DIALOG_SERVICE };

	void DoDataExchange(CDataExchange* dataExchange) override;
	BOOL OnInitDialog() override;
	afx_msg void OnDestroy();
	afx_msg void OnSize(UINT type, int width, int height);
	afx_msg void OnRefresh();
	afx_msg void OnStartService();
	afx_msg void OnStopService();
	afx_msg LRESULT OnSocketData(WPARAM wParam, LPARAM lParam);

	DECLARE_MESSAGE_MAP()

private:
	bool SendRequest(UINT command, const void* payload = NULL,
		UINT payloadLength = 0);
	void SendServiceAction(UINT command, LPCTSTR actionText,
		bool confirm);
	bool GetSelectedService(CString& serviceName, CString& displayName) const;
	void ProcessReceiveBuffer();
	bool ParseServiceList(const BYTE* payload, size_t length);
	void SetStatus(const CString& text);
	void LayoutControls(int width, int height);

	CString m_Address;
	ULONG_PTR m_ConnectionId;
	CHPSocketServer* m_Server;
	UINT m_NextRequestId;
	std::vector<BYTE> m_ReceiveBuffer;
	std::vector<CString> m_ServiceNames;
	::CListCtrl m_ServiceList;
};
