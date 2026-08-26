#pragma once

#include <vector>

class CHPSocketServer;

class CRemoteRegistryDlg : public CDialogEx
{
public:
	CRemoteRegistryDlg(const CString& address, ULONG_PTR connectionId,
		CHPSocketServer* server, CWnd* parent = NULL);

protected:
	enum { IDD = IDD_DIALOG_REGISTRY };

	void DoDataExchange(CDataExchange* dataExchange) override;
	BOOL OnInitDialog() override;
	afx_msg void OnDestroy();
	afx_msg void OnSize(UINT type, int width, int height);
	afx_msg void OnTreeSelectionChanged(NMHDR* header, LRESULT* result);
	afx_msg void OnTreeExpanding(NMHDR* header, LRESULT* result);
	afx_msg void OnValueDoubleClick(NMHDR* header, LRESULT* result);
	afx_msg void OnRefresh();
	afx_msg void OnNewKey();
	afx_msg void OnDeleteKey();
	afx_msg void OnNewValue();
	afx_msg void OnEditValue();
	afx_msg void OnDeleteValue();
	afx_msg LRESULT OnSocketData(WPARAM wParam, LPARAM lParam);

	DECLARE_MESSAGE_MAP()

private:
	struct ValueInfo
	{
		DWORD type;
		CString name;
		std::vector<BYTE> data;
	};

	UINT SendRequest(UINT command, const void* payload, UINT payloadLength);
	bool SendKeyRequest(UINT command, HTREEITEM item,
		const CString* appendedName = NULL);
	bool SendValueRequest(UINT command, HTREEITEM item,
		const CString& name, DWORD type, const std::vector<BYTE>& data);
	bool GetKeyIdentity(HTREEITEM item, UINT& root, CString& path) const;
	void RequestList(HTREEITEM item);
	void ProcessReceiveBuffer();
	bool ParseRegistryList(const BYTE* payload, size_t length,
		HTREEITEM targetItem);
	bool GetSelectedValue(ValueInfo& value) const;
	void SetStatus(const CString& text);
	void LayoutControls(int width, int height);

	CString m_Address;
	ULONG_PTR m_ConnectionId;
	CHPSocketServer* m_Server;
	UINT m_NextRequestId;
	UINT m_PendingListRequestId;
	HTREEITEM m_PendingListItem;
	HTREEITEM m_ActionRefreshItem;
	std::vector<BYTE> m_ReceiveBuffer;
	std::vector<ValueInfo> m_Values;
	CTreeCtrl m_KeyTree;
	CListCtrl m_ValueList;
};
