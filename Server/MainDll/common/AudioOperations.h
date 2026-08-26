#pragma once

#include <Windows.h>

#include <vector>

namespace pcremote
{
	struct AudioChunk
	{
		DWORD sampleRate;
		WORD channels;
		WORD bitsPerSample;
		std::vector<unsigned char> pcm;
	};

	bool CaptureAudioChunk(DWORD sampleRate, DWORD milliseconds,
		AudioChunk& chunk, DWORD& status);
}
