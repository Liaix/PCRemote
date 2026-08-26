#pragma once

#include <Windows.h>

#include <string>
#include <vector>

namespace pcremote
{
	struct ServiceInfo
	{
		DWORD currentState;
		DWORD processId;
		DWORD serviceType;
		std::wstring name;
		std::wstring displayName;
	};

	enum class ServiceAction
	{
		Start,
		Stop
	};

	bool EnumerateServices(std::vector<ServiceInfo>& services, DWORD& status);
	bool ControlServiceByName(const std::wstring& serviceName,
		ServiceAction action, DWORD& status);
}
