#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <TlHelp32.h>

#include "ProcessOperations.h"

namespace pcremote
{
	bool EnumerateProcesses(std::vector<ProcessInfo>& processes, DWORD& status)
	{
		processes.clear();
		HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
		if (snapshot == INVALID_HANDLE_VALUE)
		{
			status = ::GetLastError();
			return false;
		}

		PROCESSENTRY32W entry = {};
		entry.dwSize = sizeof(entry);
		if (!::Process32FirstW(snapshot, &entry))
		{
			status = ::GetLastError();
			::CloseHandle(snapshot);
			return false;
		}

		do
		{
			ProcessInfo process = {};
			process.processId = entry.th32ProcessID;
			process.name = entry.szExeFile;

			HANDLE handle = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,
				FALSE, process.processId);
			if (handle != NULL)
			{
				std::vector<wchar_t> path(32768);
				DWORD pathLength = static_cast<DWORD>(path.size());
				if (::QueryFullProcessImageNameW(handle, 0, path.data(),
					&pathLength))
					process.path.assign(path.data(), pathLength);
				::CloseHandle(handle);
			}
			processes.push_back(process);
		} while (::Process32NextW(snapshot, &entry));

		::CloseHandle(snapshot);
		status = ERROR_SUCCESS;
		return true;
	}

	bool TerminateProcessById(DWORD processId, DWORD& status)
	{
		if (processId == 0 || processId == 4 ||
			processId == ::GetCurrentProcessId())
		{
			status = ERROR_ACCESS_DENIED;
			return false;
		}

		HANDLE process = ::OpenProcess(PROCESS_TERMINATE, FALSE, processId);
		if (process == NULL)
		{
			status = ::GetLastError();
			return false;
		}
		const BOOL terminated = ::TerminateProcess(process, 1);
		status = terminated ? ERROR_SUCCESS : ::GetLastError();
		::CloseHandle(process);
		return terminated != FALSE;
	}
}
