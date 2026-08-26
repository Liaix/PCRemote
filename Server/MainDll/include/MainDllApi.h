#pragma once

#include <Windows.h>

#if defined(MAINDLL_STATIC)
#define MAINDLL_API extern "C"
#elif defined(MAINDLL_EXPORTS)
#define MAINDLL_API extern "C" __declspec(dllexport)
#else
#define MAINDLL_API extern "C" __declspec(dllimport)
#endif

enum MainDllEvent
{
	MAINDLL_EVENT_CONNECTED = 1,
	MAINDLL_EVENT_RECEIVED = 2,
	MAINDLL_EVENT_DISCONNECTED = 3
};

typedef void (__stdcall* MainDllEventCallback)(
	int eventCode,
	const unsigned char* data,
	int length,
	int errorCode,
	void* context);

typedef void* MainDllHandle;

MAINDLL_API MainDllHandle __stdcall MainDll_Create(
	MainDllEventCallback callback,
	void* context);
MAINDLL_API void __stdcall MainDll_Destroy(MainDllHandle handle);
MAINDLL_API BOOL __stdcall MainDll_Connect(
	MainDllHandle handle,
	LPCWSTR host,
	USHORT port);
MAINDLL_API void __stdcall MainDll_Disconnect(MainDllHandle handle);
MAINDLL_API BOOL __stdcall MainDll_Send(
	MainDllHandle handle,
	const unsigned char* data,
	int length);
MAINDLL_API BOOL __stdcall MainDll_IsConnected(MainDllHandle handle);
MAINDLL_API int __stdcall MainDll_GetLastErrorText(
	MainDllHandle handle,
	LPWSTR buffer,
	int bufferChars);
