#include "stdafx.h"
#include "PCRemote.h"
#include "resource.h"
#include "RemoteKeyboardLogDlg.h"
#include "include/HPSocketServer.h"
#include "../shared/DiagnosticProtocol.h"

#include <climits>
#include <memory>

namespace
{
	constexpr UINT WM_PCREMOTE_KEYBOARD_LOG_DATA = WM_APP + 115;
	struct KeyboardLogChunk { std::vector<BYTE> bytes; };

	CString Utf8ToCString(const BYTE* data, size_t length)
	{
		if (data == NULL || length == 0 || length > INT_MAX)
			return CString();
		const int chars = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
			reinterpret_cast<LPCCH>(data), static_cast<int>(length), NULL, 0);
		if (chars <= 0)
			return CString(_T("响应文本解码失败。"));
		CString result;
		LPWSTR buffer = result.GetBuffer(chars);
		::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
			reinterpret_cast<LPCCH>(data), static_cast<int>(length), buffer, chars);
		result.ReleaseBuffer(chars);
		return result;
	}
}

BEGIN_MESSAGE_MAP(CRemoteKeyboardLogDlg, CDialogEx)
	ON_WM_DESTROY()
	ON_WM_SIZE()
	ON_BN_CLICKED(IDC_BUTTON_KEYLOG_START, &CRemoteKeyboardLogDlg::OnStart)
	ON_BN_CLICKED(IDC_BUTTON_KEYLOG_STOP, &CRemoteKeyboardLogDlg::OnStop)
	ON_BN_CLICKED(IDC_BUTTON_KEYLOG_REFRESH, &CRemoteKeyboardLogDlg::OnRefresh)
	ON_BN_CLICKED(IDC_BUTTON_KEYLOG_CLEAR, &CRemoteKeyboardLogDlg::OnClear)
	ON_BN_CLICKED(IDC_BUTTON_KEYLOG_SAVE, &CRemoteKeyboardLogDlg::OnSave)
	ON_MESSAGE(WM_PCREMOTE_KEYBOARD_LOG_DATA, &CRemoteKeyboardLogDlg::OnSocketData)
END_MESSAGE_MAP()

CRemoteKeyboardLogDlg::CRemoteKeyboardLogDlg(const CString& address,
	ULONG_PTR connectionId, CHPSocketServer* server, CWnd* parent)
	: CDialogEx(IDD, parent), m_Address(address),
	  m_ConnectionId(connectionId), m_Server(server), m_NextRequestId(1)
{
}

BOOL CRemoteKeyboardLogDlg::OnInitDialog()
{
	CDialogEx::OnInitDialog();
	SetWindowText(_T("键盘活动记录 - ") + m_Address);
	SetDlgItemText(IDC_STATIC_KEYLOG_TARGET, _T("远程主机：") + m_Address);
	if (m_Server != NULL)
	{
		const HWND window = GetSafeHwnd();
		const ULONG_PTR connectionId = m_ConnectionId;
		m_Server->SetReceiveHandler(
			[window, connectionId](CHPSocketServer::ConnectionId id,
				const BYTE* data, int length)
			{
				if (id != connectionId || data == NULL || length <= 0 ||
					!::IsWindow(window))
					return;
				std::unique_ptr<KeyboardLogChunk> chunk(new KeyboardLogChunk());
				chunk->bytes.assign(data, data + length);
				if (::PostMessage(window, WM_PCREMOTE_KEYBOARD_LOG_DATA, 0,
					reinterpret_cast<LPARAM>(chunk.get())))
					chunk.release();
			});
	}
	CRect client;
	GetClientRect(&client);
	LayoutControls(client.Width(), client.Height());
	OnRefresh();
	return TRUE;
}

void CRemoteKeyboardLogDlg::OnDestroy()
{
	if (m_Server != NULL)
	{
		SendRequest(static_cast<UINT>(
			pcremote_diag::Command::KeyboardLogStop));
		m_Server->SetReceiveHandler(CHPSocketServer::ReceiveHandler());
	}
	CDialogEx::OnDestroy();
}

void CRemoteKeyboardLogDlg::OnSize(UINT type, int width, int height)
{
	CDialogEx::OnSize(type, width, height);
	if (type != SIZE_MINIMIZED)
		LayoutControls(width, height);
}

void CRemoteKeyboardLogDlg::OnStart()
{
	SetDlgItemText(IDC_STATIC_KEYLOG_STATUS, _T("正在启动键盘活动记录..."));
	if (!SendRequest(static_cast<UINT>(pcremote_diag::Command::KeyboardLogStart)))
		SetDlgItemText(IDC_STATIC_KEYLOG_STATUS, _T("启动请求发送失败。"));
}

void CRemoteKeyboardLogDlg::OnStop()
{
	if (!SendRequest(static_cast<UINT>(pcremote_diag::Command::KeyboardLogStop)))
		SetDlgItemText(IDC_STATIC_KEYLOG_STATUS, _T("停止请求发送失败。"));
}

void CRemoteKeyboardLogDlg::OnRefresh()
{
	SetDlgItemText(IDC_STATIC_KEYLOG_STATUS, _T("正在读取键盘活动记录..."));
	if (!SendRequest(static_cast<UINT>(pcremote_diag::Command::KeyboardLogRead)))
		SetDlgItemText(IDC_STATIC_KEYLOG_STATUS, _T("读取请求发送失败。"));
}

void CRemoteKeyboardLogDlg::OnClear()
{
	if (MessageBox(_T("确定清空远程键盘活动记录？"), _T("键盘活动记录"),
		MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES)
		return;
	if (!SendRequest(static_cast<UINT>(pcremote_diag::Command::KeyboardLogClear)))
		SetDlgItemText(IDC_STATIC_KEYLOG_STATUS, _T("清空请求发送失败。"));
}

void CRemoteKeyboardLogDlg::OnSave()
{
	CString text;
	GetDlgItemText(IDC_EDIT_KEYLOG_OUTPUT, text);
	CFileDialog dialog(FALSE, _T("txt"), _T("keyboard-activity.txt"),
		OFN_OVERWRITEPROMPT | OFN_HIDEREADONLY,
		_T("文本文件 (*.txt)|*.txt||"), this);
	if (dialog.DoModal() != IDOK)
		return;
	CFile file;
	if (!file.Open(dialog.GetPathName(), CFile::modeCreate |
		CFile::modeWrite | CFile::shareDenyWrite))
	{
		SetDlgItemText(IDC_STATIC_KEYLOG_STATUS, _T("无法创建导出文件。"));
		return;
	}
	const WORD bom = 0xFEFF;
	file.Write(&bom, sizeof(bom));
	file.Write(text.GetString(), text.GetLength() * sizeof(wchar_t));
	file.Close();
	SetDlgItemText(IDC_STATIC_KEYLOG_STATUS, _T("记录已导出。"));
}

bool CRemoteKeyboardLogDlg::SendRequest(UINT command)
{
	if (m_Server == NULL || m_ConnectionId == 0)
		return false;
	const pcremote_diag::PacketHeader header = pcremote_diag::MakeHeader(
		pcremote_diag::PacketType::Request, m_NextRequestId++,
		static_cast<pcremote_diag::Command>(command));
	return m_Server->Send(m_ConnectionId,
		reinterpret_cast<const BYTE*>(&header), sizeof(header));
}

LRESULT CRemoteKeyboardLogDlg::OnSocketData(WPARAM, LPARAM lParam)
{
	std::unique_ptr<KeyboardLogChunk> chunk(
		reinterpret_cast<KeyboardLogChunk*>(lParam));
	if (!chunk || chunk->bytes.empty())
		return 0;
	m_ReceiveBuffer.insert(m_ReceiveBuffer.end(), chunk->bytes.begin(),
		chunk->bytes.end());
	ProcessReceiveBuffer();
	return 0;
}

void CRemoteKeyboardLogDlg::ProcessReceiveBuffer()
{
	using namespace pcremote_diag;
	while (m_ReceiveBuffer.size() >= sizeof(PacketHeader))
	{
		PacketHeader header = {};
		::CopyMemory(&header, m_ReceiveBuffer.data(), sizeof(header));
		if (!IsValid(header) || header.type !=
			static_cast<std::uint16_t>(PacketType::Response))
		{
			m_ReceiveBuffer.clear();
			SetDlgItemText(IDC_STATIC_KEYLOG_STATUS, _T("收到无效的键盘记录响应。"));
			return;
		}
		const size_t packetLength = sizeof(header) + header.payloadLength;
		if (m_ReceiveBuffer.size() < packetLength)
			return;
		const BYTE* payload = m_ReceiveBuffer.data() + sizeof(header);
		const CString text = Utf8ToCString(payload, header.payloadLength);
		const Command command = static_cast<Command>(header.command);
		if (header.status != ERROR_SUCCESS)
			SetDlgItemText(IDC_STATIC_KEYLOG_STATUS, _T("操作失败：") + text);
		else if (command == Command::KeyboardLogRead)
		{
			SetDlgItemText(IDC_EDIT_KEYLOG_OUTPUT, text);
			SetDlgItemText(IDC_STATIC_KEYLOG_STATUS, _T("键盘活动记录已更新。"));
		}
		else
		{
			SetDlgItemText(IDC_STATIC_KEYLOG_STATUS, text);
			if (command == Command::KeyboardLogClear)
				SetDlgItemText(IDC_EDIT_KEYLOG_OUTPUT, _T(""));
		}
		m_ReceiveBuffer.erase(m_ReceiveBuffer.begin(),
			m_ReceiveBuffer.begin() + packetLength);
	}
}

void CRemoteKeyboardLogDlg::LayoutControls(int width, int height)
{
	if (GetSafeHwnd() == NULL || width <= 0 || height <= 0)
		return;
	const int margin = 12;
	const int top = 65;
	const int bottom = height - margin - 24;
	if (CWnd* target = GetDlgItem(IDC_STATIC_KEYLOG_TARGET))
		target->MoveWindow(margin, 10, max(0, width - margin * 2), 16);
	if (CWnd* start = GetDlgItem(IDC_BUTTON_KEYLOG_START))
		start->MoveWindow(margin, 34, 68, 24);
	if (CWnd* stop = GetDlgItem(IDC_BUTTON_KEYLOG_STOP))
		stop->MoveWindow(margin + 74, 34, 68, 24);
	if (CWnd* refresh = GetDlgItem(IDC_BUTTON_KEYLOG_REFRESH))
		refresh->MoveWindow(margin + 148, 34, 58, 24);
	if (CWnd* clear = GetDlgItem(IDC_BUTTON_KEYLOG_CLEAR))
		clear->MoveWindow(margin + 212, 34, 58, 24);
	if (CWnd* save = GetDlgItem(IDC_BUTTON_KEYLOG_SAVE))
		save->MoveWindow(margin + 276, 34, 58, 24);
	if (CWnd* edit = GetDlgItem(IDC_EDIT_KEYLOG_OUTPUT))
		edit->MoveWindow(margin, top, max(0, width - margin * 2),
			max(0, bottom - top - 10));
	if (CWnd* status = GetDlgItem(IDC_STATIC_KEYLOG_STATUS))
		status->MoveWindow(margin, bottom, max(0, width - 80), 24);
	if (CWnd* close = GetDlgItem(IDCANCEL))
		close->MoveWindow(max(margin, width - 68), bottom, 56, 24);
}
