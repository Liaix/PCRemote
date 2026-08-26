#pragma once

#include <vector>

class CHPSocketServer;

class CRemoteTerminalDlg : public CDialogEx
{
public:
	CRemoteTerminalDlg(const CString& address, ULONG_PTR connectionId,
		CHPSocketServer* server, CWnd* parent = NULL);

protected:
	enum { IDD = IDD_DIALOG_TERMINAL };

	void DoDataExchange(CDataExchange* dataExchange) override;
	BOOL OnInitDialog() override;
	BOOL PreTranslateMessage(MSG* message) override;
	void OnOK() override;
	afx_msg void OnSize(UINT type, int width, int height);
	afx_msg void OnDestroy();
	afx_msg void OnSendCommand();
	afx_msg void OnClearOutput();
	afx_msg LRESULT OnControlColor(WPARAM wParam, LPARAM lParam);
	afx_msg LRESULT OnDialogColor(WPARAM wParam, LPARAM lParam);
	afx_msg LRESULT OnSocketData(WPARAM wParam, LPARAM lParam);

	DECLARE_MESSAGE_MAP()

private:
	void AppendOutput(const CString& text);
	void LayoutControls(int width, int height);
	bool SendShellCommand(const CString& command);
	void ProcessReceiveBuffer();

	CString m_Address;
	ULONG_PTR m_ConnectionId;
	CHPSocketServer* m_Server;
	UINT m_NextRequestId;
	std::vector<BYTE> m_ReceiveBuffer;
	std::vector<CString> m_CommandHistory;
	size_t m_HistoryIndex;
	CString m_HistoryDraft;
	::CEdit m_Output;
	::CEdit m_Command;
	::CFont m_TerminalFont;
	::CBrush m_TerminalBrush;
};
