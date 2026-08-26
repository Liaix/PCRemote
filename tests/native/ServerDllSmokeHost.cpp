#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <cstdlib>

typedef BOOL (__stdcall* StartProc)();
typedef BOOL (__stdcall* StopProc)(DWORD);
typedef BOOL (__stdcall* IsRunningProc)();

int wmain(int argc, wchar_t* argv[])
{
	if (argc < 2)
		return 2;
	const DWORD holdMilliseconds = argc > 2 ?
		static_cast<DWORD>(_wcstoui64(argv[2], NULL, 10)) : 1000;
	HMODULE module = ::LoadLibraryW(argv[1]);
	if (module == NULL)
		return 3;
	StartProc start = reinterpret_cast<StartProc>(
		::GetProcAddress(module, "PCRemoteServer_Start"));
	StopProc stop = reinterpret_cast<StopProc>(
		::GetProcAddress(module, "PCRemoteServer_Stop"));
	IsRunningProc isRunning = reinterpret_cast<IsRunningProc>(
		::GetProcAddress(module, "PCRemoteServer_IsRunning"));
	if (start == NULL || stop == NULL || isRunning == NULL)
	{
		::FreeLibrary(module);
		return 4;
	}
	if (!start())
	{
		::FreeLibrary(module);
		return 5;
	}
	::Sleep(holdMilliseconds);
	const bool wasRunning = isRunning() != FALSE;
	const bool stopped = stop(10000) != FALSE;
	::FreeLibrary(module);
	return wasRunning && stopped ? 0 : 6;
}
