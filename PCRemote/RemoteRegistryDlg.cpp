#include "stdafx.h"
#include "PCRemote.h"
#include "resource.h"
#include "RemoteRegistryDlg.h"
#include "include/HPSocketServer.h"
#include "../shared/DiagnosticProtocol.h"

#include <climits>
#include <cwctype>
#include <memory>
#include <sstream>
#include <string>

namespace
{
	constexpr UINT WM_PCREMOTE_REGISTRY_DATA = WM_APP + 108;

	struct RegistryDataChunk
	{
		std::vector<BYTE> bytes;
	};

	struct RegistryTypeItem
	{
		DWORD type;
		LPCTSTR text;
	};

	const RegistryTypeItem kRegistryTypes[] = {
		{ REG_SZ, _T("REG_SZ") },
		{ REG_EXPAND_SZ, _T("REG_EXPAND_SZ") },
		{ REG_DWORD, _T("REG_DWORD") },
		{ REG_QWORD, _T("REG_QWORD") },
		{ REG_MULTI_SZ, _T("REG_MULTI_SZ") },
		{ REG_BINARY, _T("REG_BINARY") }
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

	LPCTSTR RegistryTypeText(DWORD type)
	{
		for (const RegistryTypeItem& item : kRegistryTypes)
		{
			if (item.type == type)
				return item.text;
		}
		switch (type)
		{
		case REG_NONE: return _T("REG_NONE");
		case REG_LINK: return _T("REG_LINK");
		case REG_RESOURCE_LIST: return _T("REG_RESOURCE_LIST");
		default: return _T("REG_UNKNOWN");
		}
	}

	CString FormatRegistryData(DWORD type, const std::vector<BYTE>& data)
	{
		CString result;
		if ((type == REG_SZ || type == REG_EXPAND_SZ) &&
			data.size() >= sizeof(wchar_t))
		{
			const wchar_t* text = reinterpret_cast<const wchar_t*>(data.data());
			size_t chars = data.size() / sizeof(wchar_t);
			while (chars > 0 && text[chars - 1] == L'\0')
				--chars;
			return CString(text, static_cast<int>((std::min)(chars,
				static_cast<size_t>(INT_MAX))));
		}
		if (type == REG_DWORD && data.size() >= sizeof(DWORD))
		{
			DWORD value = 0;
			::CopyMemory(&value, data.data(), sizeof(value));
			result.Format(_T("0x%08X (%u)"), value, value);
			return result;
		}
		if (type == REG_QWORD && data.size() >= sizeof(ULONGLONG))
		{
			ULONGLONG value = 0;
			::CopyMemory(&value, data.data(), sizeof(value));
			result.Format(_T("0x%016llX (%llu)"), value, value);
			return result;
		}
		if (type == REG_MULTI_SZ && data.size() >= sizeof(wchar_t))
		{
			const wchar_t* text = reinterpret_cast<const wchar_t*>(data.data());
			const size_t chars = data.size() / sizeof(wchar_t);
			for (size_t index = 0; index < chars && text[index] != L'\0';)
			{
				const size_t start = index;
				while (index < chars && text[index] != L'\0')
					++index;
				if (!result.IsEmpty())
					result += _T(" | ");
				result.Append(text + start, static_cast<int>(index - start));
				++index;
			}
			return result;
		}
		const size_t shown = (std::min)(data.size(), static_cast<size_t>(128));
		for (size_t index = 0; index < shown; ++index)
		{
			CString byteText;
			byteText.Format(index == 0 ? _T("%02X") : _T(" %02X"),
				data[index]);
			result += byteText;
		}
		if (shown < data.size())
			result += _T(" ...");
		return result;
	}

	CString FormatRegistryEditorData(DWORD type,
		const std::vector<BYTE>& data)
	{
		CString result;
		if (type == REG_DWORD && data.size() >= sizeof(DWORD))
		{
			DWORD value = 0;
			::CopyMemory(&value, data.data(), sizeof(value));
			result.Format(_T("0x%08X"), value);
			return result;
		}
		if (type == REG_QWORD && data.size() >= sizeof(ULONGLONG))
		{
			ULONGLONG value = 0;
			::CopyMemory(&value, data.data(), sizeof(value));
			result.Format(_T("0x%016llX"), value);
			return result;
		}
		if (type == REG_MULTI_SZ && data.size() >= sizeof(wchar_t))
		{
			const wchar_t* text = reinterpret_cast<const wchar_t*>(data.data());
			const size_t chars = data.size() / sizeof(wchar_t);
			for (size_t index = 0; index < chars && text[index] != L'\0';)
			{
				const size_t start = index;
				while (index < chars && text[index] != L'\0')
					++index;
				if (!result.IsEmpty())
					result += _T("\r\n");
				result.Append(text + start, static_cast<int>(index - start));
				++index;
			}
			return result;
		}
		return FormatRegistryData(type, data);
	}

	bool ParseUnsigned(const CString& text, ULONGLONG maximum,
		ULONGLONG& value)
	{
		CString trimmed(text);
		trimmed.Trim();
		if (trimmed.IsEmpty() || trimmed[0] == _T('-'))
			return false;
		TCHAR* end = NULL;
		errno = 0;
		value = _tcstoui64(trimmed.GetString(), &end, 0);
		while (end != NULL && *end != _T('\0') && _istspace(*end))
			++end;
		return errno == 0 && end != trimmed.GetString() &&
			end != NULL && *end == _T('\0') && value <= maximum;
	}

	bool EncodeRegistryData(DWORD type, const CString& text,
		std::vector<BYTE>& data, CString& error)
	{
		data.clear();
		error.Empty();
		if (type == REG_SZ || type == REG_EXPAND_SZ)
		{
			const size_t bytes = (static_cast<size_t>(text.GetLength()) + 1) *
				sizeof(wchar_t);
			data.resize(bytes);
			::CopyMemory(data.data(), text.GetString(), bytes);
			return true;
		}
		if (type == REG_DWORD || type == REG_QWORD)
		{
			ULONGLONG value = 0;
			if (!ParseUnsigned(text, type == REG_DWORD ? MAXDWORD :
				MAXULONGLONG, value))
			{
				error = type == REG_DWORD
					? _T("DWORD 必须是 0 到 0xFFFFFFFF 的整数。")
					: _T("QWORD 数据格式无效。");
				return false;
			}
			const size_t bytes = type == REG_DWORD ? sizeof(DWORD) :
				sizeof(ULONGLONG);
			data.resize(bytes);
			::CopyMemory(data.data(), &value, bytes);
			return true;
		}
		if (type == REG_MULTI_SZ)
		{
			std::wstring value(text.GetString(), text.GetLength());
			std::vector<wchar_t> multi;
			for (size_t index = 0; index < value.size(); ++index)
			{
				if (value[index] == L'\r')
					continue;
				multi.push_back(value[index] == L'\n' ? L'\0' : value[index]);
			}
			if (multi.empty() || multi.back() != L'\0')
				multi.push_back(L'\0');
			multi.push_back(L'\0');
			data.resize(multi.size() * sizeof(wchar_t));
			::CopyMemory(data.data(), multi.data(), data.size());
			return true;
		}
		if (type == REG_BINARY)
		{
			std::wstring normalized(text.GetString(), text.GetLength());
			for (wchar_t& ch : normalized)
			{
				if (ch == L',' || ch == L';' || ch == L'-' ||
					ch == L'\r' || ch == L'\n' || ch == L'\t')
					ch = L' ';
			}
			std::wistringstream stream(normalized);
			std::wstring token;
			while (stream >> token)
			{
				if (token.size() > 2 && token[0] == L'0' &&
					(token[1] == L'x' || token[1] == L'X'))
					token.erase(0, 2);
				wchar_t* end = NULL;
				const unsigned long byte = ::wcstoul(token.c_str(), &end, 16);
				if (token.empty() || end == token.c_str() || *end != L'\0' ||
					byte > 0xFF)
				{
					error = _T("REG_BINARY 请输入十六进制字节，例如 01 FF 2A。");
					return false;
				}
				data.push_back(static_cast<BYTE>(byte));
			}
			return true;
		}
		error = _T("不支持该注册表值类型。");
		return false;
	}

	class CRegistryNameDlg : public CDialogEx
	{
	public:
		CRegistryNameDlg(CWnd* parent) : CDialogEx(IDD_DIALOG_REGISTRY_NAME,
			parent) {}
		CString name;
	protected:
		BOOL OnInitDialog() override
		{
			CDialogEx::OnInitDialog();
			GetDlgItem(IDC_EDIT_REGISTRY_NAME)->SetFocus();
			return FALSE;
		}
		void OnOK() override
		{
			GetDlgItemText(IDC_EDIT_REGISTRY_NAME, name);
			name.Trim();
			if (name.IsEmpty() || name.Find(_T('\\')) >= 0)
			{
				MessageBox(_T("键名不能为空或包含反斜杠。"),
					_T("注册表管理"), MB_OK | MB_ICONWARNING);
				return;
			}
			CDialogEx::OnOK();
		}
	};

	class CRegistryValueDlg : public CDialogEx
	{
	public:
		CRegistryValueDlg(const CString& valueName, DWORD valueType,
			const std::vector<BYTE>& valueData, bool editing, CWnd* parent)
			: CDialogEx(IDD_DIALOG_REGISTRY_VALUE, parent), name(valueName),
			  type(valueType), data(valueData), m_Editing(editing) {}
		CString name;
		DWORD type;
		std::vector<BYTE> data;
	protected:
		BOOL OnInitDialog() override
		{
			CDialogEx::OnInitDialog();
			SetDlgItemText(IDC_EDIT_REGISTRY_NAME, name);
			::CEdit* nameEdit = static_cast<::CEdit*>(
				GetDlgItem(IDC_EDIT_REGISTRY_NAME));
			if (m_Editing && nameEdit != NULL)
				nameEdit->SetReadOnly(TRUE);
			::CComboBox* combo = static_cast<::CComboBox*>(
				GetDlgItem(IDC_COMBO_REGISTRY_TYPE));
			int selected = 0;
			for (const RegistryTypeItem& item : kRegistryTypes)
			{
				const int row = combo->AddString(item.text);
				combo->SetItemData(row, item.type);
				if (item.type == type)
					selected = row;
			}
			combo->SetCurSel(selected);
			SetDlgItemText(IDC_EDIT_REGISTRY_DATA,
				FormatRegistryEditorData(type, data));
			GetDlgItem(m_Editing ? IDC_EDIT_REGISTRY_DATA :
				IDC_EDIT_REGISTRY_NAME)->SetFocus();
			return FALSE;
		}
		void OnOK() override
		{
			GetDlgItemText(IDC_EDIT_REGISTRY_NAME, name);
			::CComboBox* combo = static_cast<::CComboBox*>(
				GetDlgItem(IDC_COMBO_REGISTRY_TYPE));
			const int selected = combo->GetCurSel();
			if (selected < 0)
				return;
			type = static_cast<DWORD>(combo->GetItemData(selected));
			CString text;
			GetDlgItemText(IDC_EDIT_REGISTRY_DATA, text);
			CString error;
			if (!EncodeRegistryData(type, text, data, error))
			{
				MessageBox(error, _T("注册表值"),
					MB_OK | MB_ICONWARNING);
				return;
			}
			CDialogEx::OnOK();
		}
	private:
		bool m_Editing;
	};
}

BEGIN_MESSAGE_MAP(CRemoteRegistryDlg, CDialogEx)
	ON_WM_DESTROY()
	ON_WM_SIZE()
	ON_NOTIFY(TVN_SELCHANGED, IDC_TREE_REGISTRY,
		&CRemoteRegistryDlg::OnTreeSelectionChanged)
	ON_NOTIFY(TVN_ITEMEXPANDING, IDC_TREE_REGISTRY,
		&CRemoteRegistryDlg::OnTreeExpanding)
	ON_NOTIFY(NM_DBLCLK, IDC_LIST_REGISTRY_VALUE,
		&CRemoteRegistryDlg::OnValueDoubleClick)
	ON_BN_CLICKED(IDC_BUTTON_REGISTRY_REFRESH,
		&CRemoteRegistryDlg::OnRefresh)
	ON_BN_CLICKED(IDC_BUTTON_REGISTRY_NEW_KEY,
		&CRemoteRegistryDlg::OnNewKey)
	ON_BN_CLICKED(IDC_BUTTON_REGISTRY_DELETE_KEY,
		&CRemoteRegistryDlg::OnDeleteKey)
	ON_BN_CLICKED(IDC_BUTTON_REGISTRY_NEW_VALUE,
		&CRemoteRegistryDlg::OnNewValue)
	ON_BN_CLICKED(IDC_BUTTON_REGISTRY_EDIT_VALUE,
		&CRemoteRegistryDlg::OnEditValue)
	ON_BN_CLICKED(IDC_BUTTON_REGISTRY_DELETE_VALUE,
		&CRemoteRegistryDlg::OnDeleteValue)
	ON_MESSAGE(WM_PCREMOTE_REGISTRY_DATA,
		&CRemoteRegistryDlg::OnSocketData)
END_MESSAGE_MAP()

CRemoteRegistryDlg::CRemoteRegistryDlg(const CString& address,
	ULONG_PTR connectionId, CHPSocketServer* server, CWnd* parent)
	: CDialogEx(IDD, parent), m_Address(address),
	  m_ConnectionId(connectionId), m_Server(server), m_NextRequestId(1),
	  m_PendingListRequestId(0), m_PendingListItem(NULL),
	  m_ActionRefreshItem(NULL)
{
}

void CRemoteRegistryDlg::DoDataExchange(CDataExchange* dataExchange)
{
	CDialogEx::DoDataExchange(dataExchange);
	DDX_Control(dataExchange, IDC_TREE_REGISTRY, m_KeyTree);
	DDX_Control(dataExchange, IDC_LIST_REGISTRY_VALUE, m_ValueList);
}

BOOL CRemoteRegistryDlg::OnInitDialog()
{
	CDialogEx::OnInitDialog();
	CString title;
	title.Format(_T("注册表管理 - %s"), m_Address.GetString());
	SetWindowText(title);
	SetDlgItemText(IDC_STATIC_REGISTRY_TARGET,
		_T("远程主机：") + m_Address);
	m_ValueList.SetExtendedStyle(m_ValueList.GetExtendedStyle() |
		LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
	m_ValueList.InsertColumn(0, _T("名称"), LVCFMT_LEFT, 150);
	m_ValueList.InsertColumn(1, _T("类型"), LVCFMT_LEFT, 115);
	m_ValueList.InsertColumn(2, _T("数据"), LVCFMT_LEFT, 300);

	const struct { LPCTSTR name; UINT root; } roots[] = {
		{ _T("HKEY_CLASSES_ROOT"), 1 },
		{ _T("HKEY_CURRENT_USER"), 2 },
		{ _T("HKEY_LOCAL_MACHINE"), 3 },
		{ _T("HKEY_USERS"), 4 },
		{ _T("HKEY_CURRENT_CONFIG"), 5 }
	};
	HTREEITEM currentUser = NULL;
	for (const auto& root : roots)
	{
		HTREEITEM item = m_KeyTree.InsertItem(root.name);
		m_KeyTree.SetItemData(item, root.root);
		m_KeyTree.InsertItem(_T("..."), item);
		if (root.root == 2)
			currentUser = item;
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
				std::unique_ptr<RegistryDataChunk> chunk(
					new RegistryDataChunk());
				chunk->bytes.assign(data, data + length);
				if (::PostMessage(window, WM_PCREMOTE_REGISTRY_DATA, 0,
					reinterpret_cast<LPARAM>(chunk.get())))
					chunk.release();
			});
	}
	CRect client;
	GetClientRect(&client);
	LayoutControls(client.Width(), client.Height());
	if (currentUser != NULL)
		m_KeyTree.SelectItem(currentUser);
	return TRUE;
}

void CRemoteRegistryDlg::OnDestroy()
{
	if (m_Server != NULL)
		m_Server->SetReceiveHandler(CHPSocketServer::ReceiveHandler());
	CDialogEx::OnDestroy();
}

void CRemoteRegistryDlg::OnSize(UINT type, int width, int height)
{
	CDialogEx::OnSize(type, width, height);
	if (type != SIZE_MINIMIZED)
		LayoutControls(width, height);
}

void CRemoteRegistryDlg::OnTreeSelectionChanged(NMHDR*, LRESULT* result)
{
	*result = 0;
	RequestList(m_KeyTree.GetSelectedItem());
}

void CRemoteRegistryDlg::OnTreeExpanding(NMHDR* header, LRESULT* result)
{
	*result = 0;
	const NMTREEVIEW* treeView = reinterpret_cast<const NMTREEVIEW*>(header);
	if ((treeView->action & TVE_EXPAND) == 0)
		return;
	if (m_KeyTree.GetSelectedItem() != treeView->itemNew.hItem)
		m_KeyTree.SelectItem(treeView->itemNew.hItem);
	else
		RequestList(treeView->itemNew.hItem);
}

void CRemoteRegistryDlg::OnValueDoubleClick(NMHDR*, LRESULT* result)
{
	*result = 0;
	OnEditValue();
}

void CRemoteRegistryDlg::OnRefresh()
{
	RequestList(m_KeyTree.GetSelectedItem());
}

void CRemoteRegistryDlg::OnNewKey()
{
	HTREEITEM item = m_KeyTree.GetSelectedItem();
	if (item == NULL)
		return;
	CRegistryNameDlg dialog(this);
	if (dialog.DoModal() != IDOK)
		return;
	m_ActionRefreshItem = item;
	SetStatus(_T("正在创建注册表键..."));
	if (!SendKeyRequest(static_cast<UINT>(
		pcremote_diag::Command::RegistryCreateKey), item, &dialog.name))
	{
		m_ActionRefreshItem = NULL;
		SetStatus(_T("新建注册表键请求发送失败。"));
	}
}

void CRemoteRegistryDlg::OnDeleteKey()
{
	HTREEITEM item = m_KeyTree.GetSelectedItem();
	if (item == NULL || m_KeyTree.GetParentItem(item) == NULL)
	{
		SetStatus(_T("根键不能删除。"));
		return;
	}
	CString prompt;
	prompt.Format(_T("确定递归删除键“%s”及其全部内容？"),
		m_KeyTree.GetItemText(item).GetString());
	if (MessageBox(prompt, _T("注册表管理"),
		MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES)
		return;
	m_ActionRefreshItem = m_KeyTree.GetParentItem(item);
	SetStatus(_T("正在删除注册表键..."));
	if (!SendKeyRequest(static_cast<UINT>(
		pcremote_diag::Command::RegistryDeleteKey), item))
	{
		m_ActionRefreshItem = NULL;
		SetStatus(_T("删除注册表键请求发送失败。"));
	}
}

void CRemoteRegistryDlg::OnNewValue()
{
	HTREEITEM item = m_KeyTree.GetSelectedItem();
	if (item == NULL)
		return;
	CRegistryValueDlg dialog(CString(), REG_SZ, std::vector<BYTE>(),
		false, this);
	if (dialog.DoModal() != IDOK)
		return;
	m_ActionRefreshItem = item;
	SetStatus(_T("正在保存注册表值..."));
	if (!SendValueRequest(static_cast<UINT>(
		pcremote_diag::Command::RegistrySetValue), item, dialog.name,
		dialog.type, dialog.data))
	{
		m_ActionRefreshItem = NULL;
		SetStatus(_T("注册表值请求发送失败。"));
	}
}

void CRemoteRegistryDlg::OnEditValue()
{
	ValueInfo value = {};
	if (!GetSelectedValue(value))
	{
		SetStatus(_T("请先选择一个注册表值。"));
		return;
	}
	CRegistryValueDlg dialog(value.name, value.type, value.data, true, this);
	if (dialog.DoModal() != IDOK)
		return;
	HTREEITEM item = m_KeyTree.GetSelectedItem();
	m_ActionRefreshItem = item;
	SetStatus(_T("正在保存注册表值..."));
	if (!SendValueRequest(static_cast<UINT>(
		pcremote_diag::Command::RegistrySetValue), item, dialog.name,
		dialog.type, dialog.data))
	{
		m_ActionRefreshItem = NULL;
		SetStatus(_T("注册表值请求发送失败。"));
	}
}

void CRemoteRegistryDlg::OnDeleteValue()
{
	ValueInfo value = {};
	if (!GetSelectedValue(value))
	{
		SetStatus(_T("请先选择一个注册表值。"));
		return;
	}
	CString displayName = value.name.IsEmpty() ? _T("(默认)") : value.name;
	CString prompt;
	prompt.Format(_T("确定删除值“%s”？"), displayName.GetString());
	if (MessageBox(prompt, _T("注册表管理"),
		MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES)
		return;
	HTREEITEM item = m_KeyTree.GetSelectedItem();
	m_ActionRefreshItem = item;
	SetStatus(_T("正在删除注册表值..."));
	if (!SendValueRequest(static_cast<UINT>(
		pcremote_diag::Command::RegistryDeleteValue), item, value.name,
		0, std::vector<BYTE>()))
	{
		m_ActionRefreshItem = NULL;
		SetStatus(_T("删除注册表值请求发送失败。"));
	}
}

UINT CRemoteRegistryDlg::SendRequest(UINT command, const void* payload,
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

bool CRemoteRegistryDlg::SendKeyRequest(UINT command, HTREEITEM item,
	const CString* appendedName)
{
	UINT root = 0;
	CString path;
	if (!GetKeyIdentity(item, root, path))
		return false;
	if (appendedName != NULL)
	{
		if (!path.IsEmpty())
			path += _T("\\");
		path += *appendedName;
	}
	const std::string pathUtf8 = CStringToUtf8(path);
	if (!path.IsEmpty() && pathUtf8.empty())
		return false;
	const pcremote_diag::RegistryKeyRequestHeader header = {
		root, static_cast<std::uint32_t>(pathUtf8.size())
	};
	std::vector<BYTE> request(sizeof(header) + pathUtf8.size());
	::CopyMemory(request.data(), &header, sizeof(header));
	if (!pathUtf8.empty())
		::CopyMemory(request.data() + sizeof(header), pathUtf8.data(),
			pathUtf8.size());
	return SendRequest(command, request.data(),
		static_cast<UINT>(request.size())) != 0;
}

bool CRemoteRegistryDlg::SendValueRequest(UINT command, HTREEITEM item,
	const CString& name, DWORD type, const std::vector<BYTE>& data)
{
	UINT root = 0;
	CString path;
	if (!GetKeyIdentity(item, root, path))
		return false;
	const std::string pathUtf8 = CStringToUtf8(path);
	const std::string nameUtf8 = CStringToUtf8(name);
	if ((!path.IsEmpty() && pathUtf8.empty()) ||
		(!name.IsEmpty() && nameUtf8.empty()))
		return false;
	const pcremote_diag::RegistryValueRequestHeader header = {
		root, type, static_cast<std::uint32_t>(pathUtf8.size()),
		static_cast<std::uint32_t>(nameUtf8.size()),
		static_cast<std::uint32_t>(data.size())
	};
	const size_t total = sizeof(header) + pathUtf8.size() +
		nameUtf8.size() + data.size();
	if (total > pcremote_diag::kMaxPayloadLength)
		return false;
	std::vector<BYTE> request(total);
	size_t offset = 0;
	::CopyMemory(request.data(), &header, sizeof(header));
	offset += sizeof(header);
	if (!pathUtf8.empty())
	{
		::CopyMemory(request.data() + offset, pathUtf8.data(), pathUtf8.size());
		offset += pathUtf8.size();
	}
	if (!nameUtf8.empty())
	{
		::CopyMemory(request.data() + offset, nameUtf8.data(), nameUtf8.size());
		offset += nameUtf8.size();
	}
	if (!data.empty())
		::CopyMemory(request.data() + offset, data.data(), data.size());
	return SendRequest(command, request.data(),
		static_cast<UINT>(request.size())) != 0;
}

bool CRemoteRegistryDlg::GetKeyIdentity(HTREEITEM item, UINT& root,
	CString& path) const
{
	root = 0;
	path.Empty();
	if (item == NULL)
		return false;
	std::vector<CString> parts;
	HTREEITEM cursor = item;
	while (m_KeyTree.GetParentItem(cursor) != NULL)
	{
		parts.push_back(m_KeyTree.GetItemText(cursor));
		cursor = m_KeyTree.GetParentItem(cursor);
	}
	root = static_cast<UINT>(m_KeyTree.GetItemData(cursor));
	for (auto part = parts.rbegin(); part != parts.rend(); ++part)
	{
		if (!path.IsEmpty())
			path += _T("\\");
		path += *part;
	}
	return root >= 1 && root <= 5;
}

void CRemoteRegistryDlg::RequestList(HTREEITEM item)
{
	UINT root = 0;
	CString path;
	if (!GetKeyIdentity(item, root, path))
		return;
	const std::string pathUtf8 = CStringToUtf8(path);
	if (!path.IsEmpty() && pathUtf8.empty())
		return;
	const pcremote_diag::RegistryKeyRequestHeader header = {
		root, static_cast<std::uint32_t>(pathUtf8.size())
	};
	std::vector<BYTE> request(sizeof(header) + pathUtf8.size());
	::CopyMemory(request.data(), &header, sizeof(header));
	if (!pathUtf8.empty())
		::CopyMemory(request.data() + sizeof(header), pathUtf8.data(),
			pathUtf8.size());
	SetStatus(_T("正在读取注册表键..."));
	const UINT requestId = SendRequest(static_cast<UINT>(
		pcremote_diag::Command::RegistryList), request.data(),
		static_cast<UINT>(request.size()));
	if (requestId == 0)
	{
		SetStatus(_T("注册表列表请求发送失败。"));
		return;
	}
	m_PendingListRequestId = requestId;
	m_PendingListItem = item;
}

LRESULT CRemoteRegistryDlg::OnSocketData(WPARAM, LPARAM lParam)
{
	std::unique_ptr<RegistryDataChunk> chunk(
		reinterpret_cast<RegistryDataChunk*>(lParam));
	if (!chunk || chunk->bytes.empty())
		return 0;
	m_ReceiveBuffer.insert(m_ReceiveBuffer.end(), chunk->bytes.begin(),
		chunk->bytes.end());
	ProcessReceiveBuffer();
	return 0;
}

void CRemoteRegistryDlg::ProcessReceiveBuffer()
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
			SetStatus(_T("收到无效的注册表响应。"));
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
			if (command == Command::RegistryList &&
				header.requestId == m_PendingListRequestId)
			{
				m_PendingListRequestId = 0;
				m_PendingListItem = NULL;
			}
			else
				m_ActionRefreshItem = NULL;
		}
		else if (command == Command::RegistryList &&
			header.requestId == m_PendingListRequestId)
		{
			if (!ParseRegistryList(payload, header.payloadLength,
				m_PendingListItem))
				SetStatus(_T("注册表列表数据格式无效。"));
			m_PendingListRequestId = 0;
			m_PendingListItem = NULL;
		}
		else
		{
			SetStatus(Utf8ToCString(payload, header.payloadLength));
			HTREEITEM refreshItem = m_ActionRefreshItem;
			m_ActionRefreshItem = NULL;
			if (refreshItem != NULL)
			{
				if (m_KeyTree.GetSelectedItem() != refreshItem)
					m_KeyTree.SelectItem(refreshItem);
				else
					RequestList(refreshItem);
			}
		}
		m_ReceiveBuffer.erase(m_ReceiveBuffer.begin(),
			m_ReceiveBuffer.begin() + packetLength);
	}
}

bool CRemoteRegistryDlg::ParseRegistryList(const BYTE* payload,
	size_t length, HTREEITEM targetItem)
{
	using namespace pcremote_diag;
	if (payload == NULL || targetItem == NULL ||
		length < sizeof(RegistryListHeader))
		return false;
	RegistryListHeader listHeader = {};
	::CopyMemory(&listHeader, payload, sizeof(listHeader));
	size_t offset = sizeof(listHeader);
	std::vector<CString> subKeys;
	std::vector<ValueInfo> values;
	for (std::uint32_t index = 0; index < listHeader.subKeyCount; ++index)
	{
		if (length - offset < sizeof(RegistrySubKeyEntryHeader))
			return false;
		RegistrySubKeyEntryHeader entry = {};
		::CopyMemory(&entry, payload + offset, sizeof(entry));
		offset += sizeof(entry);
		if (entry.nameLength > length - offset)
			return false;
		CString name = Utf8ToCString(payload + offset, entry.nameLength);
		if (entry.nameLength != 0 && name.IsEmpty())
			return false;
		subKeys.push_back(name);
		offset += entry.nameLength;
	}
	for (std::uint32_t index = 0; index < listHeader.valueCount; ++index)
	{
		if (length - offset < sizeof(RegistryValueEntryHeader))
			return false;
		RegistryValueEntryHeader entry = {};
		::CopyMemory(&entry, payload + offset, sizeof(entry));
		offset += sizeof(entry);
		const size_t entryLength = static_cast<size_t>(entry.nameLength) +
			entry.dataLength;
		if (entryLength > length - offset)
			return false;
		ValueInfo value = {};
		value.type = entry.valueType;
		value.name = Utf8ToCString(payload + offset, entry.nameLength);
		if (entry.nameLength != 0 && value.name.IsEmpty())
			return false;
		offset += entry.nameLength;
		value.data.assign(payload + offset, payload + offset + entry.dataLength);
		offset += entry.dataLength;
		values.push_back(value);
	}
	if (offset != length)
		return false;

	HTREEITEM child = m_KeyTree.GetChildItem(targetItem);
	while (child != NULL)
	{
		HTREEITEM next = m_KeyTree.GetNextSiblingItem(child);
		m_KeyTree.DeleteItem(child);
		child = next;
	}
	const DWORD_PTR root = m_KeyTree.GetItemData(targetItem);
	for (const CString& name : subKeys)
	{
		HTREEITEM subKey = m_KeyTree.InsertItem(name, targetItem);
		m_KeyTree.SetItemData(subKey, root);
		m_KeyTree.InsertItem(_T("..."), subKey);
	}

	if (m_KeyTree.GetSelectedItem() == targetItem)
	{
		m_Values.swap(values);
		m_ValueList.SetRedraw(FALSE);
		m_ValueList.DeleteAllItems();
		for (size_t index = 0; index < m_Values.size(); ++index)
		{
			const ValueInfo& value = m_Values[index];
			const CString name = value.name.IsEmpty() ? _T("(默认)") :
				value.name;
			const int row = m_ValueList.InsertItem(
				m_ValueList.GetItemCount(), name);
			m_ValueList.SetItemText(row, 1, RegistryTypeText(value.type));
			m_ValueList.SetItemText(row, 2,
				FormatRegistryData(value.type, value.data));
			m_ValueList.SetItemData(row, static_cast<DWORD_PTR>(index));
		}
		m_ValueList.SetRedraw(TRUE);
		m_ValueList.Invalidate();
	}
	CString status;
	status.Format(_T("共 %u 个子键，%u 个值。"),
		listHeader.subKeyCount, listHeader.valueCount);
	SetStatus(status);
	return true;
}

bool CRemoteRegistryDlg::GetSelectedValue(ValueInfo& value) const
{
	const int row = m_ValueList.GetNextItem(-1, LVNI_SELECTED);
	if (row < 0)
		return false;
	const size_t index = static_cast<size_t>(m_ValueList.GetItemData(row));
	if (index >= m_Values.size())
		return false;
	value = m_Values[index];
	return true;
}

void CRemoteRegistryDlg::SetStatus(const CString& text)
{
	SetDlgItemText(IDC_STATIC_REGISTRY_STATUS, text);
}

void CRemoteRegistryDlg::LayoutControls(int width, int height)
{
	if (m_KeyTree.GetSafeHwnd() == NULL || width <= 0 || height <= 0)
		return;
	const int margin = 12;
	const int top = 31;
	const int treeWidth = (std::max)(190, width / 3);
	const int buttonTop = height - 80;
	const int statusTop = height - 36;
	m_KeyTree.MoveWindow(margin, top, treeWidth,
		(std::max)(0, buttonTop - top - 10));
	m_ValueList.MoveWindow(margin + treeWidth + 8, top,
		(std::max)(0, width - treeWidth - margin * 2 - 8),
		(std::max)(0, buttonTop - top - 10));
	const UINT buttons[] = { IDC_BUTTON_REGISTRY_REFRESH,
		IDC_BUTTON_REGISTRY_NEW_KEY, IDC_BUTTON_REGISTRY_DELETE_KEY,
		IDC_BUTTON_REGISTRY_NEW_VALUE, IDC_BUTTON_REGISTRY_EDIT_VALUE,
		IDC_BUTTON_REGISTRY_DELETE_VALUE };
	int left = margin + treeWidth + 8;
	for (UINT id : buttons)
	{
		if (CWnd* button = GetDlgItem(id))
			button->MoveWindow(left, buttonTop, 58, 22);
		left += 64;
	}
	if (CWnd* close = GetDlgItem(IDCANCEL))
		close->MoveWindow(width - margin - 56, buttonTop, 56, 22);
	if (CWnd* status = GetDlgItem(IDC_STATIC_REGISTRY_STATUS))
		status->MoveWindow(margin, statusTop, width - margin * 2, 22);
	if (CWnd* target = GetDlgItem(IDC_STATIC_REGISTRY_TARGET))
		target->MoveWindow(margin, 10, width - margin * 2, 16);
}
