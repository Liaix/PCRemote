#pragma once

#include <Windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace pcremote
{
	struct WindowInfo
	{
		std::uint64_t windowHandle;
		DWORD processId;
		bool visible;
		bool minimized;
		std::wstring title;
		std::wstring processName;
	};

	enum class WindowAction
	{
		Show,
		Hide,
		Close
	};

	bool EnumerateWindows(std::vector<WindowInfo>& windows, DWORD& status);
	bool ControlWindow(std::uint64_t windowHandle, WindowAction action,
		DWORD& status);
}
