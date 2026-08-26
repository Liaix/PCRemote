
// PCRemoteDlg.h : 头文件
//

#pragma once
#include "afxcmn.h"
#include "include/IniSettings.h"
#include <map>
#include <vector>

namespace balloonwjui
{
	class DuiHost;
	class DuiTab;
}

class CAnimatedToolbar;
class CHPSocketServer;
class CDownloadManagerDlg;


// CPCRemoteDlg 对话框
class CPCRemoteDlg : public CDialogEx
{
// 构造
public:
	CPCRemoteDlg(CWnd* pParent = NULL);	// 标准构造函数
	virtual ~CPCRemoteDlg();

// 对话框数据
	enum { IDD = IDD_PCREMOTE_DIALOG };

	protected:
	virtual void DoDataExchange(CDataExchange* pDX);	// DDX/DDV 支持


// 实现
protected:
	HICON m_hIcon;

	// Dynamic command/control IDs are public so MFC's file-scope message map can use them.
public:
	enum
	{
		ID_TOOL_FIRST = 2000,
		ID_TOOL_LAST = ID_TOOL_FIRST + 14,
		ID_CONTEXT_SYSTEM = ID_TOOL_FIRST,
		ID_CONTEXT_FILE = ID_TOOL_FIRST + 1,
		ID_DOWNLOAD_MANAGER = ID_TOOL_FIRST + 2,
		ID_CONTEXT_DESKTOP = ID_TOOL_FIRST + 3,
		ID_CONTEXT_TERMINAL = ID_TOOL_FIRST + 4,
		ID_CONTEXT_KEYBOARD = ID_TOOL_FIRST + 5,
		ID_CONTEXT_PROCESS = ID_TOOL_FIRST + 6,
		ID_CONTEXT_WINDOW = ID_TOOL_FIRST + 7,
		ID_CONTEXT_REGISTRY = ID_TOOL_FIRST + 8,
		ID_CONTEXT_SERVICE = ID_TOOL_FIRST + 9,
		ID_CONTEXT_VOICE = ID_TOOL_FIRST + 10,
		ID_CONTEXT_VIDEO = ID_TOOL_FIRST + 11,
		ID_MENU_EXIT = 2100,
		ID_MENU_ABOUT = 2101,
		ID_CONTEXT_DISCONNECT = 2102,
		ID_TRAY_SHOW = 2103,
		ID_TRAY_EXIT = 2104,
		ID_MENU_SETTINGS = ID_TOOL_FIRST + 12,
		ID_MENU_BUILD_SERVER = ID_TOOL_FIRST + 13,
		ID_CONTEXT_BACKGROUND = ID_TOOL_FIRST + 14,
		IDC_TAB_CATEGORY = 2200,
		IDC_TAB_LOG = 2201,
		IDC_HOST_TOOLBAR = 2202,
		IDC_HOST_CATEGORY = 2203,
		IDC_HOST_LOG = 2204,
		IDT_BALLOON_ANIM = 2300,
		ID_TRAY_ICON = 1,
		WM_TRAY_ICON = WM_APP + 100
	};

	protected:
	std::unique_ptr<balloonwjui::DuiHost> m_ToolbarHost;
	std::unique_ptr<balloonwjui::DuiHost> m_CategoryHost;
	std::unique_ptr<balloonwjui::DuiHost> m_LogHost;
	std::unique_ptr<CHPSocketServer> m_HPSocketServer;
	std::unique_ptr<CDownloadManagerDlg> m_DownloadManagerDialog;
	std::map<ULONG_PTR, std::vector<BYTE>> m_ClientSummaryBuffers;
	PCRemoteSettings m_Settings;
	CAnimatedToolbar* m_AnimatedToolbar;
	balloonwjui::DuiTab* m_BalloonCategoryTab;
	balloonwjui::DuiTab* m_BalloonLogTab;
	int m_ContextRow;
	bool m_TrayIconAdded;
	::CStatusBarCtrl m_StatusBar;
	::CMenu m_MainMenu;
	::CMenu m_FileMenu;
	::CMenu m_SettingsMenu;
	::CMenu m_LanguageMenu;
	::CMenu m_HelpMenu;

	void CreateMainMenu();
	void CreateBalloonUi();
	void StartIntroAnimation();
	void LayoutControls(int cx, int cy);
	void UpdateConnectionCount();
	void AddConnectionLog(LPCTSTR address, bool connected);
	void ShowContextCommandResponse(LPCTSTR commandCaption);
	void AddTrayIcon();
	void RemoveTrayIcon();
	void RestoreFromTray();

	// 生成的消息映射函数
	virtual BOOL OnInitDialog();
	afx_msg void OnSysCommand(UINT nID, LPARAM lParam);
	afx_msg void OnPaint();
	afx_msg HCURSOR OnQueryDragIcon();
	afx_msg void OnGetMinMaxInfo(MINMAXINFO* lpMMI);
	afx_msg void OnTimer(UINT_PTR nIDEvent);
	afx_msg void OnDestroy();
	afx_msg LRESULT OnDuiNotify(WPARAM wParam, LPARAM lParam);
	afx_msg LRESULT OnHPSocketEvent(WPARAM wParam, LPARAM lParam);
	afx_msg LRESULT OnClientSummaryData(WPARAM wParam, LPARAM lParam);
	afx_msg LRESULT OnTrayIcon(WPARAM wParam, LPARAM lParam);
	afx_msg void OnOnlineRightClick(NMHDR* pNMHDR, LRESULT* pResult);
	afx_msg void OnContextTerminal();
	afx_msg void OnContextSystemInfo();
	afx_msg void OnDownloadManager();
	afx_msg void OnContextKeyboardLog();
	afx_msg void OnContextProcess();
	afx_msg void OnContextWindow();
	afx_msg void OnContextDesktop();
	afx_msg void OnContextBackground();
	afx_msg void OnContextFile();
	afx_msg void OnContextVoice();
	afx_msg void OnContextVideo();
	afx_msg void OnContextService();
	afx_msg void OnContextRegistry();
	afx_msg void OnContextDisconnect();
	afx_msg void OnMenuExit();
	afx_msg void OnMenuSettings();
	afx_msg void OnBuildServer();
	afx_msg void OnMenuAbout();
	afx_msg void OnTrayShow();
	afx_msg void OnTrayExit();
	DECLARE_MESSAGE_MAP()
public:
	CListCtrl m_CList_Online;
	CListCtrl m_CList_Message;
	afx_msg void OnSize(UINT nType, int cx, int cy);
};
