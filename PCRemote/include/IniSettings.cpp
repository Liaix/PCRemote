#include "stdafx.h"
#include "IniSettings.h"

#include <vector>

namespace
{
	const LPCTSTR kSettingsSection = _T("settings");
	const LPCTSTR kListenPortKey = _T("ListenPort");
	const LPCTSTR kMaxConnectionKey = _T("MaxConnection");
}

CString CIniSettings::GetIniPath()
{
	std::vector<TCHAR> modulePath(32768, _T('\0'));
	const DWORD length = ::GetModuleFileName(NULL, modulePath.data(),
		static_cast<DWORD>(modulePath.size()));
	if (length == 0 || length >= modulePath.size())
		return _T("PCRemote.ini");

	CString iniPath(modulePath.data(), static_cast<int>(length));
	const int slash = iniPath.ReverseFind(_T('\\'));
	if (slash >= 0)
		iniPath = iniPath.Left(slash + 1);
	else
		iniPath.Empty();
	iniPath += _T("PCRemote.ini");
	return iniPath;
}

PCRemoteSettings CIniSettings::Load()
{
	PCRemoteSettings settings;
	const CString iniPath = GetIniPath();
	const bool existed = ::GetFileAttributes(iniPath) != INVALID_FILE_ATTRIBUTES;

	settings.listenPort = ::GetPrivateProfileInt(kSettingsSection,
		kListenPortKey, settings.listenPort, iniPath);
	settings.maxConnections = ::GetPrivateProfileInt(kSettingsSection,
		kMaxConnectionKey, settings.maxConnections, iniPath);

	if (settings.listenPort == 0 || settings.listenPort > 65535)
		settings.listenPort = 9988;
	if (settings.maxConnections == 0 || settings.maxConnections > 1000000)
		settings.maxConnections = 9999;

	if (!existed)
		Save(settings);
	return settings;
}

bool CIniSettings::Save(const PCRemoteSettings& settings)
{
	const CString iniPath = GetIniPath();
	CString listenPort;
	CString maxConnections;
	listenPort.Format(_T("%u"), settings.listenPort);
	maxConnections.Format(_T("%u"), settings.maxConnections);

	const BOOL portSaved = ::WritePrivateProfileString(kSettingsSection,
		kListenPortKey, listenPort, iniPath);
	const BOOL maxSaved = ::WritePrivateProfileString(kSettingsSection,
		kMaxConnectionKey, maxConnections, iniPath);
	::WritePrivateProfileString(NULL, NULL, NULL, iniPath);
	return portSaved != FALSE && maxSaved != FALSE;
}
