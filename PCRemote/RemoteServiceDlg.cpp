#include "stdafx.h"
#include "PCRemote.h"
#include "resource.h"
#include "RemoteServiceDlg.h"
#include "include/HPSocketServer.h"
#include "../shared/DiagnosticProtocol.h"

#include <winsvc.h>
#include <climits>
#include <memory>
#include <string>

namespace
{
	constexpr UINT WM_PCREMOTE_SERVICE_DATA = WM_APP + 107;

	struct ServiceDataChunk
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

	std::string CStringToUtf8(const CString& text)
	{
		if (text.IsEmpty())
			return std::string();
		const int bytes = ::WideCharToMultiByte(CP_UTF8, 0,
			text.GetString(), text.GetLength(), NULL, 0, NULL, NULL);
		if (bytes <= 0)
			return std::string();
		std::string result(static_cast<size_t>(bytes), '\0');
		::WideCharToMultiByte(CP_UTF8, 0, text.GetString(),
			text.GetLength(), &result[0], bytes, NULL, NULL);
		return result;
	}

	LPCTSTR ServiceStateText(DWORD state)
	{
		switch (state)
		{
		case SERVICE_STOPPED: return _T("已停止");
		case SERVICE_START_PENDING: return _T("正在启动");
		case SERVICE_STOP_PENDING: return _T("正在停止");
		case SERVICE_RUNNING: return _T("运行中");
		case SERVICE_CONTINUE_PENDING: return _T("正在继续");
		case SERVICE_PAUSE_PENDING: return _T("正在暂停");
		case SERVICE_PAUSED: return _T("已暂停");
		default: return _T("未知");
		}
	}
}

BEGIN_MESSAGE_MAP(CRemoteServiceDlg, CDialogEx)
	ON_WM_DESTROY()
	ON_WM_SIZE()
	ON_BN_CLICKED(IDC_BUTTON_SERVICE_REFRESH, &CRemoteServiceDlg::OnRefresh)
	ON_BN_CLICKED(IDC_BUTTON_SERVICE_START, &CRemoteServiceDlg::OnStartService)
	ON_BN_CLICKED(IDC_BUTTON_SERVICE_STOP, &CRemoteServiceDlg::OnStopService)
	ON_MESSAGE(WM_PCREMOTE_SERVICE_DATA, &CRemoteServiceDlg::OnSocketData)
END_MESSAGE_MAP()

CRemoteServiceDlg::CRemoteServiceDlg(const CString& address,
	ULONG_PTR connectionId, CHPSocketServer* server, CWnd* parent)
	: CDialogEx(IDD, parent),
	  m_Address(address),
	  m_ConnectionId(connectionId),
	  m_Server(server),
	  m_NextRequestId(1)
{
}

void CRemoteServiceDlg::DoDataExchange(CDataExchange* dataExchange)
{
	CDialogEx::DoDataExchange(dataExchange);
	DDX_Control(dataExchange, IDC_LIST_SERVICE, m_ServiceList);
}

BOOL CRemoteServiceDlg::OnInitDialog()
{
	CDialogEx::OnInitDialog();
	CString title;
	title.Format(_T("服务管理 - %s"), m_Address.GetString());
	SetWindowText(title);
	SetDlgItemText(IDC_STATIC_SERVICE_TARGET,
		_T("远程主机：") + m_Address);
	m_ServiceList.SetExtendedStyle(
		m_ServiceList.GetExtendedStyle() | LVS_EX_FULLROWSELECT |
		LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
	m_ServiceList.InsertColumn(0, _T("服务名"), LVCFMT_LEFT, 160);
	m_ServiceList.InsertColumn(1, _T("显示名"), LVCFMT_LEFT, 225);
	m_ServiceList.InsertColumn(2, _T("状态"), LVCFMT_LEFT, 80);
	m_ServiceList.InsertColumn(3, _T("PID"), LVCFMT_RIGHT, 65);
	m_ServiceList.InsertColumn(4, _T("类型"), LVCFMT_LEFT, 110);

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
				std::unique_ptr<ServiceDataChunk> chunk(new ServiceDataChunk());
				chunk->bytes.assign(data, data + length);
				if (::PostMessage(window, WM_PCREMOTE_SERVICE_DATA, 0,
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

void CRemoteServiceDlg::OnDestroy()
{
	if (m_Server != NULL)
		m_Server->SetReceiveHandler(CHPSocketServer::ReceiveHandler());
	CDialogEx::OnDestroy();
}

void CRemoteServiceDlg::OnSize(UINT type, int width, int height)
{
	CDialogEx::OnSize(type, width, height);
	if (type != SIZE_MINIMIZED)
		LayoutControls(width, height);
}

void CRemoteServiceDlg::OnRefresh()
{
	SetStatus(_T("正在读取服务列表..."));
	if (!SendRequest(static_cast<UINT>(
		pcremote_diag::Command::ServiceList)))
		SetStatus(_T("服务列表请求发送失败。"));
}

void CRemoteServiceDlg::OnStartService()
{
	SendServiceAction(static_cast<UINT>(
		pcremote_diag::Command::ServiceStart), _T("启动"), false);
}

void CRemoteServiceDlg::OnStopService()
{
	SendServiceAction(static_cast<UINT>(
		pcremote_diag::Command::ServiceStop), _T("停止"), true);
}

void CRemoteServiceDlg::SendServiceAction(UINT command,
	LPCTSTR actionText, bool confirm)
{
	CString serviceName;
	CString displayName;
	if (!GetSelectedService(serviceName, displayName))
	{
		SetStatus(_T("请先选择一个服务。"));
		return;
	}
	if (confirm)
	{
		CString prompt;
		prompt.Format(_T("确定停止服务“%s”（%s）？"),
			displayName.GetString(), serviceName.GetString());
		if (MessageBox(prompt, _T("服务管理"),
			MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES)
			return;
	}
	const std::string payload = CStringToUtf8(serviceName);
	if (payload.empty())
	{
		SetStatus(_T("服务名称编码失败。"));
		return;
	}
	CString status;
	status.Format(_T("正在%s服务 %s..."), actionText,
		serviceName.GetString());
	SetStatus(status);
	if (!SendRequest(command, payload.data(),
		static_cast<UINT>(payload.size())))
		SetStatus(_T("服务操作请求发送失败。"));
}

bool CRemoteServiceDlg::GetSelectedService(CString& serviceName,
	CString& displayName) const
{
	const int row = m_ServiceList.GetNextItem(-1, LVNI_SELECTED);
	if (row < 0)
		return false;
	const size_t index = static_cast<size_t>(
		m_ServiceList.GetItemData(row));
	if (index >= m_ServiceNames.size())
		return false;
	serviceName = m_ServiceNames[index];
	displayName = m_ServiceList.GetItemText(row, 1);
	return true;
}

bool CRemoteServiceDlg::SendRequest(UINT command, const void* payload,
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

LRESULT CRemoteServiceDlg::OnSocketData(WPARAM, LPARAM lParam)
{
	std::unique_ptr<ServiceDataChunk> chunk(
		reinterpret_cast<ServiceDataChunk*>(lParam));
	if (!chunk || chunk->bytes.empty())
		return 0;
	m_ReceiveBuffer.insert(m_ReceiveBuffer.end(), chunk->bytes.begin(),
		chunk->bytes.end());
	ProcessReceiveBuffer();
	return 0;
}

void CRemoteServiceDlg::ProcessReceiveBuffer()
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
			SetStatus(_T("收到无效的服务管理响应。"));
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
		else if (command == Command::ServiceList)
		{
			if (!ParseServiceList(payload, header.payloadLength))
				SetStatus(_T("服务列表数据格式无效。"));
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

bool CRemoteServiceDlg::ParseServiceList(const BYTE* payload, size_t length)
{
	using namespace pcremote_diag;
	if (payload == NULL || length < sizeof(std::uint32_t))
		return false;
	std::uint32_t count = 0;
	::CopyMemory(&count, payload, sizeof(count));
	size_t offset = sizeof(count);
	m_ServiceList.SetRedraw(FALSE);
	m_ServiceList.DeleteAllItems();
	m_ServiceNames.clear();
	for (std::uint32_t index = 0; index < count; ++index)
	{
		if (length - offset < sizeof(ServiceEntryHeader))
		{
			m_ServiceList.SetRedraw(TRUE);
			return false;
		}
		ServiceEntryHeader entry = {};
		::CopyMemory(&entry, payload + offset, sizeof(entry));
		offset += sizeof(entry);
		const size_t textLength =
			static_cast<size_t>(entry.nameLength) + entry.displayNameLength;
		if (textLength > length - offset)
		{
			m_ServiceList.SetRedraw(TRUE);
			return false;
		}
		const CString name = Utf8ToCString(payload + offset,
			entry.nameLength);
		offset += entry.nameLength;
		const CString displayName = Utf8ToCString(payload + offset,
			entry.displayNameLength);
		offset += entry.displayNameLength;
		CString processId;
		processId.Format(_T("%u"), entry.processId);
		const CString type = (entry.serviceType & SERVICE_INTERACTIVE_PROCESS)
			? _T("交互服务") : _T("Win32 服务");
		const int row = m_ServiceList.InsertItem(
			m_ServiceList.GetItemCount(), name);
		m_ServiceList.SetItemText(row, 1, displayName);
		m_ServiceList.SetItemText(row, 2,
			ServiceStateText(entry.currentState));
		m_ServiceList.SetItemText(row, 3, processId);
		m_ServiceList.SetItemText(row, 4, type);
		m_ServiceNames.push_back(name);
		m_ServiceList.SetItemData(row,
			static_cast<DWORD_PTR>(m_ServiceNames.size() - 1));
	}
	m_ServiceList.SetRedraw(TRUE);
	m_ServiceList.Invalidate();
	CString status;
	status.Format(_T("共 %u 个服务。"), count);
	SetStatus(status);
	return offset == length;
}

void CRemoteServiceDlg::SetStatus(const CString& text)
{
	SetDlgItemText(IDC_STATIC_SERVICE_STATUS, text);
}

void CRemoteServiceDlg::LayoutControls(int width, int height)
{
	if (m_ServiceList.GetSafeHwnd() == NULL || width <= 0 || height <= 0)
		return;
	const int margin = 12;
	const int top = 31;
	const int buttonHeight = 24;
	const int bottom = height - margin - buttonHeight;
	m_ServiceList.MoveWindow(margin, top, max(0, width - margin * 2),
		max(0, bottom - top - 10));
	if (CWnd* status = GetDlgItem(IDC_STATIC_SERVICE_STATUS))
		status->MoveWindow(margin, bottom, max(0, width - 300), buttonHeight);
	const int right = width - margin;
	if (CWnd* close = GetDlgItem(IDCANCEL))
		close->MoveWindow(right - 56, bottom, 56, buttonHeight);
	if (CWnd* stop = GetDlgItem(IDC_BUTTON_SERVICE_STOP))
		stop->MoveWindow(right - 120, bottom, 58, buttonHeight);
	if (CWnd* start = GetDlgItem(IDC_BUTTON_SERVICE_START))
		start->MoveWindow(right - 184, bottom, 58, buttonHeight);
	if (CWnd* refresh = GetDlgItem(IDC_BUTTON_SERVICE_REFRESH))
		refresh->MoveWindow(right - 248, bottom, 58, buttonHeight);
	if (CWnd* target = GetDlgItem(IDC_STATIC_SERVICE_TARGET))
		target->MoveWindow(margin, 10, max(0, width - margin * 2), 16);
}
