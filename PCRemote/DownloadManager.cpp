#include "stdafx.h"
#include "DownloadManager.h"

#include <algorithm>

CDownloadManager& CDownloadManager::Instance()
{
	static CDownloadManager manager;
	return manager;
}

CDownloadManager::CDownloadManager()
	: m_NextId(1)
{
}

ULONGLONG CDownloadManager::Begin(const CString& address,
	const CString& remotePath, const CString& localPath, ULONGLONG total)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	DownloadRecord record = {};
	record.id = m_NextId++;
	record.address = address;
	record.remotePath = remotePath;
	record.localPath = localPath;
	record.total = total;
	record.state = DownloadState::Running;
	record.status = _T("下载中");
	::GetLocalTime(&record.startedAt);
	m_Records.insert(m_Records.begin(), record);
	return record.id;
}

void CDownloadManager::Update(ULONGLONG id, ULONGLONG transferred,
	ULONGLONG total)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	DownloadRecord* record = FindLocked(id);
	if (record == NULL)
		return;
	record->transferred = transferred;
	record->total = total;
}

void CDownloadManager::Finish(ULONGLONG id, DownloadState state,
	const CString& status)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	DownloadRecord* record = FindLocked(id);
	if (record == NULL)
		return;
	record->state = state;
	record->status = status;
}

std::vector<DownloadRecord> CDownloadManager::Snapshot() const
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	return m_Records;
}

void CDownloadManager::Remove(ULONGLONG id)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_Records.erase(std::remove_if(m_Records.begin(), m_Records.end(),
		[id](const DownloadRecord& record) { return record.id == id; }),
		m_Records.end());
}

void CDownloadManager::ClearFinished()
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_Records.erase(std::remove_if(m_Records.begin(), m_Records.end(),
		[](const DownloadRecord& record)
		{
			return record.state != DownloadState::Running;
		}), m_Records.end());
}

DownloadRecord* CDownloadManager::FindLocked(ULONGLONG id)
{
	for (DownloadRecord& record : m_Records)
	{
		if (record.id == id)
			return &record;
	}
	return NULL;
}
