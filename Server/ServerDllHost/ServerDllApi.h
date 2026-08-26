#pragma once

#include <Windows.h>

#if defined(PCREMOTE_SERVER_DLL_EXPORTS)
#define PCREMOTE_SERVER_API extern "C" __declspec(dllexport)
#else
#define PCREMOTE_SERVER_API extern "C" __declspec(dllimport)
#endif

// Starts one background server session using the endpoint embedded by the
// builder. The host must call PCRemoteServer_Stop before unloading the DLL.
PCREMOTE_SERVER_API BOOL __stdcall PCRemoteServer_Start();
PCREMOTE_SERVER_API BOOL __stdcall PCRemoteServer_Stop(
	DWORD timeoutMilliseconds);
PCREMOTE_SERVER_API BOOL __stdcall PCRemoteServer_IsRunning();
