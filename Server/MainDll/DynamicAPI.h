#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

// Keeps user32 loaded while its resolved function pointers are in use.
class DynamicAPI
{
public:
	typedef BOOL (WINAPI* CloseWindowProc)(HWND);

	DynamicAPI() noexcept
		: pCloseWindowT(NULL), m_User32(NULL)
	{
	}

	~DynamicAPI()
	{
		Reset();
	}

	DynamicAPI(const DynamicAPI&) = delete;
	DynamicAPI& operator=(const DynamicAPI&) = delete;

	bool init_user32()
	{
		if (m_User32 != NULL)
			return pCloseWindowT != NULL;

		m_User32 = ::LoadLibraryW(L"user32.dll");
		if (m_User32 == NULL)
			return false;

		pCloseWindowT = reinterpret_cast<CloseWindowProc>(
			::GetProcAddress(m_User32, "CloseWindow"));
		if (pCloseWindowT != NULL)
			return true;

		Reset();
		::SetLastError(ERROR_PROC_NOT_FOUND);
		return false;
	}

	CloseWindowProc pCloseWindowT;

private:
	void Reset() noexcept
	{
		pCloseWindowT = NULL;
		if (m_User32 != NULL)
		{
			::FreeLibrary(m_User32);
			m_User32 = NULL;
		}
	}

	HMODULE m_User32;
};
