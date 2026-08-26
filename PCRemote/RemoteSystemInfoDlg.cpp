#include "stdafx.h"
#include "PCRemote.h"
#include "resource.h"
#include "RemoteSystemInfoDlg.h"
#include "include/HPSocketServer.h"
#include "../shared/DiagnosticProtocol.h"

#include <climits>
#include <memory>

namespace
{
	constexpr UINT WM_PCREMOTE_SYSTEM_INFO_DATA = WM_APP + 114;
	struct SystemInfoChunk { std::vector<BYTE> bytes; };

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

BEGIN_MESSAGE_MAP(CRemoteSystemInfoDlg, CDialogEx)
	ON_WM_DESTROY()
	ON_WM_SIZE()
	ON_BN_CLICKED(IDC_BUTTON_SYSTEM_REFRESH, &CRemoteSystemInfoDlg::OnRefresh)
	ON_MESSAGE(WM_PCREMOTE_SYSTEM_INFO_DATA, &CRemoteSystemInfoDlg::OnSocketData)
END_MESSAGE_MAP()

CRemoteSystemInfoDlg::CRemoteSystemInfoDlg(const CString& address,
	ULONG_PTR connectionId, CHPSocketServer* server, CWnd* parent)
	: CDialogEx(IDD, parent), m_Address(address),
	  m_ConnectionId(connectionId), m_Server(server), m_NextRequestId(1)
{
}

BOOL CRemoteSystemInfoDlg::OnInitDialog()
{
	CDialogEx::OnInitDialog();
	SetWindowText(_T("系统信息 - ") + m_Address);
	SetDlgItemText(IDC_STATIC_SYSTEM_TARGET, _T("远程主机：") + m_Address);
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
				std::unique_ptr<SystemInfoChunk> chunk(new SystemInfoChunk());
				chunk->bytes.assign(data, data + length);
				if (::PostMessage(window, WM_PCREMOTE_SYSTEM_INFO_DATA, 0,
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

void CRemoteSystemInfoDlg::OnDestroy()
{
	if (m_Server != NULL)
		m_Server->SetReceiveHandler(CHPSocketServer::ReceiveHandler());
	CDialogEx::OnDestroy();
}

void CRemoteSystemInfoDlg::OnSize(UINT type, int width, int height)
{
	CDialogEx::OnSize(type, width, height);
	if (type != SIZE_MINIMIZED)
		LayoutControls(width, height);
}

void CRemoteSystemInfoDlg::OnRefresh()
{
	m_SystemInfo = _T("正在读取系统信息...");
	m_NetworkInfo = _T("正在读取网络配置...");
	Render();
	const bool systemSent = SendRequest(static_cast<UINT>(
		pcremote_diag::Command::SystemInfo));
	const bool networkSent = SendRequest(static_cast<UINT>(
		pcremote_diag::Command::IpConfig));
	if (!systemSent || !networkSent)
		SetDlgItemText(IDC_STATIC_SYSTEM_STATUS, _T("系统信息请求发送失败。"));
	else
		SetDlgItemText(IDC_STATIC_SYSTEM_STATUS, _T("正在读取远程系统信息..."));
}

bool CRemoteSystemInfoDlg::SendRequest(UINT command)
{
	if (m_Server == NULL || m_ConnectionId == 0)
		return false;
	const pcremote_diag::PacketHeader header = pcremote_diag::MakeHeader(
		pcremote_diag::PacketType::Request, m_NextRequestId++,
		static_cast<pcremote_diag::Command>(command));
	return m_Server->Send(m_ConnectionId,
		reinterpret_cast<const BYTE*>(&header), sizeof(header));
}

LRESULT CRemoteSystemInfoDlg::OnSocketData(WPARAM, LPARAM lParam)
{
	std::unique_ptr<SystemInfoChunk> chunk(
		reinterpret_cast<SystemInfoChunk*>(lParam));
	if (!chunk || chunk->bytes.empty())
		return 0;
	m_ReceiveBuffer.insert(m_ReceiveBuffer.end(), chunk->bytes.begin(),
		chunk->bytes.end());
	ProcessReceiveBuffer();
	return 0;
}

void CRemoteSystemInfoDlg::ProcessReceiveBuffer()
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
			SetDlgItemText(IDC_STATIC_SYSTEM_STATUS, _T("收到无效的系统信息响应。"));
			return;
		}
		const size_t packetLength = sizeof(header) + header.payloadLength;
		if (m_ReceiveBuffer.size() < packetLength)
			return;
		const BYTE* payload = m_ReceiveBuffer.data() + sizeof(header);
		const CString text = Utf8ToCString(payload, header.payloadLength);
		const Command command = static_cast<Command>(header.command);
		if (command == Command::SystemInfo)
			m_SystemInfo = header.status == ERROR_SUCCESS ? text : _T("读取失败：") + text;
		else if (command == Command::IpConfig)
			m_NetworkInfo = header.status == ERROR_SUCCESS ? text : _T("读取失败：") + text;
		Render();
		SetDlgItemText(IDC_STATIC_SYSTEM_STATUS, _T("系统信息已更新。"));
		m_ReceiveBuffer.erase(m_ReceiveBuffer.begin(),
			m_ReceiveBuffer.begin() + packetLength);
	}
}

void CRemoteSystemInfoDlg::Render()
{
	CString text = _T("【系统】\r\n") + m_SystemInfo +
		_T("\r\n\r\n【网络】\r\n") + m_NetworkInfo;
	SetDlgItemText(IDC_EDIT_SYSTEM_INFO, text);
}

void CRemoteSystemInfoDlg::LayoutControls(int width, int height)
{
	if (GetSafeHwnd() == NULL || width <= 0 || height <= 0)
		return;
	const int margin = 12;
	const int top = 32;
	const int bottom = height - margin - 24;
	if (CWnd* target = GetDlgItem(IDC_STATIC_SYSTEM_TARGET))
		target->MoveWindow(margin, 10, max(0, width - margin * 2), 16);
	if (CWnd* edit = GetDlgItem(IDC_EDIT_SYSTEM_INFO))
		edit->MoveWindow(margin, top, max(0, width - margin * 2),
			max(0, bottom - top - 10));
	if (CWnd* status = GetDlgItem(IDC_STATIC_SYSTEM_STATUS))
		status->MoveWindow(margin, bottom, max(0, width - 150), 24);
	if (CWnd* refresh = GetDlgItem(IDC_BUTTON_SYSTEM_REFRESH))
		refresh->MoveWindow(max(margin, width - 138), bottom, 58, 24);
	if (CWnd* close = GetDlgItem(IDCANCEL))
		close->MoveWindow(max(margin, width - 68), bottom, 56, 24);
}
