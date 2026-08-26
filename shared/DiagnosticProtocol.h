#pragma once

#include <cstdint>

namespace pcremote_diag
{
	constexpr std::uint32_t kMagic = 0x47414944; // "DIAG" in little endian.
	constexpr std::uint16_t kVersion = 1;
	constexpr std::uint32_t kMaxPayloadLength = 1024 * 1024;

	enum class PacketType : std::uint16_t
	{
		Request = 1,
		Response = 2
	};

	enum class Command : std::uint32_t
	{
		WhoAmI = 1,
		IpConfig = 2,
		Shell = 3,
		ProcessList = 4,
		ProcessTerminate = 5,
		WindowList = 6,
		WindowShow = 7,
		WindowHide = 8,
		WindowClose = 9,
		ServiceList = 10,
		ServiceStart = 11,
		ServiceStop = 12,
		RegistryList = 13,
		RegistryCreateKey = 14,
		RegistryDeleteKey = 15,
		RegistrySetValue = 16,
		RegistryDeleteValue = 17,
		FileListDrives = 18,
		FileListDirectory = 19,
		FileCreateDirectory = 20,
		FileDelete = 21,
		FileRename = 22,
		FileRead = 23,
		FileWrite = 24,
		DesktopFrame = 25,
		DesktopInput = 26,
		DesktopDisplayList = 27,
		DesktopClipboardGet = 28,
		DesktopClipboardSet = 29,
		DesktopSessionOptions = 30,
		AudioCapture = 31,
		VideoFrame = 32,
		SystemInfo = 33,
		KeyboardLogStart = 34,
		KeyboardLogStop = 35,
		KeyboardLogRead = 36,
		KeyboardLogClear = 37,
		ClientSummary = 38,
		BackgroundSessionStart = 39,
		BackgroundSessionStop = 40,
		BackgroundSessionStatus = 41,
		BackgroundFrame = 42,
		BackgroundInput = 43,
		BackgroundDisplayList = 44,
		BackgroundClipboardGet = 45,
		BackgroundClipboardSet = 46,
		BackgroundLaunch = 47
	};

	enum class DesktopCaptureBackend : std::uint32_t
	{
		Automatic = 0,
		Gdi = 1,
		Dxgi = 2
	};

	enum class DesktopInputType : std::uint32_t
	{
		MouseMove = 1,
		MouseLeftDown = 2,
		MouseLeftUp = 3,
		MouseRightDown = 4,
		MouseRightUp = 5,
		MouseWheel = 6,
		KeyDown = 7,
		KeyUp = 8
	};

	enum class RegistryRoot : std::uint32_t
	{
		ClassesRoot = 1,
		CurrentUser = 2,
		LocalMachine = 3,
		Users = 4,
		CurrentConfig = 5
	};

#pragma pack(push, 1)
	struct PacketHeader
	{
		std::uint32_t magic;
		std::uint16_t version;
		std::uint16_t type;
		std::uint32_t requestId;
		std::uint32_t command;
		std::uint32_t payloadLength;
		std::uint32_t status;
	};

	struct ProcessEntryHeader
	{
		std::uint32_t processId;
		std::uint32_t nameLength;
		std::uint32_t pathLength;
	};

	struct WindowEntryHeader
	{
		std::uint64_t windowHandle;
		std::uint32_t processId;
		std::uint32_t flags;
		std::uint32_t titleLength;
		std::uint32_t processNameLength;
	};

	struct ServiceEntryHeader
	{
		std::uint32_t currentState;
		std::uint32_t processId;
		std::uint32_t serviceType;
		std::uint32_t nameLength;
		std::uint32_t displayNameLength;
	};

	struct RegistryKeyRequestHeader
	{
		std::uint32_t root;
		std::uint32_t pathLength;
	};

	struct RegistryValueRequestHeader
	{
		std::uint32_t root;
		std::uint32_t valueType;
		std::uint32_t pathLength;
		std::uint32_t nameLength;
		std::uint32_t dataLength;
	};

	struct RegistryListHeader
	{
		std::uint32_t subKeyCount;
		std::uint32_t valueCount;
	};

	struct RegistrySubKeyEntryHeader
	{
		std::uint32_t nameLength;
	};

	struct RegistryValueEntryHeader
	{
		std::uint32_t valueType;
		std::uint32_t nameLength;
		std::uint32_t dataLength;
	};

	struct FilePathRequestHeader
	{
		std::uint32_t pathLength;
	};

	struct FileRenameRequestHeader
	{
		std::uint32_t sourceLength;
		std::uint32_t destinationLength;
	};

	struct DriveEntryHeader
	{
		std::uint32_t driveType;
		std::uint64_t totalBytes;
		std::uint64_t freeBytes;
		std::uint32_t nameLength;
	};

	struct FileEntryHeader
	{
		std::uint32_t attributes;
		std::uint64_t size;
		std::uint64_t lastWriteTime;
		std::uint32_t nameLength;
	};

	struct FileReadRequestHeader
	{
		std::uint64_t offset;
		std::uint32_t maximumLength;
		std::uint32_t pathLength;
	};

	struct FileReadResponseHeader
	{
		std::uint64_t totalSize;
		std::uint64_t offset;
		std::uint32_t dataLength;
		std::uint32_t flags;
	};

	struct FileWriteRequestHeader
	{
		std::uint64_t totalSize;
		std::uint64_t offset;
		std::uint32_t dataLength;
		std::uint32_t flags;
		std::uint32_t pathLength;
	};

	struct FileWriteResponseHeader
	{
		std::uint64_t nextOffset;
		std::uint64_t totalSize;
	};

	struct DesktopFrameRequestHeader
	{
		std::uint64_t frameId;
		std::uint64_t offset;
		std::uint32_t maximumLength;
		std::uint32_t jpegQuality;
		std::uint32_t displayId;
		std::uint32_t captureBackend;
		std::uint32_t flags;
	};

	struct DesktopFrameResponseHeader
	{
		std::uint64_t frameId;
		std::uint64_t totalSize;
		std::uint64_t offset;
		std::int32_t screenLeft;
		std::int32_t screenTop;
		std::uint32_t screenWidth;
		std::uint32_t screenHeight;
		std::uint32_t dataLength;
		std::uint32_t flags;
		std::uint32_t captureBackend;
	};

	// A delta frame contains a small header followed by rectCount records.
	// Each record is immediately followed by its independently encoded JPEG.
	// Rectangle coordinates are relative to the captured desktop image.
	struct DesktopDeltaFrameHeader
	{
		std::uint32_t rectCount;
	};

	struct DesktopDeltaRectHeader
	{
		std::int32_t left;
		std::int32_t top;
		std::uint32_t width;
		std::uint32_t height;
		std::uint32_t dataLength;
	};

	struct DesktopDisplayEntryHeader
	{
		std::uint32_t displayId;
		std::int32_t screenLeft;
		std::int32_t screenTop;
		std::uint32_t screenWidth;
		std::uint32_t screenHeight;
		std::uint32_t flags;
		std::uint32_t nameLength;
	};

	struct DesktopSessionOptionsHeader
	{
		std::uint32_t flags;
		std::uint32_t inputWatchdogMilliseconds;
	};

	struct DesktopInputHeader
	{
		std::uint32_t inputType;
		std::uint32_t flags;
		std::int32_t x;
		std::int32_t y;
		std::int32_t data;
	};

	struct BackgroundSessionHeader
	{
		std::uint32_t flags;
		std::uint32_t reserved;
	};

	struct BackgroundSessionStatusHeader
	{
		std::uint32_t flags;
		std::uint32_t desktopNameLength;
	};

	struct BackgroundLaunchHeader
	{
		std::uint32_t application;
		std::uint32_t flags;
	};

	struct AudioCaptureRequestHeader
	{
		std::uint32_t sampleRate;
		std::uint32_t milliseconds;
	};

	struct AudioCaptureResponseHeader
	{
		std::uint32_t sampleRate;
		std::uint16_t channels;
		std::uint16_t bitsPerSample;
		std::uint32_t dataLength;
	};

	struct VideoFrameRequestHeader
	{
		std::uint32_t deviceIndex;
		std::uint32_t width;
		std::uint32_t height;
		std::uint32_t jpegQuality;
	};

	struct VideoFrameResponseHeader
	{
		std::uint32_t deviceIndex;
		std::uint32_t width;
		std::uint32_t height;
		std::uint32_t dataLength;
	};

	struct ClientSummaryHeader
	{
		std::uint32_t appVersionMajor;
		std::uint32_t appVersionMinor;
		std::uint32_t osMajor;
		std::uint32_t osMinor;
		std::uint32_t osBuild;
		std::uint32_t processorArchitecture;
		std::uint32_t processorCount;
		std::uint32_t cpuMHz;
		std::uint64_t totalMemoryBytes;
		std::uint64_t totalDiskBytes;
		std::uint64_t networkBitsPerSecond;
		std::uint32_t flags;
		std::uint32_t computerNameLength;
		std::uint32_t userNameLength;
	};
#pragma pack(pop)

	constexpr std::uint32_t kFileTransferChunkLength = 256 * 1024;
	constexpr std::uint32_t kFileTransferFirst = 0x00000001;
	constexpr std::uint32_t kFileTransferLast = 0x00000002;
	constexpr std::uint32_t kDesktopFrameLast = 0x00000001;
	constexpr std::uint32_t kDesktopFrameIncludeCursor = 0x00000002;
	// In a request this asks the server to reset the delta chain.  In a
	// response it marks a complete JPEG key frame.
	constexpr std::uint32_t kDesktopFrameKeyFrame = 0x00000004;
	constexpr std::uint32_t kDesktopFrameDelta = 0x00000008;
	constexpr std::uint32_t kDesktopDisplayPrimary = 0x00000001;
	constexpr std::uint32_t kDesktopSessionPrivacyScreen = 0x00000001;
	constexpr std::uint32_t kDesktopSessionBlockLocalInput = 0x00000002;
	constexpr std::uint32_t kBackgroundSessionActive = 0x00000001;
	constexpr std::uint32_t kBackgroundSessionConsentGranted = 0x00000002;
	constexpr std::uint32_t kBackgroundSessionLocalIndicator = 0x00000004;
	constexpr std::uint32_t kBackgroundLaunchExplorer = 1;
	constexpr std::uint32_t kBackgroundLaunchNotepad = 2;
	constexpr std::uint32_t kBackgroundLaunchCalculator = 3;
	constexpr std::uint32_t kBackgroundLaunchEdgePrivate = 4;
	constexpr std::uint32_t kBackgroundLaunchChromeGuest = 5;
	constexpr std::uint32_t kClientSummaryHasCamera = 0x00000001;

	inline PacketHeader MakeHeader(PacketType type, std::uint32_t requestId,
		Command command, std::uint32_t payloadLength = 0,
		std::uint32_t status = 0)
	{
		PacketHeader header = {};
		header.magic = kMagic;
		header.version = kVersion;
		header.type = static_cast<std::uint16_t>(type);
		header.requestId = requestId;
		header.command = static_cast<std::uint32_t>(command);
		header.payloadLength = payloadLength;
		header.status = status;
		return header;
	}

	inline bool IsValid(const PacketHeader& header)
	{
		return header.magic == kMagic && header.version == kVersion &&
			header.payloadLength <= kMaxPayloadLength;
	}
}
