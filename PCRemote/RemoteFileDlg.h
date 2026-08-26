#pragma once

#include <vector>

class CHPSocketServer;

class CRemoteFileDlg : public CDialogEx
{
public:
	CRemoteFileDlg(const CString& address, ULONG_PTR connectionId,
		CHPSocketServer* server, CWnd* parent = NULL);

protected:
	enum { IDD = IDD_DIALOG_FILE };

	void DoDataExchange(CDataExchange* dataExchange) override;
	BOOL OnInitDialog() override;
	afx_msg void OnDestroy();
	afx_msg void OnSize(UINT type, int width, int height);
	afx_msg void OnDoubleClick(NMHDR* header, LRESULT* result);
	afx_msg void OnDrives();
	afx_msg void OnUp();
	afx_msg void OnRefresh();
	afx_msg void OnNewFolder();
	afx_msg void OnRename();
	afx_msg void OnDelete();
	afx_msg void OnDownload();
	afx_msg void OnUpload();
	afx_msg LRESULT OnSocketData(WPARAM wParam, LPARAM lParam);

	DECLARE_MESSAGE_MAP()

private:
	struct Entry
	{
		DWORD attributes;
		DWORD driveType;
		ULONGLONG size;
		ULONGLONG freeBytes;
		ULONGLONG lastWriteTime;
		CString name;
		bool drive;
	};

	enum class TransferMode
	{
		None,
		Download,
		Upload
	};

	UINT SendRequest(UINT command, const void* payload = NULL,
		UINT payloadLength = 0);
	bool SendPathRequest(UINT command, const CString& path);
	bool SendRenameRequest(const CString& source,
		const CString& destination);
	void RequestDrives();
	void RequestDirectory(const CString& path);
	void RequestDownloadChunk();
	void SendUploadChunk();
	void ProcessReceiveBuffer();
	bool ParseDriveList(const BYTE* payload, size_t length);
	bool ParseDirectoryList(const BYTE* payload, size_t length);
	bool ProcessDownloadChunk(const BYTE* payload, size_t length);
	bool ProcessUploadAck(const BYTE* payload, size_t length);
	bool GetSelectedEntry(Entry& entry) const;
	CString JoinCurrentPath(const CString& name) const;
	void FinishTransfer(bool success, const CString& status);
	void RefreshCurrent();
	void PopulateList(const std::vector<Entry>& entries);
	void SetStatus(const CString& text);
	void LayoutControls(int width, int height);

	CString m_Address;
	ULONG_PTR m_ConnectionId;
	CHPSocketServer* m_Server;
	UINT m_NextRequestId;
	CString m_CurrentPath;
	std::vector<BYTE> m_ReceiveBuffer;
	std::vector<Entry> m_Entries;
	CListCtrl m_FileList;
	bool m_RefreshAfterAction;
	TransferMode m_TransferMode;
	HANDLE m_LocalFile;
	CString m_RemoteTransferPath;
	CString m_LocalTransferPath;
	ULONGLONG m_TransferOffset;
	ULONGLONG m_TransferTotal;
	ULONGLONG m_DownloadRecordId;
};
