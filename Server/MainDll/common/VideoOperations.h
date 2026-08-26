#pragma once

#include <Windows.h>

#include <memory>
#include <vector>

namespace pcremote
{
	struct VideoFrameData
	{
		DWORD deviceIndex;
		DWORD width;
		DWORD height;
		std::vector<unsigned char> jpeg;
	};

	class CameraCaptureSession
	{
	public:
		CameraCaptureSession();
		~CameraCaptureSession();
		bool CaptureFrame(DWORD deviceIndex, DWORD width, DWORD height,
			DWORD jpegQuality, VideoFrameData& frame, DWORD& status);
		void Close();

	private:
		class Impl;
		std::unique_ptr<Impl> m_Impl;
		CameraCaptureSession(const CameraCaptureSession&) = delete;
		CameraCaptureSession& operator=(const CameraCaptureSession&) = delete;
	};
}
