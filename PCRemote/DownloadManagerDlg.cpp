#include "stdafx.h"
#include "PCRemote.h"
#include "resource.h"
#include "DownloadManagerDlg.h"

#include <shellapi.h>

namespace
{
	CString FormatBytes(ULONGLONG bytes)
	{
		CString text;
		if (bytes >= 1024ull * 1024 * 1024)
			text.Format(_T("%.2f GB"), static_cast<double>(bytes) /
				(1024.0 * 1024 * 1024));
		else if (bytes >= 1024ull * 1024)
			text.Format(_T("%.2f MB"), static_cast<double>(bytes) /
				(1024.0 * 1024));
		else if (bytes >= 1024)
			text.Format(_T("%.2f KB"), static_cast<double>(bytes) / 1024.0);
		else
			text.Format(_T("%llu B"), bytes);
		return text;
	}

	CString StateText(const DownloadRecord& record)
	{
		if (!record.status.IsEmpty())
			return record.status;
		switch (record.state)
		{
		case DownloadState::Running: return _T("下载中");
		case DownloadState::Completed: return _T("已完成");
		case DownloadState::Cancelled: return _T("已取消");
		default: return _T("失败");
		}
	}
}

BEGIN_MESSAGE_MAP(CDownloadManagerDlg, CDialogEx)
	ON_WM_SIZE()
	ON_WM_TIMER()
	ON_BN_CLICKED(IDC_BUTTON_DOWNLOAD_REFRESH, &CDownloadManagerDlg::OnRefresh)
	ON_BN_CLICKED(IDC_BUTTON_DOWNLOAD_OPEN, &CDownloadManagerDlg::OnOpenFolder)
	ON_BN_CLICKED(IDC_BUTTON_DOWNLOAD_DELETE, &CDownloadManagerDlg::OnDeleteFile)
	ON_BN_CLICKED(IDC_BUTTON_DOWNLOAD_CLEAR, &CDownloadManagerDlg::OnClearFinished)
END_MESSAGE_MAP()

CDownloadManagerDlg::CDownloadManagerDlg(CWnd* parent)
	: CDialogEx(IDD, parent)
{
}

void CDownloadManagerDlg::DoDataExchange(CDataExchange* dataExchange)
{
	CDialogEx::DoDataExchange(dataExchange);
	DDX_Control(dataExchange, IDC_LIST_DOWNLOAD, m_List);
}

BOOL CDownloadManagerDlg::OnInitDialog()
{
	CDialogEx::OnInitDialog();
	m_List.SetExtendedStyle(m_List.GetExtendedStyle() | LVS_EX_FULLROWSELECT |
		LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
	m_List.InsertColumn(0, _T("远程主机"), LVCFMT_LEFT, 100);
	m_List.InsertColumn(1, _T("远程文件"), LVCFMT_LEFT, 220);
	m_List.InsertColumn(2, _T("本地文件"), LVCFMT_LEFT, 220);
	m_List.InsertColumn(3, _T("进度"), LVCFMT_RIGHT, 110);
	m_List.InsertColumn(4, _T("状态"), LVCFMT_LEFT, 95);
	m_List.InsertColumn(5, _T("开始时间"), LVCFMT_LEFT, 75);
	CRect client;
	GetClientRect(&client);
	LayoutControls(client.Width(), client.Height());
	RefreshList();
	SetTimer(1, 500, NULL);
	return TRUE;
}

void CDownloadManagerDlg::OnCancel()
{
	KillTimer(1);
	DestroyWindow();
}

void CDownloadManagerDlg::OnSize(UINT type, int width, int height)
{
	CDialogEx::OnSize(type, width, height);
	if (type != SIZE_MINIMIZED)
		LayoutControls(width, height);
}

void CDownloadManagerDlg::OnTimer(UINT_PTR timerId)
{
	if (timerId == 1)
		RefreshList();
	CDialogEx::OnTimer(timerId);
}

void CDownloadManagerDlg::OnRefresh()
{
	RefreshList();
}

void CDownloadManagerDlg::OnOpenFolder()
{
	DownloadRecord record = {};
	if (!SelectedRecord(record))
	{
		SetDlgItemText(IDC_STATIC_DOWNLOAD_STATUS, _T("请先选择一条下载记录。"));
		return;
	}
	CString parameters;
	parameters.Format(_T("/select,\"%s\""), record.localPath.GetString());
	::ShellExecute(GetSafeHwnd(), _T("open"), _T("explorer.exe"),
		parameters, NULL, SW_SHOWNORMAL);
}

void CDownloadManagerDlg::OnDeleteFile()
{
	DownloadRecord record = {};
	if (!SelectedRecord(record) || record.state == DownloadState::Running)
	{
		SetDlgItemText(IDC_STATIC_DOWNLOAD_STATUS,
			_T("请选择一条已经结束的下载记录。"));
		return;
	}
	if (MessageBox(_T("确定删除本地文件和这条下载记录？"), _T("下载管理"),
		MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES)
		return;
	if (::GetFileAttributes(record.localPath) != INVALID_FILE_ATTRIBUTES &&
		!::DeleteFile(record.localPath))
	{
		SetDlgItemText(IDC_STATIC_DOWNLOAD_STATUS, _T("本地文件删除失败。"));
		return;
	}
	CDownloadManager::Instance().Remove(record.id);
	RefreshList();
}

void CDownloadManagerDlg::OnClearFinished()
{
	CDownloadManager::Instance().ClearFinished();
	RefreshList();
}

void CDownloadManagerDlg::RefreshList()
{
	if (m_List.GetSafeHwnd() == NULL)
		return;
	const ULONGLONG selectedId = [&]() -> ULONGLONG
	{
		const int row = m_List.GetNextItem(-1, LVNI_SELECTED);
		return row >= 0 ? static_cast<ULONGLONG>(m_List.GetItemData(row)) : 0;
	}();
	m_Snapshot = CDownloadManager::Instance().Snapshot();
	m_List.SetRedraw(FALSE);
	m_List.DeleteAllItems();
	for (size_t index = 0; index < m_Snapshot.size(); ++index)
	{
		const DownloadRecord& record = m_Snapshot[index];
		const int row = m_List.InsertItem(m_List.GetItemCount(), record.address);
		m_List.SetItemText(row, 1, record.remotePath);
		m_List.SetItemText(row, 2, record.localPath);
		CString progress;
		progress.Format(_T("%s / %s"), FormatBytes(record.transferred).GetString(),
			FormatBytes(record.total).GetString());
		m_List.SetItemText(row, 3, progress);
		m_List.SetItemText(row, 4, StateText(record));
		CString started;
		started.Format(_T("%02u:%02u:%02u"), record.startedAt.wHour,
			record.startedAt.wMinute, record.startedAt.wSecond);
		m_List.SetItemText(row, 5, started);
		m_List.SetItemData(row, static_cast<DWORD_PTR>(record.id));
		if (record.id == selectedId)
			m_List.SetItemState(row, LVIS_SELECTED | LVIS_FOCUSED,
				LVIS_SELECTED | LVIS_FOCUSED);
	}
	m_List.SetRedraw(TRUE);
	m_List.Invalidate();
	CString status;
	status.Format(_T("共 %u 条下载记录。"),
		static_cast<UINT>(m_Snapshot.size()));
	SetDlgItemText(IDC_STATIC_DOWNLOAD_STATUS, status);
}

bool CDownloadManagerDlg::SelectedRecord(DownloadRecord& record) const
{
	const int row = m_List.GetNextItem(-1, LVNI_SELECTED);
	if (row < 0)
		return false;
	const ULONGLONG id = static_cast<ULONGLONG>(m_List.GetItemData(row));
	for (const DownloadRecord& item : m_Snapshot)
	{
		if (item.id == id)
		{
			record = item;
			return true;
		}
	}
	return false;
}

void CDownloadManagerDlg::LayoutControls(int width, int height)
{
	if (m_List.GetSafeHwnd() == NULL || width <= 0 || height <= 0)
		return;
	const int margin = 12;
	const int bottom = height - margin - 24;
	m_List.MoveWindow(margin, margin, max(0, width - margin * 2),
		max(0, bottom - margin - 10));
	if (CWnd* status = GetDlgItem(IDC_STATIC_DOWNLOAD_STATUS))
		status->MoveWindow(margin, bottom, max(0, width - 390), 24);
	if (CWnd* refresh = GetDlgItem(IDC_BUTTON_DOWNLOAD_REFRESH))
		refresh->MoveWindow(max(margin, width - 378), bottom, 58, 24);
	if (CWnd* open = GetDlgItem(IDC_BUTTON_DOWNLOAD_OPEN))
		open->MoveWindow(max(margin, width - 314), bottom, 70, 24);
	if (CWnd* remove = GetDlgItem(IDC_BUTTON_DOWNLOAD_DELETE))
		remove->MoveWindow(max(margin, width - 238), bottom, 70, 24);
	if (CWnd* clear = GetDlgItem(IDC_BUTTON_DOWNLOAD_CLEAR))
		clear->MoveWindow(max(margin, width - 162), bottom, 82, 24);
	if (CWnd* close = GetDlgItem(IDCANCEL))
		close->MoveWindow(max(margin, width - 68), bottom, 56, 24);
}
