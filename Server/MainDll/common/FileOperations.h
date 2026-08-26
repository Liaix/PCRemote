#pragma once

#include <Windows.h>

#include <string>
#include <vector>

namespace pcremote
{
	struct DriveInfo
	{
		DWORD type;
		ULONGLONG totalBytes;
		ULONGLONG freeBytes;
		std::wstring name;
	};

	struct FileInfo
	{
		DWORD attributes;
		ULONGLONG size;
		ULONGLONG lastWriteTime;
		std::wstring name;
	};

	bool EnumerateDrives(std::vector<DriveInfo>& drives, DWORD& status);
	bool EnumerateDirectory(const std::wstring& path,
		std::vector<FileInfo>& files, DWORD& status);
	bool CreateDirectoryPath(const std::wstring& path, DWORD& status);
	bool DeleteFileSystemPath(const std::wstring& path, DWORD& status);
	bool RenameFileSystemPath(const std::wstring& source,
		const std::wstring& destination, DWORD& status);
	bool ReadFileChunk(const std::wstring& path, ULONGLONG offset,
		DWORD maximumLength, ULONGLONG& totalSize,
		std::vector<unsigned char>& data, DWORD& status);
	bool WriteFileChunk(const std::wstring& path, ULONGLONG offset,
		ULONGLONG totalSize, const unsigned char* data, DWORD dataLength,
		DWORD flags, ULONGLONG& nextOffset, DWORD& status);
}
