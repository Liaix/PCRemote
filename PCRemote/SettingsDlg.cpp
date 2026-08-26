#include "stdafx.h"
#include "PCRemote.h"
#include "resource.h"
#include "SettingsDlg.h"

BEGIN_MESSAGE_MAP(CSettingsDlg, CDialogEx)
END_MESSAGE_MAP()

CSettingsDlg::CSettingsDlg(const PCRemoteSettings& settings, CWnd* parent)
	: CDialogEx(IDD, parent),
	  m_Settings(settings)
{
}

const PCRemoteSettings& CSettingsDlg::GetSettings() const
{
	return m_Settings;
}

void CSettingsDlg::DoDataExchange(CDataExchange* dataExchange)
{
	CDialogEx::DoDataExchange(dataExchange);
	DDX_Text(dataExchange, IDC_EDIT_LISTEN_PORT, m_Settings.listenPort);
	DDV_MinMaxUInt(dataExchange, m_Settings.listenPort, 1, 65535);
	DDX_Text(dataExchange, IDC_EDIT_MAX_CONNECTIONS, m_Settings.maxConnections);
	DDV_MinMaxUInt(dataExchange, m_Settings.maxConnections, 1, 1000000);
}

BOOL CSettingsDlg::OnInitDialog()
{
	CDialogEx::OnInitDialog();
	SetWindowText(_T("设置"));
	CWnd* listenPort = GetDlgItem(IDC_EDIT_LISTEN_PORT);
	if (listenPort != NULL)
	{
		listenPort->SetFocus();
		static_cast<::CEdit*>(listenPort)->SetSel(0, -1);
		return FALSE;
	}
	return TRUE;
}

void CSettingsDlg::OnOK()
{
	if (!UpdateData(TRUE))
		return;
	CDialogEx::OnOK();
}
