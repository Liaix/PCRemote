#include "stdafx.h"
#include "PCRemote.h"
#include "resource.h"
#include "ServerBuilderDlg.h"
#include "../Server/Loder/ServerBuilder.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <string>

namespace
{
	CString SocketErrorText(int errorCode)
	{
		LPTSTR message = NULL;
		const DWORD length = ::FormatMessage(
			FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
			FORMAT_MESSAGE_IGNORE_INSERTS, NULL,
			static_cast<DWORD>(errorCode), 0,
			reinterpret_cast<LPTSTR>(&message), 0, NULL);
		CString text;
		if (length != 0 && message != NULL)
		{
			text = message;
			text.TrimRight();
			::LocalFree(message);
		}
		else
		{
			text.Format(_T("Winsock error %d"), errorCode);
		}
		return text;
	}

	bool TestTcpEndpoint(const CString& host, unsigned short port,
		DWORD timeoutMilliseconds, CString& detail)
	{
		WSADATA winsockData = {};
		int errorCode = ::WSAStartup(MAKEWORD(2, 2), &winsockData);
		if (errorCode != 0)
		{
			detail.Format(_T("WSAStartup 失败 (%d)：%s"), errorCode,
				SocketErrorText(errorCode).GetString());
			return false;
		}

		ADDRINFOW hints = {};
		hints.ai_family = AF_UNSPEC;
		hints.ai_socktype = SOCK_STREAM;
		hints.ai_protocol = IPPROTO_TCP;
		ADDRINFOW* addresses = NULL;
		const std::wstring portText = std::to_wstring(port);
		errorCode = ::GetAddrInfoW(host.GetString(), portText.c_str(),
			&hints, &addresses);
		if (errorCode != 0)
		{
			detail.Format(_T("解析主机失败 (%d)：%s"), errorCode,
				SocketErrorText(errorCode).GetString());
			::WSACleanup();
			return false;
		}

		const ULONGLONG started = ::GetTickCount64();
		bool connected = false;
		for (ADDRINFOW* address = addresses; address != NULL;
			address = address->ai_next)
		{
			SOCKET candidate = ::socket(address->ai_family,
				address->ai_socktype, address->ai_protocol);
			if (candidate == INVALID_SOCKET)
			{
				errorCode = ::WSAGetLastError();
				continue;
			}

			u_long nonBlocking = 1;
			if (::ioctlsocket(candidate, FIONBIO, &nonBlocking) == SOCKET_ERROR)
			{
				errorCode = ::WSAGetLastError();
				::closesocket(candidate);
				continue;
			}

			if (::connect(candidate, address->ai_addr,
				static_cast<int>(address->ai_addrlen)) == 0)
			{
				connected = true;
			}
			else
			{
				errorCode = ::WSAGetLastError();
				if (errorCode == WSAEWOULDBLOCK || errorCode == WSAEINPROGRESS ||
					errorCode == WSAEINVAL)
				{
					const ULONGLONG elapsed = ::GetTickCount64() - started;
					const DWORD remaining = elapsed < timeoutMilliseconds
						? timeoutMilliseconds - static_cast<DWORD>(elapsed) : 0;
					fd_set writable;
					fd_set failed;
					FD_ZERO(&writable);
					FD_ZERO(&failed);
					FD_SET(candidate, &writable);
					FD_SET(candidate, &failed);
					timeval waitTime = {};
					waitTime.tv_sec = static_cast<long>(remaining / 1000);
					waitTime.tv_usec = static_cast<long>((remaining % 1000) * 1000);
					const int selected = ::select(0, NULL, &writable, &failed,
						&waitTime);
					if (selected > 0)
					{
						int socketError = 0;
						int errorLength = sizeof(socketError);
						if (::getsockopt(candidate, SOL_SOCKET, SO_ERROR,
							reinterpret_cast<char*>(&socketError),
							&errorLength) == 0 && socketError == 0)
							connected = true;
						else
							errorCode = socketError != 0 ? socketError :
								::WSAGetLastError();
					}
					else if (selected == 0)
						errorCode = WSAETIMEDOUT;
					else
						errorCode = ::WSAGetLastError();
				}
			}

			::closesocket(candidate);
			if (connected || ::GetTickCount64() - started >= timeoutMilliseconds)
				break;
		}

		::FreeAddrInfoW(addresses);
		::WSACleanup();
		const ULONGLONG elapsed = ::GetTickCount64() - started;
		if (connected)
		{
			detail.Format(_T("TCP 握手成功，耗时 %llu ms。"), elapsed);
			return true;
		}
		detail.Format(_T("TCP 连接失败 (%d)：%s\r\n耗时 %llu ms。"),
			errorCode, SocketErrorText(errorCode).GetString(), elapsed);
		return false;
	}
}

BEGIN_MESSAGE_MAP(CServerBuilderDlg, CDialogEx)
	ON_BN_CLICKED(IDC_BUTTON_SERVER_TEST, &CServerBuilderDlg::OnTestEndpoint)
END_MESSAGE_MAP()

CServerBuilderDlg::CServerBuilderDlg(UINT defaultPort, CWnd* parent)
	: CDialogEx(IDD, parent),
	  m_DefaultPort(defaultPort)
{
}

BOOL CServerBuilderDlg::OnInitDialog()
{
	CDialogEx::OnInitDialog();
	SetDlgItemText(IDC_EDIT_SERVER_HOST, _T("127.0.0.1"));
	CString port;
	port.Format(_T("%u"), m_DefaultPort);
	SetDlgItemText(IDC_EDIT_SERVER_PORT, port);
	::CComboBox* type = static_cast<::CComboBox*>(
		GetDlgItem(IDC_COMBO_SERVER_TYPE));
	int row = type->AddString(_T("EXE（无控制台，直接运行）"));
	type->SetItemData(row, static_cast<DWORD_PTR>(
		pcremote::ServerOutputType::Executable));
	row = type->AddString(_T("DLL（显式 Start/Stop API）"));
	type->SetItemData(row, static_cast<DWORD_PTR>(
		pcremote::ServerOutputType::DynamicLibrary));
	row = type->AddString(_T("BIN（x86 Shellcode，裸字节）"));
	type->SetItemData(row, static_cast<DWORD_PTR>(
		pcremote::ServerOutputType::ShellcodeBinary));
	type->SetCurSel(0);
	GetDlgItem(IDC_EDIT_SERVER_HOST)->SetFocus();
	return FALSE;
}

bool CServerBuilderDlg::ReadEndpoint(CString& host, unsigned short& port,
	CString& portText)
{
	GetDlgItemText(IDC_EDIT_SERVER_HOST, host);
	GetDlgItemText(IDC_EDIT_SERVER_PORT, portText);
	host.Trim();
	portText.Trim();
	if (host.IsEmpty())
	{
		MessageBox(_T("IP 或主机名不能为空。"), _T("生成服务端"),
			MB_OK | MB_ICONWARNING);
		return false;
	}
	for (int index = 0; index < host.GetLength(); ++index)
	{
		if (host[index] <= _T(' ') || host[index] == _T('/') ||
			host[index] == _T('\\'))
		{
			MessageBox(_T("IP/主机名包含无效字符。"), _T("生成服务端"),
				MB_OK | MB_ICONWARNING);
			return false;
		}
	}
	TCHAR* portEnd = NULL;
	const unsigned long parsedPort = _tcstoul(portText.GetString(),
		&portEnd, 10);
	if (portText.IsEmpty() || portEnd == portText.GetString() ||
		*portEnd != _T('\0') || parsedPort == 0 || parsedPort > 65535)
	{
		MessageBox(_T("端口必须在 1 到 65535 之间。"), _T("生成服务端"),
			MB_OK | MB_ICONWARNING);
		return false;
	}
	port = static_cast<unsigned short>(parsedPort);
	return true;
}

void CServerBuilderDlg::OnTestEndpoint()
{
	CString host;
	CString portText;
	unsigned short port = 0;
	if (!ReadEndpoint(host, port, portText))
		return;

	CWnd* button = GetDlgItem(IDC_BUTTON_SERVER_TEST);
	if (button != NULL)
	{
		button->EnableWindow(FALSE);
		button->SetWindowText(_T("测试中..."));
		button->RedrawWindow();
	}
	CWaitCursor waitCursor;
	CString detail;
	const bool connected = TestTcpEndpoint(host, port, 5000, detail);
	if (button != NULL)
	{
		button->SetWindowText(_T("测试"));
		button->EnableWindow(TRUE);
	}

	CString message;
	message.Format(connected
		? _T("%s:%s 可以建立 TCP 连接。\r\n\r\n%s\r\n\r\n注意：这只证明端口可达，不代表客户端协议已经上线。")
		: _T("%s:%s 无法建立 TCP 连接。\r\n\r\n%s\r\n\r\n请检查 frpc/frps 日志、公网防火墙/安全组，以及 frps 是否允许并监听该 remote_port。"),
		host.GetString(), portText.GetString(), detail.GetString());
	MessageBox(message, _T("端口连通性测试"),
		MB_OK | (connected ? MB_ICONINFORMATION : MB_ICONERROR));
}

void CServerBuilderDlg::OnOK()
{
	CString host;
	CString portText;
	unsigned short port = 0;
	if (!ReadEndpoint(host, port, portText))
		return;

	wchar_t modulePath[32768] = {};
	const DWORD pathLength = ::GetModuleFileNameW(NULL, modulePath,
		_countof(modulePath));
	if (pathLength == 0 || pathLength >= _countof(modulePath))
	{
		MessageBox(_T("无法确定程序目录。"), _T("生成服务端"),
			MB_OK | MB_ICONERROR);
		return;
	}
	wchar_t* fileName = ::wcsrchr(modulePath, L'\\');
	if (fileName == NULL)
	{
		MessageBox(_T("程序路径格式无效。"), _T("生成服务端"),
			MB_OK | MB_ICONERROR);
		return;
	}
	*fileName = L'\0';
	const std::wstring templateDirectory(modulePath);
	const std::wstring generatedRoot =
		templateDirectory + L"\\GeneratedServer";
	if (!::CreateDirectoryW(generatedRoot.c_str(), NULL) &&
		::GetLastError() != ERROR_ALREADY_EXISTS)
	{
		MessageBox(_T("无法创建 GeneratedServer 输出目录。"),
			_T("生成服务端"), MB_OK | MB_ICONERROR);
		return;
	}
	const std::wstring outputDirectory =
		generatedRoot + L"\\server";
	::CComboBox* typeCombo = static_cast<::CComboBox*>(
		GetDlgItem(IDC_COMBO_SERVER_TYPE));
	const int selectedType = typeCombo != NULL ? typeCombo->GetCurSel() : -1;
	const pcremote::ServerOutputType outputType = selectedType >= 0 ?
		static_cast<pcremote::ServerOutputType>(
			typeCombo->GetItemData(selectedType)) :
		pcremote::ServerOutputType::Executable;
	std::wstring outputArtifact;
	std::wstring errorText;
	if (!pcremote::BuildConfiguredServer(templateDirectory,
		outputDirectory, std::wstring(host.GetString()),
		port, outputType, outputArtifact,
		errorText))
	{
		MessageBox(errorText.c_str(), _T("生成服务端"),
			MB_OK | MB_ICONERROR);
		return;
	}

	CString message(_T("生成成功，已校验内嵌配置：\r\n"));
	message += outputArtifact.c_str();
	message += _T("\r\n\r\n连接目标：");
	message += host;
	message += _T(":");
	message += portText;
	if (outputType == pcremote::ServerOutputType::Executable)
	{
		message += _T("\r\n\r\nEXE 无控制台版：MainDll 已静态链接，传输层使用系统 Winsock。\r\n")
			_T("输出目录 GeneratedServer\\server 只需 server.exe，不会弹出控制台窗口。");
	}
	else
	{
		if (outputType == pcremote::ServerOutputType::DynamicLibrary)
		{
			message += _T("\r\n\r\nDLL 显式宿主版：不会在 DllMain 自动运行。\r\n")
				_T("宿主调用 PCRemoteServer_Start，卸载前调用 PCRemoteServer_Stop。");
		}
		else
		{
			message += _T("\r\n\r\nBIN Shellcode 版：输出为无 MZ 头的 x86 裸字节。\r\n")
				_T("Shellcode 会释放内嵌 DLL 到当前目录并调用 PCRemoteServer_Start。");
		}
	}
	MessageBox(message, _T("PCRemote"), MB_OK | MB_ICONINFORMATION);
	CDialogEx::OnOK();
}
