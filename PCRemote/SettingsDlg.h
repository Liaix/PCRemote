#pragma once

#include "include/IniSettings.h"

class CSettingsDlg : public CDialogEx
{
public:
	explicit CSettingsDlg(const PCRemoteSettings& settings, CWnd* parent = NULL);
	const PCRemoteSettings& GetSettings() const;

protected:
	enum { IDD = IDD_DIALOG_SETTINGS };

	void DoDataExchange(CDataExchange* dataExchange) override;
	BOOL OnInitDialog() override;
	void OnOK() override;

private:
	PCRemoteSettings m_Settings;

	DECLARE_MESSAGE_MAP()
};
