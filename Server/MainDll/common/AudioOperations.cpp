#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <mmsystem.h>

#include "AudioOperations.h"

#include <algorithm>

#pragma comment(lib, "winmm.lib")

namespace pcremote
{
	bool CaptureAudioChunk(DWORD sampleRate, DWORD milliseconds,
		AudioChunk& chunk, DWORD& status)
	{
		chunk = {};
		if (::waveInGetNumDevs() == 0)
		{
			status = ERROR_NOT_FOUND;
			return false;
		}
		sampleRate = (std::max<DWORD>)(8000,
			(std::min<DWORD>)(sampleRate, 48000));
		milliseconds = (std::max<DWORD>)(80,
			(std::min<DWORD>)(milliseconds, 1000));

		WAVEFORMATEX format = {};
		format.wFormatTag = WAVE_FORMAT_PCM;
		format.nChannels = 1;
		format.nSamplesPerSec = sampleRate;
		format.wBitsPerSample = 16;
		format.nBlockAlign = static_cast<WORD>(
			format.nChannels * format.wBitsPerSample / 8);
		format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;

		HANDLE ready = ::CreateEventW(NULL, FALSE, FALSE, NULL);
		if (ready == NULL)
		{
			status = ::GetLastError();
			return false;
		}
		HWAVEIN input = NULL;
		MMRESULT result = ::waveInOpen(&input, WAVE_MAPPER, &format,
			reinterpret_cast<DWORD_PTR>(ready), 0, CALLBACK_EVENT);
		if (result != MMSYSERR_NOERROR)
		{
			::CloseHandle(ready);
			status = result == MMSYSERR_ALLOCATED ? ERROR_BUSY :
				ERROR_NOT_SUPPORTED;
			return false;
		}

		const DWORD requestedBytes = (format.nAvgBytesPerSec * milliseconds /
			1000 + format.nBlockAlign - 1) / format.nBlockAlign *
			format.nBlockAlign;
		std::vector<unsigned char> buffer(requestedBytes);
		WAVEHDR header = {};
		header.lpData = reinterpret_cast<LPSTR>(buffer.data());
		header.dwBufferLength = requestedBytes;
		result = ::waveInPrepareHeader(input, &header, sizeof(header));
		if (result == MMSYSERR_NOERROR)
			result = ::waveInAddBuffer(input, &header, sizeof(header));
		if (result == MMSYSERR_NOERROR)
			::ResetEvent(ready); // Discard the WIM_OPEN notification.
		if (result == MMSYSERR_NOERROR)
			result = ::waveInStart(input);

		bool captured = false;
		if (result == MMSYSERR_NOERROR)
		{
			const DWORD wait = ::WaitForSingleObject(ready,
				milliseconds + 1500);
			captured = wait == WAIT_OBJECT_0 && header.dwBytesRecorded > 0;
			if (!captured)
				status = wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : ERROR_READ_FAULT;
		}
		else
			status = ERROR_NOT_SUPPORTED;

		::waveInStop(input);
		::waveInReset(input);
		if ((header.dwFlags & WHDR_PREPARED) != 0)
			::waveInUnprepareHeader(input, &header, sizeof(header));
		::waveInClose(input);
		::CloseHandle(ready);

		if (!captured)
			return false;
		buffer.resize(header.dwBytesRecorded);
		chunk.sampleRate = sampleRate;
		chunk.channels = format.nChannels;
		chunk.bitsPerSample = format.wBitsPerSample;
		chunk.pcm.swap(buffer);
		status = ERROR_SUCCESS;
		return true;
	}
}
