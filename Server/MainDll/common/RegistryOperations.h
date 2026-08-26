#pragma once

#include <Windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace pcremote
{
	struct RegistryValueInfo
	{
		DWORD type;
		std::wstring name;
		std::vector<unsigned char> data;
	};

	bool EnumerateRegistryKey(std::uint32_t root,
		const std::wstring& path, std::vector<std::wstring>& subKeys,
		std::vector<RegistryValueInfo>& values, DWORD& status);
	bool CreateRegistryKey(std::uint32_t root,
		const std::wstring& path, DWORD& status);
	bool DeleteRegistryKey(std::uint32_t root,
		const std::wstring& path, DWORD& status);
	bool SetRegistryValue(std::uint32_t root,
		const std::wstring& path, const std::wstring& name, DWORD type,
		const unsigned char* data, DWORD dataLength, DWORD& status);
	bool DeleteRegistryValue(std::uint32_t root,
		const std::wstring& path, const std::wstring& name, DWORD& status);
}
