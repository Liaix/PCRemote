#include "stdafx.h"
#include "PCRemote.h"
#include "resource.h"
#include "RemoteTerminalDlg.h"
#include "include/HPSocketServer.h"
#include "../shared/DiagnosticProtocol.h"

#include <memory>
#include <string>

namespace
{
	constexpr UINT WM_PCREMOTE_TERMINAL_DATA = WM_APP + 104;

	struct TerminalDataChunk
	{
		std::vector<BYTE> bytes;
	};

	CString Utf8ToCString(const BYTE* data, int length)
	{
		if (data == NULL || length <= 0)
			return CString();
		const int chars = ::MultiByteToWideChar(CP_UTF8, 0,
			reinterpret_cast<LPCCH>(data), length, NULL, 0);
		if (chars <= 0)
			return CString(_T("[PCRemote] 响应文本解码失败。"));
		CString result;
		LPWSTR buffer = result.GetBuffer(chars);
		::MultiByteToWideChar(CP_UTF8, 0, reinterpret_cast<LPCCH>(data),
			length, buffer, chars);
		result.ReleaseBuffer(chars);
		return result;
	}

	std::string CStringToUtf8(const CString& text)
	{
		if (text.IsEmpty())
			return std::string();
		const int bytes = ::WideCharToMultiByte(CP_UTF8, 0, text.GetString(),
			text.GetLength(), NULL, 0, NULL, NULL);
		if (bytes <= 0)
			return std::string();
		std::string result(static_cast<size_t>(bytes), '\0');
		::WideCharToMultiByte(CP_UTF8, 0, text.GetString(), text.GetLength(),
			&result[0], bytes, NULL, NULL);
		return result;
	}
}

BEGIN_MESSAGE_MAP(CRemoteTerminalDlg, CDialogEx)
	ON_WM_SIZE()
	ON_WM_DESTROY()
	ON_BN_CLICKED(IDC_BUTTON_TERMINAL_SEND, &CRemoteTerminalDlg::OnSendCommand)
	ON_BN_CLICKED(IDC_BUTTON_TERMINAL_CLEAR, &CRemoteTerminalDlg::OnClearOutput)
	ON_MESSAGE(WM_CTLCOLOREDIT, &CRemoteTerminalDlg::OnControlColor)
	ON_MESSAGE(WM_CTLCOLORSTATIC, &CRemoteTerminalDlg::OnControlColor)
	ON_MESSAGE(WM_CTLCOLORDLG, &CRemoteTerminalDlg::OnDialogColor)
	ON_MESSAGE(WM_PCREMOTE_TERMINAL_DATA, &CRemoteTerminalDlg::OnSocketData)
END_MESSAGE_MAP()

CRemoteTerminalDlg::CRemoteTerminalDlg(const CString& address,
	ULONG_PTR connectionId, CHPSocketServer* server, CWnd* parent)
	: CDialogEx(IDD, parent),
	  m_Address(address),
	  m_ConnectionId(connectionId),
	  m_Server(server),
	  m_NextRequestId(1),
	  m_HistoryIndex(0)
{
	m_TerminalBrush.CreateSolidBrush(RGB(12, 12, 12));
}

void CRemoteTerminalDlg::DoDataExchange(CDataExchange* dataExchange)
{
	CDialogEx::DoDataExchange(dataExchange);
	DDX_Control(dataExchange, IDC_EDIT_TERMINAL_OUTPUT, m_Output);
	DDX_Control(dataExchange, IDC_EDIT_TERMINAL_COMMAND, m_Command);
}

BOOL CRemoteTerminalDlg::OnInitDialog()
{
	CDialogEx::OnInitDialog();

	CString title;
	title.Format(_T("远程终端 - %s"), m_Address.GetString());
	SetWindowText(title);

	SetDlgItemText(IDC_STATIC_TERMINAL_TARGET, _T("C:\\>"));

	m_TerminalFont.CreatePointFont(95, _T("Consolas"));
	m_Output.SetFont(&m_TerminalFont);
	m_Command.SetFont(&m_TerminalFont);
	if (CWnd* prompt = GetDlgItem(IDC_STATIC_TERMINAL_TARGET))
		prompt->SetFont(&m_TerminalFont);
	m_Output.ModifyStyle(WS_BORDER, 0);
	m_Output.ModifyStyleEx(WS_EX_CLIENTEDGE, 0);
	m_Command.ModifyStyle(WS_BORDER, 0);
	m_Command.ModifyStyleEx(WS_EX_CLIENTEDGE, 0);
	if (CWnd* send = GetDlgItem(IDC_BUTTON_TERMINAL_SEND))
		send->ShowWindow(SW_HIDE);
	if (CWnd* clear = GetDlgItem(IDC_BUTTON_TERMINAL_CLEAR))
		clear->ShowWindow(SW_HIDE);

	AppendOutput(_T("Microsoft Windows [版本 10.0]"));
	AppendOutput(_T("(c) Microsoft Corporation。保留所有权利。"));
	AppendOutput(_T(""));

	if (m_Server != NULL)
	{
		const HWND terminalWindow = GetSafeHwnd();
		const ULONG_PTR connectionId = m_ConnectionId;
		m_Server->SetReceiveHandler(
			[terminalWindow, connectionId](CHPSocketServer::ConnectionId id,
				const BYTE* data, int length)
			{
				if (id != connectionId || data == NULL || length <= 0 ||
					!::IsWindow(terminalWindow))
					return;
				std::unique_ptr<TerminalDataChunk> chunk(new TerminalDataChunk());
				chunk->bytes.assign(data, data + length);
				if (::PostMessage(terminalWindow, WM_PCREMOTE_TERMINAL_DATA, 0,
					reinterpret_cast<LPARAM>(chunk.get())))
					chunk.release();
			});
	}

	CRect client;
	GetClientRect(&client);
	LayoutControls(client.Width(), client.Height());
	m_Command.SetFocus();
	return FALSE;
}

BOOL CRemoteTerminalDlg::PreTranslateMessage(MSG* message)
{
	if (message != NULL && message->message == WM_KEYDOWN &&
		message->hwnd == m_Command.GetSafeHwnd() &&
		(message->wParam == VK_UP || message->wParam == VK_DOWN))
	{
		const size_t historySize = m_CommandHistory.size();
		if (historySize == 0)
			return TRUE;
		if (m_HistoryIndex > historySize)
			m_HistoryIndex = historySize;

		if (message->wParam == VK_UP)
		{
			if (m_HistoryIndex == historySize)
				m_Command.GetWindowText(m_HistoryDraft);
			if (m_HistoryIndex > 0)
				--m_HistoryIndex;
		}
		else if (m_HistoryIndex < historySize)
		{
			++m_HistoryIndex;
		}

		const CString text = m_HistoryIndex < historySize
			? m_CommandHistory[m_HistoryIndex] : m_HistoryDraft;
		m_Command.SetWindowText(text);
		m_Command.SetSel(text.GetLength(), text.GetLength());
		return TRUE;
	}
	return CDialogEx::PreTranslateMessage(message);
}

void CRemoteTerminalDlg::AppendOutput(const CString& text)
{
	if (m_Output.GetSafeHwnd() == NULL)
		return;

	const int end = m_Output.GetWindowTextLength();
	m_Output.SetSel(end, end);
	if (end > 0)
		m_Output.ReplaceSel(_T("\r\n"));
	m_Output.ReplaceSel(text);
	m_Output.LineScroll(m_Output.GetLineCount());
}

void CRemoteTerminalDlg::OnSendCommand()
{
	CString command;
	m_Command.GetWindowText(command);
	command.Trim();
	if (command.IsEmpty())
		return;

	if (m_CommandHistory.empty() ||
		m_CommandHistory.back().Compare(command) != 0)
	{
		m_CommandHistory.push_back(command);
		if (m_CommandHistory.size() > 100)
			m_CommandHistory.erase(m_CommandHistory.begin());
	}
	m_HistoryIndex = m_CommandHistory.size();
	m_HistoryDraft.Empty();

	AppendOutput(_T("C:\\>") + command);
	m_Command.SetWindowText(_T(""));

	if (command.CompareNoCase(_T("clear")) == 0 ||
		command.CompareNoCase(_T("cls")) == 0)
	{
		OnClearOutput();
	}
	else if (command.CompareNoCase(_T("help")) == 0)
	{
		AppendOutput(_T("可执行标准 Windows CMD 命令。"));
		AppendOutput(_T("界面命令：help、status、clear、cls"));
	}
	else if (command.CompareNoCase(_T("status")) == 0)
	{
		CString status;
		status.Format(_T("会话已关联：%s（连接 ID：%Iu）"),
			m_Address.GetString(), m_ConnectionId);
		AppendOutput(status);
	}
	else
	{
		if (!SendShellCommand(command))
			AppendOutput(_T("[PCRemote] 命令请求发送失败。"));
	}

	m_Command.SetFocus();
}

void CRemoteTerminalDlg::OnClearOutput()
{
	m_Output.SetWindowText(_T(""));
}

void CRemoteTerminalDlg::OnOK()
{
	OnSendCommand();
}

void CRemoteTerminalDlg::OnSize(UINT type, int width, int height)
{
	CDialogEx::OnSize(type, width, height);
	if (type != SIZE_MINIMIZED)
		LayoutControls(width, height);
}

void CRemoteTerminalDlg::OnDestroy()
{
	if (m_Server != NULL)
		m_Server->SetReceiveHandler(CHPSocketServer::ReceiveHandler());
	CDialogEx::OnDestroy();
}

bool CRemoteTerminalDlg::SendShellCommand(const CString& command)
{
	if (m_Server == NULL || m_ConnectionId == 0)
		return false;

	const std::string payload = CStringToUtf8(command);
	if (payload.empty() || payload.size() > pcremote_diag::kMaxPayloadLength)
		return false;
	const pcremote_diag::PacketHeader header = pcremote_diag::MakeHeader(
		pcremote_diag::PacketType::Request, m_NextRequestId++,
		pcremote_diag::Command::Shell,
		static_cast<std::uint32_t>(payload.size()));
	std::vector<BYTE> packet(sizeof(header) + payload.size());
	::CopyMemory(packet.data(), &header, sizeof(header));
	::CopyMemory(packet.data() + sizeof(header), payload.data(), payload.size());
	return m_Server->Send(m_ConnectionId,
		packet.data(), static_cast<int>(packet.size()));
}

LRESULT CRemoteTerminalDlg::OnSocketData(WPARAM, LPARAM lParam)
{
	std::unique_ptr<TerminalDataChunk> chunk(
		reinterpret_cast<TerminalDataChunk*>(lParam));
	if (!chunk || chunk->bytes.empty())
		return 0;

	m_ReceiveBuffer.insert(m_ReceiveBuffer.end(),
		chunk->bytes.begin(), chunk->bytes.end());
	ProcessReceiveBuffer();
	return 0;
}

void CRemoteTerminalDlg::ProcessReceiveBuffer()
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
			AppendOutput(_T("[PCRemote] 收到无效的终端响应。"));
			return;
		}

		const size_t packetLength = sizeof(PacketHeader) + header.payloadLength;
		if (m_ReceiveBuffer.size() < packetLength)
			return;

		const BYTE* payload = m_ReceiveBuffer.data() + sizeof(PacketHeader);
		CString text = Utf8ToCString(payload,
			static_cast<int>(header.payloadLength));
		if (header.status != 0)
			text = _T("[PCRemote] 命令执行失败：") + text;
		AppendOutput(text);
		m_ReceiveBuffer.erase(m_ReceiveBuffer.begin(),
			m_ReceiveBuffer.begin() + packetLength);
	}
}

void CRemoteTerminalDlg::LayoutControls(int width, int height)
{
	if (m_Output.GetSafeHwnd() == NULL || width <= 0 || height <= 0)
		return;

	const int margin = 12;
	const int promptWidth = 36;
	const int commandHeight = 25;
	const int commandTop = max(60, height - commandHeight);

	if (CWnd* target = GetDlgItem(IDC_STATIC_TERMINAL_TARGET))
		target->MoveWindow(margin, commandTop + 3, promptWidth, commandHeight - 3);
	m_Output.MoveWindow(margin, margin, max(0, width - margin * 2),
		max(0, commandTop - margin));
	m_Command.MoveWindow(margin + promptWidth, commandTop,
		max(0, width - margin * 2 - promptWidth), commandHeight);
}

LRESULT CRemoteTerminalDlg::OnControlColor(WPARAM wParam, LPARAM)
{
	HDC dc = reinterpret_cast<HDC>(wParam);
	::SetTextColor(dc, RGB(204, 204, 204));
	::SetBkColor(dc, RGB(12, 12, 12));
	::SetBkMode(dc, OPAQUE);
	return reinterpret_cast<LRESULT>(m_TerminalBrush.GetSafeHandle());
}

LRESULT CRemoteTerminalDlg::OnDialogColor(WPARAM wParam, LPARAM)
{
	HDC dc = reinterpret_cast<HDC>(wParam);
	::SetBkColor(dc, RGB(12, 12, 12));
	return reinterpret_cast<LRESULT>(m_TerminalBrush.GetSafeHandle());
}
