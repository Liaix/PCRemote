#pragma once

class CServerBuilderDlg : public CDialogEx
{
public:
	explicit CServerBuilderDlg(UINT defaultPort, CWnd* parent = NULL);

protected:
	enum { IDD = IDD_DIALOG_SERVER_BUILDER };

	BOOL OnInitDialog() override;
	void OnOK() override;
	afx_msg void OnTestEndpoint();

	DECLARE_MESSAGE_MAP()

private:
	bool ReadEndpoint(CString& host, unsigned short& port,
		CString& portText);
	UINT m_DefaultPort;
};
