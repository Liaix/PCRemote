#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include "FileOperations.h"
#include "../../../shared/DiagnosticProtocol.h"

#include <algorithm>
#include <cwctype>

namespace
{
	bool IsValidPath(const std::wstring& path)
	{
		return !path.empty() && path.find(L'\0') == std::wstring::npos;
	}

	ULONGLONG FileTimeToInteger(const FILETIME& time)
	{
		ULARGE_INTEGER value = {};
		value.LowPart = time.dwLowDateTime;
		value.HighPart = time.dwHighDateTime;
		return value.QuadPart;
	}

	bool FileNameLess(const pcremote::FileInfo& left,
		const pcremote::FileInfo& right)
	{
		const bool leftDirectory =
			(left.attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
		const bool rightDirectory =
			(right.attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
		if (leftDirectory != rightDirectory)
			return leftDirectory;
		return _wcsicmp(left.name.c_str(), right.name.c_str()) < 0;
	}
}

namespace pcremote
{
	bool EnumerateDrives(std::vector<DriveInfo>& drives, DWORD& status)
	{
		drives.clear();
		const DWORD length = ::GetLogicalDriveStringsW(0, NULL);
		if (length == 0)
		{
			status = ::GetLastError();
			return false;
		}
		std::vector<wchar_t> buffer(static_cast<size_t>(length) + 1);
		if (::GetLogicalDriveStringsW(length, buffer.data()) == 0)
		{
			status = ::GetLastError();
			return false;
		}
		for (const wchar_t* drive = buffer.data(); *drive != L'\0';
			drive += ::wcslen(drive) + 1)
		{
			DriveInfo info = {};
			info.name = drive;
			info.type = ::GetDriveTypeW(drive);
			ULARGE_INTEGER freeBytes = {};
			ULARGE_INTEGER totalBytes = {};
			if (::GetDiskFreeSpaceExW(drive, &freeBytes, &totalBytes, NULL))
			{
				info.totalBytes = totalBytes.QuadPart;
				info.freeBytes = freeBytes.QuadPart;
			}
			drives.push_back(info);
		}
		status = ERROR_SUCCESS;
		return true;
	}

	bool EnumerateDirectory(const std::wstring& path,
		std::vector<FileInfo>& files, DWORD& status)
	{
		files.clear();
		if (!IsValidPath(path))
		{
			status = ERROR_INVALID_NAME;
			return false;
		}
		std::wstring searchPath(path);
		if (searchPath.back() != L'\\' && searchPath.back() != L'/')
			searchPath += L'\\';
		searchPath += L'*';
		WIN32_FIND_DATAW data = {};
		HANDLE find = ::FindFirstFileW(searchPath.c_str(), &data);
		if (find == INVALID_HANDLE_VALUE)
		{
			status = ::GetLastError();
			return false;
		}
		do
		{
			if (::wcscmp(data.cFileName, L".") == 0 ||
				::wcscmp(data.cFileName, L"..") == 0)
				continue;
			FileInfo info = {};
			info.attributes = data.dwFileAttributes;
			info.size = (static_cast<ULONGLONG>(data.nFileSizeHigh) << 32) |
				data.nFileSizeLow;
			info.lastWriteTime = FileTimeToInteger(data.ftLastWriteTime);
			info.name = data.cFileName;
			files.push_back(info);
		} while (::FindNextFileW(find, &data));
		status = ::GetLastError();
		::FindClose(find);
		if (status != ERROR_NO_MORE_FILES)
			return false;
		std::sort(files.begin(), files.end(), FileNameLess);
		status = ERROR_SUCCESS;
		return true;
	}

	bool CreateDirectoryPath(const std::wstring& path, DWORD& status)
	{
		if (!IsValidPath(path))
		{
			status = ERROR_INVALID_NAME;
			return false;
		}
		if (::CreateDirectoryW(path.c_str(), NULL))
		{
			status = ERROR_SUCCESS;
			return true;
		}
		status = ::GetLastError();
		return false;
	}

	bool DeleteFileSystemPath(const std::wstring& path, DWORD& status)
	{
		if (!IsValidPath(path))
		{
			status = ERROR_INVALID_NAME;
			return false;
		}
		const DWORD attributes = ::GetFileAttributesW(path.c_str());
		if (attributes == INVALID_FILE_ATTRIBUTES)
		{
			status = ::GetLastError();
			return false;
		}
		const BOOL result = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0
			? ::RemoveDirectoryW(path.c_str())
			: ::DeleteFileW(path.c_str());
		status = result ? ERROR_SUCCESS : ::GetLastError();
		return result != FALSE;
	}

	bool RenameFileSystemPath(const std::wstring& source,
		const std::wstring& destination, DWORD& status)
	{
		if (!IsValidPath(source) || !IsValidPath(destination))
		{
			status = ERROR_INVALID_NAME;
			return false;
		}
		const BOOL result = ::MoveFileExW(source.c_str(), destination.c_str(),
			MOVEFILE_WRITE_THROUGH);
		status = result ? ERROR_SUCCESS : ::GetLastError();
		return result != FALSE;
	}

	bool ReadFileChunk(const std::wstring& path, ULONGLONG offset,
		DWORD maximumLength, ULONGLONG& totalSize,
		std::vector<unsigned char>& data, DWORD& status)
	{
		totalSize = 0;
		data.clear();
		if (!IsValidPath(path) || maximumLength == 0 ||
			maximumLength > pcremote_diag::kFileTransferChunkLength)
		{
			status = ERROR_INVALID_PARAMETER;
			return false;
		}
		HANDLE file = ::CreateFileW(path.c_str(), GENERIC_READ,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
			OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
		if (file == INVALID_HANDLE_VALUE)
		{
			status = ::GetLastError();
			return false;
		}
		LARGE_INTEGER size = {};
		if (!::GetFileSizeEx(file, &size))
		{
			status = ::GetLastError();
			::CloseHandle(file);
			return false;
		}
		totalSize = static_cast<ULONGLONG>(size.QuadPart);
		if (offset > totalSize)
		{
			status = ERROR_HANDLE_EOF;
			::CloseHandle(file);
			return false;
		}
		LARGE_INTEGER position = {};
		position.QuadPart = static_cast<LONGLONG>(offset);
		if (!::SetFilePointerEx(file, position, NULL, FILE_BEGIN))
		{
			status = ::GetLastError();
			::CloseHandle(file);
			return false;
		}
		const DWORD wanted = static_cast<DWORD>((std::min)(
			static_cast<ULONGLONG>(maximumLength), totalSize - offset));
		data.resize(wanted);
		DWORD read = 0;
		const BOOL result = wanted == 0 || ::ReadFile(file, data.data(),
			wanted, &read, NULL);
		status = result ? ERROR_SUCCESS : ::GetLastError();
		::CloseHandle(file);
		if (!result)
		{
			data.clear();
			return false;
		}
		data.resize(read);
		return true;
	}

	bool WriteFileChunk(const std::wstring& path, ULONGLONG offset,
		ULONGLONG totalSize, const unsigned char* data, DWORD dataLength,
		DWORD flags, ULONGLONG& nextOffset, DWORD& status)
	{
		nextOffset = offset;
		if (!IsValidPath(path) ||
			(dataLength != 0 && data == NULL) ||
			dataLength > pcremote_diag::kFileTransferChunkLength ||
			offset > totalSize || dataLength > totalSize - offset)
		{
			status = ERROR_INVALID_PARAMETER;
			return false;
		}
		const bool first = (flags & pcremote_diag::kFileTransferFirst) != 0;
		const bool last = (flags & pcremote_diag::kFileTransferLast) != 0;
		if (first != (offset == 0) || last != (offset + dataLength == totalSize))
		{
			status = ERROR_INVALID_DATA;
			return false;
		}
		HANDLE file = ::CreateFileW(path.c_str(), GENERIC_WRITE,
			FILE_SHARE_READ, NULL, first ? CREATE_ALWAYS : OPEN_EXISTING,
			FILE_ATTRIBUTE_NORMAL, NULL);
		if (file == INVALID_HANDLE_VALUE)
		{
			status = ::GetLastError();
			return false;
		}
		LARGE_INTEGER position = {};
		position.QuadPart = static_cast<LONGLONG>(offset);
		if (!::SetFilePointerEx(file, position, NULL, FILE_BEGIN))
		{
			status = ::GetLastError();
			::CloseHandle(file);
			return false;
		}
		DWORD written = 0;
		const BOOL writeResult = dataLength == 0 || ::WriteFile(file, data,
			dataLength, &written, NULL);
		if (!writeResult || written != dataLength)
		{
			status = writeResult ? ERROR_WRITE_FAULT : ::GetLastError();
			::CloseHandle(file);
			return false;
		}
		nextOffset = offset + written;
		if (last)
		{
			position.QuadPart = static_cast<LONGLONG>(totalSize);
			if (!::SetFilePointerEx(file, position, NULL, FILE_BEGIN) ||
				!::SetEndOfFile(file) || !::FlushFileBuffers(file))
			{
				status = ::GetLastError();
				::CloseHandle(file);
				return false;
			}
		}
		::CloseHandle(file);
		status = ERROR_SUCCESS;
		return true;
	}
}
