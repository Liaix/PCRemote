#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include "ServerDllApi.h"
#include "../MainDllHost/ServerHostEngine.h"

#include <memory>

namespace
{
	SRWLOCK g_StateLock = SRWLOCK_INIT;
	HANDLE g_WorkerThread = NULL;
	HANDLE g_StopEvent = NULL;
	HMODULE g_Module = NULL;

	struct WorkerContext
	{
		HANDLE stopEvent;
		HMODULE module;
	};

	void CleanupFinishedWorkerLocked()
	{
		if (g_WorkerThread == NULL ||
			::WaitForSingleObject(g_WorkerThread, 0) != WAIT_OBJECT_0)
			return;
		::CloseHandle(g_WorkerThread);
		::CloseHandle(g_StopEvent);
		g_WorkerThread = NULL;
		g_StopEvent = NULL;
	}

	DWORD WINAPI ServerWorker(void* value)
	{
		std::unique_ptr<WorkerContext> context(
			static_cast<WorkerContext*>(value));
		wchar_t moduleName[] = L"server.dll";
		wchar_t* arguments[] = { moduleName };
		return static_cast<DWORD>(RunServer(_countof(arguments), arguments,
			context->stopEvent, context->module));
	}
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
	if (reason == DLL_PROCESS_ATTACH)
	{
		g_Module = module;
		::DisableThreadLibraryCalls(module);
	}
	return TRUE;
}

BOOL __stdcall PCRemoteServer_Start()
{
	::AcquireSRWLockExclusive(&g_StateLock);
	CleanupFinishedWorkerLocked();
	if (g_WorkerThread != NULL)
	{
		::SetLastError(ERROR_ALREADY_EXISTS);
		::ReleaseSRWLockExclusive(&g_StateLock);
		return FALSE;
	}

	HANDLE stopEvent = ::CreateEventW(NULL, TRUE, FALSE, NULL);
	if (stopEvent == NULL)
	{
		::ReleaseSRWLockExclusive(&g_StateLock);
		return FALSE;
	}
	std::unique_ptr<WorkerContext> context(new (std::nothrow) WorkerContext());
	if (!context)
	{
		::CloseHandle(stopEvent);
		::SetLastError(ERROR_NOT_ENOUGH_MEMORY);
		::ReleaseSRWLockExclusive(&g_StateLock);
		return FALSE;
	}
	context->stopEvent = stopEvent;
	context->module = g_Module;
	HANDLE worker = ::CreateThread(NULL, 0, ServerWorker, context.get(), 0,
		NULL);
	if (worker == NULL)
	{
		::CloseHandle(stopEvent);
		::ReleaseSRWLockExclusive(&g_StateLock);
		return FALSE;
	}
	context.release();
	g_StopEvent = stopEvent;
	g_WorkerThread = worker;
	::ReleaseSRWLockExclusive(&g_StateLock);
	return TRUE;
}

BOOL __stdcall PCRemoteServer_Stop(DWORD timeoutMilliseconds)
{
	::AcquireSRWLockExclusive(&g_StateLock);
	CleanupFinishedWorkerLocked();
	if (g_WorkerThread == NULL)
	{
		::ReleaseSRWLockExclusive(&g_StateLock);
		return TRUE;
	}
	HANDLE worker = g_WorkerThread;
	::SetEvent(g_StopEvent);
	::ReleaseSRWLockExclusive(&g_StateLock);

	const DWORD wait = ::WaitForSingleObject(worker, timeoutMilliseconds);
	if (wait != WAIT_OBJECT_0)
	{
		::SetLastError(wait == WAIT_TIMEOUT ? WAIT_TIMEOUT : ::GetLastError());
		return FALSE;
	}

	::AcquireSRWLockExclusive(&g_StateLock);
	CleanupFinishedWorkerLocked();
	::ReleaseSRWLockExclusive(&g_StateLock);
	return TRUE;
}

BOOL __stdcall PCRemoteServer_IsRunning()
{
	::AcquireSRWLockExclusive(&g_StateLock);
	CleanupFinishedWorkerLocked();
	const BOOL running = g_WorkerThread != NULL;
	::ReleaseSRWLockExclusive(&g_StateLock);
	return running;
}
