#pragma once

#include <cstdint>
#include <vector>

class CHPSocketServer;

class CRemoteWindowDlg : public CDialogEx
{
public:
	CRemoteWindowDlg(const CString& address, ULONG_PTR connectionId,
		CHPSocketServer* server, CWnd* parent = NULL);

protected:
	enum { IDD = IDD_DIALOG_WINDOW };

	void DoDataExchange(CDataExchange* dataExchange) override;
	BOOL OnInitDialog() override;
	afx_msg void OnDestroy();
	afx_msg void OnSize(UINT type, int width, int height);
	afx_msg void OnRefresh();
	afx_msg void OnShowWindow();
	afx_msg void OnHideWindow();
	afx_msg void OnCloseWindow();
	afx_msg LRESULT OnSocketData(WPARAM wParam, LPARAM lParam);

	DECLARE_MESSAGE_MAP()

private:
	bool SendRequest(UINT command, const void* payload = NULL,
		UINT payloadLength = 0);
	void SendWindowAction(UINT command, LPCTSTR actionText);
	bool GetSelectedWindow(std::uint64_t& windowHandle) const;
	void ProcessReceiveBuffer();
	bool ParseWindowList(const BYTE* payload, size_t length);
	void SetStatus(const CString& text);
	void LayoutControls(int width, int height);

	CString m_Address;
	ULONG_PTR m_ConnectionId;
	CHPSocketServer* m_Server;
	UINT m_NextRequestId;
	std::vector<BYTE> m_ReceiveBuffer;
	std::vector<std::uint64_t> m_WindowHandles;
	::CListCtrl m_WindowList;
};
