#pragma once

#include <Windows.h>
#include <functional>
#include <memory>
#include <string>

constexpr UINT WM_PCREMOTE_HPSOCKET_EVENT = WM_APP + 101;

enum class HPSocketEventType
{
	Connected,
	Disconnected
};

struct HPSocketEvent
{
	HPSocketEventType type;
	ULONG_PTR connectionId;
	std::basic_string<TCHAR> address;
	USHORT port;
	int errorCode;
};

// TCP server adapter used by the UI. Network callbacks run on worker threads;
// connection lifecycle notifications are marshalled to the UI window through
// WM_PCREMOTE_HPSOCKET_EVENT. The historical class name is kept so callers do
// not need to change, but the implementation uses Winsock directly.
class CHPSocketServer
{
public:
	using ConnectionId = ULONG_PTR;
	using ReceiveHandler = std::function<void(ConnectionId, const BYTE*, int)>;

	explicit CHPSocketServer(HWND notifyWindow);
	~CHPSocketServer();

	bool Start(LPCTSTR bindAddress, USHORT port, DWORD maxConnections);
	void Stop();
	bool IsRunning() const;
	bool Send(ConnectionId connectionId, const BYTE* data, int length);
	bool Disconnect(ConnectionId connectionId, bool force = true);
	DWORD GetConnectionCount() const;
	CString GetLastErrorText() const;
	void SetReceiveHandler(ReceiveHandler handler);
	void SetObserverReceiveHandler(ReceiveHandler handler);

private:
	class Impl;
	std::unique_ptr<Impl> m_Impl;

	CHPSocketServer(const CHPSocketServer&) = delete;
	CHPSocketServer& operator=(const CHPSocketServer&) = delete;
};
