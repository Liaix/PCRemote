#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include "WindowOperations.h"
#include "ProcessOperations.h"

#include <unordered_map>

namespace
{
	struct EnumContext
	{
		std::vector<pcremote::WindowInfo>* windows;
		const std::unordered_map<DWORD, std::wstring>* processNames;
	};

	BOOL CALLBACK EnumWindowProc(HWND window, LPARAM parameter)
	{
		EnumContext* context = reinterpret_cast<EnumContext*>(parameter);
		if (context == NULL || context->windows == NULL ||
			!::IsWindow(window))
			return TRUE;

		const int titleLength = ::GetWindowTextLengthW(window);
		if (titleLength <= 0)
			return TRUE;
		std::wstring title(static_cast<size_t>(titleLength + 1), L'\0');
		const int copied = ::GetWindowTextW(window, &title[0],
			titleLength + 1);
		if (copied <= 0)
			return TRUE;
		title.resize(static_cast<size_t>(copied));

		DWORD processId = 0;
		::GetWindowThreadProcessId(window, &processId);
		pcremote::WindowInfo info = {};
		info.windowHandle = static_cast<std::uint64_t>(
			reinterpret_cast<std::uintptr_t>(window));
		info.processId = processId;
		info.visible = ::IsWindowVisible(window) != FALSE;
		info.minimized = ::IsIconic(window) != FALSE;
		info.title = title;
		if (context->processNames != NULL)
		{
			const auto found = context->processNames->find(processId);
			if (found != context->processNames->end())
				info.processName = found->second;
		}
		context->windows->push_back(info);
		return TRUE;
	}
}

namespace pcremote
{
	bool EnumerateWindows(std::vector<WindowInfo>& windows, DWORD& status)
	{
		windows.clear();
		std::vector<ProcessInfo> processes;
		DWORD processStatus = ERROR_SUCCESS;
		EnumerateProcesses(processes, processStatus);
		std::unordered_map<DWORD, std::wstring> processNames;
		for (const ProcessInfo& process : processes)
			processNames[process.processId] = process.name;

		EnumContext context = { &windows, &processNames };
		if (!::EnumWindows(EnumWindowProc,
			reinterpret_cast<LPARAM>(&context)))
		{
			status = ::GetLastError();
			return false;
		}
		status = ERROR_SUCCESS;
		return true;
	}

	bool ControlWindow(std::uint64_t windowHandle, WindowAction action,
		DWORD& status)
	{
		HWND window = reinterpret_cast<HWND>(
			static_cast<std::uintptr_t>(windowHandle));
		if (!::IsWindow(window))
		{
			status = ERROR_INVALID_WINDOW_HANDLE;
			return false;
		}

		BOOL result = FALSE;
		switch (action)
		{
		case WindowAction::Show:
			result = ::ShowWindowAsync(window, SW_RESTORE);
			if (result == FALSE && ::IsWindowVisible(window))
				result = TRUE;
			break;
		case WindowAction::Hide:
			result = ::ShowWindowAsync(window, SW_HIDE);
			if (result == FALSE && !::IsWindowVisible(window))
				result = TRUE;
			break;
		case WindowAction::Close:
			result = ::PostMessageW(window, WM_CLOSE, 0, 0);
			break;
		}
		status = result ? ERROR_SUCCESS : ::GetLastError();
		if (!result && status == ERROR_SUCCESS)
			status = ERROR_GEN_FAILURE;
		return result != FALSE;
	}
}
