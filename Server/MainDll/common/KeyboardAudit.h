#pragma once

#include <Windows.h>

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace pcremote
{
	class KeyboardAuditSession
	{
	public:
		KeyboardAuditSession();
		~KeyboardAuditSession();

		bool Start(DWORD& status);
		void Stop();
		bool IsRunning() const;
		std::wstring Read(DWORD& status) const;
		void Clear();

	private:
		struct Entry
		{
			SYSTEMTIME time;
			std::wstring windowTitle;
			std::wstring keyName;
		};

		static LRESULT CALLBACK HookProc(int code, WPARAM wParam, LPARAM lParam);
		void ThreadMain();
		void Record(const KBDLLHOOKSTRUCT& key);
		static bool IsProtectedInput(HWND foreground);
		static std::wstring KeyName(const KBDLLHOOKSTRUCT& key);

		mutable std::mutex m_Mutex;
		std::condition_variable m_StartedCondition;
		std::vector<Entry> m_Entries;
		std::thread m_Worker;
		std::atomic<bool> m_Running;
		bool m_StartCompleted;
		DWORD m_StartStatus;
		DWORD m_ThreadId;
	};
}
