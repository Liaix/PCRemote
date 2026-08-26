#pragma once

#include <Windows.h>

struct PCRemoteSettings
{
	UINT listenPort;
	UINT maxConnections;

	PCRemoteSettings()
		: listenPort(9988),
		  maxConnections(9999)
	{
	}
};

class CIniSettings
{
public:
	static PCRemoteSettings Load();
	static bool Save(const PCRemoteSettings& settings);
	static CString GetIniPath();
};
