#pragma once

#include "DownloadManager.h"

class CDownloadManagerDlg : public CDialogEx
{
public:
	explicit CDownloadManagerDlg(CWnd* parent = NULL);

protected:
	enum { IDD = IDD_DIALOG_DOWNLOAD_MANAGER };
	void DoDataExchange(CDataExchange* dataExchange) override;
	BOOL OnInitDialog() override;
	void OnCancel() override;
	afx_msg void OnSize(UINT type, int width, int height);
	afx_msg void OnTimer(UINT_PTR timerId);
	afx_msg void OnRefresh();
	afx_msg void OnOpenFolder();
	afx_msg void OnDeleteFile();
	afx_msg void OnClearFinished();
	DECLARE_MESSAGE_MAP()

private:
	void RefreshList();
	bool SelectedRecord(DownloadRecord& record) const;
	void LayoutControls(int width, int height);
	CListCtrl m_List;
	std::vector<DownloadRecord> m_Snapshot;
};
