#pragma once

#include <mmsystem.h>

#include <memory>
#include <vector>

class CHPSocketServer;

class CRemoteAudioDlg : public CDialogEx
{
public:
	CRemoteAudioDlg(const CString& address, ULONG_PTR connectionId,
		CHPSocketServer* server, CWnd* parent = NULL);

protected:
	enum { IDD = IDD_DIALOG_AUDIO };

	void DoDataExchange(CDataExchange* dataExchange) override;
	BOOL OnInitDialog() override;
	afx_msg void OnDestroy();
	afx_msg void OnTimer(UINT_PTR timerId);
	afx_msg void OnStartStop();
	afx_msg void OnRecord();
	afx_msg LRESULT OnSocketData(WPARAM wParam, LPARAM lParam);

	DECLARE_MESSAGE_MAP()

private:
	struct PlaybackBlock
	{
		WAVEHDR header;
		std::vector<BYTE> bytes;
	};

	bool SendCaptureRequest();
	void ProcessReceiveBuffer();
	bool ProcessAudioChunk(const BYTE* payload, size_t length);
	bool EnsureWaveOut(DWORD sampleRate, WORD channels, WORD bitsPerSample);
	void QueuePlayback(const BYTE* data, size_t length);
	void CleanupPlayback(bool reset);
	void UpdateLevel(const BYTE* data, size_t length);
	void ToggleRecording();
	void StopRecording();
	void SetStatus(const CString& text);

	CString m_Address;
	ULONG_PTR m_ConnectionId;
	CHPSocketServer* m_Server;
	UINT m_NextRequestId;
	std::vector<BYTE> m_ReceiveBuffer;
	bool m_Monitoring;
	bool m_RequestPending;
	HWAVEOUT m_WaveOut;
	WAVEFORMATEX m_PlaybackFormat;
	std::vector<PlaybackBlock*> m_PlaybackBlocks;
	std::unique_ptr<CFile> m_RecordFile;
	DWORD m_RecordDataBytes;
	DWORD m_RecordSampleRate;
	WORD m_RecordChannels;
	WORD m_RecordBits;
	::CProgressCtrl m_Level;
};
