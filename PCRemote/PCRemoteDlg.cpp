// PCRemoteDlg.cpp : 实现文件
//

#include "stdafx.h"
#include "PCRemote.h"
#include "PCRemoteDlg.h"
#include "afxdialogex.h"
#include "resource.h"
#include "BalloonToolbar.h"
#include "include/HPSocketServer.h"
#include "SettingsDlg.h"
#include "ServerBuilderDlg.h"
#include "RemoteTerminalDlg.h"
#include "RemoteDesktopDlg.h"
#include "RemoteFileDlg.h"
#include "RemoteProcessDlg.h"
#include "RemoteServiceDlg.h"
#include "RemoteRegistryDlg.h"
#include "RemoteWindowDlg.h"
#include "RemoteAudioDlg.h"
#include "RemoteVideoDlg.h"
#include "RemoteSystemInfoDlg.h"
#include "RemoteKeyboardLogDlg.h"
#include "DownloadManagerDlg.h"
#include "../shared/DiagnosticProtocol.h"

#include "DuiHost.h"
#include "DuiAnimation.h"
#include "DuiNotify.h"
#include "Controls/List/DuiTab.h"
#include "Controls/List/DuiMenu.h"
#include <shellapi.h>
#include <iphlpapi.h>
#include <climits>
#include <memory>

#pragma comment(lib, "iphlpapi.lib")

namespace
{
	constexpr UINT WM_PCREMOTE_CLIENT_SUMMARY_DATA = WM_APP + 116;

	struct ClientSummaryChunk
	{
		ULONG_PTR connectionId;
		std::vector<BYTE> bytes;
	};

	CString Utf8SummaryText(const BYTE* data, size_t length)
	{
		if (data == NULL || length == 0 || length > INT_MAX)
			return CString();
		const int chars = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
			reinterpret_cast<LPCCH>(data), static_cast<int>(length), NULL, 0);
		if (chars <= 0)
			return CString();
		CString result;
		LPWSTR buffer = result.GetBuffer(chars);
		::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
			reinterpret_cast<LPCCH>(data), static_cast<int>(length), buffer, chars);
		result.ReleaseBuffer(chars);
		return result;
	}

	CString FormatSummaryBytes(ULONGLONG bytes)
	{
		CString text;
		if (bytes >= 1024ull * 1024 * 1024)
			text.Format(_T("%.1f GB"), static_cast<double>(bytes) /
				(1024.0 * 1024 * 1024));
		else if (bytes >= 1024ull * 1024)
			text.Format(_T("%.1f MB"), static_cast<double>(bytes) /
				(1024.0 * 1024));
		else
			text.Format(_T("%llu B"), bytes);
		return text;
	}

	CString FormatNetworkSpeed(ULONGLONG bitsPerSecond)
	{
		CString text;
		if (bitsPerSecond >= 1000ull * 1000 * 1000)
			text.Format(_T("%.1f Gbps"), static_cast<double>(bitsPerSecond) /
				(1000.0 * 1000 * 1000));
		else if (bitsPerSecond >= 1000ull * 1000)
			text.Format(_T("%.0f Mbps"), static_cast<double>(bitsPerSecond) /
				(1000.0 * 1000));
		else if (bitsPerSecond >= 1000)
			text.Format(_T("%.0f Kbps"), static_cast<double>(bitsPerSecond) / 1000.0);
		else
			text = bitsPerSecond == 0 ? _T("未知") : _T("< 1 Kbps");
		return text;
	}

	CString NetworkRegion(const CString& address)
	{
		if (address == _T("127.0.0.1") || address == _T("::1"))
			return _T("本机 / 回环");
		if (address.Left(3) == _T("10.") ||
			address.Left(8) == _T("192.168."))
			return _T("局域网");
		if (address.Left(4) == _T("172."))
		{
			const int secondDot = address.Find(_T('.'), 4);
			const int second = secondDot > 4 ? _ttoi(address.Mid(4,
				secondDot - 4)) : 0;
			if (second >= 16 && second <= 31)
				return _T("局域网");
		}
		return _T("远程网络");
	}

	LPCTSTR ArchitectureText(DWORD architecture)
	{
		if (architecture == PROCESSOR_ARCHITECTURE_AMD64) return _T("x64");
		if (architecture == PROCESSOR_ARCHITECTURE_INTEL) return _T("x86");
		if (architecture == PROCESSOR_ARCHITECTURE_ARM64) return _T("ARM64");
		return _T("未知架构");
	}

	CString ListeningProcessDescription(USHORT port)
	{
		ULONG bytes = 0;
		DWORD result = ::GetExtendedTcpTable(NULL, &bytes, FALSE, AF_INET,
			TCP_TABLE_OWNER_PID_LISTENER, 0);
		if (result != ERROR_INSUFFICIENT_BUFFER || bytes == 0)
			return CString();
		std::vector<BYTE> storage(bytes);
		PMIB_TCPTABLE_OWNER_PID table =
			reinterpret_cast<PMIB_TCPTABLE_OWNER_PID>(storage.data());
		result = ::GetExtendedTcpTable(table, &bytes, FALSE, AF_INET,
			TCP_TABLE_OWNER_PID_LISTENER, 0);
		if (result != NO_ERROR) return CString();
		for (DWORD index = 0; index < table->dwNumEntries; ++index)
		{
			const MIB_TCPROW_OWNER_PID& row = table->table[index];
			if (::ntohs(static_cast<u_short>(row.dwLocalPort)) != port)
				continue;
			CString processName(_T("未知进程"));
			HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,
				FALSE, row.dwOwningPid);
			if (process != NULL)
			{
				wchar_t path[32768] = {};
				DWORD pathLength = _countof(path);
				if (::QueryFullProcessImageNameW(process, 0, path, &pathLength))
				{
					const wchar_t* slash = ::wcsrchr(path, L'\\');
					processName = slash == NULL ? path : slash + 1;
				}
				::CloseHandle(process);
			}
			IN_ADDR address = {};
			address.S_un.S_addr = row.dwLocalAddr;
			CString addressText;
			addressText.Format(_T("%u.%u.%u.%u"),
				address.S_un.S_un_b.s_b1, address.S_un.S_un_b.s_b2,
				address.S_un.S_un_b.s_b3, address.S_un.S_un_b.s_b4);
			CString description;
			description.Format(_T("占用者：%s (PID %lu)，监听 %s:%u"),
				processName.GetString(), row.dwOwningPid,
				addressText.GetString(), port);
			return description;
		}
		return CString();
	}

	CString BuildListenFailureMessage(USHORT port, const CString& socketError)
	{
		CString message;
		message.Format(_T("PCRemote 无法监听 TCP 端口 %u。\r\n\r\n%s"),
			port, socketError.GetString());
		const CString owner = ListeningProcessDescription(port);
		if (!owner.IsEmpty()) message += _T("\r\n") + owner;
		message += _T("\r\n\r\n客户端当前无法上线。请结束占用进程，或在参数设置和 FRP local_port 中改用同一个空闲端口。");
		return message;
	}
}

#ifdef _DEBUG
#define new DEBUG_NEW
#endif

// 用于应用程序“关于”菜单项的 CAboutDlg 对话框

class CAboutDlg : public CDialogEx
{
public:
	CAboutDlg();

// 对话框数据
	enum { IDD = IDD_ABOUTBOX };

	protected:
	virtual void DoDataExchange(CDataExchange* pDX);    // DDX/DDV 支持

// 实现
protected:
	DECLARE_MESSAGE_MAP()
};

CAboutDlg::CAboutDlg() : CDialogEx(CAboutDlg::IDD)
{
}

void CAboutDlg::DoDataExchange(CDataExchange* pDX)
{
	CDialogEx::DoDataExchange(pDX);
}

BEGIN_MESSAGE_MAP(CAboutDlg, CDialogEx)
END_MESSAGE_MAP()


// CPCRemoteDlg 对话框




CPCRemoteDlg::CPCRemoteDlg(CWnd* pParent /*=NULL*/)
	: CDialogEx(CPCRemoteDlg::IDD, pParent),
	  m_AnimatedToolbar(NULL),
	  m_BalloonCategoryTab(NULL),
	  m_BalloonLogTab(NULL),
	  m_ContextRow(-1),
	  m_TrayIconAdded(false)
{
	m_hIcon = AfxGetApp()->LoadIcon(IDR_MAINFRAME);
}

CPCRemoteDlg::~CPCRemoteDlg()
{
	balloonwjui::DuiAnimMgr::Inst().Clear();
}

void CPCRemoteDlg::DoDataExchange(CDataExchange* pDX)
{
	CDialogEx::DoDataExchange(pDX);
	DDX_Control(pDX, IDC_ONLINE, m_CList_Online);
	DDX_Control(pDX, IDC_MESSAGE, m_CList_Message);
}

BEGIN_MESSAGE_MAP(CPCRemoteDlg, CDialogEx)
	ON_WM_SYSCOMMAND()
	ON_WM_PAINT()
	ON_WM_QUERYDRAGICON()
	ON_WM_SIZE()
	ON_WM_GETMINMAXINFO()
	ON_WM_TIMER()
	ON_WM_DESTROY()
	ON_MESSAGE(WM_DUI_NOTIFY, &CPCRemoteDlg::OnDuiNotify)
	ON_MESSAGE(WM_PCREMOTE_HPSOCKET_EVENT, &CPCRemoteDlg::OnHPSocketEvent)
	ON_MESSAGE(WM_PCREMOTE_CLIENT_SUMMARY_DATA, &CPCRemoteDlg::OnClientSummaryData)
	ON_MESSAGE(WM_TRAY_ICON, &CPCRemoteDlg::OnTrayIcon)
	ON_NOTIFY(NM_RCLICK, IDC_ONLINE, &CPCRemoteDlg::OnOnlineRightClick)
	ON_COMMAND(ID_CONTEXT_TERMINAL, &CPCRemoteDlg::OnContextTerminal)
	ON_COMMAND(ID_CONTEXT_SYSTEM, &CPCRemoteDlg::OnContextSystemInfo)
	ON_COMMAND(ID_DOWNLOAD_MANAGER, &CPCRemoteDlg::OnDownloadManager)
	ON_COMMAND(ID_CONTEXT_KEYBOARD, &CPCRemoteDlg::OnContextKeyboardLog)
	ON_COMMAND(ID_CONTEXT_PROCESS, &CPCRemoteDlg::OnContextProcess)
	ON_COMMAND(ID_CONTEXT_WINDOW, &CPCRemoteDlg::OnContextWindow)
	ON_COMMAND(ID_CONTEXT_DESKTOP, &CPCRemoteDlg::OnContextDesktop)
	ON_COMMAND(ID_CONTEXT_BACKGROUND, &CPCRemoteDlg::OnContextBackground)
	ON_COMMAND(ID_CONTEXT_FILE, &CPCRemoteDlg::OnContextFile)
	ON_COMMAND(ID_CONTEXT_VOICE, &CPCRemoteDlg::OnContextVoice)
	ON_COMMAND(ID_CONTEXT_VIDEO, &CPCRemoteDlg::OnContextVideo)
	ON_COMMAND(ID_CONTEXT_SERVICE, &CPCRemoteDlg::OnContextService)
	ON_COMMAND(ID_CONTEXT_REGISTRY, &CPCRemoteDlg::OnContextRegistry)
	ON_COMMAND(ID_CONTEXT_DISCONNECT, &CPCRemoteDlg::OnContextDisconnect)
	ON_COMMAND(ID_MENU_EXIT, &CPCRemoteDlg::OnMenuExit)
	ON_COMMAND(ID_MENU_SETTINGS, &CPCRemoteDlg::OnMenuSettings)
	ON_COMMAND(ID_MENU_BUILD_SERVER, &CPCRemoteDlg::OnBuildServer)
	ON_COMMAND(ID_MENU_ABOUT, &CPCRemoteDlg::OnMenuAbout)
	ON_COMMAND(ID_TRAY_SHOW, &CPCRemoteDlg::OnTrayShow)
	ON_COMMAND(ID_TRAY_EXIT, &CPCRemoteDlg::OnTrayExit)
END_MESSAGE_MAP()


// CPCRemoteDlg 消息处理程序

BOOL CPCRemoteDlg::OnInitDialog()
{
	CDialogEx::OnInitDialog();

	// 将“关于...”菜单项添加到系统菜单中。

	// IDM_ABOUTBOX 必须在系统命令范围内。
	ASSERT((IDM_ABOUTBOX & 0xFFF0) == IDM_ABOUTBOX);
	ASSERT(IDM_ABOUTBOX < 0xF000);

	::CMenu* pSysMenu = GetSystemMenu(FALSE);
	if (pSysMenu != NULL)
	{
		BOOL bNameValid;
		CString strAboutMenu;
		bNameValid = strAboutMenu.LoadString(IDS_ABOUTBOX);
		ASSERT(bNameValid);
		if (!strAboutMenu.IsEmpty())
		{
			pSysMenu->AppendMenu(MF_SEPARATOR);
			pSysMenu->AppendMenu(MF_STRING, IDM_ABOUTBOX, strAboutMenu);
		}
	}

	// 设置此对话框的图标。当应用程序主窗口不是对话框时，框架将自动
	//  执行此操作
	SetIcon(m_hIcon, TRUE);			// 设置大图标
	SetIcon(m_hIcon, FALSE);		// 设置小图标

	SetWindowText(_T("远程协助管理端"));
	CreateMainMenu();
	SetWindowPos(NULL, 0, 0, 980, 600, SWP_NOMOVE | SWP_NOZORDER);
	CenterWindow();

	CreateBalloonUi();

	CRect emptyRect(0, 0, 0, 0);
	m_StatusBar.Create(WS_CHILD | WS_VISIBLE | CCS_BOTTOM | SBARS_SIZEGRIP,
		emptyRect, this, IDC_STATUSBAR);
	m_StatusBar.SetFont(GetFont());

	// 上线列表控件表头
	m_CList_Online.ModifyStyle(0, LVS_SHOWSELALWAYS);
	m_CList_Online.SetExtendedStyle(LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES |
		LVS_EX_DOUBLEBUFFER | LVS_EX_CHECKBOXES | LVS_EX_HEADERDRAGDROP);
	m_CList_Online.InsertColumn(0, _T("选择"), LVCFMT_LEFT, 42);
	m_CList_Online.InsertColumn(1, _T("IP地址信息"), LVCFMT_LEFT, 110);
	m_CList_Online.InsertColumn(2, _T("所在区域"), LVCFMT_LEFT, 120);
	m_CList_Online.InsertColumn(3, _T("软件版本"), LVCFMT_LEFT, 95);
	m_CList_Online.InsertColumn(4, _T("计算机名"), LVCFMT_LEFT, 120);
	m_CList_Online.InsertColumn(5, _T("操作系统"), LVCFMT_LEFT, 180);
	m_CList_Online.InsertColumn(6, _T("CPU频率"), LVCFMT_LEFT, 120);
	m_CList_Online.InsertColumn(7, _T("内存"), LVCFMT_LEFT, 85);
	m_CList_Online.InsertColumn(8, _T("硬盘"), LVCFMT_LEFT, 85);
	m_CList_Online.InsertColumn(9, _T("摄像头"), LVCFMT_LEFT, 75);
	m_CList_Online.InsertColumn(10, _T("网速"), LVCFMT_LEFT, 80);
	m_CList_Online.InsertColumn(11, _T("备注"), LVCFMT_LEFT, 115);

	// 信息日志列表控件表头
	m_CList_Message.SetExtendedStyle(LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
	m_CList_Message.InsertColumn(0, _T("信息类型"), LVCFMT_LEFT, 70);
	m_CList_Message.InsertColumn(1, _T("时间"), LVCFMT_LEFT, 140);
	m_CList_Message.InsertColumn(2, _T("信息"), LVCFMT_LEFT, 700);

	m_Settings = CIniSettings::Load();
	m_HPSocketServer.reset(new CHPSocketServer(GetSafeHwnd()));
	{
		const HWND window = GetSafeHwnd();
		m_HPSocketServer->SetObserverReceiveHandler(
			[window](CHPSocketServer::ConnectionId connectionId,
				const BYTE* data, int length)
			{
				if (data == NULL || length <= 0 || !::IsWindow(window))
					return;
				std::unique_ptr<ClientSummaryChunk> chunk(new ClientSummaryChunk());
				chunk->connectionId = connectionId;
				chunk->bytes.assign(data, data + length);
				if (::PostMessage(window, WM_PCREMOTE_CLIENT_SUMMARY_DATA, 0,
					reinterpret_cast<LPARAM>(chunk.get())))
					chunk.release();
			});
	}
	const bool serverStarted = m_HPSocketServer->Start(_T("0.0.0.0"),
		static_cast<USHORT>(m_Settings.listenPort), m_Settings.maxConnections);
	const int serverLogRow = m_CList_Message.InsertItem(0,
		serverStarted ? _T("执行成功") : _T("执行失败"));
	m_CList_Message.SetItemText(serverLogRow, 1,
		CTime::GetCurrentTime().Format(_T("%H:%M:%S")));
	CString serverMessage;
	if (serverStarted)
		serverMessage.Format(_T("Winsock 启动成功，正在监听端口 %u，最大连接数 %u..."),
			m_Settings.listenPort, m_Settings.maxConnections);
	else
		serverMessage.Format(_T("Winsock 启动失败：%s"),
			m_HPSocketServer->GetLastErrorText().GetString());
	m_CList_Message.SetItemText(serverLogRow, 2, serverMessage);

	CRect clientRect;
	GetClientRect(&clientRect);
	LayoutControls(clientRect.Width(), clientRect.Height());
	if (!serverStarted)
	{
		const CString listenFailure = BuildListenFailureMessage(
			static_cast<USHORT>(m_Settings.listenPort),
			m_HPSocketServer->GetLastErrorText());
		if (m_StatusBar.GetSafeHwnd() != NULL)
		{
			CString statusText;
			statusText.Format(_T("监听失败：TCP %u 未启动"),
				m_Settings.listenPort);
			m_StatusBar.SetText(statusText, 0, 0);
		}
		MessageBox(listenFailure, _T("PCRemote 监听失败"),
			MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
	}
	SetTimer(IDT_BALLOON_ANIM, 16, NULL);
	StartIntroAnimation();
	AddTrayIcon();
	return TRUE;  // 除非将焦点设置到控件，否则返回 TRUE
}

void CPCRemoteDlg::CreateMainMenu()
{
	m_MainMenu.CreateMenu();
	m_FileMenu.CreatePopupMenu();
	m_SettingsMenu.CreatePopupMenu();
	m_LanguageMenu.CreatePopupMenu();
	m_HelpMenu.CreatePopupMenu();

	m_FileMenu.AppendMenu(MF_STRING, ID_MENU_EXIT, _T("退出(&X)"));
	m_SettingsMenu.AppendMenu(MF_STRING, ID_MENU_SETTINGS, _T("参数设置"));
	m_SettingsMenu.AppendMenu(MF_STRING, ID_MENU_BUILD_SERVER, _T("生成服务端"));
	m_LanguageMenu.AppendMenu(MF_STRING | MF_CHECKED, 2110, _T("简体中文"));
	m_LanguageMenu.AppendMenu(MF_STRING, 2111, _T("English"));
	m_HelpMenu.AppendMenu(MF_STRING, ID_MENU_ABOUT, _T("关于(&A)..."));

	m_MainMenu.AppendMenu(MF_POPUP, (UINT_PTR)m_FileMenu.GetSafeHmenu(), _T("文件"));
	m_MainMenu.AppendMenu(MF_POPUP, (UINT_PTR)m_SettingsMenu.GetSafeHmenu(), _T("设置"));
	m_MainMenu.AppendMenu(MF_POPUP, (UINT_PTR)m_LanguageMenu.GetSafeHmenu(), _T("Language"));
	m_MainMenu.AppendMenu(MF_POPUP, (UINT_PTR)m_HelpMenu.GetSafeHmenu(), _T("帮助"));
	SetMenu(&m_MainMenu);
}

void CPCRemoteDlg::CreateBalloonUi()
{
	using namespace balloonwjui;

	m_ToolbarHost.reset(new DuiHost());
	m_ToolbarHost->Create(GetSafeHwnd(), CWindow::rcDefault, NULL,
		WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, IDC_HOST_TOOLBAR);
	std::unique_ptr<CAnimatedToolbar> toolbar(new CAnimatedToolbar());
	m_AnimatedToolbar = toolbar.get();
	m_ToolbarHost->SetRoot(std::move(toolbar));

	m_CategoryHost.reset(new DuiHost());
	m_CategoryHost->Create(GetSafeHwnd(), CWindow::rcDefault, NULL,
		WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, IDC_HOST_CATEGORY);
	std::unique_ptr<DuiTab> categoryTab(new DuiTab());
	m_BalloonCategoryTab = categoryTab.get();
	categoryTab->SetCtrlId(IDC_TAB_CATEGORY);
	categoryTab->SetTabHeight(22);
	categoryTab->SetMinTabWidth(43);
	categoryTab->SetMaxTabWidth(90);
	categoryTab->SetTabPadding(8);
	categoryTab->SetBgColor(RGB(247, 249, 252));
	categoryTab->SetTabColor(RGB(238, 242, 247));
	categoryTab->SetTabHoverColor(RGB(220, 234, 249));
	categoryTab->SetTabSelColor(RGB(255, 255, 255));
	categoryTab->SetBorderColor(RGB(196, 206, 218));
	categoryTab->AddTab(_T("User"));
	m_CategoryHost->SetRoot(std::move(categoryTab));

	m_LogHost.reset(new DuiHost());
	m_LogHost->Create(GetSafeHwnd(), CWindow::rcDefault, NULL,
		WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, IDC_HOST_LOG);
	std::unique_ptr<DuiTab> logTab(new DuiTab());
	m_BalloonLogTab = logTab.get();
	logTab->SetCtrlId(IDC_TAB_LOG);
	logTab->SetTabHeight(22);
	logTab->SetMinTabWidth(62);
	logTab->SetMaxTabWidth(100);
	logTab->SetTabPadding(9);
	logTab->SetGap(2);
	logTab->SetBgColor(RGB(247, 249, 252));
	logTab->SetTabColor(RGB(238, 242, 247));
	logTab->SetTabHoverColor(RGB(220, 234, 249));
	logTab->SetTabSelColor(RGB(255, 255, 255));
	logTab->SetBorderColor(RGB(196, 206, 218));
	logTab->AddTab(_T("日志信息"));
	logTab->AddTab(_T("批量管理"));
	m_LogHost->SetRoot(std::move(logTab));
}

void CPCRemoteDlg::StartIntroAnimation()
{
	if (m_AnimatedToolbar == NULL)
		return;

	std::unique_ptr<balloonwjui::DuiDoubleAnim> animation(new balloonwjui::DuiDoubleAnim(
		720, 0.0, 1.0,
		[this](double value)
		{
			if (m_AnimatedToolbar != NULL)
				m_AnimatedToolbar->SetIntroProgress(value);
		}));
	animation->SetEasing([](double value)
	{
		const double inverse = 1.0 - value;
		return 1.0 - inverse * inverse * inverse;
	});
	balloonwjui::DuiAnimMgr::Inst().Add(std::move(animation));
}

void CPCRemoteDlg::LayoutControls(int cx, int cy)
{
	const int toolbarHeight = 78;
	const int categoryHeight = 23;
	const int statusHeight = 22;
	const int logTabHeight = 23;
	const int logHeight = 118;

	const int statusTop = max(toolbarHeight + categoryHeight + 160, cy - statusHeight);
	const int logTabTop = statusTop - logTabHeight;
	const int messageBottom = logTabTop - 2;
	const int messageTop = max(toolbarHeight + categoryHeight + 80, messageBottom - logHeight);
	const int onlineBottom = max(toolbarHeight + categoryHeight + 20, messageTop - 4);

	if (m_ToolbarHost && m_ToolbarHost->m_hWnd != NULL)
		::MoveWindow(m_ToolbarHost->m_hWnd, 0, 0, cx, toolbarHeight, TRUE);
	if (m_CategoryHost && m_CategoryHost->m_hWnd != NULL)
		::MoveWindow(m_CategoryHost->m_hWnd, 1, toolbarHeight, max(0, cx - 2), categoryHeight, TRUE);
	if (m_CList_Online.GetSafeHwnd() != NULL)
		m_CList_Online.MoveWindow(1, toolbarHeight + categoryHeight - 1,
			max(0, cx - 2), max(0, onlineBottom - toolbarHeight - categoryHeight + 1));
	if (m_CList_Message.GetSafeHwnd() != NULL)
		m_CList_Message.MoveWindow(1, messageTop, max(0, cx - 2), max(0, messageBottom - messageTop));
	if (m_LogHost && m_LogHost->m_hWnd != NULL)
		::MoveWindow(m_LogHost->m_hWnd, 1, logTabTop, max(0, cx - 2), logTabHeight, TRUE);
	if (m_StatusBar.GetSafeHwnd() != NULL)
	{
		m_StatusBar.MoveWindow(0, statusTop, cx, statusHeight);
		int parts[2] = { max(0, cx - 50), -1 };
		m_StatusBar.SetParts(2, parts);
		UpdateConnectionCount();
		m_StatusBar.SetText(_T("控制"), 1, 0);
	}
}

void CPCRemoteDlg::UpdateConnectionCount()
{
	if (m_StatusBar.GetSafeHwnd() == NULL)
		return;

	CString status;
	if (m_HPSocketServer && !m_HPSocketServer->IsRunning())
		status.Format(_T("监听失败：TCP %u 未启动"), m_Settings.listenPort);
	else
		status.Format(_T("连接：%d"), m_CList_Online.GetItemCount());
	m_StatusBar.SetText(status, 0, 0);
}

void CPCRemoteDlg::AddConnectionLog(LPCTSTR address, bool connected)
{
	if (m_CList_Message.GetSafeHwnd() == NULL)
		return;

	const int logRow = m_CList_Message.InsertItem(0, _T("执行成功"));
	m_CList_Message.SetItemText(logRow, 1,
		CTime::GetCurrentTime().Format(_T("%H:%M:%S")));

	CString message;
	message.Format(connected ? _T("%s 主机连接成功") : _T("%s 主机断开连接"),
		address);
	m_CList_Message.SetItemText(logRow, 2, message);
}

#if 0 // Superseded by the balloonui DuiHost toolbar in BalloonToolbar.cpp.
void CPCRemoteDlg::DrawToolbarGlyph(CDC& dc, int index, const CRect& rect)
{
	CRect iconRect(rect);
	iconRect.DeflateRect(4, 4);
	CPen outlinePen(PS_SOLID, 1, RGB(46, 83, 118));
	CBrush colorBrush(kToolbarColors[index]);
	CPen* oldPen = dc.SelectObject(&outlinePen);
	CBrush* oldBrush = dc.SelectObject(&colorBrush);
	dc.RoundRect(iconRect, CPoint(7, 7));

	CPen whitePen(PS_SOLID, 3, RGB(255, 255, 255));
	dc.SelectObject(&whitePen);
	const int left = iconRect.left;
	const int top = iconRect.top;
	const int right = iconRect.right;
	const int bottom = iconRect.bottom;
	const int midX = (left + right) / 2;
	const int midY = (top + bottom) / 2;

	switch (index)
	{
	case 0:
		dc.MoveTo(left + 7, top + 10); dc.LineTo(right - 7, bottom - 10);
		dc.MoveTo(right - 7, top + 10); dc.LineTo(left + 7, bottom - 10);
		break;
	case 1:
		dc.MoveTo(left + 7, top + 12); dc.LineTo(midX, top + 12);
		dc.LineTo(midX + 4, top + 17); dc.LineTo(right - 7, top + 17);
		dc.LineTo(right - 7, bottom - 8); dc.LineTo(left + 7, bottom - 8); dc.LineTo(left + 7, top + 12);
		break;
	case 2:
		dc.MoveTo(left + 8, bottom - 10); dc.LineTo(midX - 3, midY + 2);
		dc.LineTo(midX + 2, midY + 7); dc.LineTo(right - 7, top + 9);
		break;
	case 3:
		dc.Rectangle(left + 6, top + 7, right - 6, bottom - 11);
		dc.MoveTo(midX, bottom - 11); dc.LineTo(midX, bottom - 6);
		dc.MoveTo(midX - 8, bottom - 6); dc.LineTo(midX + 8, bottom - 6);
		break;
	case 4:
		dc.MoveTo(midX, top + 7); dc.LineTo(midX, bottom - 10);
		dc.MoveTo(midX - 8, midY + 2); dc.LineTo(midX, bottom - 10); dc.LineTo(midX + 8, midY + 2);
		break;
	case 5:
		for (int row = 0; row < 3; ++row)
		{
			dc.MoveTo(left + 7, top + 10 + row * 8);
			dc.LineTo(right - 7, top + 10 + row * 8);
		}
		break;
	case 6:
	case 7:
		dc.MoveTo(left + 6, bottom - 11); dc.LineTo(left + 14, midY + 3);
		dc.LineTo(midX - 2, midY + 8); dc.LineTo(midX + 5, top + 10); dc.LineTo(right - 6, midY - 1);
		break;
	case 8:
		dc.Rectangle(left + 7, top + 8, midX - 1, midY);
		dc.Rectangle(midX + 2, top + 8, right - 7, midY);
		dc.Rectangle(left + 7, midY + 3, midX - 1, bottom - 7);
		dc.Rectangle(midX + 2, midY + 3, right - 7, bottom - 7);
		break;
	case 9:
		dc.Ellipse(left + 8, top + 8, right - 8, bottom - 8);
		dc.Ellipse(midX - 3, midY - 3, midX + 4, midY + 4);
		break;
	case 10:
		dc.MoveTo(midX, top + 8); dc.LineTo(midX, bottom - 14);
		dc.Ellipse(midX - 2, bottom - 10, midX + 3, bottom - 5);
		break;
	case 11:
		dc.Ellipse(left + 7, top + 9, midX + 4, bottom - 8);
		dc.MoveTo(midX + 4, midY - 5); dc.LineTo(right - 6, top + 12);
		dc.LineTo(right - 6, bottom - 10); dc.LineTo(midX + 4, midY + 5);
		break;
	case 12:
		dc.Rectangle(left + 6, top + 7, right - 6, bottom - 7);
		dc.MoveTo(left + 11, midY); dc.LineTo(midX - 2, bottom - 12); dc.LineTo(right - 10, top + 12);
		break;
	default:
		dc.Ellipse(left + 7, top + 7, midX + 2, midY + 4);
		dc.Ellipse(midX - 1, top + 10, right - 6, midY + 7);
		dc.MoveTo(left + 7, bottom - 8); dc.LineTo(left + 10, midY + 7);
		dc.LineTo(right - 7, midY + 7); dc.LineTo(right - 5, bottom - 8);
		break;
	}

	dc.SelectObject(oldBrush);
	dc.SelectObject(oldPen);
}

void CPCRemoteDlg::OnDrawItem(int nIDCtl, LPDRAWITEMSTRUCT lpDrawItemStruct)
{
	if (nIDCtl < ID_TOOL_FIRST || nIDCtl > ID_TOOL_LAST)
	{
		CDialogEx::OnDrawItem(nIDCtl, lpDrawItemStruct);
		return;
	}

	CDC dc;
	dc.Attach(lpDrawItemStruct->hDC);
	CRect rect(lpDrawItemStruct->rcItem);
	const BOOL pressed = (lpDrawItemStruct->itemState & ODS_SELECTED) != 0;
	dc.FillSolidRect(rect, pressed ? RGB(220, 233, 247) : RGB(247, 249, 252));
	if (pressed)
		dc.Draw3dRect(rect, RGB(90, 140, 195), RGB(255, 255, 255));

	const int index = nIDCtl - ID_TOOL_FIRST;
	CRect glyphRect(rect.left + (rect.Width() - 42) / 2, rect.top + 3,
		rect.left + (rect.Width() - 42) / 2 + 42, rect.top + 45);
	DrawToolbarGlyph(dc, index, glyphRect);

	CRect textRect(rect.left, rect.top + 49, rect.right, rect.bottom - 1);
	dc.SetBkMode(TRANSPARENT);
	dc.SetTextColor(RGB(0, 0, 0));
	CFont* oldFont = dc.SelectObject(GetFont());
	dc.DrawText(kToolbarCaptions[index], textRect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
	dc.SelectObject(oldFont);
	dc.Detach();
}
#endif

LRESULT CPCRemoteDlg::OnDuiNotify(WPARAM, LPARAM lParam)
{
	const balloonwjui::DuiNotify* notify =
		reinterpret_cast<const balloonwjui::DuiNotify*>(lParam);
	if (notify == NULL)
		return 0;

	if (notify->code == balloonwjui::DUIN_CLICK &&
		notify->ctrlId >= ID_TOOL_FIRST && notify->ctrlId <= ID_TOOL_LAST)
	{
		if (notify->ctrlId == ID_MENU_SETTINGS)
		{
			OnMenuSettings();
			return 0;
		}
		if (notify->ctrlId == ID_MENU_BUILD_SERVER)
		{
			OnBuildServer();
			return 0;
		}
		if (notify->ctrlId == ID_CONTEXT_TERMINAL)
		{
			OnContextTerminal();
			return 0;
		}
		if (notify->ctrlId == ID_CONTEXT_SYSTEM)
		{
			OnContextSystemInfo();
			return 0;
		}
		if (notify->ctrlId == ID_DOWNLOAD_MANAGER)
		{
			OnDownloadManager();
			return 0;
		}
		if (notify->ctrlId == ID_CONTEXT_KEYBOARD)
		{
			OnContextKeyboardLog();
			return 0;
		}
		if (notify->ctrlId == ID_CONTEXT_FILE)
		{
			OnContextFile();
			return 0;
		}
		if (notify->ctrlId == ID_CONTEXT_DESKTOP)
		{
			OnContextDesktop();
			return 0;
		}
		if (notify->ctrlId == ID_CONTEXT_BACKGROUND)
		{
			OnContextBackground();
			return 0;
		}
		if (notify->ctrlId == ID_CONTEXT_PROCESS)
		{
			OnContextProcess();
			return 0;
		}
		if (notify->ctrlId == ID_CONTEXT_WINDOW)
		{
			OnContextWindow();
			return 0;
		}
		if (notify->ctrlId == ID_CONTEXT_SERVICE)
		{
			OnContextService();
			return 0;
		}
		if (notify->ctrlId == ID_CONTEXT_REGISTRY)
		{
			OnContextRegistry();
			return 0;
		}
		if (notify->ctrlId == ID_CONTEXT_VOICE)
		{
			OnContextVoice();
			return 0;
		}
		if (notify->ctrlId == ID_CONTEXT_VIDEO)
		{
			OnContextVideo();
			return 0;
		}

		const LPCTSTR caption =
			GetPcRemoteToolCaption(notify->ctrlId - ID_TOOL_FIRST);
		MessageBox(caption, _T("PCRemote"), MB_OK | MB_APPLMODAL);
	}
	else if (notify->code == balloonwjui::DUIN_VALUECHANGED &&
		notify->ctrlId == IDC_TAB_LOG)
	{
		if (m_StatusBar.GetSafeHwnd() != NULL)
			m_StatusBar.SetText(notify->extra == 0 ? _T("日志信息") : _T("批量管理"), 0, 0);
	}

	return 0;
}

LRESULT CPCRemoteDlg::OnHPSocketEvent(WPARAM, LPARAM lParam)
{
	std::unique_ptr<HPSocketEvent> event(
		reinterpret_cast<HPSocketEvent*>(lParam));
	if (!event)
		return 0;

	if (event->type == HPSocketEventType::Connected)
	{
		for (int existingRow = 0; existingRow < m_CList_Online.GetItemCount(); ++existingRow)
		{
			if (m_CList_Online.GetItemData(existingRow) ==
				static_cast<DWORD_PTR>(event->connectionId))
				return 0;
		}

		const int row = m_CList_Online.InsertItem(m_CList_Online.GetItemCount(), _T(""));
		CString address(event->address.c_str());
		m_CList_Online.SetItemText(row, 1, address);
		m_CList_Online.SetItemText(row, 2, NetworkRegion(address));
		m_CList_Online.SetItemText(row, 3, _T("正在识别..."));
		m_CList_Online.SetItemText(row, 4, _T("正在读取..."));
		m_CList_Online.SetItemText(row, 5, _T("正在读取..."));
		m_CList_Online.SetItemText(row, 6, _T("正在读取..."));
		m_CList_Online.SetItemText(row, 7, _T("正在读取..."));
		m_CList_Online.SetItemText(row, 8, _T("正在读取..."));
		m_CList_Online.SetItemText(row, 9, _T("正在检测..."));
		m_CList_Online.SetItemText(row, 10, _T("正在读取..."));
		m_CList_Online.SetItemText(row, 11, _T("Winsock"));
		m_CList_Online.SetItemData(row, static_cast<DWORD_PTR>(event->connectionId));
		m_CList_Online.SetCheck(row, FALSE);

		const pcremote_diag::PacketHeader summaryRequest =
			pcremote_diag::MakeHeader(pcremote_diag::PacketType::Request, 0,
				pcremote_diag::Command::ClientSummary);
		if (!m_HPSocketServer->Send(event->connectionId,
			reinterpret_cast<const BYTE*>(&summaryRequest), sizeof(summaryRequest)))
			m_CList_Online.SetItemText(row, 11, _T("摘要请求失败"));
		AddConnectionLog(address, true);
	}
	else
	{
		for (int row = 0; row < m_CList_Online.GetItemCount(); ++row)
		{
			if (m_CList_Online.GetItemData(row) !=
				static_cast<DWORD_PTR>(event->connectionId))
				continue;

			const CString address = m_CList_Online.GetItemText(row, 1);
			m_CList_Online.DeleteItem(row);
			AddConnectionLog(address, false);
			break;
		}
		m_ClientSummaryBuffers.erase(event->connectionId);
	}

	UpdateConnectionCount();
	return 0;
}

LRESULT CPCRemoteDlg::OnClientSummaryData(WPARAM, LPARAM lParam)
{
	std::unique_ptr<ClientSummaryChunk> chunk(
		reinterpret_cast<ClientSummaryChunk*>(lParam));
	if (!chunk || chunk->bytes.empty())
		return 0;
	std::vector<BYTE>& buffer = m_ClientSummaryBuffers[chunk->connectionId];
	buffer.insert(buffer.end(), chunk->bytes.begin(), chunk->bytes.end());
	using namespace pcremote_diag;
	while (buffer.size() >= sizeof(PacketHeader))
	{
		PacketHeader packet = {};
		::CopyMemory(&packet, buffer.data(), sizeof(packet));
		if (!IsValid(packet) || packet.type !=
			static_cast<std::uint16_t>(PacketType::Response))
		{
			buffer.clear();
			break;
		}
		const size_t packetLength = sizeof(packet) + packet.payloadLength;
		if (buffer.size() < packetLength)
			break;
		if (static_cast<Command>(packet.command) == Command::ClientSummary)
		{
			int row = -1;
			for (int index = 0; index < m_CList_Online.GetItemCount(); ++index)
			{
				if (m_CList_Online.GetItemData(index) ==
					static_cast<DWORD_PTR>(chunk->connectionId))
				{
					row = index;
					break;
				}
			}
			const BYTE* payload = buffer.data() + sizeof(packet);
			if (row >= 0 && packet.status == ERROR_SUCCESS &&
				packet.payloadLength >= sizeof(ClientSummaryHeader))
			{
				ClientSummaryHeader summary = {};
				::CopyMemory(&summary, payload, sizeof(summary));
				const size_t textBytes =
					static_cast<size_t>(summary.computerNameLength) +
					summary.userNameLength;
				if (textBytes == packet.payloadLength - sizeof(summary))
				{
					const CString computer = Utf8SummaryText(
						payload + sizeof(summary), summary.computerNameLength);
					const CString user = Utf8SummaryText(
						payload + sizeof(summary) + summary.computerNameLength,
						summary.userNameLength);
					CString version;
					version.Format(_T("MainDll %u.%u"),
						summary.appVersionMajor, summary.appVersionMinor);
					CString operatingSystem;
					operatingSystem.Format(_T("Windows %u.%u Build %u / %s"),
						summary.osMajor, summary.osMinor, summary.osBuild,
						ArchitectureText(summary.processorArchitecture));
					CString cpu;
					if (summary.cpuMHz != 0)
						cpu.Format(_T("%u MHz / %u 核"), summary.cpuMHz,
							summary.processorCount);
					else
						cpu.Format(_T("%u 核"), summary.processorCount);
					m_CList_Online.SetItemText(row, 3, version);
					m_CList_Online.SetItemText(row, 4,
						computer.IsEmpty() ? _T("未知主机") : computer);
					m_CList_Online.SetItemText(row, 5, operatingSystem);
					m_CList_Online.SetItemText(row, 6, cpu);
					m_CList_Online.SetItemText(row, 7,
						FormatSummaryBytes(summary.totalMemoryBytes));
					m_CList_Online.SetItemText(row, 8,
						FormatSummaryBytes(summary.totalDiskBytes));
					m_CList_Online.SetItemText(row, 9,
						(summary.flags & kClientSummaryHasCamera) != 0
							? _T("有") : _T("无"));
					m_CList_Online.SetItemText(row, 10,
						FormatNetworkSpeed(summary.networkBitsPerSecond));
					m_CList_Online.SetItemText(row, 11,
						user.IsEmpty() ? _T("Winsock") : _T("Winsock / ") + user);
				}
			}
			else if (row >= 0)
			{
				m_CList_Online.SetItemText(row, 11, _T("客户端摘要读取失败"));
			}
		}
		buffer.erase(buffer.begin(), buffer.begin() + packetLength);
	}
	return 0;
}

void CPCRemoteDlg::OnOnlineRightClick(NMHDR*, LRESULT* pResult)
{
	*pResult = 0;

	POINT screenPoint = {};
	::GetCursorPos(&screenPoint);
	CPoint listPoint(screenPoint);
	m_CList_Online.ScreenToClient(&listPoint);

	LVHITTESTINFO hit = {};
	hit.pt = listPoint;
	const int row = m_CList_Online.SubItemHitTest(&hit);
	const bool hasTarget = row >= 0;
	m_ContextRow = hasTarget ? row : -1;
	m_CList_Online.SetItemState(-1, 0, LVIS_SELECTED | LVIS_FOCUSED);
	if (hasTarget)
	{
		m_CList_Online.SetItemState(row, LVIS_SELECTED | LVIS_FOCUSED,
			LVIS_SELECTED | LVIS_FOCUSED);
		m_CList_Online.SetFocus();
	}

	balloonwjui::DuiMenu menu;
	const auto appendMenuItem = [&menu, hasTarget](UINT id, LPCTSTR text)
	{
		if (hasTarget)
			menu.AppendItem(id, text);
		else
			menu.AppendDisabled(id, text);
	};
	appendMenuItem(ID_CONTEXT_TERMINAL, _T("终端管理"));
	appendMenuItem(ID_CONTEXT_SYSTEM, _T("系统信息"));
	appendMenuItem(ID_CONTEXT_KEYBOARD, _T("键盘活动记录"));
	appendMenuItem(ID_CONTEXT_PROCESS, _T("进程管理"));
	appendMenuItem(ID_CONTEXT_WINDOW, _T("窗口管理"));
	appendMenuItem(ID_CONTEXT_DESKTOP, _T("桌面管理"));
	appendMenuItem(ID_CONTEXT_BACKGROUND, _T("隔离协助桌面"));
	appendMenuItem(ID_CONTEXT_FILE, _T("文件管理"));
	appendMenuItem(ID_CONTEXT_VOICE, _T("语音管理"));
	appendMenuItem(ID_CONTEXT_VIDEO, _T("视频管理"));
	appendMenuItem(ID_CONTEXT_SERVICE, _T("服务管理"));
	appendMenuItem(ID_CONTEXT_REGISTRY, _T("注册表管理"));
	appendMenuItem(ID_CONTEXT_DISCONNECT, _T("断开连接"));

	const UINT command = menu.TrackPopup(screenPoint.x, screenPoint.y, GetSafeHwnd());
	if (command != 0)
		SendMessage(WM_COMMAND, MAKEWPARAM(command, 0), 0);
	m_ContextRow = -1;
}

void CPCRemoteDlg::ShowContextCommandResponse(LPCTSTR commandCaption)
{
	const int row = m_CList_Online.GetNextItem(-1, LVNI_SELECTED);
	CString status;
	if (row >= 0)
	{
		const CString address = m_CList_Online.GetItemText(row, 1);
		status.Format(_T("已响应：%s - %s"), commandCaption, address.GetString());
	}
	else
	{
		status.Format(_T("已响应：%s"), commandCaption);
	}

	if (m_StatusBar.GetSafeHwnd() != NULL)
		m_StatusBar.SetText(status, 0, 0);
}

void CPCRemoteDlg::OnContextTerminal()
{
	int row = m_ContextRow;
	if (row < 0)
		row = m_CList_Online.GetNextItem(-1, LVNI_SELECTED);
	if (row < 0 && m_CList_Online.GetItemCount() == 1)
		row = 0;
	if (row < 0)
	{
		MessageBox(_T("请先在上线列表中选择一台主机。"),
			_T("远程终端"), MB_OK | MB_ICONINFORMATION);
		return;
	}

	const CString address = m_CList_Online.GetItemText(row, 1);
	const ULONG_PTR connectionId = static_cast<ULONG_PTR>(
		m_CList_Online.GetItemData(row));
	CRemoteTerminalDlg dialog(address, connectionId,
		m_HPSocketServer.get(), this);
	dialog.DoModal();
}

void CPCRemoteDlg::OnContextSystemInfo()
{
	int row = m_ContextRow;
	if (row < 0)
		row = m_CList_Online.GetNextItem(-1, LVNI_SELECTED);
	if (row < 0 && m_CList_Online.GetItemCount() == 1)
		row = 0;
	if (row < 0)
	{
		MessageBox(_T("请先在上线列表中选择一台主机。"),
			_T("系统信息"), MB_OK | MB_ICONINFORMATION);
		return;
	}
	const CString address = m_CList_Online.GetItemText(row, 1);
	const ULONG_PTR connectionId = static_cast<ULONG_PTR>(
		m_CList_Online.GetItemData(row));
	CRemoteSystemInfoDlg dialog(address, connectionId,
		m_HPSocketServer.get(), this);
	dialog.DoModal();
}

void CPCRemoteDlg::OnDownloadManager()
{
	if (m_DownloadManagerDialog &&
		::IsWindow(m_DownloadManagerDialog->GetSafeHwnd()))
	{
		m_DownloadManagerDialog->ShowWindow(SW_RESTORE);
		m_DownloadManagerDialog->SetForegroundWindow();
		return;
	}
	m_DownloadManagerDialog.reset(new CDownloadManagerDlg(this));
	if (!m_DownloadManagerDialog->Create(IDD_DIALOG_DOWNLOAD_MANAGER, this))
	{
		m_DownloadManagerDialog.reset();
		MessageBox(_T("下载管理窗口创建失败。"), _T("下载管理"),
			MB_OK | MB_ICONERROR);
		return;
	}
	m_DownloadManagerDialog->ShowWindow(SW_SHOW);
}

void CPCRemoteDlg::OnContextKeyboardLog()
{
	int row = m_ContextRow;
	if (row < 0)
		row = m_CList_Online.GetNextItem(-1, LVNI_SELECTED);
	if (row < 0 && m_CList_Online.GetItemCount() == 1)
		row = 0;
	if (row < 0)
	{
		MessageBox(_T("请先在上线列表中选择一台主机。"),
			_T("键盘活动记录"), MB_OK | MB_ICONINFORMATION);
		return;
	}
	const CString address = m_CList_Online.GetItemText(row, 1);
	const ULONG_PTR connectionId = static_cast<ULONG_PTR>(
		m_CList_Online.GetItemData(row));
	CRemoteKeyboardLogDlg dialog(address, connectionId,
		m_HPSocketServer.get(), this);
	dialog.DoModal();
}

void CPCRemoteDlg::OnContextProcess()
{
	int row = m_ContextRow;
	if (row < 0)
		row = m_CList_Online.GetNextItem(-1, LVNI_SELECTED);
	if (row < 0 && m_CList_Online.GetItemCount() == 1)
		row = 0;
	if (row < 0)
	{
		MessageBox(_T("请先在上线列表中选择一台主机。"),
			_T("进程管理"), MB_OK | MB_ICONINFORMATION);
		return;
	}

	const CString address = m_CList_Online.GetItemText(row, 1);
	const ULONG_PTR connectionId = static_cast<ULONG_PTR>(
		m_CList_Online.GetItemData(row));
	CRemoteProcessDlg dialog(address, connectionId,
		m_HPSocketServer.get(), this);
	dialog.DoModal();
}

void CPCRemoteDlg::OnContextWindow()
{
	int row = m_ContextRow;
	if (row < 0)
		row = m_CList_Online.GetNextItem(-1, LVNI_SELECTED);
	if (row < 0 && m_CList_Online.GetItemCount() == 1)
		row = 0;
	if (row < 0)
	{
		MessageBox(_T("请先在上线列表中选择一台主机。"),
			_T("窗口管理"), MB_OK | MB_ICONINFORMATION);
		return;
	}
	const CString address = m_CList_Online.GetItemText(row, 1);
	const ULONG_PTR connectionId = static_cast<ULONG_PTR>(
		m_CList_Online.GetItemData(row));
	CRemoteWindowDlg dialog(address, connectionId,
		m_HPSocketServer.get(), this);
	dialog.DoModal();
}

void CPCRemoteDlg::OnContextDesktop()
{
	int row = m_ContextRow;
	if (row < 0)
		row = m_CList_Online.GetNextItem(-1, LVNI_SELECTED);
	if (row < 0 && m_CList_Online.GetItemCount() == 1)
		row = 0;
	if (row < 0)
	{
		MessageBox(_T("请先在上线列表中选择一台主机。"),
			_T("桌面管理"), MB_OK | MB_ICONINFORMATION);
		return;
	}
	const CString address = m_CList_Online.GetItemText(row, 1);
	const CString hostName = m_CList_Online.GetItemText(row, 4);
	const ULONG_PTR connectionId = static_cast<ULONG_PTR>(
		m_CList_Online.GetItemData(row));
	CRemoteDesktopDlg dialog(hostName, address, connectionId,
		m_HPSocketServer.get(), this);
	dialog.DoModal();
}

void CPCRemoteDlg::OnContextBackground()
{
	int row = m_ContextRow;
	if (row < 0)
		row = m_CList_Online.GetNextItem(-1, LVNI_SELECTED);
	if (row < 0 && m_CList_Online.GetItemCount() == 1)
		row = 0;
	if (row < 0)
	{
		MessageBox(_T("请先在上线列表中选择一台主机。"),
			_T("隔离协助桌面"), MB_OK | MB_ICONINFORMATION);
		return;
	}
	const CString address = m_CList_Online.GetItemText(row, 1);
	const CString hostName = m_CList_Online.GetItemText(row, 4);
	const ULONG_PTR connectionId = static_cast<ULONG_PTR>(
		m_CList_Online.GetItemData(row));
	CRemoteDesktopDlg dialog(hostName, address, connectionId,
		m_HPSocketServer.get(), this, true);
	dialog.DoModal();
}

void CPCRemoteDlg::OnContextFile()
{
	int row = m_ContextRow;
	if (row < 0)
		row = m_CList_Online.GetNextItem(-1, LVNI_SELECTED);
	if (row < 0 && m_CList_Online.GetItemCount() == 1)
		row = 0;
	if (row < 0)
	{
		MessageBox(_T("请先在上线列表中选择一台主机。"),
			_T("文件管理"), MB_OK | MB_ICONINFORMATION);
		return;
	}
	const CString address = m_CList_Online.GetItemText(row, 1);
	const ULONG_PTR connectionId = static_cast<ULONG_PTR>(
		m_CList_Online.GetItemData(row));
	CRemoteFileDlg dialog(address, connectionId,
		m_HPSocketServer.get(), this);
	dialog.DoModal();
}

void CPCRemoteDlg::OnContextVoice()
{
	int row = m_ContextRow;
	if (row < 0)
		row = m_CList_Online.GetNextItem(-1, LVNI_SELECTED);
	if (row < 0 && m_CList_Online.GetItemCount() == 1)
		row = 0;
	if (row < 0)
	{
		MessageBox(_T("请先在上线列表中选择一台主机。"),
			_T("音频监控"), MB_OK | MB_ICONINFORMATION);
		return;
	}
	const CString address = m_CList_Online.GetItemText(row, 1);
	const ULONG_PTR connectionId = static_cast<ULONG_PTR>(
		m_CList_Online.GetItemData(row));
	CRemoteAudioDlg dialog(address, connectionId,
		m_HPSocketServer.get(), this);
	dialog.DoModal();
}

void CPCRemoteDlg::OnContextVideo()
{
	int row = m_ContextRow;
	if (row < 0)
		row = m_CList_Online.GetNextItem(-1, LVNI_SELECTED);
	if (row < 0 && m_CList_Online.GetItemCount() == 1)
		row = 0;
	if (row < 0)
	{
		MessageBox(_T("请先在上线列表中选择一台主机。"),
			_T("视频监控"), MB_OK | MB_ICONINFORMATION);
		return;
	}
	const CString address = m_CList_Online.GetItemText(row, 1);
	const ULONG_PTR connectionId = static_cast<ULONG_PTR>(
		m_CList_Online.GetItemData(row));
	CRemoteVideoDlg dialog(address, connectionId,
		m_HPSocketServer.get(), this);
	dialog.DoModal();
}

void CPCRemoteDlg::OnContextService()
{
	int row = m_ContextRow;
	if (row < 0)
		row = m_CList_Online.GetNextItem(-1, LVNI_SELECTED);
	if (row < 0 && m_CList_Online.GetItemCount() == 1)
		row = 0;
	if (row < 0)
	{
		MessageBox(_T("请先在上线列表中选择一台主机。"),
			_T("服务管理"), MB_OK | MB_ICONINFORMATION);
		return;
	}
	const CString address = m_CList_Online.GetItemText(row, 1);
	const ULONG_PTR connectionId = static_cast<ULONG_PTR>(
		m_CList_Online.GetItemData(row));
	CRemoteServiceDlg dialog(address, connectionId,
		m_HPSocketServer.get(), this);
	dialog.DoModal();
}

void CPCRemoteDlg::OnContextRegistry()
{
	int row = m_ContextRow;
	if (row < 0)
		row = m_CList_Online.GetNextItem(-1, LVNI_SELECTED);
	if (row < 0 && m_CList_Online.GetItemCount() == 1)
		row = 0;
	if (row < 0)
	{
		MessageBox(_T("请先在上线列表中选择一台主机。"),
			_T("注册表管理"), MB_OK | MB_ICONINFORMATION);
		return;
	}
	const CString address = m_CList_Online.GetItemText(row, 1);
	const ULONG_PTR connectionId = static_cast<ULONG_PTR>(
		m_CList_Online.GetItemData(row));
	CRemoteRegistryDlg dialog(address, connectionId,
		m_HPSocketServer.get(), this);
	dialog.DoModal();
}

void CPCRemoteDlg::OnContextDisconnect()
{
	int row = m_ContextRow;
	if (row < 0)
		row = m_CList_Online.GetNextItem(-1, LVNI_SELECTED);
	if (row < 0)
		return;

	const CHPSocketServer::ConnectionId connectionId =
		static_cast<CHPSocketServer::ConnectionId>(m_CList_Online.GetItemData(row));
	if (connectionId != 0 && m_HPSocketServer &&
		m_HPSocketServer->Disconnect(connectionId))
	{
		// The HP-Socket OnClose event removes the corresponding list row.
		return;
	}

	const CString address = m_CList_Online.GetItemText(row, 1);
	m_CList_Online.DeleteItem(row);
	AddConnectionLog(address, false);
	UpdateConnectionCount();
}

void CPCRemoteDlg::OnSysCommand(UINT nID, LPARAM lParam)
{
	if ((nID & 0xFFF0) == IDM_ABOUTBOX)
	{
		CAboutDlg dlgAbout;
		dlgAbout.DoModal();
	}
	else
	{
		CDialogEx::OnSysCommand(nID, lParam);
	}
}

// 如果向对话框添加最小化按钮，则需要下面的代码
//  来绘制该图标。对于使用文档/视图模型的 MFC 应用程序，
//  这将由框架自动完成。

void CPCRemoteDlg::OnPaint()
{
	if (IsIconic())
	{
		::CPaintDC dc(this); // 用于绘制的设备上下文

		SendMessage(WM_ICONERASEBKGND, reinterpret_cast<WPARAM>(dc.GetSafeHdc()), 0);

		// 使图标在工作区矩形中居中
		int cxIcon = GetSystemMetrics(SM_CXICON);
		int cyIcon = GetSystemMetrics(SM_CYICON);
		CRect rect;
		GetClientRect(&rect);
		int x = (rect.Width() - cxIcon + 1) / 2;
		int y = (rect.Height() - cyIcon + 1) / 2;

		// 绘制图标
		dc.DrawIcon(x, y, m_hIcon);
	}
	else
	{
		CDialogEx::OnPaint();
	}
}

//当用户拖动最小化窗口时系统调用此函数取得光标
//显示。
HCURSOR CPCRemoteDlg::OnQueryDragIcon()
{
	return static_cast<HCURSOR>(m_hIcon);
}



void CPCRemoteDlg::OnSize(UINT nType, int cx, int cy)
{
	CDialogEx::OnSize(nType, cx, cy);
	if (nType == SIZE_MINIMIZED)
	{
		ShowWindow(SW_HIDE);
		return;
	}
	if (cx > 0 && cy > 0)
		LayoutControls(cx, cy);
}

void CPCRemoteDlg::OnGetMinMaxInfo(MINMAXINFO* lpMMI)
{
	CDialogEx::OnGetMinMaxInfo(lpMMI);
	lpMMI->ptMinTrackSize.x = 820;
	lpMMI->ptMinTrackSize.y = 480;
}

void CPCRemoteDlg::OnTimer(UINT_PTR nIDEvent)
{
	if (nIDEvent == IDT_BALLOON_ANIM)
	{
		balloonwjui::DuiAnimMgr::Inst().TickAll(::GetTickCount());
		return;
	}
	CDialogEx::OnTimer(nIDEvent);
}

void CPCRemoteDlg::OnDestroy()
{
	if (m_DownloadManagerDialog &&
		::IsWindow(m_DownloadManagerDialog->GetSafeHwnd()))
		m_DownloadManagerDialog->DestroyWindow();
	m_DownloadManagerDialog.reset();
	if (m_HPSocketServer)
	{
		m_HPSocketServer->SetObserverReceiveHandler(
			CHPSocketServer::ReceiveHandler());
		m_HPSocketServer.reset();
	}
	RemoveTrayIcon();
	KillTimer(IDT_BALLOON_ANIM);
	balloonwjui::DuiAnimMgr::Inst().Clear();
	m_AnimatedToolbar = NULL;
	m_BalloonCategoryTab = NULL;
	m_BalloonLogTab = NULL;
	CDialogEx::OnDestroy();
}

void CPCRemoteDlg::OnMenuExit()
{
	OnCancel();
}

void CPCRemoteDlg::OnMenuSettings()
{
	CSettingsDlg dialog(m_Settings, this);
	if (dialog.DoModal() != IDOK)
		return;

	const PCRemoteSettings newSettings = dialog.GetSettings();
	if (newSettings.listenPort == m_Settings.listenPort &&
		newSettings.maxConnections == m_Settings.maxConnections)
	{
		if (!CIniSettings::Save(newSettings))
			MessageBox(_T("无法写入 PCRemote.ini，请检查程序目录的写入权限。"),
				_T("参数设置"), MB_OK | MB_ICONERROR);
		return;
	}

	const PCRemoteSettings oldSettings = m_Settings;
	m_HPSocketServer->Stop();
	if (!m_HPSocketServer->Start(_T("0.0.0.0"),
		static_cast<USHORT>(newSettings.listenPort), newSettings.maxConnections))
	{
		const CString startError = m_HPSocketServer->GetLastErrorText();
		const bool restored = m_HPSocketServer->Start(_T("0.0.0.0"),
			static_cast<USHORT>(oldSettings.listenPort), oldSettings.maxConnections);
		CString message;
		message.Format(_T("监听端口 %u 启动失败：%s\r\n%s"),
			newSettings.listenPort, startError.GetString(),
			restored ? _T("已恢复原监听参数。") : _T("原监听参数恢复失败。"));
		MessageBox(message, _T("参数设置"), MB_OK | MB_ICONERROR);
		return;
	}

	m_Settings = newSettings;
	if (!CIniSettings::Save(m_Settings))
	{
		MessageBox(_T("新监听参数已经生效，但无法写入 PCRemote.ini。"),
			_T("参数设置"), MB_OK | MB_ICONWARNING);
	}

	const int logRow = m_CList_Message.InsertItem(0, _T("执行成功"));
	m_CList_Message.SetItemText(logRow, 1,
		CTime::GetCurrentTime().Format(_T("%H:%M:%S")));
	CString logMessage;
	logMessage.Format(_T("HP-Socket 已重新监听端口 %u，最大连接数 %u；配置：%s"),
		m_Settings.listenPort, m_Settings.maxConnections,
		CIniSettings::GetIniPath().GetString());
	m_CList_Message.SetItemText(logRow, 2, logMessage);
}

void CPCRemoteDlg::OnBuildServer()
{
	CServerBuilderDlg dialog(m_Settings.listenPort, this);
	dialog.DoModal();
}

void CPCRemoteDlg::OnMenuAbout()
{
	CAboutDlg dlgAbout;
	dlgAbout.DoModal();
}

void CPCRemoteDlg::AddTrayIcon()
{
	if (m_TrayIconAdded || GetSafeHwnd() == NULL)
		return;

	NOTIFYICONDATA trayIcon = {};
	trayIcon.cbSize = sizeof(trayIcon);
	trayIcon.hWnd = GetSafeHwnd();
	trayIcon.uID = ID_TRAY_ICON;
	trayIcon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
	trayIcon.uCallbackMessage = WM_TRAY_ICON;
	trayIcon.hIcon = m_hIcon;
	_tcscpy_s(trayIcon.szTip, _countof(trayIcon.szTip),
		_T("PCRemote 远程协助管理端"));
	m_TrayIconAdded = ::Shell_NotifyIcon(NIM_ADD, &trayIcon) != FALSE;
}

void CPCRemoteDlg::RemoveTrayIcon()
{
	if (!m_TrayIconAdded)
		return;

	NOTIFYICONDATA trayIcon = {};
	trayIcon.cbSize = sizeof(trayIcon);
	trayIcon.hWnd = GetSafeHwnd();
	trayIcon.uID = ID_TRAY_ICON;
	::Shell_NotifyIcon(NIM_DELETE, &trayIcon);
	m_TrayIconAdded = false;
}

void CPCRemoteDlg::RestoreFromTray()
{
	ShowWindow(SW_RESTORE);
	SetForegroundWindow();
}

LRESULT CPCRemoteDlg::OnTrayIcon(WPARAM wParam, LPARAM lParam)
{
	if (static_cast<UINT>(wParam) != ID_TRAY_ICON)
		return 0;

	switch (static_cast<UINT>(lParam))
	{
	case WM_LBUTTONDBLCLK:
		RestoreFromTray();
		break;

	case WM_RBUTTONUP:
	case WM_CONTEXTMENU:
	{
		POINT cursor = {};
		::GetCursorPos(&cursor);
		SetForegroundWindow();

		balloonwjui::DuiMenu menu;
		menu.AppendItem(ID_TRAY_SHOW, _T("显示主窗口"));
		menu.AppendItem(ID_TRAY_EXIT, _T("退出程序"));
		const UINT command = menu.TrackPopup(cursor.x, cursor.y, GetSafeHwnd());
		if (command != 0)
			SendMessage(WM_COMMAND, MAKEWPARAM(command, 0), 0);
		PostMessage(WM_NULL);
		break;
	}
	}

	return 0;
}

void CPCRemoteDlg::OnTrayShow()
{
	RestoreFromTray();
}

void CPCRemoteDlg::OnTrayExit()
{
	OnCancel();
}
