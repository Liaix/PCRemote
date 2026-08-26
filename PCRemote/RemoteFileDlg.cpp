#include "stdafx.h"
#include "PCRemote.h"
#include "resource.h"
#include "RemoteFileDlg.h"
#include "DownloadManager.h"
#include "include/HPSocketServer.h"
#include "../shared/DiagnosticProtocol.h"

#include <algorithm>
#include <climits>
#include <memory>
#include <string>

namespace
{
	constexpr UINT WM_PCREMOTE_FILE_DATA = WM_APP + 109;

	struct FileDataChunk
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

	std::string CStringToUtf8(const CString& text)
	{
		if (text.IsEmpty())
			return std::string();
		const int bytes = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
			text.GetString(), text.GetLength(), NULL, 0, NULL, NULL);
		if (bytes <= 0)
			return std::string();
		std::string result(static_cast<size_t>(bytes), '\0');
		::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
			text.GetString(), text.GetLength(), &result[0], bytes, NULL, NULL);
		return result;
	}

	CString FormatBytes(ULONGLONG bytes)
	{
		CString text;
		if (bytes >= 1024ull * 1024 * 1024)
			text.Format(_T("%.2f GB"), static_cast<double>(bytes) /
				(1024.0 * 1024 * 1024));
		else if (bytes >= 1024ull * 1024)
			text.Format(_T("%.2f MB"), static_cast<double>(bytes) /
				(1024.0 * 1024));
		else if (bytes >= 1024)
			text.Format(_T("%.2f KB"), static_cast<double>(bytes) / 1024.0);
		else
			text.Format(_T("%llu B"), bytes);
		return text;
	}

	LPCTSTR DriveTypeText(DWORD type)
	{
		switch (type)
		{
		case DRIVE_REMOVABLE: return _T("可移动磁盘");
		case DRIVE_FIXED: return _T("本地磁盘");
		case DRIVE_REMOTE: return _T("网络磁盘");
		case DRIVE_CDROM: return _T("光驱");
		case DRIVE_RAMDISK: return _T("RAM 磁盘");
		default: return _T("磁盘");
		}
	}

	CString FormatFileTime(ULONGLONG value)
	{
		if (value == 0)
			return CString();
		ULARGE_INTEGER integer = {};
		integer.QuadPart = value;
		FILETIME utc = { integer.LowPart, integer.HighPart };
		FILETIME local = {};
		SYSTEMTIME time = {};
		if (!::FileTimeToLocalFileTime(&utc, &local) ||
			!::FileTimeToSystemTime(&local, &time))
			return CString();
		CString text;
		text.Format(_T("%04u-%02u-%02u %02u:%02u:%02u"), time.wYear,
			time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond);
		return text;
	}

	bool IsValidFileName(const CString& name)
	{
		if (name.IsEmpty() || name == _T(".") || name == _T(".."))
			return false;
		return name.FindOneOf(_T("\\/:*?\"<>|")) < 0;
	}

	class CFileNameDlg : public CDialogEx
	{
	public:
		CFileNameDlg(const CString& title, const CString& prompt,
			const CString& initial, CWnd* parent)
			: CDialogEx(IDD_DIALOG_REGISTRY_NAME, parent), name(initial),
			  m_Title(title), m_Prompt(prompt) {}
		CString name;
	protected:
		BOOL OnInitDialog() override
		{
			CDialogEx::OnInitDialog();
			SetWindowText(m_Title);
			SetDlgItemText(IDC_STATIC_REGISTRY_PROMPT, m_Prompt);
			SetDlgItemText(IDC_EDIT_REGISTRY_NAME, name);
			::CEdit* edit = static_cast<::CEdit*>(
				GetDlgItem(IDC_EDIT_REGISTRY_NAME));
			edit->SetFocus();
			edit->SetSel(0, -1);
			return FALSE;
		}
		void OnOK() override
		{
			GetDlgItemText(IDC_EDIT_REGISTRY_NAME, name);
			name.Trim();
			if (!IsValidFileName(name))
			{
				MessageBox(_T("名称不能为空，且不能包含 \\ / : * ? \" < > |"),
					m_Title, MB_OK | MB_ICONWARNING);
				return;
			}
			CDialogEx::OnOK();
		}
	private:
		CString m_Title;
		CString m_Prompt;
	};
}

BEGIN_MESSAGE_MAP(CRemoteFileDlg, CDialogEx)
	ON_WM_DESTROY()
	ON_WM_SIZE()
	ON_NOTIFY(NM_DBLCLK, IDC_LIST_FILE, &CRemoteFileDlg::OnDoubleClick)
	ON_BN_CLICKED(IDC_BUTTON_FILE_DRIVES, &CRemoteFileDlg::OnDrives)
	ON_BN_CLICKED(IDC_BUTTON_FILE_UP, &CRemoteFileDlg::OnUp)
	ON_BN_CLICKED(IDC_BUTTON_FILE_REFRESH, &CRemoteFileDlg::OnRefresh)
	ON_BN_CLICKED(IDC_BUTTON_FILE_NEW_FOLDER, &CRemoteFileDlg::OnNewFolder)
	ON_BN_CLICKED(IDC_BUTTON_FILE_RENAME, &CRemoteFileDlg::OnRename)
	ON_BN_CLICKED(IDC_BUTTON_FILE_DELETE, &CRemoteFileDlg::OnDelete)
	ON_BN_CLICKED(IDC_BUTTON_FILE_DOWNLOAD, &CRemoteFileDlg::OnDownload)
	ON_BN_CLICKED(IDC_BUTTON_FILE_UPLOAD, &CRemoteFileDlg::OnUpload)
	ON_MESSAGE(WM_PCREMOTE_FILE_DATA, &CRemoteFileDlg::OnSocketData)
END_MESSAGE_MAP()

CRemoteFileDlg::CRemoteFileDlg(const CString& address,
	ULONG_PTR connectionId, CHPSocketServer* server, CWnd* parent)
	: CDialogEx(IDD, parent), m_Address(address),
	  m_ConnectionId(connectionId), m_Server(server), m_NextRequestId(1),
	  m_RefreshAfterAction(false), m_TransferMode(TransferMode::None),
	  m_LocalFile(INVALID_HANDLE_VALUE), m_TransferOffset(0),
	  m_TransferTotal(0), m_DownloadRecordId(0)
{
}

void CRemoteFileDlg::DoDataExchange(CDataExchange* dataExchange)
{
	CDialogEx::DoDataExchange(dataExchange);
	DDX_Control(dataExchange, IDC_LIST_FILE, m_FileList);
}

BOOL CRemoteFileDlg::OnInitDialog()
{
	CDialogEx::OnInitDialog();
	CString title;
	title.Format(_T("文件管理 - %s"), m_Address.GetString());
	SetWindowText(title);
	SetDlgItemText(IDC_STATIC_FILE_TARGET, _T("远程主机：") +
		m_Address);
	m_FileList.SetExtendedStyle(m_FileList.GetExtendedStyle() |
		LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
	m_FileList.InsertColumn(0, _T("名称"), LVCFMT_LEFT, 250);
	m_FileList.InsertColumn(1, _T("大小/空间"), LVCFMT_RIGHT, 125);
	m_FileList.InsertColumn(2, _T("类型"), LVCFMT_LEFT, 105);
	m_FileList.InsertColumn(3, _T("修改时间"), LVCFMT_LEFT, 155);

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
				std::unique_ptr<FileDataChunk> chunk(new FileDataChunk());
				chunk->bytes.assign(data, data + length);
				if (::PostMessage(window, WM_PCREMOTE_FILE_DATA, 0,
					reinterpret_cast<LPARAM>(chunk.get())))
					chunk.release();
			});
	}
	CRect client;
	GetClientRect(&client);
	LayoutControls(client.Width(), client.Height());
	RequestDrives();
	return TRUE;
}

void CRemoteFileDlg::OnDestroy()
{
	if (m_Server != NULL)
		m_Server->SetReceiveHandler(CHPSocketServer::ReceiveHandler());
	if (m_LocalFile != INVALID_HANDLE_VALUE)
	{
		::CloseHandle(m_LocalFile);
		m_LocalFile = INVALID_HANDLE_VALUE;
		if (m_TransferMode == TransferMode::Download &&
			m_TransferOffset < m_TransferTotal)
			::DeleteFileW(m_LocalTransferPath);
	}
	if (m_DownloadRecordId != 0)
	{
		CDownloadManager::Instance().Finish(m_DownloadRecordId,
			DownloadState::Cancelled, _T("已取消"));
		m_DownloadRecordId = 0;
	}
	CDialogEx::OnDestroy();
}

void CRemoteFileDlg::OnSize(UINT type, int width, int height)
{
	CDialogEx::OnSize(type, width, height);
	if (type != SIZE_MINIMIZED)
		LayoutControls(width, height);
}

void CRemoteFileDlg::OnDoubleClick(NMHDR*, LRESULT* result)
{
	*result = 0;
	Entry entry = {};
	if (!GetSelectedEntry(entry))
		return;
	if (entry.drive)
		RequestDirectory(entry.name);
	else if ((entry.attributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
		RequestDirectory(JoinCurrentPath(entry.name));
	else
		OnDownload();
}

void CRemoteFileDlg::OnDrives()
{
	RequestDrives();
}

void CRemoteFileDlg::OnUp()
{
	if (m_CurrentPath.IsEmpty() || m_CurrentPath.GetLength() <= 3)
	{
		RequestDrives();
		return;
	}
	CString path(m_CurrentPath);
	while (path.GetLength() > 3 &&
		(path[path.GetLength() - 1] == _T('\\') ||
			path[path.GetLength() - 1] == _T('/')))
		path.Delete(path.GetLength() - 1);
	const int slash = path.ReverseFind(_T('\\'));
	if (slash < 0)
		RequestDrives();
	else if (slash == 2)
		RequestDirectory(path.Left(3));
	else
		RequestDirectory(path.Left(slash));
}

void CRemoteFileDlg::OnRefresh()
{
	CString path;
	GetDlgItemText(IDC_EDIT_FILE_PATH, path);
	path.Trim();
	if (path.IsEmpty())
		RequestDrives();
	else
		RequestDirectory(path);
}

void CRemoteFileDlg::OnNewFolder()
{
	if (m_CurrentPath.IsEmpty())
	{
		SetStatus(_T("请先进入一个磁盘或目录。"));
		return;
	}
	CFileNameDlg dialog(_T("新建目录"), _T("名称："),
		CString(), this);
	if (dialog.DoModal() != IDOK)
		return;
	m_RefreshAfterAction = true;
	SetStatus(_T("正在创建目录..."));
	if (!SendPathRequest(static_cast<UINT>(
		pcremote_diag::Command::FileCreateDirectory),
		JoinCurrentPath(dialog.name)))
	{
		m_RefreshAfterAction = false;
		SetStatus(_T("创建目录请求发送失败。"));
	}
}

void CRemoteFileDlg::OnRename()
{
	Entry entry = {};
	if (!GetSelectedEntry(entry) || entry.drive)
	{
		SetStatus(_T("请先选择文件或目录。"));
		return;
	}
	CFileNameDlg dialog(_T("重命名"), _T("新名称："),
		entry.name, this);
	if (dialog.DoModal() != IDOK || dialog.name == entry.name)
		return;
	m_RefreshAfterAction = true;
	SetStatus(_T("正在重命名..."));
	if (!SendRenameRequest(JoinCurrentPath(entry.name),
		JoinCurrentPath(dialog.name)))
	{
		m_RefreshAfterAction = false;
		SetStatus(_T("重命名请求发送失败。"));
	}
}

void CRemoteFileDlg::OnDelete()
{
	Entry entry = {};
	if (!GetSelectedEntry(entry) || entry.drive)
	{
		SetStatus(_T("请先选择文件或空目录。"));
		return;
	}
	CString prompt;
	prompt.Format((entry.attributes & FILE_ATTRIBUTE_DIRECTORY) != 0
		? _T("确定删除空目录“%s”？")
		: _T("确定删除文件“%s”？"), entry.name.GetString());
	if (MessageBox(prompt, _T("文件管理"),
		MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES)
		return;
	m_RefreshAfterAction = true;
	SetStatus(_T("正在删除..."));
	if (!SendPathRequest(static_cast<UINT>(
		pcremote_diag::Command::FileDelete), JoinCurrentPath(entry.name)))
	{
		m_RefreshAfterAction = false;
		SetStatus(_T("删除请求发送失败。"));
	}
}

void CRemoteFileDlg::OnDownload()
{
	if (m_TransferMode != TransferMode::None)
	{
		SetStatus(_T("已有文件正在传输。"));
		return;
	}
	Entry entry = {};
	if (!GetSelectedEntry(entry) || entry.drive ||
		(entry.attributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
	{
		SetStatus(_T("请先选择要下载的文件。"));
		return;
	}
	CFileDialog dialog(FALSE, NULL, entry.name,
		OFN_OVERWRITEPROMPT | OFN_HIDEREADONLY,
		_T("所有文件 (*.*)|*.*||"), this);
	if (dialog.DoModal() != IDOK)
		return;
	m_LocalTransferPath = dialog.GetPathName();
	m_LocalFile = ::CreateFileW(m_LocalTransferPath, GENERIC_WRITE, 0, NULL,
		CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (m_LocalFile == INVALID_HANDLE_VALUE)
	{
		SetStatus(_T("无法创建本地下载文件。"));
		return;
	}
	m_RemoteTransferPath = JoinCurrentPath(entry.name);
	m_TransferOffset = 0;
	m_TransferTotal = entry.size;
	m_TransferMode = TransferMode::Download;
	m_DownloadRecordId = CDownloadManager::Instance().Begin(m_Address,
		m_RemoteTransferPath, m_LocalTransferPath, m_TransferTotal);
	SetStatus(_T("正在下载..."));
	RequestDownloadChunk();
}

void CRemoteFileDlg::OnUpload()
{
	if (m_TransferMode != TransferMode::None)
	{
		SetStatus(_T("已有文件正在传输。"));
		return;
	}
	if (m_CurrentPath.IsEmpty())
	{
		SetStatus(_T("请先进入一个远程目录。"));
		return;
	}
	CFileDialog dialog(TRUE, NULL, NULL,
		OFN_FILEMUSTEXIST | OFN_HIDEREADONLY,
		_T("所有文件 (*.*)|*.*||"), this);
	if (dialog.DoModal() != IDOK)
		return;
	m_LocalTransferPath = dialog.GetPathName();
	const int slash = (std::max)(m_LocalTransferPath.ReverseFind(_T('\\')),
		m_LocalTransferPath.ReverseFind(_T('/')));
	const CString fileName = slash >= 0 ? m_LocalTransferPath.Mid(slash + 1) :
		m_LocalTransferPath;
	m_RemoteTransferPath = JoinCurrentPath(fileName);
	CString prompt;
	prompt.Format(_T("上传到“%s”？远程同名文件将被覆盖。"),
		m_RemoteTransferPath.GetString());
	if (MessageBox(prompt, _T("文件管理"),
		MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES)
		return;
	m_LocalFile = ::CreateFileW(m_LocalTransferPath, GENERIC_READ,
		FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (m_LocalFile == INVALID_HANDLE_VALUE)
	{
		SetStatus(_T("无法打开本地上传文件。"));
		return;
	}
	LARGE_INTEGER size = {};
	if (!::GetFileSizeEx(m_LocalFile, &size))
	{
		::CloseHandle(m_LocalFile);
		m_LocalFile = INVALID_HANDLE_VALUE;
		SetStatus(_T("无法读取本地文件大小。"));
		return;
	}
	m_TransferOffset = 0;
	m_TransferTotal = static_cast<ULONGLONG>(size.QuadPart);
	m_TransferMode = TransferMode::Upload;
	SetStatus(_T("正在上传..."));
	SendUploadChunk();
}

UINT CRemoteFileDlg::SendRequest(UINT command, const void* payload,
	UINT payloadLength)
{
	if (m_Server == NULL || m_ConnectionId == 0 ||
		payloadLength > pcremote_diag::kMaxPayloadLength ||
		(payloadLength > 0 && payload == NULL))
		return 0;
	const UINT requestId = m_NextRequestId++;
	const pcremote_diag::PacketHeader header = pcremote_diag::MakeHeader(
		pcremote_diag::PacketType::Request, requestId,
		static_cast<pcremote_diag::Command>(command), payloadLength);
	std::vector<BYTE> packet(sizeof(header) + payloadLength);
	::CopyMemory(packet.data(), &header, sizeof(header));
	if (payloadLength > 0)
		::CopyMemory(packet.data() + sizeof(header), payload, payloadLength);
	return m_Server->Send(m_ConnectionId, packet.data(),
		static_cast<int>(packet.size())) ? requestId : 0;
}

bool CRemoteFileDlg::SendPathRequest(UINT command, const CString& path)
{
	const std::string utf8 = CStringToUtf8(path);
	if (path.IsEmpty() || utf8.empty())
		return false;
	const pcremote_diag::FilePathRequestHeader header = {
		static_cast<std::uint32_t>(utf8.size())
	};
	std::vector<BYTE> request(sizeof(header) + utf8.size());
	::CopyMemory(request.data(), &header, sizeof(header));
	::CopyMemory(request.data() + sizeof(header), utf8.data(), utf8.size());
	return SendRequest(command, request.data(),
		static_cast<UINT>(request.size())) != 0;
}

bool CRemoteFileDlg::SendRenameRequest(const CString& source,
	const CString& destination)
{
	const std::string sourceUtf8 = CStringToUtf8(source);
	const std::string destinationUtf8 = CStringToUtf8(destination);
	if (sourceUtf8.empty() || destinationUtf8.empty())
		return false;
	const pcremote_diag::FileRenameRequestHeader header = {
		static_cast<std::uint32_t>(sourceUtf8.size()),
		static_cast<std::uint32_t>(destinationUtf8.size())
	};
	std::vector<BYTE> request(sizeof(header) + sourceUtf8.size() +
		destinationUtf8.size());
	::CopyMemory(request.data(), &header, sizeof(header));
	::CopyMemory(request.data() + sizeof(header), sourceUtf8.data(),
		sourceUtf8.size());
	::CopyMemory(request.data() + sizeof(header) + sourceUtf8.size(),
		destinationUtf8.data(), destinationUtf8.size());
	return SendRequest(static_cast<UINT>(
		pcremote_diag::Command::FileRename), request.data(),
		static_cast<UINT>(request.size())) != 0;
}

void CRemoteFileDlg::RequestDrives()
{
	m_CurrentPath.Empty();
	SetDlgItemText(IDC_EDIT_FILE_PATH, _T(""));
	SetStatus(_T("正在读取磁盘列表..."));
	if (SendRequest(static_cast<UINT>(
		pcremote_diag::Command::FileListDrives)) == 0)
		SetStatus(_T("磁盘列表请求发送失败。"));
}

void CRemoteFileDlg::RequestDirectory(const CString& path)
{
	m_CurrentPath = path;
	SetDlgItemText(IDC_EDIT_FILE_PATH, path);
	SetStatus(_T("正在读取目录..."));
	if (!SendPathRequest(static_cast<UINT>(
		pcremote_diag::Command::FileListDirectory), path))
		SetStatus(_T("目录列表请求发送失败。"));
}

void CRemoteFileDlg::RequestDownloadChunk()
{
	const std::string path = CStringToUtf8(m_RemoteTransferPath);
	if (path.empty())
	{
		FinishTransfer(false, _T("远程文件路径编码失败。"));
		return;
	}
	const pcremote_diag::FileReadRequestHeader header = {
		m_TransferOffset, pcremote_diag::kFileTransferChunkLength,
		static_cast<std::uint32_t>(path.size())
	};
	std::vector<BYTE> request(sizeof(header) + path.size());
	::CopyMemory(request.data(), &header, sizeof(header));
	::CopyMemory(request.data() + sizeof(header), path.data(), path.size());
	if (SendRequest(static_cast<UINT>(pcremote_diag::Command::FileRead),
		request.data(), static_cast<UINT>(request.size())) == 0)
		FinishTransfer(false, _T("文件下载请求发送失败。"));
}

void CRemoteFileDlg::SendUploadChunk()
{
	const std::string path = CStringToUtf8(m_RemoteTransferPath);
	if (path.empty() || m_LocalFile == INVALID_HANDLE_VALUE)
	{
		FinishTransfer(false, _T("上传状态无效。"));
		return;
	}
	const DWORD wanted = static_cast<DWORD>((std::min)(
		static_cast<ULONGLONG>(pcremote_diag::kFileTransferChunkLength),
		m_TransferTotal - m_TransferOffset));
	std::vector<BYTE> data(wanted);
	LARGE_INTEGER position = {};
	position.QuadPart = static_cast<LONGLONG>(m_TransferOffset);
	DWORD read = 0;
	if (!::SetFilePointerEx(m_LocalFile, position, NULL, FILE_BEGIN) ||
		(wanted != 0 && !::ReadFile(m_LocalFile, data.data(), wanted,
			&read, NULL)) || read != wanted)
	{
		FinishTransfer(false, _T("读取本地上传文件失败。"));
		return;
	}
	DWORD flags = m_TransferOffset == 0 ?
		pcremote_diag::kFileTransferFirst : 0;
	if (m_TransferOffset + data.size() == m_TransferTotal)
		flags |= pcremote_diag::kFileTransferLast;
	const pcremote_diag::FileWriteRequestHeader header = {
		m_TransferTotal, m_TransferOffset,
		static_cast<std::uint32_t>(data.size()), flags,
		static_cast<std::uint32_t>(path.size())
	};
	std::vector<BYTE> request(sizeof(header) + path.size() + data.size());
	::CopyMemory(request.data(), &header, sizeof(header));
	::CopyMemory(request.data() + sizeof(header), path.data(), path.size());
	if (!data.empty())
		::CopyMemory(request.data() + sizeof(header) + path.size(),
			data.data(), data.size());
	if (SendRequest(static_cast<UINT>(pcremote_diag::Command::FileWrite),
		request.data(), static_cast<UINT>(request.size())) == 0)
		FinishTransfer(false, _T("文件上传请求发送失败。"));
}

LRESULT CRemoteFileDlg::OnSocketData(WPARAM, LPARAM lParam)
{
	std::unique_ptr<FileDataChunk> chunk(
		reinterpret_cast<FileDataChunk*>(lParam));
	if (!chunk || chunk->bytes.empty())
		return 0;
	m_ReceiveBuffer.insert(m_ReceiveBuffer.end(), chunk->bytes.begin(),
		chunk->bytes.end());
	ProcessReceiveBuffer();
	return 0;
}

void CRemoteFileDlg::ProcessReceiveBuffer()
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
			FinishTransfer(false, _T("收到无效的文件管理响应。"));
			return;
		}
		const size_t packetLength = sizeof(header) + header.payloadLength;
		if (m_ReceiveBuffer.size() < packetLength)
			return;
		const BYTE* payload = m_ReceiveBuffer.data() + sizeof(header);
		const Command command = static_cast<Command>(header.command);
		if (header.status != ERROR_SUCCESS)
		{
			const CString error = _T("操作失败：") +
				Utf8ToCString(payload, header.payloadLength);
			if (command == Command::FileRead || command == Command::FileWrite)
				FinishTransfer(false, error);
			else
			{
				m_RefreshAfterAction = false;
				SetStatus(error);
			}
		}
		else if (command == Command::FileListDrives)
		{
			if (!ParseDriveList(payload, header.payloadLength))
				SetStatus(_T("磁盘列表数据格式无效。"));
		}
		else if (command == Command::FileListDirectory)
		{
			if (!ParseDirectoryList(payload, header.payloadLength))
				SetStatus(_T("目录列表数据格式无效。"));
		}
		else if (command == Command::FileRead)
		{
			if (!ProcessDownloadChunk(payload, header.payloadLength))
				FinishTransfer(false, _T("下载数据格式无效。"));
		}
		else if (command == Command::FileWrite)
		{
			if (!ProcessUploadAck(payload, header.payloadLength))
				FinishTransfer(false, _T("上传确认数据格式无效。"));
		}
		else
		{
			SetStatus(Utf8ToCString(payload, header.payloadLength));
			if (m_RefreshAfterAction)
			{
				m_RefreshAfterAction = false;
				RefreshCurrent();
			}
		}
		m_ReceiveBuffer.erase(m_ReceiveBuffer.begin(),
			m_ReceiveBuffer.begin() + packetLength);
	}
}

bool CRemoteFileDlg::ParseDriveList(const BYTE* payload, size_t length)
{
	using namespace pcremote_diag;
	if (payload == NULL || length < sizeof(std::uint32_t))
		return false;
	std::uint32_t count = 0;
	::CopyMemory(&count, payload, sizeof(count));
	size_t offset = sizeof(count);
	std::vector<Entry> entries;
	for (std::uint32_t index = 0; index < count; ++index)
	{
		if (length - offset < sizeof(DriveEntryHeader))
			return false;
		DriveEntryHeader header = {};
		::CopyMemory(&header, payload + offset, sizeof(header));
		offset += sizeof(header);
		if (header.nameLength > length - offset)
			return false;
		Entry entry = {};
		entry.drive = true;
		entry.attributes = FILE_ATTRIBUTE_DIRECTORY;
		entry.driveType = header.driveType;
		entry.size = header.totalBytes;
		entry.freeBytes = header.freeBytes;
		entry.name = Utf8ToCString(payload + offset, header.nameLength);
		if (entry.name.IsEmpty())
			return false;
		offset += header.nameLength;
		entries.push_back(entry);
	}
	if (offset != length)
		return false;
	m_CurrentPath.Empty();
	SetDlgItemText(IDC_EDIT_FILE_PATH, _T(""));
	PopulateList(entries);
	CString status;
	status.Format(_T("共 %u 个磁盘。"), count);
	SetStatus(status);
	return true;
}

bool CRemoteFileDlg::ParseDirectoryList(const BYTE* payload, size_t length)
{
	using namespace pcremote_diag;
	if (payload == NULL || length < sizeof(std::uint32_t))
		return false;
	std::uint32_t count = 0;
	::CopyMemory(&count, payload, sizeof(count));
	size_t offset = sizeof(count);
	std::vector<Entry> entries;
	for (std::uint32_t index = 0; index < count; ++index)
	{
		if (length - offset < sizeof(FileEntryHeader))
			return false;
		FileEntryHeader header = {};
		::CopyMemory(&header, payload + offset, sizeof(header));
		offset += sizeof(header);
		if (header.nameLength > length - offset)
			return false;
		Entry entry = {};
		entry.drive = false;
		entry.attributes = header.attributes;
		entry.size = header.size;
		entry.lastWriteTime = header.lastWriteTime;
		entry.name = Utf8ToCString(payload + offset, header.nameLength);
		if (entry.name.IsEmpty())
			return false;
		offset += header.nameLength;
		entries.push_back(entry);
	}
	if (offset != length)
		return false;
	PopulateList(entries);
	CString status;
	status.Format(_T("共 %u 个项目。"), count);
	SetStatus(status);
	return true;
}

bool CRemoteFileDlg::ProcessDownloadChunk(const BYTE* payload, size_t length)
{
	using namespace pcremote_diag;
	if (m_TransferMode != TransferMode::Download ||
		m_LocalFile == INVALID_HANDLE_VALUE || payload == NULL ||
		length < sizeof(FileReadResponseHeader))
		return false;
	FileReadResponseHeader header = {};
	::CopyMemory(&header, payload, sizeof(header));
	if (header.dataLength != length - sizeof(header) ||
		header.offset != m_TransferOffset ||
		(m_TransferOffset != 0 && header.totalSize != m_TransferTotal))
		return false;
	m_TransferTotal = header.totalSize;
	DWORD written = 0;
	if (header.dataLength != 0 && !::WriteFile(m_LocalFile,
		payload + sizeof(header), header.dataLength, &written, NULL))
		return false;
	if (written != header.dataLength)
		return false;
	m_TransferOffset += written;
	if (m_DownloadRecordId != 0)
		CDownloadManager::Instance().Update(m_DownloadRecordId,
			m_TransferOffset, m_TransferTotal);
	if ((header.flags & kFileTransferLast) != 0)
	{
		if (m_TransferOffset != m_TransferTotal)
			return false;
		FinishTransfer(true, _T("下载完成。"));
		return true;
	}
	CString status;
	status.Format(_T("正在下载：%s / %s"),
		FormatBytes(m_TransferOffset).GetString(),
		FormatBytes(m_TransferTotal).GetString());
	SetStatus(status);
	RequestDownloadChunk();
	return true;
}

bool CRemoteFileDlg::ProcessUploadAck(const BYTE* payload, size_t length)
{
	using namespace pcremote_diag;
	if (m_TransferMode != TransferMode::Upload || payload == NULL ||
		length != sizeof(FileWriteResponseHeader))
		return false;
	FileWriteResponseHeader header = {};
	::CopyMemory(&header, payload, sizeof(header));
	if (header.totalSize != m_TransferTotal ||
		header.nextOffset <= m_TransferOffset ||
		header.nextOffset > m_TransferTotal)
	{
		if (!(m_TransferTotal == 0 && header.nextOffset == 0))
			return false;
	}
	m_TransferOffset = header.nextOffset;
	if (m_TransferOffset == m_TransferTotal)
	{
		FinishTransfer(true, _T("上传完成。"));
		RefreshCurrent();
		return true;
	}
	CString status;
	status.Format(_T("正在上传：%s / %s"),
		FormatBytes(m_TransferOffset).GetString(),
		FormatBytes(m_TransferTotal).GetString());
	SetStatus(status);
	SendUploadChunk();
	return true;
}

bool CRemoteFileDlg::GetSelectedEntry(Entry& entry) const
{
	const int row = m_FileList.GetNextItem(-1, LVNI_SELECTED);
	if (row < 0)
		return false;
	const size_t index = static_cast<size_t>(m_FileList.GetItemData(row));
	if (index >= m_Entries.size())
		return false;
	entry = m_Entries[index];
	return true;
}

CString CRemoteFileDlg::JoinCurrentPath(const CString& name) const
{
	CString path(m_CurrentPath);
	if (!path.IsEmpty() && path[path.GetLength() - 1] != _T('\\') &&
		path[path.GetLength() - 1] != _T('/'))
		path += _T("\\");
	path += name;
	return path;
}

void CRemoteFileDlg::FinishTransfer(bool success, const CString& status)
{
	const TransferMode previousMode = m_TransferMode;
	if (previousMode == TransferMode::Download && m_DownloadRecordId != 0)
	{
		CDownloadManager::Instance().Update(m_DownloadRecordId,
			m_TransferOffset, m_TransferTotal);
		CDownloadManager::Instance().Finish(m_DownloadRecordId,
			success ? DownloadState::Completed : DownloadState::Failed,
			success ? CString(_T("已完成")) : status);
		m_DownloadRecordId = 0;
	}
	if (m_LocalFile != INVALID_HANDLE_VALUE)
	{
		if (success && previousMode == TransferMode::Download)
			::FlushFileBuffers(m_LocalFile);
		::CloseHandle(m_LocalFile);
		m_LocalFile = INVALID_HANDLE_VALUE;
	}
	if (!success && previousMode == TransferMode::Download &&
		!m_LocalTransferPath.IsEmpty())
		::DeleteFileW(m_LocalTransferPath);
	m_TransferMode = TransferMode::None;
	m_TransferOffset = 0;
	m_TransferTotal = 0;
	m_RemoteTransferPath.Empty();
	m_LocalTransferPath.Empty();
	SetStatus(status);
}

void CRemoteFileDlg::RefreshCurrent()
{
	if (m_CurrentPath.IsEmpty())
		RequestDrives();
	else
		RequestDirectory(m_CurrentPath);
}

void CRemoteFileDlg::PopulateList(const std::vector<Entry>& entries)
{
	m_Entries = entries;
	m_FileList.SetRedraw(FALSE);
	m_FileList.DeleteAllItems();
	for (size_t index = 0; index < m_Entries.size(); ++index)
	{
		const Entry& entry = m_Entries[index];
		const int row = m_FileList.InsertItem(m_FileList.GetItemCount(),
			entry.name);
		if (entry.drive)
		{
			CString space;
			space.Format(_T("可用 %s / 共 %s"),
				FormatBytes(entry.freeBytes).GetString(),
				FormatBytes(entry.size).GetString());
			m_FileList.SetItemText(row, 1, space);
			m_FileList.SetItemText(row, 2, DriveTypeText(entry.driveType));
		}
		else
		{
			const bool directory =
				(entry.attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
			m_FileList.SetItemText(row, 1,
				directory ? CString() : FormatBytes(entry.size));
			CString type = directory ? _T("文件夹") : _T("文件");
			if ((entry.attributes & FILE_ATTRIBUTE_HIDDEN) != 0)
				type += _T(" / 隐藏");
			if ((entry.attributes & FILE_ATTRIBUTE_READONLY) != 0)
				type += _T(" / 只读");
			m_FileList.SetItemText(row, 2, type);
			m_FileList.SetItemText(row, 3,
				FormatFileTime(entry.lastWriteTime));
		}
		m_FileList.SetItemData(row, static_cast<DWORD_PTR>(index));
	}
	m_FileList.SetRedraw(TRUE);
	m_FileList.Invalidate();
}

void CRemoteFileDlg::SetStatus(const CString& text)
{
	SetDlgItemText(IDC_STATIC_FILE_STATUS, text);
}

void CRemoteFileDlg::LayoutControls(int width, int height)
{
	if (m_FileList.GetSafeHwnd() == NULL || width <= 0 || height <= 0)
		return;
	const int margin = 12;
	const int top = 59;
	const int buttonTop = height - 62;
	const int statusTop = height - 32;
	if (CWnd* path = GetDlgItem(IDC_EDIT_FILE_PATH))
		path->MoveWindow(margin, 31, (std::max)(0, width - 220), 20);
	int right = width - margin;
	if (CWnd* refresh = GetDlgItem(IDC_BUTTON_FILE_REFRESH))
		refresh->MoveWindow(right - 62, 31, 62, 20);
	if (CWnd* up = GetDlgItem(IDC_BUTTON_FILE_UP))
		up->MoveWindow(right - 126, 31, 58, 20);
	if (CWnd* drives = GetDlgItem(IDC_BUTTON_FILE_DRIVES))
		drives->MoveWindow(right - 188, 31, 56, 20);
	m_FileList.MoveWindow(margin, top, width - margin * 2,
		(std::max)(0, buttonTop - top - 9));
	const UINT buttons[] = { IDC_BUTTON_FILE_NEW_FOLDER,
		IDC_BUTTON_FILE_RENAME, IDC_BUTTON_FILE_DELETE,
		IDC_BUTTON_FILE_DOWNLOAD, IDC_BUTTON_FILE_UPLOAD };
	int left = margin;
	for (UINT id : buttons)
	{
		const int buttonWidth = id == IDC_BUTTON_FILE_NEW_FOLDER ? 70 : 58;
		if (CWnd* button = GetDlgItem(id))
			button->MoveWindow(left, buttonTop, buttonWidth, 22);
		left += buttonWidth + 6;
	}
	if (CWnd* close = GetDlgItem(IDCANCEL))
		close->MoveWindow(right - 56, buttonTop, 56, 22);
	if (CWnd* status = GetDlgItem(IDC_STATIC_FILE_STATUS))
		status->MoveWindow(margin, statusTop, width - margin * 2, 22);
	if (CWnd* target = GetDlgItem(IDC_STATIC_FILE_TARGET))
		target->MoveWindow(margin, 10, width - margin * 2, 16);
}
