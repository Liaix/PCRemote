#include "stdafx.h"
#include "PCRemote.h"
#include "resource.h"
#include "RemoteVideoDlg.h"
#include "include/HPSocketServer.h"
#include "../shared/DiagnosticProtocol.h"

#include <objidl.h>
#include <gdiplus.h>

#include <algorithm>
#include <climits>
#include <memory>

namespace
{
	constexpr UINT WM_PCREMOTE_VIDEO_DATA = WM_APP + 112;
	constexpr UINT_PTR IDT_VIDEO_CAPTURE = 1;

	struct VideoDataChunk
	{
		std::vector<BYTE> bytes;
	};

	CString Utf8ToCString(const BYTE* data, size_t length)
	{
		if (data == NULL || length == 0 || length > INT_MAX)
			return CString();
		const int chars = ::MultiByteToWideChar(CP_UTF8, 0,
			reinterpret_cast<LPCCH>(data), static_cast<int>(length), NULL, 0);
		if (chars <= 0) return CString();
		CString result;
		LPWSTR target = result.GetBuffer(chars);
		::MultiByteToWideChar(CP_UTF8, 0, reinterpret_cast<LPCCH>(data),
			static_cast<int>(length), target, chars);
		result.ReleaseBuffer(chars);
		return result;
	}

	CString SnapshotPath()
	{
		wchar_t modulePath[32768] = {};
		if (::GetModuleFileNameW(NULL, modulePath, _countof(modulePath)) == 0)
			return CString();
		wchar_t* slash = ::wcsrchr(modulePath, L'\\');
		if (slash == NULL) return CString();
		*(slash + 1) = L'\0';
		CString directory(modulePath);
		directory += _T("Captures");
		::CreateDirectoryW(directory, NULL);
		SYSTEMTIME time = {};
		::GetLocalTime(&time);
		CString fileName;
		fileName.Format(_T("\\Camera_%04u%02u%02u_%02u%02u%02u.jpg"),
			time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute,
			time.wSecond);
		return directory + fileName;
	}
}

BEGIN_MESSAGE_MAP(CRemoteVideoView, ::CStatic)
	ON_WM_PAINT()
	ON_MESSAGE(WM_ERASEBKGND, &CRemoteVideoView::OnEraseBackground)
END_MESSAGE_MAP()

CRemoteVideoView::CRemoteVideoView()
	: m_Bitmap(NULL), m_Width(0), m_Height(0)
{
}

CRemoteVideoView::~CRemoteVideoView()
{
	ClearFrame();
}

void CRemoteVideoView::SetFrame(HBITMAP bitmap, DWORD width, DWORD height)
{
	if (m_Bitmap != NULL) ::DeleteObject(m_Bitmap);
	m_Bitmap = bitmap;
	m_Width = width;
	m_Height = height;
	Invalidate(FALSE);
}

void CRemoteVideoView::ClearFrame()
{
	if (m_Bitmap != NULL) ::DeleteObject(m_Bitmap);
	m_Bitmap = NULL;
	m_Width = 0;
	m_Height = 0;
}

LRESULT CRemoteVideoView::OnEraseBackground(WPARAM, LPARAM)
{
	return TRUE;
}

void CRemoteVideoView::OnPaint()
{
	::CPaintDC dc(this);
	CRect client;
	GetClientRect(&client);
	dc.FillSolidRect(client, RGB(18, 22, 26));
	if (m_Bitmap == NULL || m_Width == 0 || m_Height == 0)
	{
		dc.SetBkMode(TRANSPARENT);
		dc.SetTextColor(RGB(180, 188, 198));
		dc.DrawText(_T("正在等待远程摄像头..."), client,
			DT_CENTER | DT_VCENTER | DT_SINGLELINE);
		return;
	}
	const double scale = (std::min)(
		static_cast<double>(client.Width()) / m_Width,
		static_cast<double>(client.Height()) / m_Height);
	const int width = (std::max)(1, static_cast<int>(m_Width * scale));
	const int height = (std::max)(1, static_cast<int>(m_Height * scale));
	const int x = (client.Width() - width) / 2;
	const int y = (client.Height() - height) / 2;
	::CDC memory;
	memory.CreateCompatibleDC(&dc);
	HGDIOBJ previous = ::SelectObject(memory.GetSafeHdc(), m_Bitmap);
	::SetStretchBltMode(dc.GetSafeHdc(), HALFTONE);
	::StretchBlt(dc.GetSafeHdc(), x, y, width, height,
		memory.GetSafeHdc(), 0, 0, m_Width, m_Height, SRCCOPY);
	::SelectObject(memory.GetSafeHdc(), previous);
}

BEGIN_MESSAGE_MAP(CRemoteVideoDlg, CDialogEx)
	ON_WM_DESTROY()
	ON_WM_SIZE()
	ON_WM_TIMER()
	ON_BN_CLICKED(IDC_BUTTON_VIDEO_START, &CRemoteVideoDlg::OnStartStop)
	ON_BN_CLICKED(IDC_BUTTON_VIDEO_SNAPSHOT, &CRemoteVideoDlg::OnSnapshot)
	ON_CBN_SELCHANGE(IDC_COMBO_VIDEO_RESOLUTION,
		&CRemoteVideoDlg::OnOptionsChanged)
	ON_EN_CHANGE(IDC_EDIT_VIDEO_QUALITY, &CRemoteVideoDlg::OnOptionsChanged)
	ON_MESSAGE(WM_PCREMOTE_VIDEO_DATA, &CRemoteVideoDlg::OnSocketData)
END_MESSAGE_MAP()

CRemoteVideoDlg::CRemoteVideoDlg(const CString& address,
	ULONG_PTR connectionId, CHPSocketServer* server, CWnd* parent)
	: CDialogEx(IDD, parent), m_Address(address),
	  m_ConnectionId(connectionId), m_Server(server), m_NextRequestId(1),
	  m_Previewing(false), m_RequestPending(false), m_SnapshotPending(false),
	  m_FpsTick(::GetTickCount64()), m_FpsFrames(0), m_Fps(0.0),
	  m_GdiPlusToken(0)
{
}

void CRemoteVideoDlg::DoDataExchange(CDataExchange* dataExchange)
{
	CDialogEx::DoDataExchange(dataExchange);
	DDX_Control(dataExchange, IDC_STATIC_VIDEO_VIEW, m_VideoView);
}

BOOL CRemoteVideoDlg::OnInitDialog()
{
	CDialogEx::OnInitDialog();
	SetWindowText(_T("视频监控 - ") + m_Address);
	SetDlgItemText(IDC_STATIC_VIDEO_TARGET, _T("远程主机：") + m_Address);
	Gdiplus::GdiplusStartupInput input;
	if (Gdiplus::GdiplusStartup(&m_GdiPlusToken, &input, NULL) !=
		Gdiplus::Ok)
		m_GdiPlusToken = 0;
	::CComboBox* resolution = static_cast<::CComboBox*>(
		GetDlgItem(IDC_COMBO_VIDEO_RESOLUTION));
	const LPCTSTR names[] = { _T("320 × 240"), _T("640 × 480"),
		_T("1280 × 720") };
	const DWORD sizes[][2] = { {320, 240}, {640, 480}, {1280, 720} };
	for (int index = 0; index < _countof(names); ++index)
	{
		const int row = resolution->AddString(names[index]);
		resolution->SetItemData(row,
			MAKELONG(sizes[index][0], sizes[index][1]));
	}
	resolution->SetCurSel(1);
	SetDlgItemInt(IDC_EDIT_VIDEO_QUALITY, 70, FALSE);
	static_cast<::CSpinButtonCtrl*>(GetDlgItem(IDC_SPIN_VIDEO_QUALITY))
		->SetRange32(20, 95);
	if (m_Server != NULL)
	{
		const HWND window = GetSafeHwnd();
		const ULONG_PTR connectionId = m_ConnectionId;
		m_Server->SetReceiveHandler(
			[window, connectionId](CHPSocketServer::ConnectionId id,
				const BYTE* data, int length)
			{
				if (id != connectionId || data == NULL || length <= 0 ||
					!::IsWindow(window)) return;
				std::unique_ptr<VideoDataChunk> chunk(new VideoDataChunk());
				chunk->bytes.assign(data, data + length);
				if (::PostMessage(window, WM_PCREMOTE_VIDEO_DATA, 0,
					reinterpret_cast<LPARAM>(chunk.get())))
					chunk.release();
			});
	}
	CRect client;
	GetClientRect(&client);
	LayoutControls(client.Width(), client.Height());
	SetTimer(IDT_VIDEO_CAPTURE, 80, NULL);
	OnStartStop();
	return TRUE;
}

void CRemoteVideoDlg::OnDestroy()
{
	KillTimer(IDT_VIDEO_CAPTURE);
	m_Previewing = false;
	if (m_Server != NULL)
		m_Server->SetReceiveHandler(CHPSocketServer::ReceiveHandler());
	m_VideoView.ClearFrame();
	if (m_GdiPlusToken != 0)
	{
		Gdiplus::GdiplusShutdown(m_GdiPlusToken);
		m_GdiPlusToken = 0;
	}
	CDialogEx::OnDestroy();
}

void CRemoteVideoDlg::OnSize(UINT type, int width, int height)
{
	CDialogEx::OnSize(type, width, height);
	if (type != SIZE_MINIMIZED) LayoutControls(width, height);
}

void CRemoteVideoDlg::OnTimer(UINT_PTR timerId)
{
	if (timerId == IDT_VIDEO_CAPTURE && m_Previewing && !m_RequestPending)
		SendFrameRequest();
	CDialogEx::OnTimer(timerId);
}

void CRemoteVideoDlg::OnStartStop()
{
	m_Previewing = !m_Previewing;
	SetDlgItemText(IDC_BUTTON_VIDEO_START,
		m_Previewing ? _T("停止预览") : _T("开始预览"));
	SetStatus(m_Previewing ? _T("正在打开远程摄像头...") :
		_T("预览已停止。"));
	if (m_Previewing && !m_RequestPending) SendFrameRequest();
}

void CRemoteVideoDlg::OnSnapshot()
{
	m_SnapshotPending = true;
	if (!m_Previewing && !m_RequestPending) SendFrameRequest();
	SetStatus(_T("正在获取快照..."));
}

void CRemoteVideoDlg::OnOptionsChanged()
{
	if (GetSafeHwnd() == NULL) return;
	if (m_Previewing && !m_RequestPending) SendFrameRequest();
}

bool CRemoteVideoDlg::SendFrameRequest()
{
	if (m_Server == NULL || m_ConnectionId == 0) return false;
	const pcremote_diag::VideoFrameRequestHeader request = {
		0, SelectedWidth(), SelectedHeight(), SelectedQuality()
	};
	const pcremote_diag::PacketHeader header = pcremote_diag::MakeHeader(
		pcremote_diag::PacketType::Request, m_NextRequestId++,
		pcremote_diag::Command::VideoFrame, sizeof(request));
	std::vector<BYTE> packet(sizeof(header) + sizeof(request));
	::CopyMemory(packet.data(), &header, sizeof(header));
	::CopyMemory(packet.data() + sizeof(header), &request, sizeof(request));
	m_RequestPending = m_Server->Send(m_ConnectionId, packet.data(),
		static_cast<int>(packet.size()));
	if (!m_RequestPending) SetStatus(_T("视频帧请求发送失败。"));
	return m_RequestPending;
}

LRESULT CRemoteVideoDlg::OnSocketData(WPARAM, LPARAM lParam)
{
	std::unique_ptr<VideoDataChunk> chunk(
		reinterpret_cast<VideoDataChunk*>(lParam));
	if (!chunk || chunk->bytes.empty()) return 0;
	m_ReceiveBuffer.insert(m_ReceiveBuffer.end(), chunk->bytes.begin(),
		chunk->bytes.end());
	ProcessReceiveBuffer();
	return 0;
}

void CRemoteVideoDlg::ProcessReceiveBuffer()
{
	using namespace pcremote_diag;
	while (m_ReceiveBuffer.size() >= sizeof(PacketHeader))
	{
		PacketHeader header = {};
		::CopyMemory(&header, m_ReceiveBuffer.data(), sizeof(header));
		if (!IsValid(header) || header.type != static_cast<std::uint16_t>(
			PacketType::Response))
		{
			m_ReceiveBuffer.clear();
			m_RequestPending = false;
			SetStatus(_T("收到无效的视频响应。"));
			return;
		}
		const size_t packetLength = sizeof(header) + header.payloadLength;
		if (m_ReceiveBuffer.size() < packetLength) return;
		const BYTE* payload = m_ReceiveBuffer.data() + sizeof(header);
		if (static_cast<Command>(header.command) == Command::VideoFrame)
		{
			m_RequestPending = false;
			if (header.status != ERROR_SUCCESS)
				SetStatus(_T("预览失败：") +
					Utf8ToCString(payload, header.payloadLength));
			else if (!ProcessVideoFrame(payload, header.payloadLength))
				SetStatus(_T("视频帧数据格式无效。"));
		}
		m_ReceiveBuffer.erase(m_ReceiveBuffer.begin(),
			m_ReceiveBuffer.begin() + packetLength);
	}
}

bool CRemoteVideoDlg::ProcessVideoFrame(const BYTE* payload, size_t length)
{
	using namespace pcremote_diag;
	if (payload == NULL || length < sizeof(VideoFrameResponseHeader))
		return false;
	VideoFrameResponseHeader header = {};
	::CopyMemory(&header, payload, sizeof(header));
	if (header.dataLength != length - sizeof(header) ||
		header.width == 0 || header.height == 0 ||
		header.width > 4096 || header.height > 2160)
		return false;
	const BYTE* jpeg = payload + sizeof(header);
	if (m_SnapshotPending)
	{
		SaveSnapshot(jpeg, header.dataLength);
		m_SnapshotPending = false;
	}
	if (!DecodeFrame(jpeg, header.dataLength, header.width, header.height))
		return false;
	++m_FpsFrames;
	const ULONGLONG now = ::GetTickCount64();
	const ULONGLONG elapsed = now - m_FpsTick;
	if (elapsed >= 500)
	{
		m_Fps = static_cast<double>(m_FpsFrames) * 1000.0 / elapsed;
		m_FpsFrames = 0;
		m_FpsTick = now;
	}
	CString status;
	status.Format(_T("预览中 · %u × %u · JPEG %.1f KB · FPS %.1f"),
		header.width, header.height, header.dataLength / 1024.0, m_Fps);
	SetStatus(status);
	return true;
}

bool CRemoteVideoDlg::DecodeFrame(const BYTE* data, size_t length,
	DWORD width, DWORD height)
{
	if (m_GdiPlusToken == 0 || data == NULL || length == 0) return false;
	HGLOBAL global = ::GlobalAlloc(GMEM_MOVEABLE, length);
	if (global == NULL) return false;
	void* bytes = ::GlobalLock(global);
	if (bytes == NULL)
	{
		::GlobalFree(global);
		return false;
	}
	::CopyMemory(bytes, data, length);
	::GlobalUnlock(global);
	IStream* stream = NULL;
	if (::CreateStreamOnHGlobal(global, TRUE, &stream) != S_OK)
	{
		::GlobalFree(global);
		return false;
	}
	HBITMAP bitmap = NULL;
	{
		Gdiplus::Bitmap image(stream);
		if (image.GetLastStatus() == Gdiplus::Ok)
			image.GetHBITMAP(Gdiplus::Color(0, 0, 0), &bitmap);
	}
	stream->Release();
	if (bitmap == NULL) return false;
	m_VideoView.SetFrame(bitmap, width, height);
	return true;
}

void CRemoteVideoDlg::SaveSnapshot(const BYTE* data, size_t length)
{
	const CString path = SnapshotPath();
	try
	{
		CFile file(path, CFile::modeCreate | CFile::modeWrite |
			CFile::shareDenyWrite);
		file.Write(data, static_cast<UINT>(length));
		file.Close();
	}
	catch (CFileException* exception)
	{
		exception->Delete();
		SetStatus(_T("快照保存失败。"));
	}
}

DWORD CRemoteVideoDlg::SelectedWidth() const
{
	const ::CComboBox* combo = static_cast<const ::CComboBox*>(
		GetDlgItem(IDC_COMBO_VIDEO_RESOLUTION));
	return combo != NULL && combo->GetCurSel() >= 0 ? LOWORD(
		combo->GetItemData(combo->GetCurSel())) : 640;
}

DWORD CRemoteVideoDlg::SelectedHeight() const
{
	const ::CComboBox* combo = static_cast<const ::CComboBox*>(
		GetDlgItem(IDC_COMBO_VIDEO_RESOLUTION));
	return combo != NULL && combo->GetCurSel() >= 0 ? HIWORD(
		combo->GetItemData(combo->GetCurSel())) : 480;
}

DWORD CRemoteVideoDlg::SelectedQuality() const
{
	BOOL translated = FALSE;
	DWORD quality = GetDlgItemInt(IDC_EDIT_VIDEO_QUALITY, &translated, FALSE);
	if (!translated) quality = 70;
	return (std::max<DWORD>)(20, (std::min<DWORD>)(quality, 95));
}

void CRemoteVideoDlg::SetStatus(const CString& text)
{
	SetDlgItemText(IDC_STATIC_VIDEO_STATUS, text);
}

void CRemoteVideoDlg::LayoutControls(int width, int height)
{
	if (m_VideoView.GetSafeHwnd() == NULL || width <= 0 || height <= 0)
		return;
	const int margin = 8;
	const int viewTop = 46;
	const int statusHeight = 24;
	const int statusTop = height - margin - statusHeight;
	m_VideoView.MoveWindow(margin, viewTop, width - margin * 2,
		(std::max)(20, statusTop - viewTop - 8));
	if (CWnd* status = GetDlgItem(IDC_STATIC_VIDEO_STATUS))
		status->MoveWindow(margin, statusTop, (std::max)(0, width - 86),
			statusHeight);
	if (CWnd* close = GetDlgItem(IDCANCEL))
		close->MoveWindow((std::max)(margin, width - 68), statusTop, 60,
			statusHeight);
	if (CWnd* target = GetDlgItem(IDC_STATIC_VIDEO_TARGET))
		target->MoveWindow(440, 14, (std::max)(0, width - 452), 18);
}
