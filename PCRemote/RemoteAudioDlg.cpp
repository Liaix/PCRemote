#include "stdafx.h"
#include "PCRemote.h"
#include "resource.h"
#include "RemoteAudioDlg.h"
#include "include/HPSocketServer.h"
#include "../shared/DiagnosticProtocol.h"

#include <algorithm>
#include <cmath>
#include <memory>

#pragma comment(lib, "winmm.lib")

namespace
{
	constexpr UINT WM_PCREMOTE_AUDIO_DATA = WM_APP + 111;
	constexpr UINT_PTR IDT_AUDIO_CAPTURE = 1;

	struct AudioDataChunk
	{
		std::vector<BYTE> bytes;
	};

	CString Utf8ToCString(const BYTE* data, size_t length)
	{
		if (data == NULL || length == 0 || length > INT_MAX)
			return CString();
		const int chars = ::MultiByteToWideChar(CP_UTF8, 0,
			reinterpret_cast<LPCCH>(data), static_cast<int>(length), NULL, 0);
		if (chars <= 0) return CString();
		CString result;
		LPWSTR buffer = result.GetBuffer(chars);
		::MultiByteToWideChar(CP_UTF8, 0, reinterpret_cast<LPCCH>(data),
			static_cast<int>(length), buffer, chars);
		result.ReleaseBuffer(chars);
		return result;
	}

	CString RecordingPath()
	{
		wchar_t modulePath[32768] = {};
		if (::GetModuleFileNameW(NULL, modulePath, _countof(modulePath)) == 0)
			return CString();
		wchar_t* slash = ::wcsrchr(modulePath, L'\\');
		if (slash == NULL) return CString();
		*(slash + 1) = L'\0';
		CString directory(modulePath);
		directory += _T("Recordings");
		::CreateDirectoryW(directory, NULL);
		SYSTEMTIME time = {};
		::GetLocalTime(&time);
		CString fileName;
		fileName.Format(_T("\\Audio_%04u%02u%02u_%02u%02u%02u.wav"),
			time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute,
			time.wSecond);
		return directory + fileName;
	}

#pragma pack(push, 1)
	struct WaveFileHeader
	{
		DWORD riff;
		DWORD fileSize;
		DWORD wave;
		DWORD fmt;
		DWORD formatSize;
		WORD formatTag;
		WORD channels;
		DWORD sampleRate;
		DWORD averageBytesPerSecond;
		WORD blockAlign;
		WORD bitsPerSample;
		DWORD data;
		DWORD dataSize;
	};
#pragma pack(pop)
}

BEGIN_MESSAGE_MAP(CRemoteAudioDlg, CDialogEx)
	ON_WM_DESTROY()
	ON_WM_TIMER()
	ON_BN_CLICKED(IDC_BUTTON_AUDIO_START, &CRemoteAudioDlg::OnStartStop)
	ON_BN_CLICKED(IDC_BUTTON_AUDIO_RECORD, &CRemoteAudioDlg::OnRecord)
	ON_MESSAGE(WM_PCREMOTE_AUDIO_DATA, &CRemoteAudioDlg::OnSocketData)
END_MESSAGE_MAP()

CRemoteAudioDlg::CRemoteAudioDlg(const CString& address,
	ULONG_PTR connectionId, CHPSocketServer* server, CWnd* parent)
	: CDialogEx(IDD, parent), m_Address(address),
	  m_ConnectionId(connectionId), m_Server(server), m_NextRequestId(1),
	  m_Monitoring(false), m_RequestPending(false), m_WaveOut(NULL),
	  m_RecordDataBytes(0), m_RecordSampleRate(16000), m_RecordChannels(1),
	  m_RecordBits(16)
{
	::ZeroMemory(&m_PlaybackFormat, sizeof(m_PlaybackFormat));
}

void CRemoteAudioDlg::DoDataExchange(CDataExchange* dataExchange)
{
	CDialogEx::DoDataExchange(dataExchange);
	DDX_Control(dataExchange, IDC_PROGRESS_AUDIO_LEVEL, m_Level);
}

BOOL CRemoteAudioDlg::OnInitDialog()
{
	CDialogEx::OnInitDialog();
	SetWindowText(_T("音频监控 - ") + m_Address);
	SetDlgItemText(IDC_STATIC_AUDIO_TARGET, _T("远程主机：") + m_Address);
	m_Level.SetRange32(0, 100);
	if (m_Server != NULL)
	{
		const HWND window = GetSafeHwnd();
		const ULONG_PTR connectionId = m_ConnectionId;
		m_Server->SetReceiveHandler(
			[window, connectionId](CHPSocketServer::ConnectionId id,
				const BYTE* data, int length)
			{
				if (id != connectionId || data == NULL || length <= 0 ||
					!::IsWindow(window)) return;
				std::unique_ptr<AudioDataChunk> chunk(new AudioDataChunk());
				chunk->bytes.assign(data, data + length);
				if (::PostMessage(window, WM_PCREMOTE_AUDIO_DATA, 0,
					reinterpret_cast<LPARAM>(chunk.get())))
					chunk.release();
			});
	}
	SetTimer(IDT_AUDIO_CAPTURE, 40, NULL);
	return TRUE;
}

void CRemoteAudioDlg::OnDestroy()
{
	KillTimer(IDT_AUDIO_CAPTURE);
	m_Monitoring = false;
	if (m_Server != NULL)
		m_Server->SetReceiveHandler(CHPSocketServer::ReceiveHandler());
	StopRecording();
	CleanupPlayback(true);
	CDialogEx::OnDestroy();
}

void CRemoteAudioDlg::OnTimer(UINT_PTR timerId)
{
	if (timerId == IDT_AUDIO_CAPTURE)
	{
		CleanupPlayback(false);
		if (m_Monitoring && !m_RequestPending)
			SendCaptureRequest();
	}
	CDialogEx::OnTimer(timerId);
}

void CRemoteAudioDlg::OnStartStop()
{
	m_Monitoring = !m_Monitoring;
	SetDlgItemText(IDC_BUTTON_AUDIO_START,
		m_Monitoring ? _T("停止监听") : _T("开始监听"));
	SetStatus(m_Monitoring ? _T("正在连接远程麦克风...") :
		_T("监听已停止。"));
	if (m_Monitoring && !m_RequestPending)
		SendCaptureRequest();
}

void CRemoteAudioDlg::OnRecord()
{
	ToggleRecording();
}

bool CRemoteAudioDlg::SendCaptureRequest()
{
	if (m_Server == NULL || m_ConnectionId == 0) return false;
	const pcremote_diag::AudioCaptureRequestHeader request = { 16000, 200 };
	const pcremote_diag::PacketHeader header = pcremote_diag::MakeHeader(
		pcremote_diag::PacketType::Request, m_NextRequestId++,
		pcremote_diag::Command::AudioCapture, sizeof(request));
	std::vector<BYTE> packet(sizeof(header) + sizeof(request));
	::CopyMemory(packet.data(), &header, sizeof(header));
	::CopyMemory(packet.data() + sizeof(header), &request, sizeof(request));
	m_RequestPending = m_Server->Send(m_ConnectionId, packet.data(),
		static_cast<int>(packet.size()));
	if (!m_RequestPending) SetStatus(_T("音频请求发送失败。"));
	return m_RequestPending;
}

LRESULT CRemoteAudioDlg::OnSocketData(WPARAM, LPARAM lParam)
{
	std::unique_ptr<AudioDataChunk> chunk(
		reinterpret_cast<AudioDataChunk*>(lParam));
	if (!chunk || chunk->bytes.empty()) return 0;
	m_ReceiveBuffer.insert(m_ReceiveBuffer.end(), chunk->bytes.begin(),
		chunk->bytes.end());
	ProcessReceiveBuffer();
	return 0;
}

void CRemoteAudioDlg::ProcessReceiveBuffer()
{
	using namespace pcremote_diag;
	while (m_ReceiveBuffer.size() >= sizeof(PacketHeader))
	{
		PacketHeader header = {};
		::CopyMemory(&header, m_ReceiveBuffer.data(), sizeof(header));
		if (!IsValid(header) || header.type != static_cast<std::uint16_t>(
			PacketType::Response))
		{
			m_ReceiveBuffer.clear();
			m_RequestPending = false;
			SetStatus(_T("收到无效的音频响应。"));
			return;
		}
		const size_t packetLength = sizeof(header) + header.payloadLength;
		if (m_ReceiveBuffer.size() < packetLength) return;
		const BYTE* payload = m_ReceiveBuffer.data() + sizeof(header);
		if (static_cast<Command>(header.command) == Command::AudioCapture)
		{
			m_RequestPending = false;
			if (header.status != ERROR_SUCCESS)
				SetStatus(_T("监听失败：") +
					Utf8ToCString(payload, header.payloadLength));
			else if (!ProcessAudioChunk(payload, header.payloadLength))
				SetStatus(_T("音频数据格式无效。"));
		}
		m_ReceiveBuffer.erase(m_ReceiveBuffer.begin(),
			m_ReceiveBuffer.begin() + packetLength);
	}
}

bool CRemoteAudioDlg::ProcessAudioChunk(const BYTE* payload, size_t length)
{
	using namespace pcremote_diag;
	if (payload == NULL || length < sizeof(AudioCaptureResponseHeader))
		return false;
	AudioCaptureResponseHeader header = {};
	::CopyMemory(&header, payload, sizeof(header));
	if (header.dataLength != length - sizeof(header) ||
		header.channels == 0 || header.bitsPerSample != 16 ||
		header.sampleRate < 8000 || header.sampleRate > 48000)
		return false;
	const BYTE* pcm = payload + sizeof(header);
	UpdateLevel(pcm, header.dataLength);
	if (m_RecordFile)
	{
		m_RecordFile->Write(pcm, header.dataLength);
		m_RecordDataBytes += header.dataLength;
		m_RecordSampleRate = header.sampleRate;
		m_RecordChannels = header.channels;
		m_RecordBits = header.bitsPerSample;
	}
	if (IsDlgButtonChecked(IDC_CHECK_AUDIO_MUTE) != BST_CHECKED &&
		EnsureWaveOut(header.sampleRate, header.channels, header.bitsPerSample))
		QueuePlayback(pcm, header.dataLength);
	CString status;
	status.Format(_T("监听中 · %u Hz · %u-bit · %u bytes%s"),
		header.sampleRate, header.bitsPerSample, header.dataLength,
		m_RecordFile ? _T(" · 录音中") : _T(""));
	SetStatus(status);
	return true;
}

bool CRemoteAudioDlg::EnsureWaveOut(DWORD sampleRate, WORD channels,
	WORD bitsPerSample)
{
	if (m_WaveOut != NULL && m_PlaybackFormat.nSamplesPerSec == sampleRate &&
		m_PlaybackFormat.nChannels == channels &&
		m_PlaybackFormat.wBitsPerSample == bitsPerSample)
		return true;
	CleanupPlayback(true);
	::ZeroMemory(&m_PlaybackFormat, sizeof(m_PlaybackFormat));
	m_PlaybackFormat.wFormatTag = WAVE_FORMAT_PCM;
	m_PlaybackFormat.nChannels = channels;
	m_PlaybackFormat.nSamplesPerSec = sampleRate;
	m_PlaybackFormat.wBitsPerSample = bitsPerSample;
	m_PlaybackFormat.nBlockAlign = channels * bitsPerSample / 8;
	m_PlaybackFormat.nAvgBytesPerSec = sampleRate *
		m_PlaybackFormat.nBlockAlign;
	return ::waveOutOpen(&m_WaveOut, WAVE_MAPPER, &m_PlaybackFormat,
		0, 0, CALLBACK_NULL) == MMSYSERR_NOERROR;
}

void CRemoteAudioDlg::QueuePlayback(const BYTE* data, size_t length)
{
	if (m_WaveOut == NULL || data == NULL || length == 0 || length > MAXDWORD)
		return;
	std::unique_ptr<PlaybackBlock> block(new PlaybackBlock());
	::ZeroMemory(&block->header, sizeof(block->header));
	block->bytes.assign(data, data + length);
	block->header.lpData = reinterpret_cast<LPSTR>(block->bytes.data());
	block->header.dwBufferLength = static_cast<DWORD>(block->bytes.size());
	if (::waveOutPrepareHeader(m_WaveOut, &block->header,
		sizeof(block->header)) != MMSYSERR_NOERROR)
		return;
	if (::waveOutWrite(m_WaveOut, &block->header,
		sizeof(block->header)) != MMSYSERR_NOERROR)
	{
		::waveOutUnprepareHeader(m_WaveOut, &block->header,
			sizeof(block->header));
		return;
	}
	m_PlaybackBlocks.push_back(block.release());
}

void CRemoteAudioDlg::CleanupPlayback(bool reset)
{
	if (reset && m_WaveOut != NULL) ::waveOutReset(m_WaveOut);
	for (auto iterator = m_PlaybackBlocks.begin();
		iterator != m_PlaybackBlocks.end();)
	{
		PlaybackBlock* block = *iterator;
		if (!reset && (block->header.dwFlags & WHDR_DONE) == 0)
		{
			++iterator;
			continue;
		}
		if (m_WaveOut != NULL)
			::waveOutUnprepareHeader(m_WaveOut, &block->header,
				sizeof(block->header));
		delete block;
		iterator = m_PlaybackBlocks.erase(iterator);
	}
	if (reset && m_WaveOut != NULL)
	{
		::waveOutClose(m_WaveOut);
		m_WaveOut = NULL;
	}
}

void CRemoteAudioDlg::UpdateLevel(const BYTE* data, size_t length)
{
	if (data == NULL || length < sizeof(short)) return;
	const short* samples = reinterpret_cast<const short*>(data);
	const size_t count = length / sizeof(short);
	int peak = 0;
	for (size_t index = 0; index < count; ++index)
		peak = (std::max)(peak, std::abs(static_cast<int>(samples[index])));
	m_Level.SetPos((std::min)(100, peak * 100 / 32767));
}

void CRemoteAudioDlg::ToggleRecording()
{
	if (m_RecordFile)
	{
		StopRecording();
		SetStatus(_T("录音已保存。"));
		return;
	}
	const CString path = RecordingPath();
	try
	{
		m_RecordFile.reset(new CFile(path,
			CFile::modeCreate | CFile::modeWrite | CFile::shareDenyWrite));
		BYTE placeholder[sizeof(WaveFileHeader)] = {};
		m_RecordFile->Write(placeholder, sizeof(placeholder));
		m_RecordDataBytes = 0;
		SetDlgItemText(IDC_BUTTON_AUDIO_RECORD, _T("停止录音"));
		SetStatus(_T("录音已开始：") + path);
	}
	catch (CFileException* exception)
	{
		exception->Delete();
		m_RecordFile.reset();
		SetStatus(_T("无法创建录音文件。"));
	}
}

void CRemoteAudioDlg::StopRecording()
{
	if (!m_RecordFile) return;
	WaveFileHeader header = {};
	header.riff = mmioFOURCC('R', 'I', 'F', 'F');
	header.fileSize = 36 + m_RecordDataBytes;
	header.wave = mmioFOURCC('W', 'A', 'V', 'E');
	header.fmt = mmioFOURCC('f', 'm', 't', ' ');
	header.formatSize = 16;
	header.formatTag = WAVE_FORMAT_PCM;
	header.channels = m_RecordChannels;
	header.sampleRate = m_RecordSampleRate;
	header.bitsPerSample = m_RecordBits;
	header.blockAlign = header.channels * header.bitsPerSample / 8;
	header.averageBytesPerSecond = header.sampleRate * header.blockAlign;
	header.data = mmioFOURCC('d', 'a', 't', 'a');
	header.dataSize = m_RecordDataBytes;
	m_RecordFile->SeekToBegin();
	m_RecordFile->Write(&header, sizeof(header));
	m_RecordFile->Close();
	m_RecordFile.reset();
	SetDlgItemText(IDC_BUTTON_AUDIO_RECORD, _T("开始录音"));
}

void CRemoteAudioDlg::SetStatus(const CString& text)
{
	SetDlgItemText(IDC_STATIC_AUDIO_STATUS, text);
}
