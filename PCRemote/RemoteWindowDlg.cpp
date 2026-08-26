#include "stdafx.h"
#include "PCRemote.h"
#include "resource.h"
#include "RemoteWindowDlg.h"
#include "include/HPSocketServer.h"
#include "../shared/DiagnosticProtocol.h"

#include <climits>
#include <memory>

namespace
{
	constexpr UINT WM_PCREMOTE_WINDOW_DATA = WM_APP + 106;

	struct WindowDataChunk
	{
		std::vector<BYTE> bytes;
	};

	CString Utf8ToCString(const BYTE* data, size_t length)
	{
		if (data == NULL || length == 0 || length > INT_MAX)
			return CString();
		const int chars = ::MultiByteToWideChar(CP_UTF8, 0,
			reinterpret_cast<LPCCH>(data), static_cast<int>(length), NULL, 0);
		if (chars <= 0)
			return CString(_T("[PCRemote] 响应文本解码失败。"));
		CString result;
		LPWSTR buffer = result.GetBuffer(chars);
		::MultiByteToWideChar(CP_UTF8, 0, reinterpret_cast<LPCCH>(data),
			static_cast<int>(length), buffer, chars);
		result.ReleaseBuffer(chars);
		return result;
	}
}

BEGIN_MESSAGE_MAP(CRemoteWindowDlg, CDialogEx)
	ON_WM_DESTROY()
	ON_WM_SIZE()
	ON_BN_CLICKED(IDC_BUTTON_WINDOW_REFRESH, &CRemoteWindowDlg::OnRefresh)
	ON_BN_CLICKED(IDC_BUTTON_WINDOW_SHOW, &CRemoteWindowDlg::OnShowWindow)
	ON_BN_CLICKED(IDC_BUTTON_WINDOW_HIDE, &CRemoteWindowDlg::OnHideWindow)
	ON_BN_CLICKED(IDC_BUTTON_WINDOW_CLOSE, &CRemoteWindowDlg::OnCloseWindow)
	ON_MESSAGE(WM_PCREMOTE_WINDOW_DATA, &CRemoteWindowDlg::OnSocketData)
END_MESSAGE_MAP()

CRemoteWindowDlg::CRemoteWindowDlg(const CString& address,
	ULONG_PTR connectionId, CHPSocketServer* server, CWnd* parent)
	: CDialogEx(IDD, parent),
	  m_Address(address),
	  m_ConnectionId(connectionId),
	  m_Server(server),
	  m_NextRequestId(1)
{
}

void CRemoteWindowDlg::DoDataExchange(CDataExchange* dataExchange)
{
	CDialogEx::DoDataExchange(dataExchange);
	DDX_Control(dataExchange, IDC_LIST_WINDOW, m_WindowList);
}

BOOL CRemoteWindowDlg::OnInitDialog()
{
	CDialogEx::OnInitDialog();
	CString title;
	title.Format(_T("窗口管理 - %s"), m_Address.GetString());
	SetWindowText(title);
	SetDlgItemText(IDC_STATIC_WINDOW_TARGET,
		_T("远程主机：") + m_Address);

	m_WindowList.SetExtendedStyle(
		m_WindowList.GetExtendedStyle() | LVS_EX_FULLROWSELECT |
		LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
	m_WindowList.InsertColumn(0, _T("句柄"), LVCFMT_LEFT, 90);
	m_WindowList.InsertColumn(1, _T("状态"), LVCFMT_LEFT, 70);
	m_WindowList.InsertColumn(2, _T("PID"), LVCFMT_RIGHT, 65);
	m_WindowList.InsertColumn(3, _T("进程"), LVCFMT_LEFT, 140);
	m_WindowList.InsertColumn(4, _T("窗口标题"), LVCFMT_LEFT, 290);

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
				std::unique_ptr<WindowDataChunk> chunk(new WindowDataChunk());
				chunk->bytes.assign(data, data + length);
				if (::PostMessage(window, WM_PCREMOTE_WINDOW_DATA, 0,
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

void CRemoteWindowDlg::OnDestroy()
{
	if (m_Server != NULL)
		m_Server->SetReceiveHandler(CHPSocketServer::ReceiveHandler());
	CDialogEx::OnDestroy();
}

void CRemoteWindowDlg::OnSize(UINT type, int width, int height)
{
	CDialogEx::OnSize(type, width, height);
	if (type != SIZE_MINIMIZED)
		LayoutControls(width, height);
}

void CRemoteWindowDlg::OnRefresh()
{
	SetStatus(_T("正在读取窗口列表..."));
	if (!SendRequest(static_cast<UINT>(
		pcremote_diag::Command::WindowList)))
		SetStatus(_T("窗口列表请求发送失败。"));
}

void CRemoteWindowDlg::OnShowWindow()
{
	SendWindowAction(static_cast<UINT>(
		pcremote_diag::Command::WindowShow), _T("显示"));
}

void CRemoteWindowDlg::OnHideWindow()
{
	SendWindowAction(static_cast<UINT>(
		pcremote_diag::Command::WindowHide), _T("隐藏"));
}

void CRemoteWindowDlg::OnCloseWindow()
{
	const int row = m_WindowList.GetNextItem(-1, LVNI_SELECTED);
	if (row < 0)
	{
		SetStatus(_T("请先选择一个窗口。"));
		return;
	}
	CString prompt;
	prompt.Format(_T("确定关闭窗口“%s”？"),
		m_WindowList.GetItemText(row, 4).GetString());
	if (MessageBox(prompt, _T("窗口管理"),
		MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES)
		return;
	SendWindowAction(static_cast<UINT>(
		pcremote_diag::Command::WindowClose), _T("关闭"));
}

void CRemoteWindowDlg::SendWindowAction(UINT command, LPCTSTR actionText)
{
	std::uint64_t windowHandle = 0;
	if (!GetSelectedWindow(windowHandle))
	{
		SetStatus(_T("请先选择一个窗口。"));
		return;
	}
	CString status;
	status.Format(_T("正在%s窗口..."), actionText);
	SetStatus(status);
	if (!SendRequest(command, &windowHandle, sizeof(windowHandle)))
		SetStatus(_T("窗口操作请求发送失败。"));
}

bool CRemoteWindowDlg::GetSelectedWindow(
	std::uint64_t& windowHandle) const
{
	const int row = m_WindowList.GetNextItem(-1, LVNI_SELECTED);
	if (row < 0)
		return false;
	const size_t index = static_cast<size_t>(
		m_WindowList.GetItemData(row));
	if (index >= m_WindowHandles.size())
		return false;
	windowHandle = m_WindowHandles[index];
	return true;
}

bool CRemoteWindowDlg::SendRequest(UINT command, const void* payload,
	UINT payloadLength)
{
	if (m_Server == NULL || m_ConnectionId == 0 ||
		payloadLength > pcremote_diag::kMaxPayloadLength ||
		(payloadLength > 0 && payload == NULL))
		return false;
	const pcremote_diag::PacketHeader header = pcremote_diag::MakeHeader(
		pcremote_diag::PacketType::Request, m_NextRequestId++,
		static_cast<pcremote_diag::Command>(command), payloadLength);
	std::vector<BYTE> packet(sizeof(header) + payloadLength);
	::CopyMemory(packet.data(), &header, sizeof(header));
	if (payloadLength > 0)
		::CopyMemory(packet.data() + sizeof(header), payload, payloadLength);
	return m_Server->Send(m_ConnectionId, packet.data(),
		static_cast<int>(packet.size()));
}

LRESULT CRemoteWindowDlg::OnSocketData(WPARAM, LPARAM lParam)
{
	std::unique_ptr<WindowDataChunk> chunk(
		reinterpret_cast<WindowDataChunk*>(lParam));
	if (!chunk || chunk->bytes.empty())
		return 0;
	m_ReceiveBuffer.insert(m_ReceiveBuffer.end(), chunk->bytes.begin(),
		chunk->bytes.end());
	ProcessReceiveBuffer();
	return 0;
}

void CRemoteWindowDlg::ProcessReceiveBuffer()
{
	using namespace pcremote_diag;
	while (m_ReceiveBuffer.size() >= sizeof(PacketHeader))
	{
		PacketHeader header = {};
		::CopyMemory(&header, m_ReceiveBuffer.data(), sizeof(header));
		if (!IsValid(header) ||
			header.type != static_cast<std::uint16_t>(PacketType::Response))
		{
			m_ReceiveBuffer.clear();
			SetStatus(_T("收到无效的窗口管理响应。"));
			return;
		}
		const size_t packetLength = sizeof(header) + header.payloadLength;
		if (m_ReceiveBuffer.size() < packetLength)
			return;
		const BYTE* payload = m_ReceiveBuffer.data() + sizeof(header);
		const Command command = static_cast<Command>(header.command);
		if (header.status != ERROR_SUCCESS)
		{
			SetStatus(_T("操作失败：") +
				Utf8ToCString(payload, header.payloadLength));
		}
		else if (command == Command::WindowList)
		{
			if (!ParseWindowList(payload, header.payloadLength))
				SetStatus(_T("窗口列表数据格式无效。"));
		}
		else
		{
			SetStatus(Utf8ToCString(payload, header.payloadLength));
			OnRefresh();
		}
		m_ReceiveBuffer.erase(m_ReceiveBuffer.begin(),
			m_ReceiveBuffer.begin() + packetLength);
	}
}

bool CRemoteWindowDlg::ParseWindowList(const BYTE* payload, size_t length)
{
	using namespace pcremote_diag;
	if (payload == NULL || length < sizeof(std::uint32_t))
		return false;
	std::uint32_t count = 0;
	::CopyMemory(&count, payload, sizeof(count));
	size_t offset = sizeof(count);
	m_WindowList.SetRedraw(FALSE);
	m_WindowList.DeleteAllItems();
	m_WindowHandles.clear();
	for (std::uint32_t index = 0; index < count; ++index)
	{
		if (length - offset < sizeof(WindowEntryHeader))
		{
			m_WindowList.SetRedraw(TRUE);
			return false;
		}
		WindowEntryHeader entry = {};
		::CopyMemory(&entry, payload + offset, sizeof(entry));
		offset += sizeof(entry);
		const size_t textLength =
			static_cast<size_t>(entry.titleLength) + entry.processNameLength;
		if (textLength > length - offset)
		{
			m_WindowList.SetRedraw(TRUE);
			return false;
		}
		const CString title = Utf8ToCString(payload + offset,
			entry.titleLength);
		offset += entry.titleLength;
		const CString processName = Utf8ToCString(payload + offset,
			entry.processNameLength);
		offset += entry.processNameLength;

		CString handleText;
		handleText.Format(_T("0x%I64X"), entry.windowHandle);
		CString processId;
		processId.Format(_T("%u"), entry.processId);
		CString state = (entry.flags & 1) != 0 ? _T("可见") : _T("隐藏");
		if ((entry.flags & 2) != 0)
			state += _T("/最小化");
		const int row = m_WindowList.InsertItem(
			m_WindowList.GetItemCount(), handleText);
		m_WindowList.SetItemText(row, 1, state);
		m_WindowList.SetItemText(row, 2, processId);
		m_WindowList.SetItemText(row, 3, processName);
		m_WindowList.SetItemText(row, 4, title);
		m_WindowHandles.push_back(entry.windowHandle);
		m_WindowList.SetItemData(row,
			static_cast<DWORD_PTR>(m_WindowHandles.size() - 1));
	}
	m_WindowList.SetRedraw(TRUE);
	m_WindowList.Invalidate();
	CString status;
	status.Format(_T("共 %u 个顶层窗口。"), count);
	SetStatus(status);
	return offset == length;
}

void CRemoteWindowDlg::SetStatus(const CString& text)
{
	SetDlgItemText(IDC_STATIC_WINDOW_STATUS, text);
}

void CRemoteWindowDlg::LayoutControls(int width, int height)
{
	if (m_WindowList.GetSafeHwnd() == NULL || width <= 0 || height <= 0)
		return;
	const int margin = 12;
	const int top = 31;
	const int buttonHeight = 24;
	const int bottom = height - margin - buttonHeight;
	m_WindowList.MoveWindow(margin, top, max(0, width - margin * 2),
		max(0, bottom - top - 10));
	if (CWnd* status = GetDlgItem(IDC_STATIC_WINDOW_STATUS))
		status->MoveWindow(margin, bottom, max(0, width - 400), buttonHeight);
	const int right = width - margin;
	if (CWnd* closeDialog = GetDlgItem(IDCANCEL))
		closeDialog->MoveWindow(right - 56, bottom, 56, buttonHeight);
	if (CWnd* closeWindow = GetDlgItem(IDC_BUTTON_WINDOW_CLOSE))
		closeWindow->MoveWindow(right - 126, bottom, 64, buttonHeight);
	if (CWnd* hide = GetDlgItem(IDC_BUTTON_WINDOW_HIDE))
		hide->MoveWindow(right - 190, bottom, 58, buttonHeight);
	if (CWnd* show = GetDlgItem(IDC_BUTTON_WINDOW_SHOW))
		show->MoveWindow(right - 254, bottom, 58, buttonHeight);
	if (CWnd* refresh = GetDlgItem(IDC_BUTTON_WINDOW_REFRESH))
		refresh->MoveWindow(right - 318, bottom, 58, buttonHeight);
	if (CWnd* target = GetDlgItem(IDC_STATIC_WINDOW_TARGET))
		target->MoveWindow(margin, 10, max(0, width - margin * 2), 16);
}
