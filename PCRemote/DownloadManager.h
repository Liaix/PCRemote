#pragma once

#include <mutex>
#include <vector>

enum class DownloadState
{
	Running,
	Completed,
	Failed,
	Cancelled
};

struct DownloadRecord
{
	ULONGLONG id;
	CString address;
	CString remotePath;
	CString localPath;
	ULONGLONG transferred;
	ULONGLONG total;
	DownloadState state;
	CString status;
	SYSTEMTIME startedAt;
};

class CDownloadManager
{
public:
	static CDownloadManager& Instance();

	ULONGLONG Begin(const CString& address, const CString& remotePath,
		const CString& localPath, ULONGLONG total);
	void Update(ULONGLONG id, ULONGLONG transferred, ULONGLONG total);
	void Finish(ULONGLONG id, DownloadState state, const CString& status);
	std::vector<DownloadRecord> Snapshot() const;
	void Remove(ULONGLONG id);
	void ClearFinished();

private:
	CDownloadManager();
	DownloadRecord* FindLocked(ULONGLONG id);

	mutable std::mutex m_Mutex;
	std::vector<DownloadRecord> m_Records;
	ULONGLONG m_NextId;
};
