#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>

#include "include/MainDllApi.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <new>
#include <string>
#include <thread>

namespace
{
	std::wstring FormatSocketError(int error)
	{
		wchar_t* message = NULL;
		const DWORD length = ::FormatMessageW(
			FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
			FORMAT_MESSAGE_IGNORE_INSERTS, NULL, static_cast<DWORD>(error),
			0, reinterpret_cast<LPWSTR>(&message), 0, NULL);
		std::wstring text = length != 0 && message != NULL
			? std::wstring(message, length)
			: L"Winsock error " + std::to_wstring(error);
		if (message != NULL)
			::LocalFree(message);
		while (!text.empty() &&
			(text.back() == L'\r' || text.back() == L'\n'))
			text.pop_back();
		return text;
	}

	class CTransportClient
	{
	public:
		CTransportClient(MainDllEventCallback callback, void* context)
			: m_Callback(callback), m_Context(context),
			  m_Socket(INVALID_SOCKET), m_StopRequested(false),
			  m_Connected(false), m_WinsockReady(false)
		{
			WSADATA data = {};
			const int error = ::WSAStartup(MAKEWORD(2, 2), &data);
			m_WinsockReady = error == 0;
			if (!m_WinsockReady)
				SetLastError(error);
		}

		~CTransportClient()
		{
			DisableCallback();
			Disconnect();
			if (m_WinsockReady)
				::WSACleanup();
		}

		BOOL Connect(LPCWSTR host, USHORT port)
		{
			if (!m_WinsockReady || host == NULL || host[0] == L'\0' ||
				port == 0)
				return FALSE;

			Disconnect();
			m_StopRequested.store(false);
			m_Connected.store(false);
			try
			{
				m_Worker = std::thread(&CTransportClient::Run, this,
					std::wstring(host), port);
			}
			catch (...)
			{
				SetLastError(ERROR_NOT_ENOUGH_MEMORY);
				return FALSE;
			}
			return TRUE;
		}

		void Disconnect()
		{
			m_StopRequested.store(true);
			SOCKET socket = INVALID_SOCKET;
			{
				std::lock_guard<std::mutex> lock(m_SocketMutex);
				socket = m_Socket;
				m_Socket = INVALID_SOCKET;
			}
			if (socket != INVALID_SOCKET)
			{
				::shutdown(socket, SD_BOTH);
				::closesocket(socket);
			}
			if (m_Worker.joinable() &&
				m_Worker.get_id() != std::this_thread::get_id())
				m_Worker.join();
			m_Connected.store(false);
		}

		BOOL Send(const unsigned char* data, int length)
		{
			if (data == NULL || length <= 0 || !m_Connected.load())
				return FALSE;

			std::lock_guard<std::mutex> sendLock(m_SendMutex);
			SOCKET socket = INVALID_SOCKET;
			{
				std::lock_guard<std::mutex> lock(m_SocketMutex);
				socket = m_Socket;
			}
			if (socket == INVALID_SOCKET)
				return FALSE;

			int sent = 0;
			while (sent < length)
			{
				const int result = ::send(socket,
					reinterpret_cast<const char*>(data) + sent,
					length - sent, 0);
				if (result == SOCKET_ERROR || result == 0)
				{
					SetLastError(::WSAGetLastError());
					return FALSE;
				}
				sent += result;
			}
			return TRUE;
		}

		BOOL IsConnected() const
		{
			return m_Connected.load() ? TRUE : FALSE;
		}

		std::wstring GetLastErrorText() const
		{
			std::lock_guard<std::mutex> lock(m_ErrorMutex);
			return m_LastErrorText;
		}

		void DisableCallback()
		{
			std::lock_guard<std::mutex> lock(m_CallbackMutex);
			m_Callback = NULL;
			m_Context = NULL;
		}

	private:
		void Run(std::wstring host, USHORT port)
		{
			ADDRINFOW hints = {};
			hints.ai_family = AF_UNSPEC;
			hints.ai_socktype = SOCK_STREAM;
			hints.ai_protocol = IPPROTO_TCP;
			ADDRINFOW* addresses = NULL;
			const std::wstring portText = std::to_wstring(port);
			int error = ::GetAddrInfoW(host.c_str(), portText.c_str(),
				&hints, &addresses);
			if (error != 0)
			{
				SetLastError(error);
				Notify(MAINDLL_EVENT_DISCONNECTED, NULL, 0, error);
				return;
			}

			SOCKET connectedSocket = INVALID_SOCKET;
			for (ADDRINFOW* address = addresses;
				address != NULL && !m_StopRequested.load();
				address = address->ai_next)
			{
				SOCKET candidate = ::socket(address->ai_family,
					address->ai_socktype, address->ai_protocol);
				if (candidate == INVALID_SOCKET)
				{
					error = ::WSAGetLastError();
					continue;
				}
				BOOL noDelay = TRUE;
				::setsockopt(candidate, IPPROTO_TCP, TCP_NODELAY,
					reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
				{
					std::lock_guard<std::mutex> lock(m_SocketMutex);
					if (m_StopRequested.load())
					{
						::closesocket(candidate);
						break;
					}
					m_Socket = candidate;
				}

				if (::connect(candidate, address->ai_addr,
					static_cast<int>(address->ai_addrlen)) == 0)
				{
					connectedSocket = candidate;
					break;
				}

				error = ::WSAGetLastError();
				CloseOwnedSocket(candidate);
			}
			::FreeAddrInfoW(addresses);

			if (connectedSocket == INVALID_SOCKET)
			{
				if (!m_StopRequested.load())
				{
					SetLastError(error);
					Notify(MAINDLL_EVENT_DISCONNECTED, NULL, 0, error);
				}
				return;
			}

			m_Connected.store(true);
			Notify(MAINDLL_EVENT_CONNECTED, NULL, 0, 0);

			unsigned char buffer[64 * 1024];
			for (;;)
			{
				const int received = ::recv(connectedSocket,
					reinterpret_cast<char*>(buffer), sizeof(buffer), 0);
				if (received > 0)
				{
					Notify(MAINDLL_EVENT_RECEIVED, buffer, received, 0);
					continue;
				}
				error = received == 0 ? 0 : ::WSAGetLastError();
				break;
			}

			m_Connected.store(false);
			CloseOwnedSocket(connectedSocket);
			if (!m_StopRequested.load())
			{
				SetLastError(error);
				Notify(MAINDLL_EVENT_DISCONNECTED, NULL, 0, error);
			}
		}

		void CloseOwnedSocket(SOCKET socket)
		{
			bool owned = false;
			{
				std::lock_guard<std::mutex> lock(m_SocketMutex);
				if (m_Socket == socket)
				{
					m_Socket = INVALID_SOCKET;
					owned = true;
				}
			}
			if (owned)
				::closesocket(socket);
		}

		void SetLastError(int error)
		{
			std::lock_guard<std::mutex> lock(m_ErrorMutex);
			m_LastErrorText = FormatSocketError(error);
		}

		void Notify(int eventCode, const unsigned char* data,
			int length, int errorCode)
		{
			MainDllEventCallback callback = NULL;
			void* context = NULL;
			{
				std::lock_guard<std::mutex> lock(m_CallbackMutex);
				callback = m_Callback;
				context = m_Context;
			}
			if (callback != NULL)
				callback(eventCode, data, length, errorCode, context);
		}

		mutable std::mutex m_CallbackMutex;
		mutable std::mutex m_ErrorMutex;
		std::mutex m_SocketMutex;
		std::mutex m_SendMutex;
		MainDllEventCallback m_Callback;
		void* m_Context;
		SOCKET m_Socket;
		std::thread m_Worker;
		std::atomic<bool> m_StopRequested;
		std::atomic<bool> m_Connected;
		bool m_WinsockReady;
		std::wstring m_LastErrorText;
	};

	CTransportClient* FromHandle(MainDllHandle handle)
	{
		return static_cast<CTransportClient*>(handle);
	}
}

MainDllHandle __stdcall MainDll_Create(MainDllEventCallback callback,
	void* context)
{
	return new (std::nothrow) CTransportClient(callback, context);
}

void __stdcall MainDll_Destroy(MainDllHandle handle)
{
	delete FromHandle(handle);
}

BOOL __stdcall MainDll_Connect(MainDllHandle handle, LPCWSTR host,
	USHORT port)
{
	CTransportClient* client = FromHandle(handle);
	return client != NULL ? client->Connect(host, port) : FALSE;
}

void __stdcall MainDll_Disconnect(MainDllHandle handle)
{
	CTransportClient* client = FromHandle(handle);
	if (client != NULL)
		client->Disconnect();
}

BOOL __stdcall MainDll_Send(MainDllHandle handle,
	const unsigned char* data, int length)
{
	CTransportClient* client = FromHandle(handle);
	return client != NULL ? client->Send(data, length) : FALSE;
}

BOOL __stdcall MainDll_IsConnected(MainDllHandle handle)
{
	CTransportClient* client = FromHandle(handle);
	return client != NULL ? client->IsConnected() : FALSE;
}

int __stdcall MainDll_GetLastErrorText(MainDllHandle handle,
	LPWSTR buffer, int bufferChars)
{
	if (buffer == NULL || bufferChars <= 0)
		return 0;
	buffer[0] = L'\0';
	CTransportClient* client = FromHandle(handle);
	if (client == NULL)
		return 0;
	const std::wstring text = client->GetLastErrorText();
	const int copyLength = (std::min)(static_cast<int>(text.length()),
		bufferChars - 1);
	if (copyLength > 0)
		::CopyMemory(buffer, text.data(), copyLength * sizeof(wchar_t));
	buffer[copyLength] = L'\0';
	return copyLength;
}
