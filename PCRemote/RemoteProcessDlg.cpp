#include "stdafx.h"
#include "PCRemote.h"
#include "resource.h"
#include "RemoteProcessDlg.h"
#include "include/HPSocketServer.h"
#include "../shared/DiagnosticProtocol.h"

#include <climits>
#include <memory>

namespace
{
	constexpr UINT WM_PCREMOTE_PROCESS_DATA = WM_APP + 105;

	struct ProcessDataChunk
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

BEGIN_MESSAGE_MAP(CRemoteProcessDlg, CDialogEx)
	ON_WM_DESTROY()
	ON_WM_SIZE()
	ON_BN_CLICKED(IDC_BUTTON_PROCESS_REFRESH, &CRemoteProcessDlg::OnRefresh)
	ON_BN_CLICKED(IDC_BUTTON_PROCESS_TERMINATE, &CRemoteProcessDlg::OnTerminate)
	ON_MESSAGE(WM_PCREMOTE_PROCESS_DATA, &CRemoteProcessDlg::OnSocketData)
END_MESSAGE_MAP()

CRemoteProcessDlg::CRemoteProcessDlg(const CString& address,
	ULONG_PTR connectionId, CHPSocketServer* server, CWnd* parent)
	: CDialogEx(IDD, parent),
	  m_Address(address),
	  m_ConnectionId(connectionId),
	  m_Server(server),
	  m_NextRequestId(1)
{
}

void CRemoteProcessDlg::DoDataExchange(CDataExchange* dataExchange)
{
	CDialogEx::DoDataExchange(dataExchange);
	DDX_Control(dataExchange, IDC_LIST_PROCESS, m_ProcessList);
}

BOOL CRemoteProcessDlg::OnInitDialog()
{
	CDialogEx::OnInitDialog();
	CString title;
	title.Format(_T("进程管理 - %s"), m_Address.GetString());
	SetWindowText(title);
	SetDlgItemText(IDC_STATIC_PROCESS_TARGET,
		_T("远程主机：") + m_Address);

	m_ProcessList.SetExtendedStyle(
		m_ProcessList.GetExtendedStyle() | LVS_EX_FULLROWSELECT |
		LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
	m_ProcessList.InsertColumn(0, _T("PID"), LVCFMT_RIGHT, 75);
	m_ProcessList.InsertColumn(1, _T("进程名"), LVCFMT_LEFT, 175);
	m_ProcessList.InsertColumn(2, _T("映像路径"), LVCFMT_LEFT, 350);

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
				std::unique_ptr<ProcessDataChunk> chunk(new ProcessDataChunk());
				chunk->bytes.assign(data, data + length);
				if (::PostMessage(window, WM_PCREMOTE_PROCESS_DATA, 0,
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

void CRemoteProcessDlg::OnDestroy()
{
	if (m_Server != NULL)
		m_Server->SetReceiveHandler(CHPSocketServer::ReceiveHandler());
	CDialogEx::OnDestroy();
}

void CRemoteProcessDlg::OnSize(UINT type, int width, int height)
{
	CDialogEx::OnSize(type, width, height);
	if (type != SIZE_MINIMIZED)
		LayoutControls(width, height);
}

void CRemoteProcessDlg::OnRefresh()
{
	SetStatus(_T("正在读取进程列表..."));
	if (!SendRequest(static_cast<UINT>(
		pcremote_diag::Command::ProcessList)))
		SetStatus(_T("进程列表请求发送失败。"));
}

void CRemoteProcessDlg::OnTerminate()
{
	const int row = m_ProcessList.GetNextItem(-1, LVNI_SELECTED);
	if (row < 0)
	{
		SetStatus(_T("请先选择一个进程。"));
		return;
	}
	const DWORD processId = static_cast<DWORD>(
		m_ProcessList.GetItemData(row));
	CString prompt;
	prompt.Format(_T("确定结束进程 %s（PID %lu）？"),
		m_ProcessList.GetItemText(row, 1).GetString(), processId);
	if (MessageBox(prompt, _T("进程管理"),
		MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES)
		return;

	SetStatus(_T("正在结束进程..."));
	if (!SendRequest(static_cast<UINT>(
		pcremote_diag::Command::ProcessTerminate), &processId,
		sizeof(processId)))
		SetStatus(_T("结束进程请求发送失败。"));
}

bool CRemoteProcessDlg::SendRequest(UINT command, const void* payload,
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

LRESULT CRemoteProcessDlg::OnSocketData(WPARAM, LPARAM lParam)
{
	std::unique_ptr<ProcessDataChunk> chunk(
		reinterpret_cast<ProcessDataChunk*>(lParam));
	if (!chunk || chunk->bytes.empty())
		return 0;
	m_ReceiveBuffer.insert(m_ReceiveBuffer.end(), chunk->bytes.begin(),
		chunk->bytes.end());
	ProcessReceiveBuffer();
	return 0;
}

void CRemoteProcessDlg::ProcessReceiveBuffer()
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
			SetStatus(_T("收到无效的进程管理响应。"));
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
		else if (command == Command::ProcessList)
		{
			if (!ParseProcessList(payload, header.payloadLength))
				SetStatus(_T("进程列表数据格式无效。"));
		}
		else if (command == Command::ProcessTerminate)
		{
			SetStatus(Utf8ToCString(payload, header.payloadLength));
			OnRefresh();
		}
		m_ReceiveBuffer.erase(m_ReceiveBuffer.begin(),
			m_ReceiveBuffer.begin() + packetLength);
	}
}

bool CRemoteProcessDlg::ParseProcessList(const BYTE* payload, size_t length)
{
	using namespace pcremote_diag;
	if (payload == NULL || length < sizeof(std::uint32_t))
		return false;
	std::uint32_t count = 0;
	::CopyMemory(&count, payload, sizeof(count));
	size_t offset = sizeof(count);
	m_ProcessList.SetRedraw(FALSE);
	m_ProcessList.DeleteAllItems();
	for (std::uint32_t index = 0; index < count; ++index)
	{
		if (length - offset < sizeof(ProcessEntryHeader))
		{
			m_ProcessList.SetRedraw(TRUE);
			return false;
		}
		ProcessEntryHeader entry = {};
		::CopyMemory(&entry, payload + offset, sizeof(entry));
		offset += sizeof(entry);
		const size_t textLength =
			static_cast<size_t>(entry.nameLength) + entry.pathLength;
		if (textLength > length - offset)
		{
			m_ProcessList.SetRedraw(TRUE);
			return false;
		}

		CString processId;
		processId.Format(_T("%lu"), entry.processId);
		const CString name = Utf8ToCString(payload + offset,
			entry.nameLength);
		offset += entry.nameLength;
		const CString path = Utf8ToCString(payload + offset,
			entry.pathLength);
		offset += entry.pathLength;

		const int row = m_ProcessList.InsertItem(
			m_ProcessList.GetItemCount(), processId);
		m_ProcessList.SetItemText(row, 1, name);
		m_ProcessList.SetItemText(row, 2, path);
		m_ProcessList.SetItemData(row, entry.processId);
	}
	m_ProcessList.SetRedraw(TRUE);
	m_ProcessList.Invalidate();
	CString status;
	status.Format(_T("共 %u 个进程。"), count);
	SetStatus(status);
	return offset == length;
}

void CRemoteProcessDlg::SetStatus(const CString& text)
{
	SetDlgItemText(IDC_STATIC_PROCESS_STATUS, text);
}

void CRemoteProcessDlg::LayoutControls(int width, int height)
{
	if (m_ProcessList.GetSafeHwnd() == NULL || width <= 0 || height <= 0)
		return;
	const int margin = 12;
	const int top = 31;
	const int buttonHeight = 24;
	const int bottom = height - margin - buttonHeight;
	m_ProcessList.MoveWindow(margin, top, max(0, width - margin * 2),
		max(0, bottom - top - 10));
	if (CWnd* status = GetDlgItem(IDC_STATIC_PROCESS_STATUS))
		status->MoveWindow(margin, bottom, max(0, width - 300), buttonHeight);
	if (CWnd* refresh = GetDlgItem(IDC_BUTTON_PROCESS_REFRESH))
		refresh->MoveWindow(max(margin, width - 220), bottom, 64, buttonHeight);
	if (CWnd* terminate = GetDlgItem(IDC_BUTTON_PROCESS_TERMINATE))
		terminate->MoveWindow(max(margin, width - 150), bottom, 76, buttonHeight);
	if (CWnd* close = GetDlgItem(IDCANCEL))
		close->MoveWindow(max(margin, width - 68), bottom, 56, buttonHeight);
	if (CWnd* target = GetDlgItem(IDC_STATIC_PROCESS_TARGET))
		target->MoveWindow(margin, 10, max(0, width - margin * 2), 16);
}
