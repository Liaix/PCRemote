#include "stdafx.h"
#include "HPSocketServer.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <atomic>
#include <climits>
#include <map>
#include <mutex>
#include <utility>
#include <vector>

namespace
{
	CString SocketErrorText(int errorCode)
	{
		LPTSTR message = NULL;
		const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER |
			FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
		const DWORD length = ::FormatMessage(flags, NULL,
			static_cast<DWORD>(errorCode), 0,
			reinterpret_cast<LPTSTR>(&message), 0, NULL);

		CString text;
		if (length != 0 && message != NULL)
		{
			text = message;
			text.TrimRight();
			::LocalFree(message);
		}
		else
		{
			text.Format(_T("Winsock error %d"), errorCode);
		}
		return text;
	}
}

class CHPSocketServer::Impl
{
private:
	struct Connection
	{
		Connection(ConnectionId newId, SOCKET acceptedSocket,
			const CString& remoteAddress, USHORT remotePort)
			: id(newId), socket(acceptedSocket), address(remoteAddress),
			  port(remotePort), closeEventPosted(false)
		{
		}

		ConnectionId id;
		std::atomic<SOCKET> socket;
		CString address;
		USHORT port;
		std::mutex sendMutex;
		std::atomic<bool> closeEventPosted;
	};

	struct ReceiveThreadContext
	{
		Impl* owner;
		std::shared_ptr<Connection> connection;
	};

public:
	explicit Impl(HWND notifyWindow)
		: m_NotifyWindow(notifyWindow), m_Running(false),
		  m_WinsockStarted(false), m_ListenSocket(INVALID_SOCKET),
		  m_AcceptThread(NULL), m_MaxConnections(0), m_NextConnectionId(1)
	{
	}

	~Impl()
	{
		m_NotifyWindow.store(NULL);
		Stop();
	}

	bool Start(LPCTSTR bindAddress, USHORT port, DWORD maxConnections)
	{
		std::lock_guard<std::mutex> lifecycleLock(m_LifecycleMutex);
		if (m_Running.load())
			return true;

		SetLastError(CString());
		WSADATA winsockData = {};
		int result = ::WSAStartup(MAKEWORD(2, 2), &winsockData);
		if (result != 0)
		{
			SetLastSocketError(result, _T("WSAStartup"));
			return false;
		}
		m_WinsockStarted = true;

		SOCKET listenSocket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
		if (listenSocket == INVALID_SOCKET)
			return FailStart(_T("socket"));

		sockaddr_in localAddress = {};
		localAddress.sin_family = AF_INET;
		localAddress.sin_port = ::htons(port);
		if (bindAddress == NULL || bindAddress[0] == _T('\0') ||
			_tcscmp(bindAddress, _T("0.0.0.0")) == 0 ||
			_tcscmp(bindAddress, _T("*")) == 0)
		{
			localAddress.sin_addr.s_addr = htonl(INADDR_ANY);
		}
		else if (::InetPton(AF_INET, bindAddress, &localAddress.sin_addr) != 1)
		{
			SetLastError(CString(_T("无效的 IPv4 监听地址：")) + bindAddress);
			::closesocket(listenSocket);
			CleanupWinsock();
			return false;
		}

		if (::bind(listenSocket, reinterpret_cast<sockaddr*>(&localAddress),
			sizeof(localAddress)) == SOCKET_ERROR)
		{
			const int errorCode = ::WSAGetLastError();
			::closesocket(listenSocket);
			return FailStart(_T("bind"), errorCode);
		}

		const int backlog = maxConnections == 0 || maxConnections > INT_MAX
			? SOMAXCONN : static_cast<int>(maxConnections);
		if (::listen(listenSocket, backlog) == SOCKET_ERROR)
		{
			const int errorCode = ::WSAGetLastError();
			::closesocket(listenSocket);
			return FailStart(_T("listen"), errorCode);
		}

		m_MaxConnections = maxConnections == 0 ? MAXDWORD : maxConnections;
		m_ListenSocket.store(listenSocket);
		m_Running.store(true);
		m_AcceptThread = ::CreateThread(NULL, 0, &Impl::AcceptThreadEntry,
			this, 0, NULL);
		if (m_AcceptThread == NULL)
		{
			const int errorCode = static_cast<int>(::GetLastError());
			m_Running.store(false);
			CloseListenSocket();
			SetLastSocketError(errorCode, _T("CreateThread"));
			CleanupWinsock();
			return false;
		}
		return true;
	}

	void Stop()
	{
		std::lock_guard<std::mutex> lifecycleLock(m_LifecycleMutex);
		if (!m_WinsockStarted)
			return;

		m_Running.store(false);
		CloseListenSocket();

		if (m_AcceptThread != NULL)
		{
			::WaitForSingleObject(m_AcceptThread, INFINITE);
			::CloseHandle(m_AcceptThread);
			m_AcceptThread = NULL;
		}

		std::vector<std::shared_ptr<Connection>> connections;
		{
			std::lock_guard<std::mutex> lock(m_ConnectionsMutex);
			for (const auto& item : m_Connections)
				connections.push_back(item.second);
		}
		for (const auto& connection : connections)
			CloseConnectionSocket(connection);

		std::vector<HANDLE> workerThreads;
		{
			std::lock_guard<std::mutex> lock(m_WorkerThreadsMutex);
			workerThreads.swap(m_WorkerThreads);
		}
		for (HANDLE thread : workerThreads)
		{
			::WaitForSingleObject(thread, INFINITE);
			::CloseHandle(thread);
		}

		{
			std::lock_guard<std::mutex> lock(m_ConnectionsMutex);
			m_Connections.clear();
		}
		CleanupWinsock();
	}

	bool IsRunning() const
	{
		return m_Running.load();
	}

	bool Send(ConnectionId connectionId, const BYTE* data, int length)
	{
		if (data == NULL || length <= 0)
			return false;

		const std::shared_ptr<Connection> connection = FindConnection(connectionId);
		if (!connection)
			return false;

		std::lock_guard<std::mutex> sendLock(connection->sendMutex);
		int sentTotal = 0;
		while (sentTotal < length)
		{
			const SOCKET socket = connection->socket.load();
			if (socket == INVALID_SOCKET)
				return false;
			const int sent = ::send(socket,
				reinterpret_cast<const char*>(data) + sentTotal,
				length - sentTotal, 0);
			if (sent == SOCKET_ERROR || sent == 0)
			{
				if (sent == SOCKET_ERROR)
					SetLastSocketError(::WSAGetLastError(), _T("send"));
				return false;
			}
			sentTotal += sent;
		}
		return true;
	}

	bool Disconnect(ConnectionId connectionId, bool)
	{
		const std::shared_ptr<Connection> connection = FindConnection(connectionId);
		if (!connection)
			return false;
		CloseConnectionSocket(connection);
		return true;
	}

	DWORD GetConnectionCount() const
	{
		std::lock_guard<std::mutex> lock(m_ConnectionsMutex);
		return static_cast<DWORD>(m_Connections.size());
	}

	CString GetLastErrorText() const
	{
		std::lock_guard<std::mutex> lock(m_LastErrorMutex);
		return m_LastError;
	}

	void SetReceiveHandler(ReceiveHandler handler)
	{
		std::lock_guard<std::mutex> lock(m_HandlerMutex);
		m_ReceiveHandler = std::move(handler);
	}

	void SetObserverReceiveHandler(ReceiveHandler handler)
	{
		std::lock_guard<std::mutex> lock(m_ObserverMutex);
		m_ObserverReceiveHandler = std::move(handler);
	}

private:
	static DWORD WINAPI AcceptThreadEntry(LPVOID context)
	{
		static_cast<Impl*>(context)->AcceptLoop();
		return 0;
	}

	static DWORD WINAPI ReceiveThreadEntry(LPVOID context)
	{
		std::unique_ptr<ReceiveThreadContext> threadContext(
			static_cast<ReceiveThreadContext*>(context));
		threadContext->owner->ReceiveLoop(threadContext->connection);
		return 0;
	}

	void AcceptLoop()
	{
		while (m_Running.load())
		{
			sockaddr_in remoteAddress = {};
			int remoteAddressLength = sizeof(remoteAddress);
			const SOCKET acceptedSocket = ::accept(m_ListenSocket.load(),
				reinterpret_cast<sockaddr*>(&remoteAddress), &remoteAddressLength);
			if (acceptedSocket == INVALID_SOCKET)
			{
				const int errorCode = ::WSAGetLastError();
				if (m_Running.load() && errorCode != WSAEINTR &&
					errorCode != WSAENOTSOCK)
					SetLastSocketError(errorCode, _T("accept"));
				break;
			}

			if (!m_Running.load() || GetConnectionCount() >= m_MaxConnections)
			{
				::shutdown(acceptedSocket, SD_BOTH);
				::closesocket(acceptedSocket);
				continue;
			}

			TCHAR addressBuffer[INET_ADDRSTRLEN] = {};
			if (::InetNtop(AF_INET, &remoteAddress.sin_addr, addressBuffer,
				_countof(addressBuffer)) == NULL)
				_tcscpy_s(addressBuffer, _T("0.0.0.0"));

			ConnectionId connectionId = m_NextConnectionId.fetch_add(1);
			if (connectionId == 0)
				connectionId = m_NextConnectionId.fetch_add(1);
			const std::shared_ptr<Connection> connection(new Connection(
				connectionId, acceptedSocket, addressBuffer,
				::ntohs(remoteAddress.sin_port)));

			{
				std::lock_guard<std::mutex> lock(m_ConnectionsMutex);
				m_Connections[connectionId] = connection;
			}

			std::unique_ptr<ReceiveThreadContext> context(new ReceiveThreadContext());
			context->owner = this;
			context->connection = connection;
			HANDLE worker = ::CreateThread(NULL, 0, &Impl::ReceiveThreadEntry,
				context.get(), CREATE_SUSPENDED, NULL);
			if (worker == NULL)
			{
				const int errorCode = static_cast<int>(::GetLastError());
				RemoveConnection(connection);
				CloseConnectionSocket(connection);
				SetLastSocketError(errorCode, _T("CreateThread"));
				continue;
			}
			context.release();
			{
				std::lock_guard<std::mutex> lock(m_WorkerThreadsMutex);
				m_WorkerThreads.push_back(worker);
			}
			PostLifecycleEvent(HPSocketEventType::Connected, connection, 0);
			::ResumeThread(worker);
		}
	}

	void ReceiveLoop(const std::shared_ptr<Connection>& connection)
	{
		std::vector<BYTE> buffer(64 * 1024);
		int errorCode = 0;
		for (;;)
		{
			const SOCKET socket = connection->socket.load();
			if (socket == INVALID_SOCKET)
				break;
			const int received = ::recv(socket,
				reinterpret_cast<char*>(buffer.data()),
				static_cast<int>(buffer.size()), 0);
			if (received > 0)
			{
				ReceiveHandler handler;
				ReceiveHandler observer;
				{
					std::lock_guard<std::mutex> lock(m_HandlerMutex);
					handler = m_ReceiveHandler;
				}
				{
					std::lock_guard<std::mutex> lock(m_ObserverMutex);
					observer = m_ObserverReceiveHandler;
				}
				if (observer)
					observer(connection->id, buffer.data(), received);
				if (handler)
					handler(connection->id, buffer.data(), received);
				continue;
			}
			if (received == SOCKET_ERROR)
			{
				errorCode = ::WSAGetLastError();
				if (!m_Running.load() || errorCode == WSAESHUTDOWN ||
					errorCode == WSAENOTSOCK || errorCode == WSAECONNABORTED)
					errorCode = 0;
			}
			break;
		}

		CloseConnectionSocket(connection);
		RemoveConnection(connection);
		PostLifecycleEvent(HPSocketEventType::Disconnected, connection, errorCode);
	}

	std::shared_ptr<Connection> FindConnection(ConnectionId connectionId) const
	{
		std::lock_guard<std::mutex> lock(m_ConnectionsMutex);
		const auto found = m_Connections.find(connectionId);
		return found == m_Connections.end() ? std::shared_ptr<Connection>() : found->second;
	}

	void RemoveConnection(const std::shared_ptr<Connection>& connection)
	{
		std::lock_guard<std::mutex> lock(m_ConnectionsMutex);
		const auto found = m_Connections.find(connection->id);
		if (found != m_Connections.end() && found->second == connection)
			m_Connections.erase(found);
	}

	static void CloseConnectionSocket(const std::shared_ptr<Connection>& connection)
	{
		const SOCKET socket = connection->socket.exchange(INVALID_SOCKET);
		if (socket != INVALID_SOCKET)
		{
			::shutdown(socket, SD_BOTH);
			::closesocket(socket);
		}
	}

	void CloseListenSocket()
	{
		const SOCKET listenSocket = m_ListenSocket.exchange(INVALID_SOCKET);
		if (listenSocket != INVALID_SOCKET)
		{
			::shutdown(listenSocket, SD_BOTH);
			::closesocket(listenSocket);
		}
	}

	bool FailStart(LPCTSTR operation, int errorCode = -1)
	{
		if (errorCode < 0)
			errorCode = ::WSAGetLastError();
		SetLastSocketError(errorCode, operation);
		CleanupWinsock();
		return false;
	}

	void CleanupWinsock()
	{
		if (m_WinsockStarted)
		{
			::WSACleanup();
			m_WinsockStarted = false;
		}
	}

	void SetLastError(const CString& text)
	{
		std::lock_guard<std::mutex> lock(m_LastErrorMutex);
		m_LastError = text;
	}

	void SetLastSocketError(int errorCode, LPCTSTR operation)
	{
		CString text;
		text.Format(_T("%s 失败 (%d): %s"), operation, errorCode,
			SocketErrorText(errorCode).GetString());
		SetLastError(text);
	}

	void PostLifecycleEvent(HPSocketEventType type,
		const std::shared_ptr<Connection>& connection, int errorCode)
	{
		if (type == HPSocketEventType::Disconnected &&
			connection->closeEventPosted.exchange(true))
			return;

		const HWND notifyWindow = m_NotifyWindow.load();
		if (notifyWindow == NULL || !::IsWindow(notifyWindow))
			return;

		std::unique_ptr<HPSocketEvent> event(new HPSocketEvent());
		event->type = type;
		event->connectionId = connection->id;
		event->address = connection->address.GetString();
		event->port = connection->port;
		event->errorCode = errorCode;

		if (::PostMessage(notifyWindow, WM_PCREMOTE_HPSOCKET_EVENT, 0,
			reinterpret_cast<LPARAM>(event.get())))
			event.release();
	}

	std::atomic<HWND> m_NotifyWindow;
	std::atomic<bool> m_Running;
	bool m_WinsockStarted;
	std::atomic<SOCKET> m_ListenSocket;
	HANDLE m_AcceptThread;
	DWORD m_MaxConnections;
	std::atomic<ConnectionId> m_NextConnectionId;

	mutable std::mutex m_LifecycleMutex;
	mutable std::mutex m_ConnectionsMutex;
	std::map<ConnectionId, std::shared_ptr<Connection>> m_Connections;
	std::mutex m_WorkerThreadsMutex;
	std::vector<HANDLE> m_WorkerThreads;
	std::mutex m_HandlerMutex;
	ReceiveHandler m_ReceiveHandler;
	std::mutex m_ObserverMutex;
	ReceiveHandler m_ObserverReceiveHandler;
	mutable std::mutex m_LastErrorMutex;
	CString m_LastError;
};

CHPSocketServer::CHPSocketServer(HWND notifyWindow)
	: m_Impl(new Impl(notifyWindow))
{
}

CHPSocketServer::~CHPSocketServer() = default;

bool CHPSocketServer::Start(LPCTSTR bindAddress, USHORT port, DWORD maxConnections)
{
	return m_Impl->Start(bindAddress, port, maxConnections);
}

void CHPSocketServer::Stop()
{
	m_Impl->Stop();
}

bool CHPSocketServer::IsRunning() const
{
	return m_Impl->IsRunning();
}

bool CHPSocketServer::Send(ConnectionId connectionId, const BYTE* data, int length)
{
	return m_Impl->Send(connectionId, data, length);
}

bool CHPSocketServer::Disconnect(ConnectionId connectionId, bool force)
{
	return m_Impl->Disconnect(connectionId, force);
}

DWORD CHPSocketServer::GetConnectionCount() const
{
	return m_Impl->GetConnectionCount();
}

CString CHPSocketServer::GetLastErrorText() const
{
	return m_Impl->GetLastErrorText();
}

void CHPSocketServer::SetReceiveHandler(ReceiveHandler handler)
{
	m_Impl->SetReceiveHandler(std::move(handler));
}

void CHPSocketServer::SetObserverReceiveHandler(ReceiveHandler handler)
{
	m_Impl->SetObserverReceiveHandler(std::move(handler));
}
