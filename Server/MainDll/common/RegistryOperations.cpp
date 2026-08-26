#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include "RegistryOperations.h"

#include <algorithm>

namespace
{
	HKEY ResolveRoot(std::uint32_t root)
	{
		switch (root)
		{
		case 1: return HKEY_CLASSES_ROOT;
		case 2: return HKEY_CURRENT_USER;
		case 3: return HKEY_LOCAL_MACHINE;
		case 4: return HKEY_USERS;
		case 5: return HKEY_CURRENT_CONFIG;
		default: return NULL;
		}
	}

	bool OpenKey(std::uint32_t root, const std::wstring& path,
		REGSAM access, HKEY& key, DWORD& status)
	{
		key = NULL;
		HKEY rootKey = ResolveRoot(root);
		if (rootKey == NULL)
		{
			status = ERROR_INVALID_PARAMETER;
			return false;
		}
		status = ::RegOpenKeyExW(rootKey,
			path.empty() ? NULL : path.c_str(), 0, access, &key);
		return status == ERROR_SUCCESS;
	}

	bool IsSupportedType(DWORD type)
	{
		return type == REG_NONE || type == REG_SZ ||
			type == REG_EXPAND_SZ || type == REG_BINARY ||
			type == REG_DWORD || type == REG_MULTI_SZ ||
			type == REG_QWORD;
	}
}

namespace pcremote
{
	bool EnumerateRegistryKey(std::uint32_t root,
		const std::wstring& path, std::vector<std::wstring>& subKeys,
		std::vector<RegistryValueInfo>& values, DWORD& status)
	{
		subKeys.clear();
		values.clear();
		HKEY key = NULL;
		if (!OpenKey(root, path, KEY_READ, key, status))
			return false;

		DWORD subKeyCount = 0;
		DWORD maxSubKeyLength = 0;
		DWORD valueCount = 0;
		DWORD maxValueNameLength = 0;
		DWORD maxValueDataLength = 0;
		status = ::RegQueryInfoKeyW(key, NULL, NULL, NULL, &subKeyCount,
			&maxSubKeyLength, NULL, &valueCount, &maxValueNameLength,
			&maxValueDataLength, NULL, NULL);
		if (status != ERROR_SUCCESS)
		{
			::RegCloseKey(key);
			return false;
		}

		std::vector<wchar_t> nameBuffer(
			(static_cast<size_t>((std::max)(maxSubKeyLength,
				maxValueNameLength)) + 2));
		subKeys.reserve(subKeyCount);
		for (DWORD index = 0; index < subKeyCount; ++index)
		{
			DWORD nameLength = static_cast<DWORD>(nameBuffer.size());
			status = ::RegEnumKeyExW(key, index, nameBuffer.data(),
				&nameLength, NULL, NULL, NULL, NULL);
			if (status != ERROR_SUCCESS)
			{
				::RegCloseKey(key);
				return false;
			}
			subKeys.push_back(std::wstring(nameBuffer.data(), nameLength));
		}

		std::vector<unsigned char> dataBuffer(
			(static_cast<size_t>(maxValueDataLength) + sizeof(wchar_t) * 2));
		values.reserve(valueCount);
		for (DWORD index = 0; index < valueCount; ++index)
		{
			DWORD nameLength = static_cast<DWORD>(nameBuffer.size());
			DWORD dataLength = static_cast<DWORD>(dataBuffer.size());
			DWORD type = REG_NONE;
			status = ::RegEnumValueW(key, index, nameBuffer.data(),
				&nameLength, NULL, &type, dataBuffer.data(), &dataLength);
			if (status != ERROR_SUCCESS)
			{
				::RegCloseKey(key);
				return false;
			}
			RegistryValueInfo value = {};
			value.type = type;
			value.name.assign(nameBuffer.data(), nameLength);
			value.data.assign(dataBuffer.begin(),
				dataBuffer.begin() + dataLength);
			values.push_back(value);
		}

		::RegCloseKey(key);
		status = ERROR_SUCCESS;
		return true;
	}

	bool CreateRegistryKey(std::uint32_t root,
		const std::wstring& path, DWORD& status)
	{
		HKEY rootKey = ResolveRoot(root);
		if (rootKey == NULL || path.empty())
		{
			status = ERROR_INVALID_PARAMETER;
			return false;
		}
		HKEY key = NULL;
		DWORD disposition = 0;
		status = ::RegCreateKeyExW(rootKey, path.c_str(), 0, NULL,
			REG_OPTION_NON_VOLATILE, KEY_READ | KEY_WRITE, NULL, &key,
			&disposition);
		if (key != NULL)
			::RegCloseKey(key);
		return status == ERROR_SUCCESS;
	}

	bool DeleteRegistryKey(std::uint32_t root,
		const std::wstring& path, DWORD& status)
	{
		HKEY rootKey = ResolveRoot(root);
		if (rootKey == NULL || path.empty())
		{
			status = ERROR_INVALID_PARAMETER;
			return false;
		}
		status = ::RegDeleteTreeW(rootKey, path.c_str());
		return status == ERROR_SUCCESS;
	}

	bool SetRegistryValue(std::uint32_t root,
		const std::wstring& path, const std::wstring& name, DWORD type,
		const unsigned char* data, DWORD dataLength, DWORD& status)
	{
		if (!IsSupportedType(type) || (dataLength != 0 && data == NULL))
		{
			status = ERROR_INVALID_PARAMETER;
			return false;
		}
		HKEY key = NULL;
		if (!OpenKey(root, path, KEY_SET_VALUE, key, status))
			return false;
		status = ::RegSetValueExW(key, name.c_str(), 0, type, data,
			dataLength);
		::RegCloseKey(key);
		return status == ERROR_SUCCESS;
	}

	bool DeleteRegistryValue(std::uint32_t root,
		const std::wstring& path, const std::wstring& name, DWORD& status)
	{
		HKEY key = NULL;
		if (!OpenKey(root, path, KEY_SET_VALUE, key, status))
			return false;
		status = ::RegDeleteValueW(key, name.c_str());
		::RegCloseKey(key);
		return status == ERROR_SUCCESS;
	}
}
