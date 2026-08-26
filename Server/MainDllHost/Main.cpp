#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>
#include <iphlpapi.h>
#include <Lmcons.h>
#include <vfw.h>

#include <cstdio>
#include <cstdlib>
#include <climits>
#include <cwchar>
#include <string>
#include <vector>

#include "include/MainDllApi.h"
#include "../../shared/DiagnosticProtocol.h"
#include "../../shared/ServerConfig.h"
#include "common/DesktopOperations.h"
#include "common/AudioOperations.h"
#include "common/FileOperations.h"
#include "common/ProcessOperations.h"
#include "common/RegistryOperations.h"
#include "common/ServiceOperations.h"
#include "common/WindowOperations.h"
#include "common/VideoOperations.h"
#include "common/KeyboardAudit.h"
#include "ServerHostEngine.h"

namespace
{
	const USHORT kDefaultPort = 9988;
	const DWORD kConnectTimeoutMilliseconds = 5000;
	const DWORD kReconnectDelayMilliseconds = 2000;

	USHORT ReadConfiguredPort(HMODULE module)
	{
		wchar_t iniPath[32768] = {};
		const DWORD length = ::GetModuleFileNameW(module, iniPath,
			_countof(iniPath));
		if (length == 0 || length >= _countof(iniPath))
			return kDefaultPort;

		wchar_t* fileName = ::wcsrchr(iniPath, L'\\');
		if (fileName == NULL)
			return kDefaultPort;
		::wcscpy_s(fileName + 1, _countof(iniPath) - (fileName + 1 - iniPath),
			L"PCRemote.ini");

		const UINT port = ::GetPrivateProfileIntW(
			L"settings", L"ListenPort", kDefaultPort, iniPath);
		return port > 0 && port <= 65535
			? static_cast<USHORT>(port) : kDefaultPort;
	}

	struct HostContext
	{
		HANDLE connectedEvent;
		HANDLE closedEvent;
		MainDllHandle client;
		std::vector<unsigned char> receiveBuffer;
		std::uint64_t desktopFrameId;
		pcremote::DesktopCaptureSession desktopCapture;
		pcremote::DesktopFrameData desktopFrame;
		std::uint64_t backgroundFrameId;
		pcremote::BackgroundDesktopSession backgroundDesktop;
		pcremote::DesktopFrameData backgroundFrame;
		pcremote::CameraCaptureSession camera;
		pcremote::KeyboardAuditSession keyboardAudit;
	};

	std::string WideToUtf8(const std::wstring& text)
	{
		if (text.empty())
			return std::string();
		const int bytes = ::WideCharToMultiByte(CP_UTF8, 0, text.data(),
			static_cast<int>(text.size()), NULL, 0, NULL, NULL);
		if (bytes <= 0)
			return std::string();
		std::string result(static_cast<size_t>(bytes), '\0');
		::WideCharToMultiByte(CP_UTF8, 0, text.data(),
			static_cast<int>(text.size()), &result[0], bytes, NULL, NULL);
		return result;
	}

	std::wstring Utf8ToWide(const unsigned char* data, size_t length)
	{
		if (data == NULL || length == 0 || length > INT_MAX)
			return std::wstring();
		const int chars = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
			reinterpret_cast<LPCCH>(data), static_cast<int>(length), NULL, 0);
		if (chars <= 0)
			return std::wstring();
		std::wstring result(static_cast<size_t>(chars), L'\0');
		::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
			reinterpret_cast<LPCCH>(data), static_cast<int>(length),
			&result[0], chars);
		return result;
	}

	bool ApplyEmbeddedServerConfig(
		const pcremote_config::EmbeddedServerConfig& config,
		std::wstring& host, USHORT& port)
	{
		if (!pcremote_config::IsValid(config))
			return false;
		size_t hostLength = 0;
		while (hostLength < pcremote_config::kHostCapacity &&
			config.host[hostLength] != '\0')
			++hostLength;
		host = Utf8ToWide(
			reinterpret_cast<const unsigned char*>(config.host),
			hostLength);
		if (host.empty())
			return false;
		port = config.port;
		return true;
	}

	bool IsReadableMemory(const void* address, size_t size)
	{
		const unsigned char* cursor =
			static_cast<const unsigned char*>(address);
		size_t remaining = size;
		while (remaining > 0)
		{
			MEMORY_BASIC_INFORMATION info = {};
			if (::VirtualQuery(cursor, &info, sizeof(info)) == 0 ||
				info.State != MEM_COMMIT ||
				(info.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0)
				return false;
			const size_t available =
				static_cast<const unsigned char*>(info.BaseAddress) +
				info.RegionSize - cursor;
			if (available >= remaining)
				return true;
			remaining -= available;
			cursor += available;
		}
		return true;
	}

	bool ReadEmbeddedServerConfigFromMappedImage(HMODULE module,
		std::wstring& host, USHORT& port)
	{
		if (module == NULL)
			return false;
		const unsigned char* base =
			reinterpret_cast<const unsigned char*>(module);
		if (!IsReadableMemory(base, sizeof(IMAGE_DOS_HEADER)))
			return false;
		const IMAGE_DOS_HEADER* dos =
			reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
		if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 ||
			dos->e_lfanew > 1024 * 1024)
			return false;
		if (!IsReadableMemory(base + dos->e_lfanew,
			sizeof(IMAGE_NT_HEADERS)))
			return false;
		const IMAGE_NT_HEADERS* nt =
			reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
		if (nt->Signature != IMAGE_NT_SIGNATURE ||
			nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR_MAGIC ||
			nt->OptionalHeader.SizeOfImage == 0)
			return false;
		const unsigned char* configAddress =
			base + nt->OptionalHeader.SizeOfImage;
		if (!IsReadableMemory(configAddress,
			sizeof(pcremote_config::EmbeddedServerConfig)))
			return false;
		pcremote_config::EmbeddedServerConfig config = {};
		std::memcpy(&config, configAddress, sizeof(config));
		return ApplyEmbeddedServerConfig(config, host, port);
	}

	bool ReadEmbeddedServerConfig(HMODULE module, std::wstring& host,
		USHORT& port)
	{
		host.clear();
		port = 0;
		if (ReadEmbeddedServerConfigFromMappedImage(module, host, port))
			return true;

		wchar_t modulePath[32768] = {};
		const DWORD pathLength = ::GetModuleFileNameW(module, modulePath,
			_countof(modulePath));
		if (pathLength == 0 || pathLength >= _countof(modulePath))
			return false;

		HANDLE file = ::CreateFileW(modulePath, GENERIC_READ,
			FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
			FILE_ATTRIBUTE_NORMAL, NULL);
		if (file == INVALID_HANDLE_VALUE)
			return false;
		LARGE_INTEGER fileSize = {};
		if (!::GetFileSizeEx(file, &fileSize) ||
			fileSize.QuadPart <
				static_cast<LONGLONG>(
					sizeof(pcremote_config::EmbeddedServerConfig)))
		{
			::CloseHandle(file);
			return false;
		}

		LARGE_INTEGER offset = {};
		offset.QuadPart = -static_cast<LONGLONG>(
			sizeof(pcremote_config::EmbeddedServerConfig));
		if (!::SetFilePointerEx(file, offset, NULL, FILE_END))
		{
			::CloseHandle(file);
			return false;
		}
		pcremote_config::EmbeddedServerConfig config = {};
		DWORD bytesRead = 0;
		const BOOL readResult = ::ReadFile(file, &config, sizeof(config),
			&bytesRead, NULL);
		::CloseHandle(file);
		if (!readResult || bytesRead != sizeof(config))
			return false;
		return ApplyEmbeddedServerConfig(config, host, port);
	}

	std::string OemToUtf8(const std::vector<unsigned char>& bytes)
	{
		if (bytes.empty())
			return std::string();
		const int chars = ::MultiByteToWideChar(CP_OEMCP, 0,
			reinterpret_cast<LPCCH>(bytes.data()),
			static_cast<int>(bytes.size()), NULL, 0);
		if (chars <= 0)
			return std::string();
		std::wstring wide(static_cast<size_t>(chars), L'\0');
		::MultiByteToWideChar(CP_OEMCP, 0,
			reinterpret_cast<LPCCH>(bytes.data()),
			static_cast<int>(bytes.size()), &wide[0], chars);
		return WideToUtf8(wide);
	}

	std::string ExecuteShellCommand(const std::wstring& command, DWORD& status)
	{
		constexpr DWORD kCommandTimeoutMilliseconds = 30000;
		constexpr size_t kMaxCapturedBytes =
			pcremote_diag::kMaxPayloadLength / 4;

		if (command.empty() || command.size() > 32000)
		{
			status = ERROR_INVALID_PARAMETER;
			return WideToUtf8(L"命令为空或超过 Windows 命令行长度限制。");
		}

		SECURITY_ATTRIBUTES attributes = {};
		attributes.nLength = sizeof(attributes);
		attributes.bInheritHandle = TRUE;
		HANDLE readPipe = NULL;
		HANDLE writePipe = NULL;
		if (!::CreatePipe(&readPipe, &writePipe, &attributes, 0) ||
			!::SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0))
		{
			status = ::GetLastError();
			if (readPipe != NULL)
				::CloseHandle(readPipe);
			if (writePipe != NULL)
				::CloseHandle(writePipe);
			return WideToUtf8(L"无法创建命令输出管道。错误码：" +
				std::to_wstring(status));
		}

		wchar_t systemDirectory[MAX_PATH] = {};
		if (::GetSystemDirectoryW(systemDirectory, _countof(systemDirectory)) == 0)
		{
			status = ::GetLastError();
			::CloseHandle(readPipe);
			::CloseHandle(writePipe);
			return WideToUtf8(L"无法定位 cmd.exe。错误码：" +
				std::to_wstring(status));
		}
		std::wstring cmdPath(systemDirectory);
		cmdPath += L"\\cmd.exe";
		std::wstring commandLine = L"cmd.exe /D /C " + command;
		std::vector<wchar_t> mutableCommandLine(commandLine.begin(), commandLine.end());
		mutableCommandLine.push_back(L'\0');

		STARTUPINFOW startup = {};
		startup.cb = sizeof(startup);
		startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
		startup.wShowWindow = SW_HIDE;
		startup.hStdInput = ::GetStdHandle(STD_INPUT_HANDLE);
		startup.hStdOutput = writePipe;
		startup.hStdError = writePipe;
		PROCESS_INFORMATION process = {};
		const BOOL created = ::CreateProcessW(cmdPath.c_str(),
			mutableCommandLine.data(), NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL,
			NULL, &startup, &process);
		const DWORD createError = created ? ERROR_SUCCESS : ::GetLastError();
		::CloseHandle(writePipe);
		if (!created)
		{
			status = createError;
			::CloseHandle(readPipe);
			return WideToUtf8(L"无法启动 cmd.exe。错误码：" +
				std::to_wstring(status));
		}

		std::vector<unsigned char> captured;
		bool truncated = false;
		bool timedOut = false;
		bool processExited = false;
		ULONGLONG drainDeadline = 0;
		const ULONGLONG deadline = ::GetTickCount64() +
			kCommandTimeoutMilliseconds;
		for (;;)
		{
			DWORD available = 0;
			if (!::PeekNamedPipe(readPipe, NULL, 0, NULL, &available, NULL))
				break;
			if (available > 0)
			{
				unsigned char buffer[4096];
				const DWORD toRead = available > sizeof(buffer)
					? static_cast<DWORD>(sizeof(buffer)) : available;
				DWORD bytesRead = 0;
				if (!::ReadFile(readPipe, buffer, toRead, &bytesRead, NULL))
					break;
				const size_t remaining = captured.size() < kMaxCapturedBytes
					? kMaxCapturedBytes - captured.size() : 0;
				const size_t toKeep = bytesRead < remaining ? bytesRead : remaining;
				captured.insert(captured.end(), buffer, buffer + toKeep);
				if (toKeep < bytesRead)
					truncated = true;
				continue;
			}

			// cmd.exe can become signaled just before a console child flushes its
			// redirected output. Keep the pipe alive briefly after cmd exits so
			// short commands such as dir/whoami are not reported as empty.
			if (processExited)
			{
				if (::GetTickCount64() >= drainDeadline)
					break;
				::Sleep(10);
				continue;
			}
			if (::WaitForSingleObject(process.hProcess, 25) == WAIT_OBJECT_0)
			{
				processExited = true;
				drainDeadline = ::GetTickCount64() + 1000;
				continue;
			}
			if (::GetTickCount64() >= deadline)
			{
				timedOut = true;
				::TerminateProcess(process.hProcess, ERROR_TIMEOUT);
				::WaitForSingleObject(process.hProcess, 1000);
				break;
			}
		}

		DWORD exitCode = ERROR_GEN_FAILURE;
		::GetExitCodeProcess(process.hProcess, &exitCode);
		::CloseHandle(process.hThread);
		::CloseHandle(process.hProcess);
		::CloseHandle(readPipe);

		if (timedOut)
		{
			status = ERROR_TIMEOUT;
			return OemToUtf8(captured) + WideToUtf8(
				L"\r\n[PCRemote] 命令执行超过 30 秒，已终止。");
		}
		status = exitCode;
		std::string output = OemToUtf8(captured);
		if (truncated)
			output += WideToUtf8(L"\r\n[PCRemote] 输出过长，后续内容已截断。");
		if (output.empty())
			output = status == ERROR_SUCCESS
				? WideToUtf8(L"[PCRemote] 命令执行完成，无输出。")
				: WideToUtf8(L"命令退出码：" + std::to_wstring(status));
		return output;
	}

	std::string BuildProcessList(DWORD& status)
	{
		std::vector<pcremote::ProcessInfo> processes;
		if (!pcremote::EnumerateProcesses(processes, status))
			return WideToUtf8(L"无法枚举进程。错误码：" +
				std::to_wstring(status));

		std::string payload(sizeof(std::uint32_t), '\0');
		std::uint32_t count = 0;
		for (const pcremote::ProcessInfo& process : processes)
		{
			const std::string name = WideToUtf8(process.name);
			const std::string path = WideToUtf8(process.path);
			const pcremote_diag::ProcessEntryHeader entry = {
				process.processId,
				static_cast<std::uint32_t>(name.size()),
				static_cast<std::uint32_t>(path.size())
			};
			const size_t entryLength = sizeof(entry) + name.size() + path.size();
			if (payload.size() + entryLength >
				pcremote_diag::kMaxPayloadLength)
				break;

			const size_t offset = payload.size();
			payload.resize(offset + entryLength);
			::CopyMemory(&payload[offset], &entry, sizeof(entry));
			if (!name.empty())
				::CopyMemory(&payload[offset + sizeof(entry)], name.data(),
					name.size());
			if (!path.empty())
				::CopyMemory(&payload[offset + sizeof(entry) + name.size()],
					path.data(), path.size());
			++count;
		}
		::CopyMemory(&payload[0], &count, sizeof(count));
		status = ERROR_SUCCESS;
		return payload;
	}

	std::string BuildWindowList(DWORD& status)
	{
		std::vector<pcremote::WindowInfo> windows;
		if (!pcremote::EnumerateWindows(windows, status))
			return WideToUtf8(L"无法枚举窗口。错误码：" +
				std::to_wstring(status));

		std::string payload(sizeof(std::uint32_t), '\0');
		std::uint32_t count = 0;
		for (const pcremote::WindowInfo& window : windows)
		{
			const std::string title = WideToUtf8(window.title);
			const std::string processName = WideToUtf8(window.processName);
			const pcremote_diag::WindowEntryHeader entry = {
				window.windowHandle,
				window.processId,
				(window.visible ? 1u : 0u) | (window.minimized ? 2u : 0u),
				static_cast<std::uint32_t>(title.size()),
				static_cast<std::uint32_t>(processName.size())
			};
			const size_t entryLength =
				sizeof(entry) + title.size() + processName.size();
			if (payload.size() + entryLength >
				pcremote_diag::kMaxPayloadLength)
				break;
			const size_t offset = payload.size();
			payload.resize(offset + entryLength);
			::CopyMemory(&payload[offset], &entry, sizeof(entry));
			if (!title.empty())
				::CopyMemory(&payload[offset + sizeof(entry)], title.data(),
					title.size());
			if (!processName.empty())
				::CopyMemory(&payload[offset + sizeof(entry) + title.size()],
					processName.data(), processName.size());
			++count;
		}
		::CopyMemory(&payload[0], &count, sizeof(count));
		status = ERROR_SUCCESS;
		return payload;
	}

	std::string BuildServiceList(DWORD& status)
	{
		std::vector<pcremote::ServiceInfo> services;
		if (!pcremote::EnumerateServices(services, status))
			return WideToUtf8(L"无法枚举服务。错误码：" +
				std::to_wstring(status));

		std::string payload(sizeof(std::uint32_t), '\0');
		std::uint32_t count = 0;
		for (const pcremote::ServiceInfo& service : services)
		{
			const std::string name = WideToUtf8(service.name);
			const std::string displayName = WideToUtf8(service.displayName);
			const pcremote_diag::ServiceEntryHeader entry = {
				service.currentState,
				service.processId,
				service.serviceType,
				static_cast<std::uint32_t>(name.size()),
				static_cast<std::uint32_t>(displayName.size())
			};
			const size_t entryLength =
				sizeof(entry) + name.size() + displayName.size();
			if (payload.size() + entryLength >
				pcremote_diag::kMaxPayloadLength)
				break;
			const size_t offset = payload.size();
			payload.resize(offset + entryLength);
			::CopyMemory(&payload[offset], &entry, sizeof(entry));
			if (!name.empty())
				::CopyMemory(&payload[offset + sizeof(entry)], name.data(),
					name.size());
			if (!displayName.empty())
				::CopyMemory(&payload[offset + sizeof(entry) + name.size()],
					displayName.data(), displayName.size());
			++count;
		}
		::CopyMemory(&payload[0], &count, sizeof(count));
		status = ERROR_SUCCESS;
		return payload;
	}

	bool ParseRegistryKeyRequest(const unsigned char* payload, size_t length,
		std::uint32_t& root, std::wstring& path)
	{
		using namespace pcremote_diag;
		if (payload == NULL || length < sizeof(RegistryKeyRequestHeader))
			return false;
		RegistryKeyRequestHeader header = {};
		::CopyMemory(&header, payload, sizeof(header));
		if (header.pathLength != length - sizeof(header))
			return false;
		root = header.root;
		path = Utf8ToWide(payload + sizeof(header), header.pathLength);
		return header.pathLength == 0 || !path.empty();
	}

	bool ParseRegistryValueRequest(const unsigned char* payload, size_t length,
		pcremote_diag::RegistryValueRequestHeader& header,
		std::wstring& path, std::wstring& name,
		const unsigned char*& valueData)
	{
		if (payload == NULL || length < sizeof(header))
			return false;
		::CopyMemory(&header, payload, sizeof(header));
		const size_t variableLength = static_cast<size_t>(header.pathLength) +
			header.nameLength + header.dataLength;
		if (variableLength != length - sizeof(header))
			return false;
		const unsigned char* cursor = payload + sizeof(header);
		path = Utf8ToWide(cursor, header.pathLength);
		cursor += header.pathLength;
		name = Utf8ToWide(cursor, header.nameLength);
		cursor += header.nameLength;
		valueData = cursor;
		return (header.pathLength == 0 || !path.empty()) &&
			(header.nameLength == 0 || !name.empty());
	}

	std::string BuildRegistryList(std::uint32_t root,
		const std::wstring& path, DWORD& status)
	{
		using namespace pcremote_diag;
		std::vector<std::wstring> subKeys;
		std::vector<pcremote::RegistryValueInfo> values;
		if (!pcremote::EnumerateRegistryKey(root, path, subKeys, values,
			status))
			return WideToUtf8(L"无法枚举注册表键。错误码：" +
				std::to_wstring(status));

		RegistryListHeader listHeader = {};
		std::string result(sizeof(listHeader), '\0');
		for (const std::wstring& subKey : subKeys)
		{
			const std::string name = WideToUtf8(subKey);
			const RegistrySubKeyEntryHeader entry = {
				static_cast<std::uint32_t>(name.size())
			};
			const size_t entryLength = sizeof(entry) + name.size();
			if (result.size() + entryLength > kMaxPayloadLength)
				break;
			const size_t offset = result.size();
			result.resize(offset + entryLength);
			::CopyMemory(&result[offset], &entry, sizeof(entry));
			if (!name.empty())
				::CopyMemory(&result[offset + sizeof(entry)], name.data(),
					name.size());
			++listHeader.subKeyCount;
		}
		for (const pcremote::RegistryValueInfo& value : values)
		{
			const std::string name = WideToUtf8(value.name);
			const RegistryValueEntryHeader entry = {
				value.type,
				static_cast<std::uint32_t>(name.size()),
				static_cast<std::uint32_t>(value.data.size())
			};
			const size_t entryLength = sizeof(entry) + name.size() +
				value.data.size();
			if (result.size() + entryLength > kMaxPayloadLength)
				break;
			const size_t offset = result.size();
			result.resize(offset + entryLength);
			::CopyMemory(&result[offset], &entry, sizeof(entry));
			if (!name.empty())
				::CopyMemory(&result[offset + sizeof(entry)], name.data(),
					name.size());
			if (!value.data.empty())
				::CopyMemory(&result[offset + sizeof(entry) + name.size()],
					value.data.data(), value.data.size());
			++listHeader.valueCount;
		}
		::CopyMemory(&result[0], &listHeader, sizeof(listHeader));
		status = ERROR_SUCCESS;
		return result;
	}

	bool ParseFilePathRequest(const unsigned char* payload, size_t length,
		std::wstring& path)
	{
		using namespace pcremote_diag;
		if (payload == NULL || length < sizeof(FilePathRequestHeader))
			return false;
		FilePathRequestHeader header = {};
		::CopyMemory(&header, payload, sizeof(header));
		if (header.pathLength == 0 ||
			header.pathLength != length - sizeof(header))
			return false;
		path = Utf8ToWide(payload + sizeof(header), header.pathLength);
		return !path.empty();
	}

	bool ParseFileRenameRequest(const unsigned char* payload, size_t length,
		std::wstring& source, std::wstring& destination)
	{
		using namespace pcremote_diag;
		if (payload == NULL || length < sizeof(FileRenameRequestHeader))
			return false;
		FileRenameRequestHeader header = {};
		::CopyMemory(&header, payload, sizeof(header));
		const size_t textLength = static_cast<size_t>(header.sourceLength) +
			header.destinationLength;
		if (header.sourceLength == 0 || header.destinationLength == 0 ||
			textLength != length - sizeof(header))
			return false;
		const unsigned char* cursor = payload + sizeof(header);
		source = Utf8ToWide(cursor, header.sourceLength);
		cursor += header.sourceLength;
		destination = Utf8ToWide(cursor, header.destinationLength);
		return !source.empty() && !destination.empty();
	}

	bool ParseFileReadRequest(const unsigned char* payload, size_t length,
		pcremote_diag::FileReadRequestHeader& header, std::wstring& path)
	{
		if (payload == NULL || length < sizeof(header))
			return false;
		::CopyMemory(&header, payload, sizeof(header));
		if (header.pathLength == 0 ||
			header.pathLength != length - sizeof(header))
			return false;
		path = Utf8ToWide(payload + sizeof(header), header.pathLength);
		return !path.empty();
	}

	bool ParseFileWriteRequest(const unsigned char* payload, size_t length,
		pcremote_diag::FileWriteRequestHeader& header, std::wstring& path,
		const unsigned char*& fileData)
	{
		if (payload == NULL || length < sizeof(header))
			return false;
		::CopyMemory(&header, payload, sizeof(header));
		const size_t variableLength = static_cast<size_t>(header.pathLength) +
			header.dataLength;
		if (header.pathLength == 0 ||
			variableLength != length - sizeof(header))
			return false;
		path = Utf8ToWide(payload + sizeof(header), header.pathLength);
		fileData = payload + sizeof(header) + header.pathLength;
		return !path.empty();
	}

	std::string BuildDriveList(DWORD& status)
	{
		using namespace pcremote_diag;
		std::vector<pcremote::DriveInfo> drives;
		if (!pcremote::EnumerateDrives(drives, status))
			return WideToUtf8(L"无法枚举磁盘。错误码：" +
				std::to_wstring(status));
		std::string result(sizeof(std::uint32_t), '\0');
		std::uint32_t count = 0;
		for (const pcremote::DriveInfo& drive : drives)
		{
			const std::string name = WideToUtf8(drive.name);
			const DriveEntryHeader entry = { drive.type, drive.totalBytes,
				drive.freeBytes, static_cast<std::uint32_t>(name.size()) };
			const size_t entryLength = sizeof(entry) + name.size();
			if (result.size() + entryLength > kMaxPayloadLength)
				break;
			const size_t offset = result.size();
			result.resize(offset + entryLength);
			::CopyMemory(&result[offset], &entry, sizeof(entry));
			if (!name.empty())
				::CopyMemory(&result[offset + sizeof(entry)], name.data(),
					name.size());
			++count;
		}
		::CopyMemory(&result[0], &count, sizeof(count));
		status = ERROR_SUCCESS;
		return result;
	}

	std::string BuildDirectoryList(const std::wstring& path, DWORD& status)
	{
		using namespace pcremote_diag;
		std::vector<pcremote::FileInfo> files;
		if (!pcremote::EnumerateDirectory(path, files, status))
			return WideToUtf8(L"无法枚举目录。错误码：" +
				std::to_wstring(status));
		std::string result(sizeof(std::uint32_t), '\0');
		std::uint32_t count = 0;
		for (const pcremote::FileInfo& file : files)
		{
			const std::string name = WideToUtf8(file.name);
			const FileEntryHeader entry = { file.attributes, file.size,
				file.lastWriteTime, static_cast<std::uint32_t>(name.size()) };
			const size_t entryLength = sizeof(entry) + name.size();
			if (result.size() + entryLength > kMaxPayloadLength)
				break;
			const size_t offset = result.size();
			result.resize(offset + entryLength);
			::CopyMemory(&result[offset], &entry, sizeof(entry));
			if (!name.empty())
				::CopyMemory(&result[offset + sizeof(entry)], name.data(),
					name.size());
			++count;
		}
		::CopyMemory(&result[0], &count, sizeof(count));
		status = ERROR_SUCCESS;
		return result;
	}

	std::string BuildFileReadResponse(const std::wstring& path,
		const pcremote_diag::FileReadRequestHeader& request, DWORD& status)
	{
		using namespace pcremote_diag;
		ULONGLONG totalSize = 0;
		std::vector<unsigned char> data;
		if (!pcremote::ReadFileChunk(path, request.offset,
			request.maximumLength, totalSize, data, status))
			return WideToUtf8(L"无法读取文件。错误码：" +
				std::to_wstring(status));
		const FileReadResponseHeader header = { totalSize, request.offset,
			static_cast<std::uint32_t>(data.size()),
			request.offset + data.size() >= totalSize ?
				kFileTransferLast : 0u };
		std::string result(sizeof(header) + data.size(), '\0');
		::CopyMemory(&result[0], &header, sizeof(header));
		if (!data.empty())
			::CopyMemory(&result[sizeof(header)], data.data(), data.size());
		status = ERROR_SUCCESS;
		return result;
	}

	std::string BuildDesktopFrameResponse(HostContext* host,
		const pcremote_diag::DesktopFrameRequestHeader& request,
		DWORD& status)
	{
		using namespace pcremote_diag;
		if (host == NULL || request.maximumLength == 0 ||
			request.maximumLength > kFileTransferChunkLength)
		{
			status = ERROR_INVALID_PARAMETER;
			return WideToUtf8(L"桌面帧请求参数无效。");
		}
		if (request.frameId == 0)
		{
			if (!pcremote::CaptureDesktopJpeg(request.jpegQuality,
				request.displayId, request.captureBackend,
				(request.flags & kDesktopFrameIncludeCursor) != 0,
				(request.flags & kDesktopFrameKeyFrame) != 0,
				host->desktopCapture, host->desktopFrame, status))
				return WideToUtf8(L"无法捕获桌面。错误码：" +
					std::to_wstring(status));
			++host->desktopFrameId;
			if (host->desktopFrameId == 0)
				++host->desktopFrameId;
		}
		else if (request.frameId != host->desktopFrameId)
		{
			status = ERROR_INVALID_DATA;
			return WideToUtf8(L"桌面帧已过期，请重新捕获。");
		}
		const size_t totalSize = host->desktopFrame.jpeg.size();
		if (request.offset > totalSize)
		{
			status = ERROR_HANDLE_EOF;
			return WideToUtf8(L"桌面帧偏移越界。");
		}
		const size_t dataLength = (std::min)(
			static_cast<size_t>(request.maximumLength),
			totalSize - static_cast<size_t>(request.offset));
		const DesktopFrameResponseHeader header = {
			host->desktopFrameId,
			static_cast<std::uint64_t>(totalSize),
			request.offset,
			host->desktopFrame.screenLeft,
			host->desktopFrame.screenTop,
			host->desktopFrame.screenWidth,
			host->desktopFrame.screenHeight,
			static_cast<std::uint32_t>(dataLength),
			host->desktopFrame.flags |
				(request.offset + dataLength >= totalSize ?
					kDesktopFrameLast : 0u),
			host->desktopFrame.captureBackend
		};
		std::string result(sizeof(header) + dataLength, '\0');
		::CopyMemory(&result[0], &header, sizeof(header));
		if (dataLength != 0)
			::CopyMemory(&result[sizeof(header)],
				host->desktopFrame.jpeg.data() + request.offset, dataLength);
		status = ERROR_SUCCESS;
		return result;
	}

	std::string BuildDesktopDisplayList(DWORD& status)
	{
		using namespace pcremote_diag;
		std::vector<pcremote::DesktopDisplayInfo> displays;
		if (!pcremote::EnumerateDesktopDisplays(displays, status))
			return WideToUtf8(L"无法枚举显示器。错误码：" +
				std::to_wstring(status));
		std::string result(sizeof(std::uint32_t), '\0');
		const std::uint32_t count = static_cast<std::uint32_t>(
			displays.size());
		::CopyMemory(&result[0], &count, sizeof(count));
		for (const pcremote::DesktopDisplayInfo& display : displays)
		{
			const std::string name = WideToUtf8(display.name);
			const DesktopDisplayEntryHeader entry = {
				display.displayId, display.screenLeft, display.screenTop,
				display.screenWidth, display.screenHeight, display.flags,
				static_cast<std::uint32_t>(name.size())
			};
			const size_t offset = result.size();
			result.resize(offset + sizeof(entry) + name.size());
			::CopyMemory(&result[offset], &entry, sizeof(entry));
			if (!name.empty())
				::CopyMemory(&result[offset + sizeof(entry)], name.data(),
					name.size());
		}
		status = ERROR_SUCCESS;
		return result;
	}

	std::string BuildBackgroundFrameResponse(HostContext* host,
		const pcremote_diag::DesktopFrameRequestHeader& request,
		DWORD& status)
	{
		using namespace pcremote_diag;
		if (host == NULL || request.maximumLength == 0 ||
			request.maximumLength > kFileTransferChunkLength)
		{
			status = ERROR_INVALID_PARAMETER;
			return WideToUtf8(L"隔离桌面帧请求参数无效。");
		}
		if (request.frameId == 0)
		{
			if (!host->backgroundDesktop.Capture(request.jpegQuality,
				request.displayId,
				(request.flags & kDesktopFrameIncludeCursor) != 0,
				(request.flags & kDesktopFrameKeyFrame) != 0,
				host->backgroundFrame, status))
				return WideToUtf8(L"无法捕获隔离协助桌面。错误码：" +
					std::to_wstring(status));
			++host->backgroundFrameId;
			if (host->backgroundFrameId == 0) ++host->backgroundFrameId;
		}
		else if (request.frameId != host->backgroundFrameId)
		{
			status = ERROR_INVALID_DATA;
			return WideToUtf8(L"隔离桌面帧已过期，请重新捕获。");
		}
		const size_t totalSize = host->backgroundFrame.jpeg.size();
		if (request.offset > totalSize)
		{
			status = ERROR_HANDLE_EOF;
			return WideToUtf8(L"隔离桌面帧偏移越界。");
		}
		const size_t dataLength = (std::min)(
			static_cast<size_t>(request.maximumLength),
			totalSize - static_cast<size_t>(request.offset));
		const DesktopFrameResponseHeader header = {
			host->backgroundFrameId, static_cast<std::uint64_t>(totalSize),
			request.offset, host->backgroundFrame.screenLeft,
			host->backgroundFrame.screenTop, host->backgroundFrame.screenWidth,
			host->backgroundFrame.screenHeight,
			static_cast<std::uint32_t>(dataLength), host->backgroundFrame.flags |
				(request.offset + dataLength >= totalSize ? kDesktopFrameLast : 0u),
			host->backgroundFrame.captureBackend
		};
		std::string result(sizeof(header) + dataLength, '\0');
		::CopyMemory(&result[0], &header, sizeof(header));
		if (dataLength != 0)
			::CopyMemory(&result[sizeof(header)],
				host->backgroundFrame.jpeg.data() + request.offset, dataLength);
		status = ERROR_SUCCESS;
		return result;
	}

	std::string BuildBackgroundStatus(HostContext* host, DWORD& status)
	{
		if (host == NULL)
		{
			status = ERROR_INVALID_HANDLE;
			return std::string();
		}
		const std::string name = WideToUtf8(host->backgroundDesktop.DesktopName());
		const pcremote_diag::BackgroundSessionStatusHeader header = {
			host->backgroundDesktop.StatusFlags(),
			static_cast<std::uint32_t>(name.size())
		};
		std::string result(sizeof(header) + name.size(), '\0');
		::CopyMemory(&result[0], &header, sizeof(header));
		if (!name.empty())
			::CopyMemory(&result[sizeof(header)], name.data(), name.size());
		status = ERROR_SUCCESS;
		return result;
	}

	std::string BuildWhoAmI(DWORD& status)
	{
		wchar_t computer[MAX_COMPUTERNAME_LENGTH + 1] = {};
		DWORD computerLength = _countof(computer);
		wchar_t user[UNLEN + 1] = {};
		DWORD userLength = _countof(user);
		if (!::GetComputerNameW(computer, &computerLength) ||
			!::GetUserNameW(user, &userLength))
		{
			status = ::GetLastError();
			return WideToUtf8(L"无法读取当前用户信息。错误码：" +
				std::to_wstring(status));
		}
		status = ERROR_SUCCESS;
		return WideToUtf8(std::wstring(computer) + L"\\" + user);
	}

	std::string BuildSystemInfo(DWORD& status)
	{
		wchar_t computer[MAX_COMPUTERNAME_LENGTH + 1] = {};
		DWORD computerLength = _countof(computer);
		wchar_t user[UNLEN + 1] = {};
		DWORD userLength = _countof(user);
		if (!::GetComputerNameW(computer, &computerLength) ||
			!::GetUserNameW(user, &userLength))
		{
			status = ::GetLastError();
			return WideToUtf8(L"无法读取系统身份信息。错误码：" +
				std::to_wstring(status));
		}

		OSVERSIONINFOEXW version = {};
		version.dwOSVersionInfoSize = sizeof(version);
		::GetVersionExW(reinterpret_cast<OSVERSIONINFOW*>(&version));

		SYSTEM_INFO systemInfo = {};
		::GetNativeSystemInfo(&systemInfo);
		const wchar_t* architecture = L"未知";
		if (systemInfo.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64)
			architecture = L"x64";
		else if (systemInfo.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_INTEL)
			architecture = L"x86";
		else if (systemInfo.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64)
			architecture = L"ARM64";

		MEMORYSTATUSEX memory = {};
		memory.dwLength = sizeof(memory);
		if (!::GlobalMemoryStatusEx(&memory))
		{
			status = ::GetLastError();
			return WideToUtf8(L"无法读取内存信息。错误码：" +
				std::to_wstring(status));
		}

		const ULONGLONG uptimeSeconds = ::GetTickCount64() / 1000;
		const ULONGLONG uptimeDays = uptimeSeconds / 86400;
		const ULONGLONG uptimeHours = (uptimeSeconds / 3600) % 24;
		const ULONGLONG uptimeMinutes = (uptimeSeconds / 60) % 60;
		const double totalGiB = static_cast<double>(memory.ullTotalPhys) /
			(1024.0 * 1024 * 1024);
		const double availableGiB = static_cast<double>(memory.ullAvailPhys) /
			(1024.0 * 1024 * 1024);

		wchar_t text[2048] = {};
		swprintf_s(text,
			L"计算机名：%s\r\n当前用户：%s\r\n"
			L"Windows：%lu.%lu（Build %lu）\r\n"
			L"系统架构：%s\r\n逻辑处理器：%lu\r\n"
			L"物理内存：%.2f GB（可用 %.2f GB，负载 %lu%%）\r\n"
			L"运行时间：%llu 天 %llu 小时 %llu 分钟\r\n",
			computer, user, version.dwMajorVersion, version.dwMinorVersion,
			version.dwBuildNumber, architecture,
			systemInfo.dwNumberOfProcessors, totalGiB, availableGiB,
			memory.dwMemoryLoad, uptimeDays, uptimeHours, uptimeMinutes);
		status = ERROR_SUCCESS;
		return WideToUtf8(text);
	}

	std::string BuildClientSummary(DWORD& status)
	{
		using namespace pcremote_diag;
		wchar_t computer[MAX_COMPUTERNAME_LENGTH + 1] = {};
		DWORD computerLength = _countof(computer);
		wchar_t user[UNLEN + 1] = {};
		DWORD userLength = _countof(user);
		if (!::GetComputerNameW(computer, &computerLength) ||
			!::GetUserNameW(user, &userLength))
		{
			status = ::GetLastError();
			return WideToUtf8(L"无法读取客户端摘要。错误码：" +
				std::to_wstring(status));
		}

		OSVERSIONINFOEXW version = {};
		version.dwOSVersionInfoSize = sizeof(version);
		::GetVersionExW(reinterpret_cast<OSVERSIONINFOW*>(&version));

		SYSTEM_INFO systemInfo = {};
		::GetNativeSystemInfo(&systemInfo);
		DWORD cpuMHz = 0;
		DWORD cpuMHzBytes = sizeof(cpuMHz);
		::RegGetValueW(HKEY_LOCAL_MACHINE,
			L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"~MHz",
			RRF_RT_REG_DWORD, NULL, &cpuMHz, &cpuMHzBytes);

		MEMORYSTATUSEX memory = {};
		memory.dwLength = sizeof(memory);
		::GlobalMemoryStatusEx(&memory);
		ULONGLONG diskBytes = 0;
		wchar_t windowsDirectory[MAX_PATH] = {};
		if (::GetWindowsDirectoryW(windowsDirectory,
			_countof(windowsDirectory)) != 0)
		{
			wchar_t root[] = L"C:\\";
			if (windowsDirectory[1] == L':')
				root[0] = windowsDirectory[0];
			ULARGE_INTEGER total = {};
			if (::GetDiskFreeSpaceExW(root, NULL, &total, NULL))
				diskBytes = total.QuadPart;
		}

		ULONGLONG networkBitsPerSecond = 0;
		ULONG adapterBytes = 16 * 1024;
		std::vector<unsigned char> adapterBuffer(adapterBytes);
		IP_ADAPTER_ADDRESSES* adapters = reinterpret_cast<
			IP_ADAPTER_ADDRESSES*>(adapterBuffer.data());
		ULONG adapterResult = ::GetAdaptersAddresses(AF_UNSPEC,
			GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
			GAA_FLAG_SKIP_DNS_SERVER, NULL, adapters, &adapterBytes);
		if (adapterResult == ERROR_BUFFER_OVERFLOW)
		{
			adapterBuffer.resize(adapterBytes);
			adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(
				adapterBuffer.data());
			adapterResult = ::GetAdaptersAddresses(AF_UNSPEC,
				GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
				GAA_FLAG_SKIP_DNS_SERVER, NULL, adapters, &adapterBytes);
		}
		if (adapterResult == NO_ERROR)
		{
			for (IP_ADAPTER_ADDRESSES* adapter = adapters; adapter != NULL;
				adapter = adapter->Next)
			{
				if (adapter->OperStatus == IfOperStatusUp &&
					adapter->IfType != IF_TYPE_SOFTWARE_LOOPBACK)
					networkBitsPerSecond = (std::max)(networkBitsPerSecond,
						static_cast<ULONGLONG>(adapter->TransmitLinkSpeed));
			}
		}

		char cameraName[128] = {};
		char cameraVersion[64] = {};
		const bool hasCamera = ::capGetDriverDescriptionA(0, cameraName,
			_countof(cameraName), cameraVersion, _countof(cameraVersion)) != FALSE;
		const std::string computerUtf8 = WideToUtf8(computer);
		const std::string userUtf8 = WideToUtf8(user);
		const ClientSummaryHeader header = {
			1, 1,
			version.dwMajorVersion, version.dwMinorVersion,
			version.dwBuildNumber,
			systemInfo.wProcessorArchitecture,
			systemInfo.dwNumberOfProcessors,
			cpuMHz,
			memory.ullTotalPhys,
			diskBytes,
			networkBitsPerSecond,
			hasCamera ? kClientSummaryHasCamera : 0,
			static_cast<std::uint32_t>(computerUtf8.size()),
			static_cast<std::uint32_t>(userUtf8.size())
		};
		std::string payload(sizeof(header) + computerUtf8.size() +
			userUtf8.size(), '\0');
		::CopyMemory(&payload[0], &header, sizeof(header));
		if (!computerUtf8.empty())
			::CopyMemory(&payload[sizeof(header)], computerUtf8.data(),
				computerUtf8.size());
		if (!userUtf8.empty())
			::CopyMemory(&payload[sizeof(header) + computerUtf8.size()],
				userUtf8.data(), userUtf8.size());
		status = ERROR_SUCCESS;
		return payload;
	}

	std::string BuildIpConfig(DWORD& status)
	{
		ULONG bufferLength = 16 * 1024;
		std::vector<unsigned char> buffer(bufferLength);
		IP_ADAPTER_ADDRESSES* adapters =
			reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
		const ULONG flags = GAA_FLAG_INCLUDE_PREFIX | GAA_FLAG_SKIP_ANYCAST |
			GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
		ULONG result = ::GetAdaptersAddresses(AF_UNSPEC, flags, NULL,
			adapters, &bufferLength);
		if (result == ERROR_BUFFER_OVERFLOW)
		{
			buffer.resize(bufferLength);
			adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
			result = ::GetAdaptersAddresses(AF_UNSPEC, flags, NULL,
				adapters, &bufferLength);
		}
		if (result != NO_ERROR)
		{
			status = result;
			return WideToUtf8(L"无法读取网络配置。错误码：" +
				std::to_wstring(result));
		}

		std::wstring output = L"Windows IP Configuration\r\n";
		bool foundAddress = false;
		for (IP_ADAPTER_ADDRESSES* adapter = adapters; adapter != NULL;
			adapter = adapter->Next)
		{
			if (adapter->OperStatus != IfOperStatusUp ||
				adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK)
				continue;

			std::wstring adapterBlock;
			adapterBlock += L"\r\nAdapter ";
			adapterBlock += adapter->FriendlyName != NULL
				? adapter->FriendlyName : L"Unknown";
			adapterBlock += L":\r\n";
			bool adapterHasAddress = false;
			for (IP_ADAPTER_UNICAST_ADDRESS* address = adapter->FirstUnicastAddress;
				address != NULL; address = address->Next)
			{
				const int family = address->Address.lpSockaddr->sa_family;
				if (family != AF_INET && family != AF_INET6)
					continue;
				wchar_t text[INET6_ADDRSTRLEN] = {};
				const void* rawAddress = family == AF_INET
					? static_cast<const void*>(&reinterpret_cast<sockaddr_in*>(
						address->Address.lpSockaddr)->sin_addr)
					: static_cast<const void*>(&reinterpret_cast<sockaddr_in6*>(
						address->Address.lpSockaddr)->sin6_addr);
				if (::InetNtopW(family, const_cast<void*>(rawAddress), text,
					_countof(text)) == NULL)
					continue;
				adapterBlock += family == AF_INET
					? L"   IPv4 Address. . . . . . . . . . . : "
					: L"   IPv6 Address. . . . . . . . . . . : ";
				adapterBlock += text;
				adapterBlock += L"\r\n";
				adapterHasAddress = true;
				foundAddress = true;
			}
			if (adapterHasAddress)
				output += adapterBlock;
		}
		if (!foundAddress)
			output += L"\r\nNo active network addresses were found.\r\n";
		status = ERROR_SUCCESS;
		return WideToUtf8(output);
	}

	std::string BuildAudioCaptureResponse(
		const pcremote_diag::AudioCaptureRequestHeader& request,
		DWORD& status)
	{
		pcremote::AudioChunk chunk = {};
		if (!pcremote::CaptureAudioChunk(request.sampleRate,
			request.milliseconds, chunk, status))
			return WideToUtf8(L"无法读取麦克风音频。错误码：" +
				std::to_wstring(status));
		const pcremote_diag::AudioCaptureResponseHeader header = {
			chunk.sampleRate, chunk.channels, chunk.bitsPerSample,
			static_cast<std::uint32_t>(chunk.pcm.size())
		};
		std::string payload(sizeof(header) + chunk.pcm.size(), '\0');
		::CopyMemory(&payload[0], &header, sizeof(header));
		if (!chunk.pcm.empty())
			::CopyMemory(&payload[sizeof(header)], chunk.pcm.data(),
				chunk.pcm.size());
		status = ERROR_SUCCESS;
		return payload;
	}

	std::string BuildVideoFrameResponse(HostContext* host,
		const pcremote_diag::VideoFrameRequestHeader& request,
		DWORD& status)
	{
		pcremote::VideoFrameData frame = {};
		if (host == NULL || !host->camera.CaptureFrame(request.deviceIndex,
			request.width, request.height, request.jpegQuality, frame, status))
			return WideToUtf8(L"无法读取摄像头画面。错误码：" +
				std::to_wstring(status));
		const size_t length = sizeof(
			pcremote_diag::VideoFrameResponseHeader) + frame.jpeg.size();
		if (length > pcremote_diag::kMaxPayloadLength)
		{
			status = ERROR_INSUFFICIENT_BUFFER;
			return WideToUtf8(L"摄像头帧超过协议大小限制，请降低分辨率或质量。");
		}
		const pcremote_diag::VideoFrameResponseHeader header = {
			frame.deviceIndex, frame.width, frame.height,
			static_cast<std::uint32_t>(frame.jpeg.size())
		};
		std::string payload(length, '\0');
		::CopyMemory(&payload[0], &header, sizeof(header));
		if (!frame.jpeg.empty())
			::CopyMemory(&payload[sizeof(header)], frame.jpeg.data(),
				frame.jpeg.size());
		status = ERROR_SUCCESS;
		return payload;
	}

	void SendDiagnosticResponse(HostContext* host,
		const pcremote_diag::PacketHeader& request,
		const unsigned char* requestPayload)
	{
		if (host == NULL || host->client == NULL)
			return;

		DWORD status = ERROR_NOT_SUPPORTED;
		std::string payload;
		const pcremote_diag::Command command =
			static_cast<pcremote_diag::Command>(request.command);
		if (command == pcremote_diag::Command::WhoAmI)
			payload = BuildWhoAmI(status);
		else if (command == pcremote_diag::Command::IpConfig)
			payload = BuildIpConfig(status);
		else if (command == pcremote_diag::Command::SystemInfo)
			payload = BuildSystemInfo(status);
		else if (command == pcremote_diag::Command::ClientSummary)
			payload = BuildClientSummary(status);
		else if (command == pcremote_diag::Command::KeyboardLogStart)
		{
			if (host->keyboardAudit.Start(status))
				payload = WideToUtf8(L"键盘活动记录已启动。受保护输入不会保存明文按键。");
			else
				payload = WideToUtf8(L"无法启动键盘活动记录。错误码：" +
					std::to_wstring(status));
		}
		else if (command == pcremote_diag::Command::KeyboardLogStop)
		{
			host->keyboardAudit.Stop();
			status = ERROR_SUCCESS;
			payload = WideToUtf8(L"键盘活动记录已停止。");
		}
		else if (command == pcremote_diag::Command::KeyboardLogRead)
		{
			payload = WideToUtf8(host->keyboardAudit.Read(status));
			if (payload.size() > pcremote_diag::kMaxPayloadLength)
			{
				const size_t minimumCut =
					payload.size() - pcremote_diag::kMaxPayloadLength;
				const size_t lineEnd = payload.find('\n', minimumCut);
				payload.erase(0, lineEnd == std::string::npos
					? minimumCut : lineEnd + 1);
			}
		}
		else if (command == pcremote_diag::Command::KeyboardLogClear)
		{
			host->keyboardAudit.Clear();
			status = ERROR_SUCCESS;
			payload = WideToUtf8(L"键盘活动记录已清空。");
		}
		else if (command == pcremote_diag::Command::Shell)
		{
			const std::wstring shellCommand = Utf8ToWide(requestPayload,
				request.payloadLength);
			if (shellCommand.empty())
			{
				status = ERROR_INVALID_DATA;
				payload = WideToUtf8(L"命令文本不是有效的 UTF-8。");
			}
			else
				payload = ExecuteShellCommand(shellCommand, status);
		}
		else if (command == pcremote_diag::Command::ProcessList)
		{
			payload = BuildProcessList(status);
		}
		else if (command == pcremote_diag::Command::ProcessTerminate)
		{
			if (request.payloadLength != sizeof(std::uint32_t))
			{
				status = ERROR_INVALID_DATA;
				payload = WideToUtf8(L"结束进程请求格式无效。");
			}
			else
			{
				std::uint32_t processId = 0;
				::CopyMemory(&processId, requestPayload, sizeof(processId));
				if (pcremote::TerminateProcessById(processId, status))
					payload = WideToUtf8(L"进程已结束。");
				else
					payload = WideToUtf8(L"无法结束进程。错误码：" +
						std::to_wstring(status));
			}
		}
		else if (command == pcremote_diag::Command::WindowList)
		{
			payload = BuildWindowList(status);
		}
		else if (command == pcremote_diag::Command::WindowShow ||
			command == pcremote_diag::Command::WindowHide ||
			command == pcremote_diag::Command::WindowClose)
		{
			if (request.payloadLength != sizeof(std::uint64_t))
			{
				status = ERROR_INVALID_DATA;
				payload = WideToUtf8(L"窗口操作请求格式无效。");
			}
			else
			{
				std::uint64_t windowHandle = 0;
				::CopyMemory(&windowHandle, requestPayload,
					sizeof(windowHandle));
				const pcremote::WindowAction action =
					command == pcremote_diag::Command::WindowShow
						? pcremote::WindowAction::Show
						: command == pcremote_diag::Command::WindowHide
							? pcremote::WindowAction::Hide
							: pcremote::WindowAction::Close;
				if (pcremote::ControlWindow(windowHandle, action, status))
					payload = WideToUtf8(L"窗口操作已提交。");
				else
					payload = WideToUtf8(L"窗口操作失败。错误码：" +
						std::to_wstring(status));
			}
		}
		else if (command == pcremote_diag::Command::ServiceList)
		{
			payload = BuildServiceList(status);
		}
		else if (command == pcremote_diag::Command::ServiceStart ||
			command == pcremote_diag::Command::ServiceStop)
		{
			const std::wstring serviceName = Utf8ToWide(requestPayload,
				request.payloadLength);
			if (serviceName.empty())
			{
				status = ERROR_INVALID_DATA;
				payload = WideToUtf8(L"服务名称不是有效的 UTF-8。");
			}
			else
			{
				const pcremote::ServiceAction action =
					command == pcremote_diag::Command::ServiceStart
						? pcremote::ServiceAction::Start
						: pcremote::ServiceAction::Stop;
				if (pcremote::ControlServiceByName(serviceName, action,
					status))
					payload = WideToUtf8(action ==
						pcremote::ServiceAction::Start
							? L"服务已启动。" : L"服务已停止。");
				else
					payload = WideToUtf8(L"服务操作失败。错误码：" +
						std::to_wstring(status));
			}
		}
		else if (command == pcremote_diag::Command::RegistryList ||
			command == pcremote_diag::Command::RegistryCreateKey ||
			command == pcremote_diag::Command::RegistryDeleteKey)
		{
			std::uint32_t root = 0;
			std::wstring path;
			if (!ParseRegistryKeyRequest(requestPayload,
				request.payloadLength, root, path))
			{
				status = ERROR_INVALID_DATA;
				payload = WideToUtf8(L"注册表键请求格式无效。");
			}
			else if (command == pcremote_diag::Command::RegistryList)
				payload = BuildRegistryList(root, path, status);
			else
			{
				const bool success = command ==
					pcremote_diag::Command::RegistryCreateKey
						? pcremote::CreateRegistryKey(root, path, status)
						: pcremote::DeleteRegistryKey(root, path, status);
				if (success)
					payload = WideToUtf8(command ==
						pcremote_diag::Command::RegistryCreateKey
							? L"注册表键已创建。"
							: L"注册表键已删除。");
				else
					payload = WideToUtf8(L"注册表键操作失败。错误码：" +
						std::to_wstring(status));
			}
		}
		else if (command == pcremote_diag::Command::RegistrySetValue ||
			command == pcremote_diag::Command::RegistryDeleteValue)
		{
			pcremote_diag::RegistryValueRequestHeader valueHeader = {};
			std::wstring path;
			std::wstring name;
			const unsigned char* valueData = NULL;
			if (!ParseRegistryValueRequest(requestPayload,
				request.payloadLength, valueHeader, path, name, valueData) ||
				(command == pcremote_diag::Command::RegistryDeleteValue &&
					valueHeader.dataLength != 0))
			{
				status = ERROR_INVALID_DATA;
				payload = WideToUtf8(L"注册表值请求格式无效。");
			}
			else
			{
				const bool success = command ==
					pcremote_diag::Command::RegistrySetValue
						? pcremote::SetRegistryValue(valueHeader.root, path,
							name, valueHeader.valueType, valueData,
							valueHeader.dataLength, status)
						: pcremote::DeleteRegistryValue(valueHeader.root,
							path, name, status);
				if (success)
					payload = WideToUtf8(command ==
						pcremote_diag::Command::RegistrySetValue
							? L"注册表值已保存。"
							: L"注册表值已删除。");
				else
					payload = WideToUtf8(L"注册表值操作失败。错误码：" +
						std::to_wstring(status));
			}
		}
		else if (command == pcremote_diag::Command::FileListDrives)
		{
			if (request.payloadLength != 0)
			{
				status = ERROR_INVALID_DATA;
				payload = WideToUtf8(L"磁盘列表请求格式无效。");
			}
			else
				payload = BuildDriveList(status);
		}
		else if (command == pcremote_diag::Command::FileListDirectory ||
			command == pcremote_diag::Command::FileCreateDirectory ||
			command == pcremote_diag::Command::FileDelete)
		{
			std::wstring path;
			if (!ParseFilePathRequest(requestPayload, request.payloadLength,
				path))
			{
				status = ERROR_INVALID_DATA;
				payload = WideToUtf8(L"文件路径请求格式无效。");
			}
			else if (command == pcremote_diag::Command::FileListDirectory)
				payload = BuildDirectoryList(path, status);
			else
			{
				const bool success = command ==
					pcremote_diag::Command::FileCreateDirectory
						? pcremote::CreateDirectoryPath(path, status)
						: pcremote::DeleteFileSystemPath(path, status);
				if (success)
					payload = WideToUtf8(command ==
						pcremote_diag::Command::FileCreateDirectory
							? L"目录已创建。" : L"路径已删除。");
				else
					payload = WideToUtf8(L"文件系统操作失败。错误码：" +
						std::to_wstring(status));
			}
		}
		else if (command == pcremote_diag::Command::FileRename)
		{
			std::wstring source;
			std::wstring destination;
			if (!ParseFileRenameRequest(requestPayload,
				request.payloadLength, source, destination))
			{
				status = ERROR_INVALID_DATA;
				payload = WideToUtf8(L"重命名请求格式无效。");
			}
			else if (pcremote::RenameFileSystemPath(source, destination,
				status))
				payload = WideToUtf8(L"重命名已完成。");
			else
				payload = WideToUtf8(L"重命名失败。错误码：" +
					std::to_wstring(status));
		}
		else if (command == pcremote_diag::Command::FileRead)
		{
			pcremote_diag::FileReadRequestHeader readHeader = {};
			std::wstring path;
			if (!ParseFileReadRequest(requestPayload, request.payloadLength,
				readHeader, path))
			{
				status = ERROR_INVALID_DATA;
				payload = WideToUtf8(L"文件读取请求格式无效。");
			}
			else
				payload = BuildFileReadResponse(path, readHeader, status);
		}
		else if (command == pcremote_diag::Command::FileWrite)
		{
			pcremote_diag::FileWriteRequestHeader writeHeader = {};
			std::wstring path;
			const unsigned char* fileData = NULL;
			if (!ParseFileWriteRequest(requestPayload, request.payloadLength,
				writeHeader, path, fileData))
			{
				status = ERROR_INVALID_DATA;
				payload = WideToUtf8(L"文件写入请求格式无效。");
			}
			else
			{
				ULONGLONG nextOffset = writeHeader.offset;
				if (pcremote::WriteFileChunk(path, writeHeader.offset,
					writeHeader.totalSize, fileData, writeHeader.dataLength,
					writeHeader.flags, nextOffset, status))
				{
					const pcremote_diag::FileWriteResponseHeader responseHeader = {
						nextOffset, writeHeader.totalSize
					};
					payload.assign(reinterpret_cast<const char*>(&responseHeader),
						reinterpret_cast<const char*>(&responseHeader) +
							sizeof(responseHeader));
				}
				else
					payload = WideToUtf8(L"文件写入失败。错误码：" +
						std::to_wstring(status));
			}
		}
		else if (command == pcremote_diag::Command::DesktopFrame)
		{
			if (request.payloadLength != sizeof(
				pcremote_diag::DesktopFrameRequestHeader))
			{
				status = ERROR_INVALID_DATA;
				payload = WideToUtf8(L"桌面帧请求格式无效。");
			}
			else
			{
				pcremote_diag::DesktopFrameRequestHeader frameRequest = {};
				::CopyMemory(&frameRequest, requestPayload,
					sizeof(frameRequest));
				payload = BuildDesktopFrameResponse(host, frameRequest, status);
			}
		}
		else if (command == pcremote_diag::Command::DesktopInput)
		{
			if (request.payloadLength != sizeof(
				pcremote_diag::DesktopInputHeader))
			{
				status = ERROR_INVALID_DATA;
				payload = WideToUtf8(L"桌面输入请求格式无效。");
			}
			else
			{
				pcremote_diag::DesktopInputHeader input = {};
				::CopyMemory(&input, requestPayload, sizeof(input));
				if (pcremote::ApplyDesktopInput(input.inputType, input.x,
					input.y, input.data, status))
					payload = WideToUtf8(L"远程输入已提交。");
				else
					payload = WideToUtf8(L"远程输入失败。错误码：" +
						std::to_wstring(status));
			}
		}
		else if (command == pcremote_diag::Command::DesktopDisplayList)
		{
			payload = BuildDesktopDisplayList(status);
		}
		else if (command == pcremote_diag::Command::DesktopClipboardGet)
		{
			std::wstring text;
			if (pcremote::GetDesktopClipboardText(text, status))
				payload = WideToUtf8(text);
			else
				payload = WideToUtf8(L"无法读取远程剪贴板。错误码：" +
					std::to_wstring(status));
		}
		else if (command == pcremote_diag::Command::DesktopClipboardSet)
		{
			const std::wstring text = Utf8ToWide(requestPayload,
				request.payloadLength);
			if (text.empty() && request.payloadLength != 0)
			{
				status = ERROR_INVALID_DATA;
				payload = WideToUtf8(L"剪贴板文本不是有效的 UTF-8。");
			}
			else if (pcremote::SetDesktopClipboardText(text, status))
				payload = WideToUtf8(L"远程剪贴板已同步。");
			else
				payload = WideToUtf8(L"无法写入远程剪贴板。错误码：" +
					std::to_wstring(status));
		}
		else if (command == pcremote_diag::Command::DesktopSessionOptions)
		{
			if (request.payloadLength != sizeof(
				pcremote_diag::DesktopSessionOptionsHeader))
			{
				status = ERROR_INVALID_DATA;
				payload = WideToUtf8(L"桌面会话选项格式无效。");
			}
			else
			{
				pcremote_diag::DesktopSessionOptionsHeader options = {};
				::CopyMemory(&options, requestPayload, sizeof(options));
				if (pcremote::ApplyDesktopSessionOptions(options.flags,
					options.inputWatchdogMilliseconds, status))
					payload = WideToUtf8(L"桌面会话选项已应用。");
				else
					payload = WideToUtf8(L"无法应用桌面会话选项。错误码：" +
						std::to_wstring(status));
			}
		}
		else if (command == pcremote_diag::Command::BackgroundSessionStart ||
			command == pcremote_diag::Command::BackgroundSessionStop ||
			command == pcremote_diag::Command::BackgroundSessionStatus)
		{
			if (request.payloadLength != sizeof(
				pcremote_diag::BackgroundSessionHeader))
			{
				status = ERROR_INVALID_DATA;
				payload = WideToUtf8(L"隔离桌面会话请求格式无效。");
			}
			else if (command ==
				pcremote_diag::Command::BackgroundSessionStart)
			{
				if (host->backgroundDesktop.Start(status))
					payload = BuildBackgroundStatus(host, status);
				else
					payload = WideToUtf8(status == ERROR_CANCELLED ?
						L"本机用户未授权隔离协助桌面。" :
						L"隔离协助桌面启动失败。错误码：" +
						std::to_wstring(status));
			}
			else if (command ==
				pcremote_diag::Command::BackgroundSessionStop)
			{
				host->backgroundDesktop.Stop();
				host->backgroundFrame = {};
				host->backgroundFrameId = 0;
				payload = BuildBackgroundStatus(host, status);
			}
			else
				payload = BuildBackgroundStatus(host, status);
		}
		else if (command == pcremote_diag::Command::BackgroundFrame)
		{
			if (request.payloadLength != sizeof(
				pcremote_diag::DesktopFrameRequestHeader))
			{
				status = ERROR_INVALID_DATA;
				payload = WideToUtf8(L"隔离桌面帧请求格式无效。");
			}
			else
			{
				pcremote_diag::DesktopFrameRequestHeader frameRequest = {};
				::CopyMemory(&frameRequest, requestPayload, sizeof(frameRequest));
				payload = BuildBackgroundFrameResponse(host, frameRequest, status);
			}
		}
		else if (command == pcremote_diag::Command::BackgroundInput)
		{
			if (request.payloadLength != sizeof(
				pcremote_diag::DesktopInputHeader))
			{
				status = ERROR_INVALID_DATA;
				payload = WideToUtf8(L"隔离桌面输入请求格式无效。");
			}
			else
			{
				pcremote_diag::DesktopInputHeader input = {};
				::CopyMemory(&input, requestPayload, sizeof(input));
				if (host->backgroundDesktop.ApplyInput(input.inputType, input.x,
					input.y, input.data, status))
					payload = WideToUtf8(L"隔离桌面输入已提交。");
				else
					payload = WideToUtf8(L"隔离桌面输入失败。错误码：" +
						std::to_wstring(status));
			}
		}
		else if (command == pcremote_diag::Command::BackgroundDisplayList)
		{
			payload = BuildDesktopDisplayList(status);
		}
		else if (command == pcremote_diag::Command::BackgroundClipboardGet)
		{
			std::wstring text;
			if (!host->backgroundDesktop.IsActive())
				status = ERROR_INVALID_STATE;
			if (status == ERROR_SUCCESS &&
				pcremote::GetDesktopClipboardText(text, status))
				payload = WideToUtf8(text);
			else
				payload = WideToUtf8(L"无法读取隔离桌面剪贴板。错误码：" +
					std::to_wstring(status));
		}
		else if (command == pcremote_diag::Command::BackgroundClipboardSet)
		{
			const std::wstring text = Utf8ToWide(requestPayload,
				request.payloadLength);
			if (!host->backgroundDesktop.IsActive())
			{
				status = ERROR_INVALID_STATE;
				payload = WideToUtf8(L"隔离协助桌面尚未启动。");
			}
			else if (text.empty() && request.payloadLength != 0)
			{
				status = ERROR_INVALID_DATA;
				payload = WideToUtf8(L"剪贴板文本不是有效的 UTF-8。");
			}
			else if (pcremote::SetDesktopClipboardText(text, status))
				payload = WideToUtf8(L"隔离桌面剪贴板已同步。");
			else
				payload = WideToUtf8(L"无法写入隔离桌面剪贴板。错误码：" +
					std::to_wstring(status));
		}
		else if (command == pcremote_diag::Command::BackgroundLaunch)
		{
			if (request.payloadLength != sizeof(
				pcremote_diag::BackgroundLaunchHeader))
			{
				status = ERROR_INVALID_DATA;
				payload = WideToUtf8(L"隔离桌面启动应用请求格式无效。");
			}
			else
			{
				pcremote_diag::BackgroundLaunchHeader launch = {};
				::CopyMemory(&launch, requestPayload, sizeof(launch));
				if (host->backgroundDesktop.Launch(launch.application, status))
					payload = WideToUtf8(L"应用已在隔离桌面启动。");
				else
					payload = WideToUtf8(L"无法启动应用。错误码：" +
						std::to_wstring(status));
			}
		}
		else if (command == pcremote_diag::Command::AudioCapture)
		{
			if (request.payloadLength != sizeof(
				pcremote_diag::AudioCaptureRequestHeader))
			{
				status = ERROR_INVALID_DATA;
				payload = WideToUtf8(L"音频采集请求格式无效。");
			}
			else
			{
				pcremote_diag::AudioCaptureRequestHeader audioRequest = {};
				::CopyMemory(&audioRequest, requestPayload,
					sizeof(audioRequest));
				payload = BuildAudioCaptureResponse(audioRequest, status);
			}
		}
		else if (command == pcremote_diag::Command::VideoFrame)
		{
			if (request.payloadLength != sizeof(
				pcremote_diag::VideoFrameRequestHeader))
			{
				status = ERROR_INVALID_DATA;
				payload = WideToUtf8(L"视频帧请求格式无效。");
			}
			else
			{
				pcremote_diag::VideoFrameRequestHeader videoRequest = {};
				::CopyMemory(&videoRequest, requestPayload,
					sizeof(videoRequest));
				payload = BuildVideoFrameResponse(host, videoRequest, status);
			}
		}
		else
			payload = WideToUtf8(L"不支持的诊断命令。");

		const pcremote_diag::PacketHeader response =
			pcremote_diag::MakeHeader(pcremote_diag::PacketType::Response,
				request.requestId, command,
				static_cast<std::uint32_t>(payload.size()), status);
		std::vector<unsigned char> packet(sizeof(response) + payload.size());
		::CopyMemory(packet.data(), &response, sizeof(response));
		if (!payload.empty())
			::CopyMemory(packet.data() + sizeof(response), payload.data(), payload.size());
		MainDll_Send(host->client, packet.data(),
			static_cast<int>(packet.size()));
	}

	void ProcessDiagnosticData(HostContext* host,
		const unsigned char* data, int length)
	{
		if (host == NULL || data == NULL || length <= 0)
			return;
		host->receiveBuffer.insert(host->receiveBuffer.end(), data, data + length);
		while (host->receiveBuffer.size() >= sizeof(pcremote_diag::PacketHeader))
		{
			pcremote_diag::PacketHeader header = {};
			::CopyMemory(&header, host->receiveBuffer.data(), sizeof(header));
			if (!pcremote_diag::IsValid(header) ||
				header.type != static_cast<std::uint16_t>(
					pcremote_diag::PacketType::Request))
			{
				host->receiveBuffer.clear();
				return;
			}
			const size_t packetLength = sizeof(header) + header.payloadLength;
			if (host->receiveBuffer.size() < packetLength)
				return;
			const unsigned char* payload = host->receiveBuffer.data() +
				sizeof(header);
			SendDiagnosticResponse(host, header, payload);
			host->receiveBuffer.erase(host->receiveBuffer.begin(),
				host->receiveBuffer.begin() + packetLength);
		}
	}

	void __stdcall OnTransportEvent(int eventCode,
		const unsigned char* data, int length, int errorCode, void* context)
	{
		HostContext* host = static_cast<HostContext*>(context);
		switch (eventCode)
		{
		case MAINDLL_EVENT_CONNECTED:
			::wprintf(L"connected\n");
			::SetEvent(host->connectedEvent);
			break;
		case MAINDLL_EVENT_RECEIVED:
			::wprintf(L"received %d bytes\n", length);
			ProcessDiagnosticData(host, data, length);
			break;
		case MAINDLL_EVENT_DISCONNECTED:
			host->keyboardAudit.Stop();
			::wprintf(L"disconnected (error=%d)\n", errorCode);
			::SetEvent(host->closedEvent);
			break;
		}
	}
}

int RunServer(int argc, wchar_t* argv[], HANDLE stopEvent,
	HMODULE configModule)
{
	std::wstring embeddedHost;
	USHORT embeddedPort = 0;
	const bool hasEmbeddedConfig =
		ReadEmbeddedServerConfig(configModule, embeddedHost, embeddedPort);
	const wchar_t* host = argc > 1 ? argv[1] :
		hasEmbeddedConfig ? embeddedHost.c_str() : L"127.0.0.1";
	const int parsedPort = argc > 2 ? _wtoi(argv[2]) :
		hasEmbeddedConfig ? embeddedPort : ReadConfiguredPort(configModule);
	const DWORD holdMilliseconds = argc > 3
		? static_cast<DWORD>(_wcstoui64(argv[3], NULL, 10))
		: INFINITE;
	if (parsedPort <= 0 || parsedPort > 65535)
	{
		::fwprintf(stderr, L"invalid port\n");
		return 2;
	}

	::wprintf(L"MainDll transport uses direct static calls (native Winsock)\n");
	::wprintf(L"target: %s:%d%s\n", host, parsedPort,
		argc > 2 ? L"" : hasEmbeddedConfig
			? L" (embedded)" : L" (from PCRemote.ini/default)");
	if (argc <= 2 && !hasEmbeddedConfig)
	{
		::fwprintf(stderr,
			L"warning: no embedded endpoint; this is a template/legacy "
			L"executable. Run GeneratedServer\\server.exe or pass "
			L"host and port explicitly.\n");
	}

	HostContext context = {};
	context.connectedEvent = ::CreateEvent(NULL, TRUE, FALSE, NULL);
	context.closedEvent = ::CreateEvent(NULL, TRUE, FALSE, NULL);
	if (context.connectedEvent == NULL || context.closedEvent == NULL)
	{
		if (context.connectedEvent != NULL)
			::CloseHandle(context.connectedEvent);
		if (context.closedEvent != NULL)
			::CloseHandle(context.closedEvent);
		return 3;
	}

	MainDllHandle client = MainDll_Create(OnTransportEvent, &context);
	if (client == NULL)
	{
		::fwprintf(stderr, L"unable to create transport client\n");
		::CloseHandle(context.connectedEvent);
		::CloseHandle(context.closedEvent);
		return 4;
	}
	context.client = client;

	int exitCode = 0;
	HANDLE connectionEvents[] = { context.connectedEvent, context.closedEvent,
		stopEvent };
	const DWORD connectionEventCount = stopEvent != NULL ? 3u : 2u;
	bool stopRequested = false;
	for (;;)
	{
		::ResetEvent(context.connectedEvent);
		::ResetEvent(context.closedEvent);
		::wprintf(L"connecting...\n");

		if (!MainDll_Connect(client, host, static_cast<USHORT>(parsedPort)))
		{
			wchar_t errorText[512] = {};
			MainDll_GetLastErrorText(client, errorText, _countof(errorText));
			::fwprintf(stderr, L"connect start failed: %s\n", errorText);
		}
		else
		{
			const DWORD waitResult = ::WaitForMultipleObjects(
				connectionEventCount, connectionEvents, FALSE,
				kConnectTimeoutMilliseconds);
			if (waitResult == WAIT_OBJECT_0)
				break;
			if (stopEvent != NULL && waitResult == WAIT_OBJECT_0 + 2)
			{
				stopRequested = true;
				break;
			}

			::fwprintf(stderr, waitResult == WAIT_OBJECT_0 + 1
				? L"connection closed before ready\n" : L"connect timeout\n");
		}

		if (holdMilliseconds == 0)
		{
			exitCode = 5;
			break;
		}
		if (stopRequested)
			break;

		::wprintf(L"retrying in %lu ms...\n", kReconnectDelayMilliseconds);
		if (stopEvent != NULL)
		{
			if (::WaitForSingleObject(stopEvent,
				kReconnectDelayMilliseconds) == WAIT_OBJECT_0)
			{
				stopRequested = true;
				break;
			}
		}
		else
			::Sleep(kReconnectDelayMilliseconds);
	}

	if (exitCode == 0 && !stopRequested && holdMilliseconds != 0)
	{
		if (holdMilliseconds == INFINITE)
			::wprintf(L"connection is active; press Ctrl+C to stop\n");
		else
			::wprintf(L"connection is active for %lu ms\n", holdMilliseconds);
		if (stopEvent != NULL)
		{
			HANDLE activeEvents[] = { context.closedEvent, stopEvent };
			::WaitForMultipleObjects(_countof(activeEvents), activeEvents,
				FALSE, holdMilliseconds);
		}
		else
			::WaitForSingleObject(context.closedEvent, holdMilliseconds);
	}

	context.keyboardAudit.Stop();
	context.backgroundDesktop.Stop();
	pcremote::ResetDesktopSessionOptions();
	MainDll_Disconnect(client);
	MainDll_Destroy(client);
	::CloseHandle(context.connectedEvent);
	::CloseHandle(context.closedEvent);
	return exitCode;
}

#if defined(_CONSOLE)
int wmain(int argc, wchar_t* argv[])
{
	return RunServer(argc, argv, NULL, NULL);
}
#elif !defined(PCREMOTE_SERVER_DLL)
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
	// The Windows-subsystem Release build has no console window, but the CRT
	// still provides the Unicode argv array so command-line diagnostics and
	// the generated executable's embedded configuration share one code path.
	return RunServer(__argc, __wargv, NULL, NULL);
}
#endif
