#pragma once

#include <Windows.h>

#include <string>
#include <vector>

namespace pcremote
{
	struct ProcessInfo
	{
		DWORD processId;
		std::wstring name;
		std::wstring path;
	};

	bool EnumerateProcesses(std::vector<ProcessInfo>& processes, DWORD& status);
	bool TerminateProcessById(DWORD processId, DWORD& status);
}
