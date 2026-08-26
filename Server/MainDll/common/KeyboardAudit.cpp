#include "KeyboardAudit.h"

#include <algorithm>
#include <cwchar>
#include <sstream>

namespace
{
	std::atomic<pcremote::KeyboardAuditSession*> g_ActiveSession(NULL);
	const size_t kMaximumEntries = 5000;
}

namespace pcremote
{
	KeyboardAuditSession::KeyboardAuditSession()
		: m_Running(false), m_StartCompleted(false),
		  m_StartStatus(ERROR_SUCCESS), m_ThreadId(0)
	{
	}

	KeyboardAuditSession::~KeyboardAuditSession()
	{
		Stop();
	}

	bool KeyboardAuditSession::Start(DWORD& status)
	{
		if (m_Running.load())
		{
			status = ERROR_SUCCESS;
			return true;
		}
		Stop();
		{
			std::lock_guard<std::mutex> lock(m_Mutex);
			m_StartCompleted = false;
			m_StartStatus = ERROR_GEN_FAILURE;
			m_ThreadId = 0;
		}
		try
		{
			m_Worker = std::thread(&KeyboardAuditSession::ThreadMain, this);
		}
		catch (...)
		{
			status = ERROR_NOT_ENOUGH_MEMORY;
			return false;
		}

		std::unique_lock<std::mutex> lock(m_Mutex);
		m_StartedCondition.wait(lock, [this]() { return m_StartCompleted; });
		status = m_StartStatus;
		lock.unlock();
		if (status != ERROR_SUCCESS && m_Worker.joinable())
			m_Worker.join();
		return status == ERROR_SUCCESS;
	}

	void KeyboardAuditSession::Stop()
	{
		DWORD threadId = 0;
		{
			std::lock_guard<std::mutex> lock(m_Mutex);
			threadId = m_ThreadId;
		}
		if (threadId != 0)
			::PostThreadMessage(threadId, WM_QUIT, 0, 0);
		if (m_Worker.joinable() &&
			m_Worker.get_id() != std::this_thread::get_id())
			m_Worker.join();
		m_Running.store(false);
	}

	bool KeyboardAuditSession::IsRunning() const
	{
		return m_Running.load();
	}

	std::wstring KeyboardAuditSession::Read(DWORD& status) const
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		std::wostringstream output;
		for (const Entry& entry : m_Entries)
		{
			output << L'[' << (entry.time.wHour < 10 ? L"0" : L"")
				<< entry.time.wHour << L':'
				<< (entry.time.wMinute < 10 ? L"0" : L"")
				<< entry.time.wMinute << L':'
				<< (entry.time.wSecond < 10 ? L"0" : L"")
				<< entry.time.wSecond << L"] ["
				<< (entry.windowTitle.empty() ? L"未知窗口" : entry.windowTitle)
				<< L"] " << entry.keyName << L"\r\n";
		}
		if (m_Entries.empty())
			output << L"尚无键盘活动记录。\r\n";
		status = ERROR_SUCCESS;
		return output.str();
	}

	void KeyboardAuditSession::Clear()
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		m_Entries.clear();
	}

	void KeyboardAuditSession::ThreadMain()
	{
		MSG message = {};
		::PeekMessage(&message, NULL, WM_USER, WM_USER, PM_NOREMOVE);
		g_ActiveSession.store(this);
		HHOOK hook = ::SetWindowsHookExW(WH_KEYBOARD_LL,
			&KeyboardAuditSession::HookProc, ::GetModuleHandleW(NULL), 0);
		{
			std::lock_guard<std::mutex> lock(m_Mutex);
			m_ThreadId = ::GetCurrentThreadId();
			m_StartStatus = hook != NULL ? ERROR_SUCCESS : ::GetLastError();
			m_StartCompleted = true;
			m_Running.store(hook != NULL);
		}
		m_StartedCondition.notify_all();
		if (hook != NULL)
		{
			while (::GetMessage(&message, NULL, 0, 0) > 0)
			{
				::TranslateMessage(&message);
				::DispatchMessage(&message);
			}
			::UnhookWindowsHookEx(hook);
		}
		KeyboardAuditSession* expected = this;
		g_ActiveSession.compare_exchange_strong(expected, NULL);
		{
			std::lock_guard<std::mutex> lock(m_Mutex);
			m_ThreadId = 0;
		}
		m_Running.store(false);
	}

	LRESULT CALLBACK KeyboardAuditSession::HookProc(int code,
		WPARAM wParam, LPARAM lParam)
	{
		if (code == HC_ACTION &&
			(wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN))
		{
			KeyboardAuditSession* session = g_ActiveSession.load();
			if (session != NULL)
				session->Record(*reinterpret_cast<KBDLLHOOKSTRUCT*>(lParam));
		}
		return ::CallNextHookEx(NULL, code, wParam, lParam);
	}

	void KeyboardAuditSession::Record(const KBDLLHOOKSTRUCT& key)
	{
		Entry entry = {};
		::GetLocalTime(&entry.time);
		const HWND foreground = ::GetForegroundWindow();
		wchar_t title[512] = {};
		if (foreground != NULL)
			::GetWindowTextW(foreground, title, _countof(title));
		entry.windowTitle = title;
		entry.keyName = IsProtectedInput(foreground)
			? L"[受保护输入已隐藏]" : KeyName(key);

		std::lock_guard<std::mutex> lock(m_Mutex);
		if (!m_Entries.empty() && entry.keyName == L"[受保护输入已隐藏]" &&
			m_Entries.back().keyName == entry.keyName &&
			m_Entries.back().windowTitle == entry.windowTitle)
			return;
		if (m_Entries.size() >= kMaximumEntries)
			m_Entries.erase(m_Entries.begin(),
				m_Entries.begin() + kMaximumEntries / 10);
		m_Entries.push_back(std::move(entry));
	}

	bool KeyboardAuditSession::IsProtectedInput(HWND foreground)
	{
		if (foreground == NULL)
			return false;
		const DWORD threadId = ::GetWindowThreadProcessId(foreground, NULL);
		GUITHREADINFO info = {};
		info.cbSize = sizeof(info);
		if (!::GetGUIThreadInfo(threadId, &info) || info.hwndFocus == NULL)
			return false;
		wchar_t className[64] = {};
		::GetClassNameW(info.hwndFocus, className, _countof(className));
		return _wcsicmp(className, L"Edit") == 0 &&
			(::GetWindowLongPtr(info.hwndFocus, GWL_STYLE) & ES_PASSWORD) != 0;
	}

	std::wstring KeyboardAuditSession::KeyName(const KBDLLHOOKSTRUCT& key)
	{
		LONG keyData = static_cast<LONG>(key.scanCode << 16);
		if ((key.flags & LLKHF_EXTENDED) != 0)
			keyData |= 1 << 24;
		wchar_t name[128] = {};
		if (::GetKeyNameTextW(keyData, name, _countof(name)) > 0)
			return name;
		wchar_t fallback[32] = {};
		swprintf_s(fallback, L"VK_%02X", key.vkCode);
		return fallback;
	}
}
