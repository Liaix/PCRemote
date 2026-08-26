#pragma once

#include <Windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace pcremote
{
	struct DesktopDisplayInfo
	{
		DWORD displayId;
		LONG screenLeft;
		LONG screenTop;
		DWORD screenWidth;
		DWORD screenHeight;
		DWORD flags;
		std::wstring name;
	};

	struct DesktopFrameData
	{
		LONG screenLeft;
		LONG screenTop;
		DWORD screenWidth;
		DWORD screenHeight;
		DWORD captureBackend;
		DWORD flags;
		std::vector<unsigned char> jpeg;
	};

	class DesktopCaptureSession
	{
	public:
		DesktopCaptureSession();
		~DesktopCaptureSession();
		void Reset();

	private:
		DesktopCaptureSession(const DesktopCaptureSession&);
		DesktopCaptureSession& operator=(const DesktopCaptureSession&);
		void* implementation_;

		friend bool CaptureDesktopJpeg(DWORD, DWORD, DWORD, bool, bool,
			DesktopCaptureSession&, DesktopFrameData&, DWORD&);
		friend bool EncodeDesktopPixels(const std::vector<unsigned char>&,
			LONG, LONG, DWORD, DWORD, DWORD, DWORD, DWORD, bool, bool,
			DesktopCaptureSession&, DesktopFrameData&, DWORD&);
	};

	class BackgroundDesktopSession
	{
	public:
		BackgroundDesktopSession();
		~BackgroundDesktopSession();
		bool Start(DWORD& status);
		void Stop();
		bool IsActive() const;
		DWORD StatusFlags() const;
		std::wstring DesktopName() const;
		bool Capture(DWORD quality, DWORD displayId, bool includeCursor,
			bool forceKeyFrame, DesktopFrameData& frame, DWORD& status);
		bool ApplyInput(std::uint32_t inputType, LONG x, LONG y, LONG data,
			DWORD& status);
		bool Launch(std::uint32_t application, DWORD& status);

	private:
		BackgroundDesktopSession(const BackgroundDesktopSession&);
		BackgroundDesktopSession& operator=(const BackgroundDesktopSession&);
		void* implementation_;
	};

	bool EnumerateDesktopDisplays(std::vector<DesktopDisplayInfo>& displays,
		DWORD& status);
	bool CaptureDesktopJpeg(DWORD quality, DWORD displayId,
		DWORD requestedBackend, bool includeCursor, bool forceKeyFrame,
		DesktopCaptureSession& session, DesktopFrameData& frame, DWORD& status);
	bool EncodeDesktopPixels(const std::vector<unsigned char>& pixels,
		LONG left, LONG top, DWORD width, DWORD height, DWORD quality,
		DWORD displayId, DWORD captureBackend, bool includeCursor,
		bool forceKeyFrame, DesktopCaptureSession& session,
		DesktopFrameData& frame, DWORD& status);
	bool ApplyDesktopInput(std::uint32_t inputType, LONG x, LONG y,
		LONG data, DWORD& status);
	bool GetDesktopClipboardText(std::wstring& text, DWORD& status);
	bool SetDesktopClipboardText(const std::wstring& text, DWORD& status);
	bool ApplyDesktopSessionOptions(DWORD flags, DWORD inputWatchdogMilliseconds,
		DWORD& status);
	void ResetDesktopSessionOptions();
}
