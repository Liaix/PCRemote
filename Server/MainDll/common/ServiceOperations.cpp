#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include "ServiceOperations.h"

namespace
{
	bool WaitForServiceState(SC_HANDLE service, DWORD desiredState,
		DWORD timeoutMilliseconds, DWORD& status)
	{
		const ULONGLONG deadline = ::GetTickCount64() + timeoutMilliseconds;
		for (;;)
		{
			SERVICE_STATUS_PROCESS serviceStatus = {};
			DWORD bytesNeeded = 0;
			if (!::QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO,
				reinterpret_cast<LPBYTE>(&serviceStatus),
				sizeof(serviceStatus), &bytesNeeded))
			{
				status = ::GetLastError();
				return false;
			}
			if (serviceStatus.dwCurrentState == desiredState)
			{
				status = ERROR_SUCCESS;
				return true;
			}
			if (::GetTickCount64() >= deadline)
			{
				status = ERROR_TIMEOUT;
				return false;
			}
			::Sleep(100);
		}
	}
}

namespace pcremote
{
	bool EnumerateServices(std::vector<ServiceInfo>& services, DWORD& status)
	{
		services.clear();
		SC_HANDLE manager = ::OpenSCManagerW(NULL, NULL,
			SC_MANAGER_ENUMERATE_SERVICE);
		if (manager == NULL)
		{
			status = ::GetLastError();
			return false;
		}

		DWORD bytesNeeded = 0;
		DWORD servicesReturned = 0;
		DWORD resumeHandle = 0;
		::EnumServicesStatusExW(manager, SC_ENUM_PROCESS_INFO,
			SERVICE_WIN32, SERVICE_STATE_ALL, NULL, 0, &bytesNeeded,
			&servicesReturned, &resumeHandle, NULL);
		const DWORD firstError = ::GetLastError();
		if (bytesNeeded == 0 && firstError != ERROR_SUCCESS)
		{
			status = firstError;
			::CloseServiceHandle(manager);
			return false;
		}

		std::vector<BYTE> buffer(bytesNeeded);
		resumeHandle = 0;
		if (!::EnumServicesStatusExW(manager, SC_ENUM_PROCESS_INFO,
			SERVICE_WIN32, SERVICE_STATE_ALL, buffer.data(),
			static_cast<DWORD>(buffer.size()), &bytesNeeded,
			&servicesReturned, &resumeHandle, NULL))
		{
			status = ::GetLastError();
			::CloseServiceHandle(manager);
			return false;
		}

		const ENUM_SERVICE_STATUS_PROCESSW* entries =
			reinterpret_cast<const ENUM_SERVICE_STATUS_PROCESSW*>(
				buffer.data());
		services.reserve(servicesReturned);
		for (DWORD index = 0; index < servicesReturned; ++index)
		{
			ServiceInfo service = {};
			service.currentState =
				entries[index].ServiceStatusProcess.dwCurrentState;
			service.processId =
				entries[index].ServiceStatusProcess.dwProcessId;
			service.serviceType =
				entries[index].ServiceStatusProcess.dwServiceType;
			if (entries[index].lpServiceName != NULL)
				service.name = entries[index].lpServiceName;
			if (entries[index].lpDisplayName != NULL)
				service.displayName = entries[index].lpDisplayName;
			services.push_back(service);
		}

		::CloseServiceHandle(manager);
		status = ERROR_SUCCESS;
		return true;
	}

	bool ControlServiceByName(const std::wstring& serviceName,
		ServiceAction action, DWORD& status)
	{
		if (serviceName.empty())
		{
			status = ERROR_INVALID_NAME;
			return false;
		}
		SC_HANDLE manager = ::OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
		if (manager == NULL)
		{
			status = ::GetLastError();
			return false;
		}
		const DWORD access = SERVICE_QUERY_STATUS |
			(action == ServiceAction::Start ? SERVICE_START : SERVICE_STOP);
		SC_HANDLE service = ::OpenServiceW(manager, serviceName.c_str(),
			access);
		if (service == NULL)
		{
			status = ::GetLastError();
			::CloseServiceHandle(manager);
			return false;
		}

		bool submitted = false;
		DWORD desiredState = SERVICE_STOPPED;
		if (action == ServiceAction::Start)
		{
			submitted = ::StartServiceW(service, 0, NULL) != FALSE;
			if (!submitted && ::GetLastError() == ERROR_SERVICE_ALREADY_RUNNING)
				submitted = true;
			desiredState = SERVICE_RUNNING;
		}
		else
		{
			SERVICE_STATUS serviceStatus = {};
			submitted = ::ControlService(service, SERVICE_CONTROL_STOP,
				&serviceStatus) != FALSE;
			if (!submitted && ::GetLastError() == ERROR_SERVICE_NOT_ACTIVE)
				submitted = true;
			desiredState = SERVICE_STOPPED;
		}
		if (!submitted)
		{
			status = ::GetLastError();
			::CloseServiceHandle(service);
			::CloseServiceHandle(manager);
			return false;
		}

		const bool reachedState = WaitForServiceState(service, desiredState,
			5000, status);
		::CloseServiceHandle(service);
		::CloseServiceHandle(manager);
		return reachedState;
	}
}
