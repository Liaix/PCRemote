#include "stdafx.h"
#include "PCRemote.h"
#include "resource.h"
#include "RemoteDesktopDlg.h"
#include "include/HPSocketServer.h"
#include "../shared/DiagnosticProtocol.h"

#include <objidl.h>
#include <gdiplus.h>

#include <algorithm>
#include <climits>
#include <memory>
#include <string>

namespace
{
	constexpr UINT WM_PCREMOTE_DESKTOP_DATA = WM_APP + 110;
	constexpr UINT_PTR IDT_DESKTOP_REFRESH = 1;
	constexpr ULONGLONG kMaximumDesktopFrameBytes = 64ull * 1024 * 1024;
	constexpr DWORD kExcludeWindowFromCapture = 0x00000011;
	constexpr DWORD kMonitorOnlyWindowAffinity = 0x00000001;

	struct DesktopDataChunk
	{
		std::vector<BYTE> bytes;
	};

	CString Utf8ToCString(const BYTE* data, size_t length)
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
			reinterpret_cast<LPCCH>(data), static_cast<int>(length), buffer,
			chars);
		result.ReleaseBuffer(chars);
		return result;
	}

	CString FormatFrameBytes(size_t bytes)
	{
		CString text;
		if (bytes >= 1024 * 1024)
			text.Format(_T("%.2f MB"), static_cast<double>(bytes) /
				(1024.0 * 1024));
		else
			text.Format(_T("%.1f KB"), static_cast<double>(bytes) / 1024.0);
		return text;
	}

	CString ApplicationOutputDirectory(LPCTSTR child)
	{
		wchar_t path[32768] = {};
		const DWORD length = ::GetModuleFileNameW(NULL, path, _countof(path));
		if (length == 0 || length >= _countof(path))
			return CString();
		wchar_t* slash = ::wcsrchr(path, L'\\');
		if (slash == NULL) return CString();
		*(slash + 1) = L'\0';
		CString result(path);
		result += child;
		::CreateDirectoryW(result, NULL);
		return result;
	}

	CString TimestampName(LPCTSTR prefix, LPCTSTR extension)
	{
		SYSTEMTIME time = {};
		::GetLocalTime(&time);
		CString name;
		name.Format(_T("%s_%04u%02u%02u_%02u%02u%02u%s"), prefix,
			time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute,
			time.wSecond, extension);
		return name;
	}

	HBITMAP DecodeJpegBitmap(const BYTE* data, size_t length)
	{
		if (data == NULL || length == 0) return NULL;
		HGLOBAL global = ::GlobalAlloc(GMEM_MOVEABLE, length);
		if (global == NULL) return NULL;
		void* bytes = ::GlobalLock(global);
		if (bytes == NULL)
		{
			::GlobalFree(global);
			return NULL;
		}
		::CopyMemory(bytes, data, length);
		::GlobalUnlock(global);
		IStream* stream = NULL;
		if (::CreateStreamOnHGlobal(global, TRUE, &stream) != S_OK)
		{
			::GlobalFree(global);
			return NULL;
		}
		HBITMAP bitmap = NULL;
		{
			Gdiplus::Bitmap image(stream);
			if (image.GetLastStatus() == Gdiplus::Ok)
				image.GetHBITMAP(Gdiplus::Color(0, 0, 0), &bitmap);
		}
		stream->Release();
		return bitmap;
	}
}

BEGIN_MESSAGE_MAP(CRemoteDesktopView, ::CStatic)
	ON_WM_PAINT()
	ON_MESSAGE(WM_ERASEBKGND, &CRemoteDesktopView::OnEraseBackground)
	ON_WM_MOUSEMOVE()
	ON_WM_LBUTTONDOWN()
	ON_WM_LBUTTONUP()
	ON_WM_RBUTTONDOWN()
	ON_WM_RBUTTONUP()
	ON_WM_MOUSEWHEEL()
	ON_WM_KEYDOWN()
	ON_WM_KEYUP()
	ON_WM_GETDLGCODE()
END_MESSAGE_MAP()

CRemoteDesktopView::CRemoteDesktopView()
	: m_Owner(NULL), m_Bitmap(NULL), m_ScreenLeft(0), m_ScreenTop(0),
	  m_ScreenWidth(0), m_ScreenHeight(0), m_BackBufferDC(NULL),
	  m_BackBufferBitmap(NULL), m_BackBufferPrevious(NULL),
	  m_BackBufferSize(0, 0)
{
}

CRemoteDesktopView::~CRemoteDesktopView()
{
	ClearFrame();
	ReleaseBackBuffer();
}

void CRemoteDesktopView::SetOwner(CRemoteDesktopDlg* owner)
{
	m_Owner = owner;
}

void CRemoteDesktopView::SetFrame(HBITMAP bitmap, LONG screenLeft,
	LONG screenTop, DWORD screenWidth, DWORD screenHeight)
{
	if (m_Bitmap != NULL)
		::DeleteObject(m_Bitmap);
	m_Bitmap = bitmap;
	m_ScreenLeft = screenLeft;
	m_ScreenTop = screenTop;
	m_ScreenWidth = screenWidth;
	m_ScreenHeight = screenHeight;
	Invalidate(FALSE);
}

bool CRemoteDesktopView::ApplyFramePatch(HBITMAP bitmap, LONG left, LONG top,
	DWORD width, DWORD height)
{
	if (bitmap == NULL) return false;
	if (m_Bitmap == NULL || left < 0 || top < 0 || width == 0 || height == 0 ||
		static_cast<ULONGLONG>(left) + width > m_ScreenWidth ||
		static_cast<ULONGLONG>(top) + height > m_ScreenHeight)
	{
		::DeleteObject(bitmap);
		return false;
	}
	BITMAP sourceInfo = {};
	if (::GetObject(bitmap, sizeof(sourceInfo), &sourceInfo) == 0)
	{
		::DeleteObject(bitmap);
		return false;
	}
	HDC target = ::CreateCompatibleDC(NULL);
	HDC source = ::CreateCompatibleDC(NULL);
	if (target == NULL || source == NULL)
	{
		if (target != NULL) ::DeleteDC(target);
		if (source != NULL) ::DeleteDC(source);
		::DeleteObject(bitmap);
		return false;
	}
	HGDIOBJ oldTarget = ::SelectObject(target, m_Bitmap);
	HGDIOBJ oldSource = ::SelectObject(source, bitmap);
	const BOOL copied = ::StretchBlt(target, left, top, width, height, source,
		0, 0, sourceInfo.bmWidth, sourceInfo.bmHeight, SRCCOPY);
	::SelectObject(source, oldSource);
	::SelectObject(target, oldTarget);
	::DeleteDC(source);
	::DeleteDC(target);
	::DeleteObject(bitmap);
	if (copied) Invalidate(FALSE);
	return copied != FALSE;
}

void CRemoteDesktopView::SetOverlayText(const CString& text)
{
	m_OverlayText = text;
	Invalidate(FALSE);
}

void CRemoteDesktopView::ClearFrame()
{
	if (m_Bitmap != NULL)
	{
		::DeleteObject(m_Bitmap);
		m_Bitmap = NULL;
	}
	m_ScreenWidth = 0;
	m_ScreenHeight = 0;
}

CRect CRemoteDesktopView::ImageRect() const
{
	CRect client;
	GetClientRect(&client);
	if (m_ScreenWidth == 0 || m_ScreenHeight == 0 ||
		client.Width() <= 0 || client.Height() <= 0)
		return CRect(0, 0, 0, 0);
	const double scale = (std::min)(
		static_cast<double>(client.Width()) / m_ScreenWidth,
		static_cast<double>(client.Height()) / m_ScreenHeight);
	const int width = (std::max)(1,
		static_cast<int>(m_ScreenWidth * scale));
	const int height = (std::max)(1,
		static_cast<int>(m_ScreenHeight * scale));
	const int left = (client.Width() - width) / 2;
	const int top = (client.Height() - height) / 2;
	return CRect(left, top, left + width, top + height);
}

bool CRemoteDesktopView::MapToRemote(CPoint point, LONG& x, LONG& y) const
{
	const CRect image = ImageRect();
	if (image.IsRectEmpty() || !image.PtInRect(point))
		return false;
	x = m_ScreenLeft + static_cast<LONG>(
		(static_cast<ULONGLONG>(point.x - image.left) * m_ScreenWidth) /
		image.Width());
	y = m_ScreenTop + static_cast<LONG>(
		(static_cast<ULONGLONG>(point.y - image.top) * m_ScreenHeight) /
		image.Height());
	x = (std::min)(m_ScreenLeft + static_cast<LONG>(m_ScreenWidth) - 1,
		(std::max)(m_ScreenLeft, x));
	y = (std::min)(m_ScreenTop + static_cast<LONG>(m_ScreenHeight) - 1,
		(std::max)(m_ScreenTop, y));
	return true;
}

void CRemoteDesktopView::OnPaint()
{
	::CPaintDC dc(this);
	CRect client;
	GetClientRect(&client);
	if (!EnsureBackBuffer(dc, client.Width(), client.Height()))
	{
		DrawView(dc, client);
		return;
	}
	::CDC* buffer = ::CDC::FromHandle(m_BackBufferDC);
	DrawView(*buffer, client);
	::BitBlt(dc.GetSafeHdc(), 0, 0, client.Width(), client.Height(),
		m_BackBufferDC, 0, 0, SRCCOPY);
}

LRESULT CRemoteDesktopView::OnEraseBackground(WPARAM, LPARAM)
{
	// DrawView always covers the complete client area.  Suppressing the
	// class background erase prevents a dark intermediate frame before
	// the completed back buffer is presented.
	return TRUE;
}

bool CRemoteDesktopView::EnsureBackBuffer(::CDC& target, int width,
	int height)
{
	if (width <= 0 || height <= 0)
		return false;
	if (m_BackBufferDC != NULL && m_BackBufferBitmap != NULL &&
		m_BackBufferSize.cx == width && m_BackBufferSize.cy == height)
		return true;

	HDC dc = ::CreateCompatibleDC(target.GetSafeHdc());
	if (dc == NULL)
		return false;
	HBITMAP bitmap = ::CreateCompatibleBitmap(target.GetSafeHdc(), width,
		height);
	if (bitmap == NULL)
	{
		::DeleteDC(dc);
		return false;
	}
	HGDIOBJ previous = ::SelectObject(dc, bitmap);
	if (previous == NULL || previous == HGDI_ERROR)
	{
		::DeleteObject(bitmap);
		::DeleteDC(dc);
		return false;
	}

	ReleaseBackBuffer();
	m_BackBufferDC = dc;
	m_BackBufferBitmap = bitmap;
	m_BackBufferPrevious = previous;
	m_BackBufferSize = CSize(width, height);
	return true;
}

void CRemoteDesktopView::ReleaseBackBuffer()
{
	if (m_BackBufferDC != NULL && m_BackBufferPrevious != NULL)
		::SelectObject(m_BackBufferDC, m_BackBufferPrevious);
	if (m_BackBufferBitmap != NULL)
		::DeleteObject(m_BackBufferBitmap);
	if (m_BackBufferDC != NULL)
		::DeleteDC(m_BackBufferDC);
	m_BackBufferDC = NULL;
	m_BackBufferBitmap = NULL;
	m_BackBufferPrevious = NULL;
	m_BackBufferSize = CSize(0, 0);
}

void CRemoteDesktopView::DrawView(::CDC& dc, CRect client)
{
	dc.FillSolidRect(client, RGB(20, 20, 20));
	if (m_Bitmap == NULL)
	{
		dc.SetBkMode(TRANSPARENT);
		dc.SetTextColor(RGB(190, 190, 190));
		dc.DrawText(_T("正在等待远程桌面..."), client,
			DT_CENTER | DT_VCENTER | DT_SINGLELINE);
		return;
	}
	BITMAP bitmap = {};
	::GetObject(m_Bitmap, sizeof(bitmap), &bitmap);
	::CDC memory;
	memory.CreateCompatibleDC(&dc);
	HGDIOBJ previous = ::SelectObject(memory.GetSafeHdc(), m_Bitmap);
	const CRect destination = ImageRect();
	::SetStretchBltMode(dc.GetSafeHdc(), HALFTONE);
	::SetBrushOrgEx(dc.GetSafeHdc(), 0, 0, NULL);
	::StretchBlt(dc.GetSafeHdc(), destination.left, destination.top,
		destination.Width(), destination.Height(), memory.GetSafeHdc(),
		0, 0, bitmap.bmWidth, bitmap.bmHeight, SRCCOPY);
	::SelectObject(memory.GetSafeHdc(), previous);
	if (!m_OverlayText.IsEmpty())
	{
		CRect overlay(client.left + 12, client.top + 12,
			client.left + 132, client.top + 38);
		dc.FillSolidRect(overlay, RGB(20, 48, 58));
		dc.SetBkMode(TRANSPARENT);
		dc.SetTextColor(RGB(240, 255, 255));
		dc.DrawText(m_OverlayText, overlay,
			DT_CENTER | DT_VCENTER | DT_SINGLELINE);
	}
}

void CRemoteDesktopView::SendMouse(UINT inputType, CPoint point, LONG data)
{
	if (m_Owner == NULL || !m_Owner->IsMouseControlEnabled())
		return;
	LONG x = 0;
	LONG y = 0;
	if (MapToRemote(point, x, y))
		m_Owner->SendInputFromView(inputType, x, y, data);
}

void CRemoteDesktopView::OnMouseMove(UINT flags, CPoint point)
{
	SendMouse(static_cast<UINT>(
		pcremote_diag::DesktopInputType::MouseMove), point);
	::CStatic::OnMouseMove(flags, point);
}

void CRemoteDesktopView::OnLButtonDown(UINT flags, CPoint point)
{
	SetFocus();
	SetCapture();
	SendMouse(static_cast<UINT>(
		pcremote_diag::DesktopInputType::MouseLeftDown), point);
	::CStatic::OnLButtonDown(flags, point);
}

void CRemoteDesktopView::OnLButtonUp(UINT flags, CPoint point)
{
	if (::GetCapture() == GetSafeHwnd())
		::ReleaseCapture();
	SendMouse(static_cast<UINT>(
		pcremote_diag::DesktopInputType::MouseLeftUp), point);
	::CStatic::OnLButtonUp(flags, point);
}

void CRemoteDesktopView::OnRButtonDown(UINT flags, CPoint point)
{
	SetFocus();
	SetCapture();
	SendMouse(static_cast<UINT>(
		pcremote_diag::DesktopInputType::MouseRightDown), point);
	::CStatic::OnRButtonDown(flags, point);
}

void CRemoteDesktopView::OnRButtonUp(UINT flags, CPoint point)
{
	if (::GetCapture() == GetSafeHwnd())
		::ReleaseCapture();
	SendMouse(static_cast<UINT>(
		pcremote_diag::DesktopInputType::MouseRightUp), point);
	::CStatic::OnRButtonUp(flags, point);
}

BOOL CRemoteDesktopView::OnMouseWheel(UINT flags, short delta, CPoint point)
{
	ScreenToClient(&point);
	SendMouse(static_cast<UINT>(
		pcremote_diag::DesktopInputType::MouseWheel), point, delta);
	return ::CStatic::OnMouseWheel(flags, delta, point);
}

void CRemoteDesktopView::OnKeyDown(UINT character, UINT repeatCount,
	UINT flags)
{
	if (m_Owner != NULL && m_Owner->IsKeyboardControlEnabled())
		m_Owner->SendInputFromView(static_cast<UINT>(
			pcremote_diag::DesktopInputType::KeyDown), 0, 0, character);
	::CStatic::OnKeyDown(character, repeatCount, flags);
}

void CRemoteDesktopView::OnKeyUp(UINT character, UINT repeatCount,
	UINT flags)
{
	if (m_Owner != NULL && m_Owner->IsKeyboardControlEnabled())
		m_Owner->SendInputFromView(static_cast<UINT>(
			pcremote_diag::DesktopInputType::KeyUp), 0, 0, character);
	::CStatic::OnKeyUp(character, repeatCount, flags);
}

UINT CRemoteDesktopView::OnGetDlgCode()
{
	return ::CStatic::OnGetDlgCode() | DLGC_WANTALLKEYS | DLGC_WANTARROWS;
}

BEGIN_MESSAGE_MAP(CRemoteDesktopDlg, CDialogEx)
	ON_WM_DESTROY()
	ON_WM_SHOWWINDOW()
	ON_WM_SIZE()
	ON_WM_TIMER()
	ON_BN_CLICKED(IDC_BUTTON_DESKTOP_REFRESH,
		&CRemoteDesktopDlg::OnRefresh)
	ON_BN_CLICKED(IDC_BUTTON_DESKTOP_RECORD,
		&CRemoteDesktopDlg::OnRecord)
	ON_BN_CLICKED(IDC_BUTTON_DESKTOP_FULLSCREEN,
		&CRemoteDesktopDlg::OnFullscreen)
	ON_BN_CLICKED(IDC_BUTTON_BACKGROUND_START,
		&CRemoteDesktopDlg::OnBackgroundStart)
	ON_BN_CLICKED(IDC_BUTTON_BACKGROUND_STOP,
		&CRemoteDesktopDlg::OnBackgroundStop)
	ON_BN_CLICKED(IDC_BUTTON_BACKGROUND_LAUNCH,
		&CRemoteDesktopDlg::OnBackgroundLaunch)
	ON_BN_CLICKED(IDC_CHECK_DESKTOP_AUTO, &CRemoteDesktopDlg::OnOptionsChanged)
	ON_BN_CLICKED(IDC_CHECK_DESKTOP_CONTROL, &CRemoteDesktopDlg::OnOptionsChanged)
	ON_BN_CLICKED(IDC_CHECK_DESKTOP_KEYBOARD, &CRemoteDesktopDlg::OnOptionsChanged)
	ON_BN_CLICKED(IDC_CHECK_DESKTOP_CLIPBOARD, &CRemoteDesktopDlg::OnOptionsChanged)
	ON_BN_CLICKED(IDC_CHECK_DESKTOP_PRIVACY, &CRemoteDesktopDlg::OnOptionsChanged)
	ON_BN_CLICKED(IDC_CHECK_DESKTOP_BLOCK_INPUT, &CRemoteDesktopDlg::OnOptionsChanged)
	ON_BN_CLICKED(IDC_CHECK_DESKTOP_HIDE_CURSOR, &CRemoteDesktopDlg::OnOptionsChanged)
	ON_BN_CLICKED(IDC_CHECK_DESKTOP_60FPS, &CRemoteDesktopDlg::OnOptionsChanged)
	ON_CBN_SELCHANGE(IDC_COMBO_DESKTOP_DISPLAY,
		&CRemoteDesktopDlg::OnOptionsChanged)
	ON_CBN_SELCHANGE(IDC_COMBO_DESKTOP_BACKEND,
		&CRemoteDesktopDlg::OnOptionsChanged)
	ON_CBN_SELCHANGE(IDC_COMBO_DESKTOP_MODE,
		&CRemoteDesktopDlg::OnOptionsChanged)
	ON_MESSAGE(WM_PCREMOTE_DESKTOP_DATA,
		&CRemoteDesktopDlg::OnSocketData)
END_MESSAGE_MAP()

CRemoteDesktopDlg::CRemoteDesktopDlg(const CString& hostName,
	const CString& address, ULONG_PTR connectionId, CHPSocketServer* server,
	CWnd* parent, bool backgroundMode)
	: CDialogEx(backgroundMode ? IDD_DIALOG_BACKGROUND_DESKTOP : IDD, parent),
	  m_HostName(hostName), m_Address(address),
	  m_ConnectionId(connectionId), m_Server(server), m_NextRequestId(1),
	  m_FrameId(0), m_FrameTotal(0), m_ScreenLeft(0), m_ScreenTop(0),
	  m_ScreenWidth(0), m_ScreenHeight(0), m_ActualCaptureBackend(0),
	  m_FrameFlags(0), m_FrameInProgress(false), m_ForceKeyFrame(true),
	  m_LastMouseMoveTick(0), m_FrameRequestTick(0), m_LastFrameTick(0),
	  m_FpsWindowTick(::GetTickCount64()), m_LastClipboardTick(0),
	  m_LastInputRenewTick(0), m_FpsFrameCount(0), m_CurrentFps(0.0),
	  m_SnapshotPending(false), m_Recording(false), m_Fullscreen(false),
	  m_LoopbackPreview(false), m_BackgroundMode(backgroundMode),
	  m_BackgroundSessionReady(false), m_RecordedFrames(0), m_GdiPlusToken(0)
{
	::ZeroMemory(&m_PreFullscreenPlacement, sizeof(m_PreFullscreenPlacement));
	m_PreFullscreenPlacement.length = sizeof(m_PreFullscreenPlacement);
}

void CRemoteDesktopDlg::DoDataExchange(CDataExchange* dataExchange)
{
	CDialogEx::DoDataExchange(dataExchange);
	DDX_Control(dataExchange, IDC_STATIC_DESKTOP_VIEW, m_DesktopView);
}

BOOL CRemoteDesktopDlg::OnInitDialog()
{
	CDialogEx::OnInitDialog();
	CString title;
	if (m_HostName.IsEmpty()) m_HostName = _T("远程主机");
	title.Format(m_BackgroundMode ? _T("隔离协助桌面 - %s (%s)") :
		_T("远程桌面 - %s (%s)"), m_HostName.GetString(),
		m_Address.GetString());
	SetWindowText(title);
	SetDlgItemText(IDC_STATIC_DESKTOP_TARGET, m_HostName + _T(" · ") +
		m_Address);
	m_DesktopView.SetOwner(this);
	Gdiplus::GdiplusStartupInput input;
	if (Gdiplus::GdiplusStartup(&m_GdiPlusToken, &input, NULL) !=
		Gdiplus::Ok)
	{
		m_GdiPlusToken = 0;
		SetStatus(_T("GDI+ 初始化失败。"));
	}
	::CComboBox* display = static_cast<::CComboBox*>(
		GetDlgItem(IDC_COMBO_DESKTOP_DISPLAY));
	int row = display->AddString(_T("全部屏幕（虚拟桌面）"));
	display->SetItemData(row, 0);
	display->SetCurSel(0);
	::CComboBox* backend = static_cast<::CComboBox*>(
		GetDlgItem(IDC_COMBO_DESKTOP_BACKEND));
	const LPCTSTR backendNames[] = { _T("自动（高速 GDI 优先）"), _T("GDI"),
		_T("DXGI") };
	for (DWORD index = 0; backend != NULL && index < _countof(backendNames);
		++index)
	{
		row = backend->AddString(backendNames[index]);
		backend->SetItemData(row, index);
	}
	if (backend != NULL) backend->SetCurSel(0);
	::CComboBox* mode = static_cast<::CComboBox*>(
		GetDlgItem(IDC_COMBO_DESKTOP_MODE));
	row = mode->AddString(_T("高速（差分 JPEG）"));
	mode->SetItemData(row, 0);
	row = mode->AddString(_T("兼容（完整 JPEG）"));
	mode->SetItemData(row, 1);
	mode->SetCurSel(0);
	SetDlgItemInt(IDC_EDIT_DESKTOP_INTERVAL, 33, FALSE);
	SetDlgItemInt(IDC_EDIT_DESKTOP_QUALITY, 55, FALSE);
	static_cast<::CSpinButtonCtrl*>(GetDlgItem(IDC_SPIN_DESKTOP_INTERVAL))
		->SetRange32(0, 5000);
	static_cast<::CSpinButtonCtrl*>(GetDlgItem(IDC_SPIN_DESKTOP_QUALITY))
		->SetRange32(10, 95);
	// FRP commonly connects to the manager through 127.0.0.1, so the peer
	// address cannot distinguish a real local preview from a remote endpoint.
	// Pausing on every loopback address leaves FRP sessions on a single failed
	// frame forever. Window capture exclusion below already prevents the
	// normal local hall-of-mirrors case; keep refresh enabled for both paths.
	m_LoopbackPreview = !m_BackgroundMode && IsLoopbackAddress();
	CheckDlgButton(IDC_CHECK_DESKTOP_AUTO, BST_CHECKED);
	CheckDlgButton(IDC_CHECK_DESKTOP_CONTROL, BST_UNCHECKED);
	CheckDlgButton(IDC_CHECK_DESKTOP_KEYBOARD, BST_UNCHECKED);
	CheckDlgButton(IDC_CHECK_DESKTOP_CLIPBOARD, BST_UNCHECKED);
	CheckDlgButton(IDC_CHECK_DESKTOP_PRIVACY, BST_UNCHECKED);
	CheckDlgButton(IDC_CHECK_DESKTOP_BLOCK_INPUT, BST_UNCHECKED);
	CheckDlgButton(IDC_CHECK_DESKTOP_HIDE_CURSOR, BST_UNCHECKED);
	CheckDlgButton(IDC_CHECK_DESKTOP_60FPS, BST_UNCHECKED);
	if (m_BackgroundMode)
	{
		::CComboBox* applications = static_cast<::CComboBox*>(
			GetDlgItem(IDC_COMBO_BACKGROUND_APP));
		struct ApplicationEntry { LPCTSTR name; DWORD value; };
		const ApplicationEntry entries[] = {
			{ _T("文件资源管理器"), pcremote_diag::kBackgroundLaunchExplorer },
			{ _T("记事本"), pcremote_diag::kBackgroundLaunchNotepad },
			{ _T("计算器"), pcremote_diag::kBackgroundLaunchCalculator },
			{ _T("Edge（独立临时资料）"), pcremote_diag::kBackgroundLaunchEdgePrivate },
			{ _T("Chrome（访客临时资料）"), pcremote_diag::kBackgroundLaunchChromeGuest }
		};
		if (applications != NULL)
		{
			for (const ApplicationEntry& entry : entries)
			{
				const int appRow = applications->AddString(entry.name);
				applications->SetItemData(appRow, entry.value);
			}
			applications->SetCurSel(0);
		}
		SetBackgroundSessionReady(false);
	}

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
				std::unique_ptr<DesktopDataChunk> chunk(new DesktopDataChunk());
				chunk->bytes.assign(data, data + length);
				if (::PostMessage(window, WM_PCREMOTE_DESKTOP_DATA, 0,
					reinterpret_cast<LPARAM>(chunk.get())))
					chunk.release();
			});
	}
	CRect client;
	GetClientRect(&client);
	LayoutControls(client.Width(), client.Height());
	ResetRefreshTimer();
	if (m_BackgroundMode)
		OnBackgroundStart();
	else
	{
		RequestDisplayList();
		RequestNewFrame();
	}
	return TRUE;
}

void CRemoteDesktopDlg::OnDestroy()
{
	KillTimer(IDT_DESKTOP_REFRESH);
	if (m_BackgroundMode)
	{
		const pcremote_diag::BackgroundSessionHeader request = { 0, 0 };
		SendRequest(static_cast<UINT>(
			pcremote_diag::Command::BackgroundSessionStop), &request,
			sizeof(request));
	}
	else
	{
		CheckDlgButton(IDC_CHECK_DESKTOP_PRIVACY, BST_UNCHECKED);
		CheckDlgButton(IDC_CHECK_DESKTOP_BLOCK_INPUT, BST_UNCHECKED);
		ApplyRemoteSessionOptions();
	}
	if (m_Recording) ToggleRecording();
	if (m_Server != NULL)
		m_Server->SetReceiveHandler(CHPSocketServer::ReceiveHandler());
	m_DesktopView.ClearFrame();
	if (m_GdiPlusToken != 0)
	{
		Gdiplus::GdiplusShutdown(m_GdiPlusToken);
		m_GdiPlusToken = 0;
	}
	CDialogEx::OnDestroy();
}

void CRemoteDesktopDlg::OnShowWindow(BOOL show, UINT status)
{
	CDialogEx::OnShowWindow(show, status);
	if (!show)
		return;
	// When the manager and the controlled endpoint run in the same desktop
	// session, capturing this viewer feeds the previous frame back into the
	// next one and creates a rapidly changing hall-of-mirrors effect.  The
	// affinity must be applied after the modal dialog becomes a visible
	// top-level window.  Older Windows versions understand WDA_MONITOR but
	// not WDA_EXCLUDEFROMCAPTURE, so use it as a stable fallback.
	if (!::SetWindowDisplayAffinity(GetSafeHwnd(),
		kExcludeWindowFromCapture))
	{
		::SetWindowDisplayAffinity(GetSafeHwnd(),
			kMonitorOnlyWindowAffinity);
	}
}

void CRemoteDesktopDlg::OnSize(UINT type, int width, int height)
{
	CDialogEx::OnSize(type, width, height);
	if (type != SIZE_MINIMIZED)
		LayoutControls(width, height);
}

void CRemoteDesktopDlg::OnTimer(UINT_PTR timerId)
{
	if (timerId == IDT_DESKTOP_REFRESH && m_FrameInProgress &&
		m_FrameRequestTick != 0)
	{
		const ULONGLONG now = ::GetTickCount64();
		if (now - m_FrameRequestTick >= 10000)
		{
			m_FrameInProgress = false;
			m_FrameRequestTick = 0;
			m_FrameBytes.clear();
			m_ForceKeyFrame = true;
			SetStatus(_T("远程桌面响应超时，正在请求完整画面..."));
		}
	}
	if (timerId == IDT_DESKTOP_REFRESH && !m_FrameInProgress &&
		IsDlgButtonChecked(IDC_CHECK_DESKTOP_AUTO) == BST_CHECKED)
		RequestNewFrame();
	if (timerId == IDT_DESKTOP_REFRESH)
	{
		const ULONGLONG now = ::GetTickCount64();
		if (IsDlgButtonChecked(IDC_CHECK_DESKTOP_CLIPBOARD) == BST_CHECKED &&
			(!m_BackgroundMode || m_BackgroundSessionReady) &&
			now - m_LastClipboardTick >= 1000)
		{
			m_LastClipboardTick = now;
			SynchronizeClipboard();
		}
		if (IsDlgButtonChecked(IDC_CHECK_DESKTOP_BLOCK_INPUT) == BST_CHECKED &&
			now - m_LastInputRenewTick >= 5000)
		{
			m_LastInputRenewTick = now;
			ApplyRemoteSessionOptions();
		}
	}
	CDialogEx::OnTimer(timerId);
}

void CRemoteDesktopDlg::OnRefresh()
{
	if (m_BackgroundMode && !m_BackgroundSessionReady)
	{
		OnBackgroundStart();
		return;
	}
	m_SnapshotPending = true;
	if (!m_FrameInProgress)
		RequestNewFrame();
	else
		SetStatus(_T("当前帧完成后保存截屏。"));
}

void CRemoteDesktopDlg::OnRecord()
{
	ToggleRecording();
}

void CRemoteDesktopDlg::OnFullscreen()
{
	if (!m_Fullscreen)
	{
		GetWindowPlacement(&m_PreFullscreenPlacement);
		ShowWindow(SW_MAXIMIZE);
		SetDlgItemText(IDC_BUTTON_DESKTOP_FULLSCREEN, _T("还原"));
	}
	else
	{
		SetWindowPlacement(&m_PreFullscreenPlacement);
		SetDlgItemText(IDC_BUTTON_DESKTOP_FULLSCREEN, _T("全屏"));
	}
	m_Fullscreen = !m_Fullscreen;
}

void CRemoteDesktopDlg::OnOptionsChanged()
{
	ResetRefreshTimer();
	if (!m_BackgroundMode) ApplyRemoteSessionOptions();
	if ((!m_BackgroundMode || m_BackgroundSessionReady) && !m_FrameInProgress)
		RequestNewFrame();
}

void CRemoteDesktopDlg::OnBackgroundStart()
{
	if (!m_BackgroundMode || m_BackgroundSessionReady) return;
	const pcremote_diag::BackgroundSessionHeader request = { 0, 0 };
	if (CWnd* start = GetDlgItem(IDC_BUTTON_BACKGROUND_START))
		start->EnableWindow(FALSE);
	SetStatus(_T("正在等待远程主机用户授权..."));
	if (SendRequest(static_cast<UINT>(
		pcremote_diag::Command::BackgroundSessionStart), &request,
		sizeof(request)) == 0)
	{
		SetStatus(_T("隔离协助桌面授权请求发送失败。"));
		if (CWnd* start = GetDlgItem(IDC_BUTTON_BACKGROUND_START))
			start->EnableWindow(TRUE);
	}
}

void CRemoteDesktopDlg::OnBackgroundStop()
{
	if (!m_BackgroundMode) return;
	const pcremote_diag::BackgroundSessionHeader request = { 0, 0 };
	SendRequest(static_cast<UINT>(
		pcremote_diag::Command::BackgroundSessionStop), &request,
		sizeof(request));
	SetBackgroundSessionReady(false);
	m_DesktopView.ClearFrame();
	SetStatus(_T("正在关闭隔离协助桌面..."));
}

void CRemoteDesktopDlg::OnBackgroundLaunch()
{
	if (!m_BackgroundMode || !m_BackgroundSessionReady)
	{
		SetStatus(_T("请先由远程主机用户授权并创建隔离协助桌面。"));
		return;
	}
	::CComboBox* applications = static_cast<::CComboBox*>(
		GetDlgItem(IDC_COMBO_BACKGROUND_APP));
	if (applications == NULL || applications->GetCurSel() < 0) return;
	const pcremote_diag::BackgroundLaunchHeader request = {
		static_cast<DWORD>(applications->GetItemData(
			applications->GetCurSel())), 0
	};
	SendRequest(static_cast<UINT>(pcremote_diag::Command::BackgroundLaunch),
		&request, sizeof(request));
	SetStatus(_T("正在隔离桌面启动应用..."));
}

bool CRemoteDesktopDlg::IsMouseControlEnabled() const
{
	return IsDlgButtonChecked(IDC_CHECK_DESKTOP_CONTROL) == BST_CHECKED;
}

bool CRemoteDesktopDlg::IsKeyboardControlEnabled() const
{
	return IsDlgButtonChecked(IDC_CHECK_DESKTOP_KEYBOARD) == BST_CHECKED;
}

void CRemoteDesktopDlg::SendInputFromView(UINT inputType, LONG x, LONG y,
	LONG data)
{
	const bool keyboard = inputType == static_cast<UINT>(
		pcremote_diag::DesktopInputType::KeyDown) || inputType ==
		static_cast<UINT>(pcremote_diag::DesktopInputType::KeyUp);
	if ((keyboard && !IsKeyboardControlEnabled()) ||
		(!keyboard && !IsMouseControlEnabled())) return;
	if (inputType == static_cast<UINT>(
		pcremote_diag::DesktopInputType::MouseMove))
	{
		const ULONGLONG now = ::GetTickCount64();
		if (now - m_LastMouseMoveTick < 30)
			return;
		m_LastMouseMoveTick = now;
	}
	const pcremote_diag::DesktopInputHeader input = {
		inputType, 0, x, y, data
	};
	SendRequest(InputCommand(),
		&input, sizeof(input));
}

UINT CRemoteDesktopDlg::SendRequest(UINT command, const void* payload,
	UINT payloadLength)
{
	if (m_Server == NULL || m_ConnectionId == 0 || payload == NULL ||
		payloadLength == 0 || payloadLength > pcremote_diag::kMaxPayloadLength)
		return 0;
	const UINT requestId = m_NextRequestId++;
	const pcremote_diag::PacketHeader header = pcremote_diag::MakeHeader(
		pcremote_diag::PacketType::Request, requestId,
		static_cast<pcremote_diag::Command>(command), payloadLength);
	std::vector<BYTE> packet(sizeof(header) + payloadLength);
	::CopyMemory(packet.data(), &header, sizeof(header));
	::CopyMemory(packet.data() + sizeof(header), payload, payloadLength);
	return m_Server->Send(m_ConnectionId, packet.data(),
		static_cast<int>(packet.size())) ? requestId : 0;
}

void CRemoteDesktopDlg::RequestDisplayList()
{
	const DWORD request = 0;
	SendRequest(DisplayListCommand(), &request,
		sizeof(request));
}

void CRemoteDesktopDlg::RequestNewFrame()
{
	if (m_GdiPlusToken == 0 || m_FrameInProgress ||
		(m_BackgroundMode && !m_BackgroundSessionReady))
		return;
	m_FrameInProgress = true;
	m_FrameId = 0;
	m_FrameTotal = 0;
	m_FrameFlags = 0;
	m_FrameBytes.clear();
	m_FrameRequestTick = ::GetTickCount64();
	SetStatus(_T("正在捕获桌面..."));
	RequestFrameChunk(0, 0);
}

void CRemoteDesktopDlg::RequestFrameChunk(ULONGLONG frameId,
	ULONGLONG offset)
{
	DWORD flags = IsDlgButtonChecked(IDC_CHECK_DESKTOP_HIDE_CURSOR) ==
		BST_CHECKED ? 0u : pcremote_diag::kDesktopFrameIncludeCursor;
	if (m_ForceKeyFrame || m_SnapshotPending || m_Recording ||
		!UseQuickDeltaMode())
		flags |= pcremote_diag::kDesktopFrameKeyFrame;
	const pcremote_diag::DesktopFrameRequestHeader request = {
		frameId, offset, pcremote_diag::kFileTransferChunkLength,
		SelectedQuality(), SelectedDisplayId(), SelectedCaptureBackend(),
		flags
	};
	if (SendRequest(FrameCommand(),
		&request, sizeof(request)) == 0)
	{
		m_FrameInProgress = false;
		m_FrameRequestTick = 0;
		SetStatus(_T("桌面帧请求发送失败。"));
	}
}

LRESULT CRemoteDesktopDlg::OnSocketData(WPARAM, LPARAM lParam)
{
	std::unique_ptr<DesktopDataChunk> chunk(
		reinterpret_cast<DesktopDataChunk*>(lParam));
	if (!chunk || chunk->bytes.empty())
		return 0;
	m_ReceiveBuffer.insert(m_ReceiveBuffer.end(), chunk->bytes.begin(),
		chunk->bytes.end());
	ProcessReceiveBuffer();
	return 0;
}

void CRemoteDesktopDlg::ProcessReceiveBuffer()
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
			m_FrameInProgress = false;
			SetStatus(_T("收到无效的桌面管理响应。"));
			return;
		}
		const size_t packetLength = sizeof(header) + header.payloadLength;
		if (m_ReceiveBuffer.size() < packetLength)
			return;
		const BYTE* payload = m_ReceiveBuffer.data() + sizeof(header);
		const Command command = static_cast<Command>(header.command);
		if (header.status != ERROR_SUCCESS)
		{
			if (command == Command::DesktopFrame ||
				command == Command::BackgroundFrame)
				m_FrameInProgress = false;
			if (command == Command::BackgroundFrame &&
				header.status == ERROR_INVALID_STATE)
				SetBackgroundSessionReady(false);
			if (command == Command::BackgroundSessionStart)
			{
				SetBackgroundSessionReady(false);
				if (CWnd* start = GetDlgItem(IDC_BUTTON_BACKGROUND_START))
					start->EnableWindow(TRUE);
			}
			SetStatus(_T("操作失败：") +
				Utf8ToCString(payload, header.payloadLength));
		}
		else if (command == Command::DesktopFrame ||
			command == Command::BackgroundFrame)
		{
			if (!ProcessFrameChunk(payload, header.payloadLength))
			{
				m_FrameInProgress = false;
				m_FrameRequestTick = 0;
				m_FrameBytes.clear();
				m_ForceKeyFrame = true;
				SetStatus(_T("桌面帧数据格式无效。"));
			}
		}
		else if (command == Command::DesktopDisplayList ||
			command == Command::BackgroundDisplayList)
		{
			if (!ProcessDisplayList(payload, header.payloadLength))
				SetStatus(_T("显示器列表格式无效。"));
		}
		else if ((command == Command::DesktopClipboardGet ||
			command == Command::BackgroundClipboardGet) &&
			IsDlgButtonChecked(IDC_CHECK_DESKTOP_CLIPBOARD) == BST_CHECKED)
		{
			const CString remote = Utf8ToCString(payload,
				header.payloadLength);
			if (!remote.IsEmpty() && remote != m_LastClipboardText)
			{
				WriteLocalClipboardText(remote);
				m_LastClipboardText = remote;
			}
		}
		else if (command == Command::BackgroundSessionStart ||
			command == Command::BackgroundSessionStop ||
			command == Command::BackgroundSessionStatus)
		{
			if (header.payloadLength < sizeof(BackgroundSessionStatusHeader))
				SetStatus(_T("隔离桌面会话状态格式无效。"));
			else
			{
				BackgroundSessionStatusHeader session = {};
				::CopyMemory(&session, payload, sizeof(session));
				const bool valid = session.desktopNameLength ==
					header.payloadLength - sizeof(session);
				const bool ready = valid && (session.flags &
					kBackgroundSessionActive) != 0;
				SetBackgroundSessionReady(ready);
				if (ready)
				{
					SetStatus(_T("隔离协助桌面已获本机授权，正在获取画面..."));
					RequestDisplayList();
					RequestNewFrame();
				}
				else
					SetStatus(_T("隔离协助桌面已关闭。"));
			}
		}
		else if (command == Command::BackgroundLaunch)
		{
			SetStatus(_T("应用已在隔离协助桌面启动。"));
			m_ForceKeyFrame = true;
			if (!m_FrameInProgress) RequestNewFrame();
		}
		m_ReceiveBuffer.erase(m_ReceiveBuffer.begin(),
			m_ReceiveBuffer.begin() + packetLength);
	}
}

bool CRemoteDesktopDlg::ProcessDisplayList(const BYTE* payload, size_t length)
{
	using namespace pcremote_diag;
	if (payload == NULL || length < sizeof(std::uint32_t)) return false;
	std::uint32_t count = 0;
	::CopyMemory(&count, payload, sizeof(count));
	size_t offset = sizeof(count);
	std::vector<RemoteDesktopDisplayInfo> parsed;
	for (std::uint32_t index = 0; index < count; ++index)
	{
		if (length - offset < sizeof(DesktopDisplayEntryHeader)) return false;
		DesktopDisplayEntryHeader entry = {};
		::CopyMemory(&entry, payload + offset, sizeof(entry));
		offset += sizeof(entry);
		if (entry.nameLength > length - offset || entry.screenWidth == 0 ||
			entry.screenHeight == 0) return false;
		RemoteDesktopDisplayInfo display = {};
		display.displayId = entry.displayId;
		display.screenLeft = entry.screenLeft;
		display.screenTop = entry.screenTop;
		display.screenWidth = entry.screenWidth;
		display.screenHeight = entry.screenHeight;
		display.flags = entry.flags;
		display.name = Utf8ToCString(payload + offset, entry.nameLength);
		offset += entry.nameLength;
		parsed.push_back(display);
	}
	if (offset != length) return false;
	m_Displays.swap(parsed);
	::CComboBox* combo = static_cast<::CComboBox*>(
		GetDlgItem(IDC_COMBO_DESKTOP_DISPLAY));
	const DWORD selected = SelectedDisplayId();
	combo->ResetContent();
	int row = combo->AddString(_T("全部屏幕（虚拟桌面）"));
	combo->SetItemData(row, 0);
	int selectedRow = selected == 0 ? row : -1;
	for (const RemoteDesktopDisplayInfo& display : m_Displays)
	{
		CString label;
		label.Format(_T("%s · %ux%u%s"), display.name.GetString(),
			display.screenWidth, display.screenHeight,
			(display.flags & kDesktopDisplayPrimary) != 0 ? _T("（主）") : _T(""));
		row = combo->AddString(label);
		combo->SetItemData(row, display.displayId);
		if (display.displayId == selected) selectedRow = row;
	}
	combo->SetCurSel(selectedRow >= 0 ? selectedRow : 0);
	return true;
}

bool CRemoteDesktopDlg::ProcessFrameChunk(const BYTE* payload, size_t length)
{
	using namespace pcremote_diag;
	if (!m_FrameInProgress || payload == NULL ||
		length < sizeof(DesktopFrameResponseHeader))
		return false;
	DesktopFrameResponseHeader header = {};
	::CopyMemory(&header, payload, sizeof(header));
	if (header.frameId == 0 || header.totalSize == 0 ||
		header.totalSize > kMaximumDesktopFrameBytes ||
		header.dataLength != length - sizeof(header) ||
		header.offset != m_FrameBytes.size() ||
		header.screenWidth == 0 || header.screenHeight == 0 ||
		header.screenWidth > 32768 || header.screenHeight > 32768)
		return false;
	m_FrameRequestTick = ::GetTickCount64();
	if (header.offset == 0)
	{
		m_FrameId = header.frameId;
		m_FrameTotal = header.totalSize;
		m_ScreenLeft = header.screenLeft;
		m_ScreenTop = header.screenTop;
		m_ScreenWidth = header.screenWidth;
		m_ScreenHeight = header.screenHeight;
		m_ActualCaptureBackend = header.captureBackend;
		m_FrameFlags = header.flags & (kDesktopFrameKeyFrame |
			kDesktopFrameDelta);
		if (m_FrameFlags != kDesktopFrameKeyFrame &&
			m_FrameFlags != kDesktopFrameDelta)
			return false;
		m_FrameBytes.reserve(static_cast<size_t>(header.totalSize));
	}
	else if (header.frameId != m_FrameId ||
		header.totalSize != m_FrameTotal ||
		header.screenLeft != m_ScreenLeft ||
		header.screenTop != m_ScreenTop ||
		header.screenWidth != m_ScreenWidth ||
		header.screenHeight != m_ScreenHeight ||
		header.captureBackend != m_ActualCaptureBackend)
		return false;
	else if ((header.flags & (kDesktopFrameKeyFrame | kDesktopFrameDelta)) !=
		m_FrameFlags)
		return false;
	m_FrameBytes.insert(m_FrameBytes.end(), payload + sizeof(header),
		payload + length);
	if ((header.flags & kDesktopFrameLast) != 0)
	{
		if (m_FrameBytes.size() != m_FrameTotal)
			return false;
		m_FrameInProgress = false;
		m_FrameRequestTick = 0;
		UpdatePerformance(m_FrameBytes.size());
		if ((m_FrameFlags & kDesktopFrameKeyFrame) != 0)
		{
			if (m_SnapshotPending) SaveSnapshot();
			if (m_Recording) RecordCurrentFrame();
		}
		const bool decoded = DecodeAndDisplayFrame();
		m_ForceKeyFrame = !decoded;
		return decoded;
	}
	RequestFrameChunk(m_FrameId, m_FrameBytes.size());
	return true;
}

bool CRemoteDesktopDlg::DecodeAndDisplayFrame()
{
	if (m_GdiPlusToken == 0 || m_FrameBytes.empty())
		return false;
	const bool delta = (m_FrameFlags &
		pcremote_diag::kDesktopFrameDelta) != 0;
	if (delta)
	{
		if (!DecodeDeltaFrame()) return false;
	}
	else
	{
		HBITMAP bitmap = DecodeJpegBitmap(m_FrameBytes.data(),
			m_FrameBytes.size());
		if (bitmap == NULL) return false;
		m_DesktopView.SetFrame(bitmap, m_ScreenLeft, m_ScreenTop,
			m_ScreenWidth, m_ScreenHeight);
		m_ForceKeyFrame = false;
	}
	const CString backend = m_ActualCaptureBackend == 3 ? _T("隔离 GDI") :
		m_ActualCaptureBackend == static_cast<DWORD>(
			pcremote_diag::DesktopCaptureBackend::Dxgi) ? _T("DXGI") : _T("GDI");
	CString status;
	status.Format(_T("画面 %ux%u · %s · %s · %s · FPS %.1f%s"),
		m_ScreenWidth, m_ScreenHeight,
		delta ? _T("高速差分") : _T("完整 JPEG"),
		FormatFrameBytes(m_FrameBytes.size()).GetString(), backend.GetString(),
		m_CurrentFps, m_Recording ? _T(" · 录制中") : _T(" · 预览"));
	if (m_LoopbackPreview &&
		IsDlgButtonChecked(IDC_CHECK_DESKTOP_AUTO) != BST_CHECKED)
	{
		status += _T(" · 本机回环已暂停自动刷新");
	}
	SetStatus(status);
	m_FrameBytes.clear();
	return true;
}

bool CRemoteDesktopDlg::DecodeDeltaFrame()
{
	using namespace pcremote_diag;
	if (m_FrameBytes.size() < sizeof(DesktopDeltaFrameHeader)) return false;
	DesktopDeltaFrameHeader frameHeader = {};
	::CopyMemory(&frameHeader, m_FrameBytes.data(), sizeof(frameHeader));
	if (frameHeader.rectCount > 256) return false;
	size_t offset = sizeof(frameHeader);
	struct Patch
	{
		DesktopDeltaRectHeader header;
		size_t dataOffset;
	};
	std::vector<Patch> patches;
	patches.reserve(frameHeader.rectCount);
	for (std::uint32_t index = 0; index < frameHeader.rectCount; ++index)
	{
		if (m_FrameBytes.size() - offset < sizeof(DesktopDeltaRectHeader))
			return false;
		Patch patch = {};
		::CopyMemory(&patch.header, m_FrameBytes.data() + offset,
			sizeof(patch.header));
		offset += sizeof(patch.header);
		if (patch.header.left < 0 || patch.header.top < 0 ||
			patch.header.width == 0 || patch.header.height == 0 ||
			static_cast<ULONGLONG>(patch.header.left) + patch.header.width >
				m_ScreenWidth ||
			static_cast<ULONGLONG>(patch.header.top) + patch.header.height >
				m_ScreenHeight ||
			patch.header.dataLength > m_FrameBytes.size() - offset)
			return false;
		patch.dataOffset = offset;
		patches.push_back(patch);
		offset += patch.header.dataLength;
	}
	if (offset != m_FrameBytes.size()) return false;
	for (const Patch& patch : patches)
	{
		HBITMAP bitmap = DecodeJpegBitmap(m_FrameBytes.data() +
			patch.dataOffset, patch.header.dataLength);
		if (!m_DesktopView.ApplyFramePatch(bitmap, patch.header.left,
			patch.header.top, patch.header.width, patch.header.height))
			return false;
	}
	return true;
}

DWORD CRemoteDesktopDlg::SelectedQuality() const
{
	BOOL translated = FALSE;
	DWORD quality = GetDlgItemInt(IDC_EDIT_DESKTOP_QUALITY, &translated,
		FALSE);
	if (!translated) quality = 55;
	return (std::max<DWORD>)(10, (std::min<DWORD>)(quality, 95));
}

DWORD CRemoteDesktopDlg::SelectedDisplayId() const
{
	const ::CComboBox* combo = static_cast<const ::CComboBox*>(
		GetDlgItem(IDC_COMBO_DESKTOP_DISPLAY));
	return combo != NULL && combo->GetCurSel() >= 0 ? static_cast<DWORD>(
		combo->GetItemData(combo->GetCurSel())) : 0;
}

DWORD CRemoteDesktopDlg::SelectedCaptureBackend() const
{
	const ::CComboBox* combo = static_cast<const ::CComboBox*>(
		GetDlgItem(IDC_COMBO_DESKTOP_BACKEND));
	return combo != NULL && combo->GetCurSel() >= 0 ? static_cast<DWORD>(
		combo->GetItemData(combo->GetCurSel())) : 0;
}

bool CRemoteDesktopDlg::UseQuickDeltaMode() const
{
	const ::CComboBox* combo = static_cast<const ::CComboBox*>(
		GetDlgItem(IDC_COMBO_DESKTOP_MODE));
	return combo == NULL || combo->GetCurSel() < 0 ||
		combo->GetItemData(combo->GetCurSel()) == 0;
}

DWORD CRemoteDesktopDlg::RefreshInterval() const
{
	if (IsDlgButtonChecked(IDC_CHECK_DESKTOP_60FPS) == BST_CHECKED)
		return 16;
	BOOL translated = FALSE;
	DWORD interval = GetDlgItemInt(IDC_EDIT_DESKTOP_INTERVAL, &translated,
		FALSE);
	if (!translated) interval = 50;
	return interval == 0 ? 16 : (std::max<DWORD>)(16,
		(std::min<DWORD>)(interval, 5000));
}

bool CRemoteDesktopDlg::IsLoopbackAddress() const
{
	CString address(m_Address);
	address.Trim();
	address.MakeLower();
	return address.Left(4) == _T("127.") || address == _T("::1") ||
		address == _T("[::1]") || address == _T("localhost");
}

void CRemoteDesktopDlg::ResetRefreshTimer()
{
	KillTimer(IDT_DESKTOP_REFRESH);
	SetTimer(IDT_DESKTOP_REFRESH, RefreshInterval(), NULL);
}

void CRemoteDesktopDlg::UpdatePerformance(size_t)
{
	const ULONGLONG now = ::GetTickCount64();
	++m_FpsFrameCount;
	const ULONGLONG elapsed = now - m_FpsWindowTick;
	if (elapsed >= 500)
	{
		m_CurrentFps = static_cast<double>(m_FpsFrameCount) * 1000.0 /
			static_cast<double>(elapsed);
		m_FpsFrameCount = 0;
		m_FpsWindowTick = now;
	}
	CString overlay;
	overlay.Format(_T("FPS: %.1f"), m_CurrentFps);
	m_DesktopView.SetOverlayText(overlay);
	m_LastFrameTick = now;
}

void CRemoteDesktopDlg::SaveSnapshot()
{
	m_SnapshotPending = false;
	const CString directory = ApplicationOutputDirectory(_T("Captures"));
	if (directory.IsEmpty()) return;
	const CString path = directory + _T("\\") +
		TimestampName(_T("Desktop"), _T(".jpg"));
	try
	{
		CFile file(path, CFile::modeCreate | CFile::modeWrite |
			CFile::shareDenyWrite);
		file.Write(m_FrameBytes.data(), static_cast<UINT>(m_FrameBytes.size()));
		file.Close();
		SetStatus(_T("截屏已保存：") + path);
	}
	catch (CFileException* error)
	{
		error->Delete();
		SetStatus(_T("截屏保存失败。"));
	}
}

void CRemoteDesktopDlg::ToggleRecording()
{
	if (!m_Recording)
	{
		const CString directory = ApplicationOutputDirectory(_T("Recordings"));
		m_RecordPath = directory + _T("\\") +
			TimestampName(_T("Desktop"), _T(".mjpeg"));
		try
		{
			m_RecordFile.reset(new CFile(m_RecordPath,
				CFile::modeCreate | CFile::modeWrite | CFile::shareDenyWrite));
			m_Recording = true;
			m_RecordedFrames = 0;
			SetDlgItemText(IDC_BUTTON_DESKTOP_RECORD, _T("停止"));
			SetStatus(_T("开始录制 MJPEG：") + m_RecordPath);
		}
		catch (CFileException* error)
		{
			error->Delete();
			m_RecordFile.reset();
			SetStatus(_T("无法创建录制文件。"));
		}
	}
	else
	{
		if (m_RecordFile) m_RecordFile->Close();
		m_RecordFile.reset();
		m_Recording = false;
		SetDlgItemText(IDC_BUTTON_DESKTOP_RECORD, _T("录制"));
		CString status;
		status.Format(_T("录制完成：%u 帧，%s"), m_RecordedFrames,
			m_RecordPath.GetString());
		SetStatus(status);
	}
}

void CRemoteDesktopDlg::RecordCurrentFrame()
{
	if (!m_RecordFile || m_FrameBytes.empty()) return;
	try
	{
		m_RecordFile->Write(m_FrameBytes.data(),
			static_cast<UINT>(m_FrameBytes.size()));
		++m_RecordedFrames;
		if ((m_RecordedFrames % 30) == 0) m_RecordFile->Flush();
	}
	catch (CFileException* error)
	{
		error->Delete();
		ToggleRecording();
		SetStatus(_T("录制写入失败，已经安全停止。"));
	}
}

CString CRemoteDesktopDlg::ReadLocalClipboardText() const
{
	CString result;
	if (!::OpenClipboard(GetSafeHwnd())) return result;
	HANDLE data = ::GetClipboardData(CF_UNICODETEXT);
	if (data != NULL)
	{
		const wchar_t* value = static_cast<const wchar_t*>(::GlobalLock(data));
		if (value != NULL)
		{
			result = value;
			::GlobalUnlock(data);
		}
	}
	::CloseClipboard();
	return result;
}

void CRemoteDesktopDlg::WriteLocalClipboardText(const CString& text)
{
	if (!::OpenClipboard(GetSafeHwnd())) return;
	if (!::EmptyClipboard()) { ::CloseClipboard(); return; }
	const SIZE_T bytes = (text.GetLength() + 1) * sizeof(wchar_t);
	HGLOBAL memory = ::GlobalAlloc(GMEM_MOVEABLE, bytes);
	if (memory != NULL)
	{
		void* target = ::GlobalLock(memory);
		if (target != NULL)
		{
			::CopyMemory(target, text.GetString(), bytes);
			::GlobalUnlock(memory);
			if (::SetClipboardData(CF_UNICODETEXT, memory) != NULL)
				memory = NULL;
		}
		if (memory != NULL) ::GlobalFree(memory);
	}
	::CloseClipboard();
}

void CRemoteDesktopDlg::SynchronizeClipboard()
{
	const CString local = ReadLocalClipboardText();
	if (!local.IsEmpty() && local != m_LastClipboardText)
	{
		const int bytes = ::WideCharToMultiByte(CP_UTF8, 0, local,
			local.GetLength(), NULL, 0, NULL, NULL);
		if (bytes > 0)
		{
			std::string utf8(static_cast<size_t>(bytes), '\0');
			::WideCharToMultiByte(CP_UTF8, 0, local, local.GetLength(),
				&utf8[0], bytes, NULL, NULL);
			SendRequest(ClipboardSetCommand(), utf8.data(),
				static_cast<UINT>(utf8.size()));
			m_LastClipboardText = local;
		}
	}
	const DWORD request = 0;
	SendRequest(ClipboardGetCommand(), &request,
		sizeof(request));
}

void CRemoteDesktopDlg::ApplyRemoteSessionOptions()
{
	if (m_BackgroundMode) return;
	DWORD flags = 0;
	if (IsDlgButtonChecked(IDC_CHECK_DESKTOP_PRIVACY) == BST_CHECKED)
		flags |= pcremote_diag::kDesktopSessionPrivacyScreen;
	if (IsDlgButtonChecked(IDC_CHECK_DESKTOP_BLOCK_INPUT) == BST_CHECKED)
		flags |= pcremote_diag::kDesktopSessionBlockLocalInput;
	const pcremote_diag::DesktopSessionOptionsHeader options = {
		flags, 15000
	};
	SendRequest(static_cast<UINT>(
		pcremote_diag::Command::DesktopSessionOptions), &options,
		sizeof(options));
}

UINT CRemoteDesktopDlg::FrameCommand() const
{
	return static_cast<UINT>(m_BackgroundMode ?
		pcremote_diag::Command::BackgroundFrame :
		pcremote_diag::Command::DesktopFrame);
}

UINT CRemoteDesktopDlg::InputCommand() const
{
	return static_cast<UINT>(m_BackgroundMode ?
		pcremote_diag::Command::BackgroundInput :
		pcremote_diag::Command::DesktopInput);
}

UINT CRemoteDesktopDlg::DisplayListCommand() const
{
	return static_cast<UINT>(m_BackgroundMode ?
		pcremote_diag::Command::BackgroundDisplayList :
		pcremote_diag::Command::DesktopDisplayList);
}

UINT CRemoteDesktopDlg::ClipboardGetCommand() const
{
	return static_cast<UINT>(m_BackgroundMode ?
		pcremote_diag::Command::BackgroundClipboardGet :
		pcremote_diag::Command::DesktopClipboardGet);
}

UINT CRemoteDesktopDlg::ClipboardSetCommand() const
{
	return static_cast<UINT>(m_BackgroundMode ?
		pcremote_diag::Command::BackgroundClipboardSet :
		pcremote_diag::Command::DesktopClipboardSet);
}

void CRemoteDesktopDlg::SetBackgroundSessionReady(bool ready)
{
	m_BackgroundSessionReady = ready;
	if (!m_BackgroundMode) return;
	if (CWnd* start = GetDlgItem(IDC_BUTTON_BACKGROUND_START))
		start->EnableWindow(!ready);
	if (CWnd* stop = GetDlgItem(IDC_BUTTON_BACKGROUND_STOP))
		stop->EnableWindow(ready);
	if (CWnd* launch = GetDlgItem(IDC_BUTTON_BACKGROUND_LAUNCH))
		launch->EnableWindow(ready);
	if (CWnd* applications = GetDlgItem(IDC_COMBO_BACKGROUND_APP))
		applications->EnableWindow(ready);
}

void CRemoteDesktopDlg::SetStatus(const CString& text)
{
	SetDlgItemText(IDC_STATIC_DESKTOP_STATUS, text);
}

void CRemoteDesktopDlg::LayoutControls(int width, int height)
{
	if (m_DesktopView.GetSafeHwnd() == NULL || width <= 0 || height <= 0)
		return;
	const int margin = 8;

	// Resource coordinates are dialog units, while MoveWindow uses pixels.
	// The old fixed 90/124-pixel top edge therefore covered the lower half of
	// the toolbar at 125%/150% DPI. Measure the actual scaled child windows.
	const UINT toolbarIds[] = {
		IDC_BUTTON_BACKGROUND_START, IDC_BUTTON_BACKGROUND_STOP,
		IDC_COMBO_BACKGROUND_APP, IDC_BUTTON_BACKGROUND_LAUNCH,
		IDC_STATIC_BACKGROUND_NOTICE, IDC_BUTTON_DESKTOP_REFRESH,
		IDC_STATIC_DESKTOP_DISPLAY, IDC_COMBO_DESKTOP_DISPLAY,
		IDC_CHECK_DESKTOP_AUTO, IDC_CHECK_DESKTOP_CONTROL,
		IDC_CHECK_DESKTOP_KEYBOARD, IDC_CHECK_DESKTOP_CLIPBOARD,
		IDC_CHECK_DESKTOP_PRIVACY, IDC_BUTTON_DESKTOP_FULLSCREEN,
		IDC_STATIC_DESKTOP_TARGET, IDC_CHECK_DESKTOP_BLOCK_INPUT,
		IDC_CHECK_DESKTOP_HIDE_CURSOR, IDC_STATIC_DESKTOP_CAPTURE,
		IDC_COMBO_DESKTOP_BACKEND, IDC_STATIC_DESKTOP_MODE,
		IDC_COMBO_DESKTOP_MODE, IDC_CHECK_DESKTOP_60FPS,
		IDC_STATIC_DESKTOP_INTERVAL, IDC_EDIT_DESKTOP_INTERVAL,
		IDC_SPIN_DESKTOP_INTERVAL, IDC_STATIC_DESKTOP_MS,
		IDC_STATIC_DESKTOP_QUALITY, IDC_EDIT_DESKTOP_QUALITY,
		IDC_SPIN_DESKTOP_QUALITY, IDC_BUTTON_DESKTOP_RECORD
	};
	int toolbarBottom = margin;
	for (UINT id : toolbarIds)
	{
		CWnd* control = GetDlgItem(id);
		if (control == NULL || (control->GetStyle() & WS_VISIBLE) == 0)
			continue;
		CRect rectangle;
		control->GetWindowRect(&rectangle);
		ScreenToClient(&rectangle);
		toolbarBottom = (std::max)(toolbarBottom,
			static_cast<int>(rectangle.bottom));
	}
	const int viewTop = toolbarBottom + margin;

	int closeWidth = 56;
	int bottomHeight = 22;
	if (CWnd* close = GetDlgItem(IDCANCEL))
	{
		CRect rectangle;
		close->GetWindowRect(&rectangle);
		closeWidth = (std::max)(closeWidth, rectangle.Width());
		bottomHeight = (std::max)(bottomHeight, rectangle.Height());
	}
	if (CWnd* status = GetDlgItem(IDC_STATIC_DESKTOP_STATUS))
	{
		CRect rectangle;
		status->GetWindowRect(&rectangle);
		bottomHeight = (std::max)(bottomHeight, rectangle.Height());
	}
	const int statusTop = height - margin - bottomHeight;
	m_DesktopView.MoveWindow(margin, viewTop, width - margin * 2,
		(std::max)(0, statusTop - viewTop - 6));
	if (CWnd* close = GetDlgItem(IDCANCEL))
		close->MoveWindow(width - margin - closeWidth, statusTop,
			closeWidth, bottomHeight);
	if (CWnd* status = GetDlgItem(IDC_STATIC_DESKTOP_STATUS))
		status->MoveWindow(margin, statusTop,
			(std::max)(0, width - margin * 3 - closeWidth), bottomHeight);
	if (CWnd* target = GetDlgItem(IDC_STATIC_DESKTOP_TARGET))
	{
		CRect rectangle;
		target->GetWindowRect(&rectangle);
		ScreenToClient(&rectangle);
		const int targetWidth = (std::min)(rectangle.Width(),
			(std::max)(120, width / 3));
		target->MoveWindow(width - margin - targetWidth, rectangle.top,
			targetWidth, rectangle.Height());
	}
	if (CWnd* fps = GetDlgItem(IDC_STATIC_DESKTOP_FPS))
		fps->ShowWindow(SW_HIDE);

	// Keep the video surface behind every toolbar control and repaint the
	// complete dialog once, rather than relying on hover invalidation.
	m_DesktopView.SetWindowPos(&CWnd::wndBottom, 0, 0, 0, 0,
		SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
	RedrawWindow(NULL, NULL, RDW_INVALIDATE | RDW_ERASE |
		RDW_ALLCHILDREN | RDW_UPDATENOW);
}
