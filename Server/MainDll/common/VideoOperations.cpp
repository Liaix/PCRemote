#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <vfw.h>

#include "VideoOperations.h"

#include <algorithm>

#pragma comment(lib, "vfw32.lib")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "ole32.lib")

namespace
{
	bool FindJpegEncoder(CLSID& encoder)
	{
		UINT count = 0;
		UINT bytes = 0;
		if (Gdiplus::GetImageEncodersSize(&count, &bytes) != Gdiplus::Ok ||
			count == 0 || bytes == 0)
			return false;
		std::vector<unsigned char> storage(bytes);
		Gdiplus::ImageCodecInfo* codecs =
			reinterpret_cast<Gdiplus::ImageCodecInfo*>(storage.data());
		if (Gdiplus::GetImageEncoders(count, bytes, codecs) != Gdiplus::Ok)
			return false;
		for (UINT index = 0; index < count; ++index)
		{
			if (codecs[index].MimeType != NULL &&
				::wcscmp(codecs[index].MimeType, L"image/jpeg") == 0)
			{
				encoder = codecs[index].Clsid;
				return true;
			}
		}
		return false;
	}

	bool CopyStream(IStream* stream, std::vector<unsigned char>& bytes)
	{
		HGLOBAL global = NULL;
		if (stream == NULL || ::GetHGlobalFromStream(stream, &global) != S_OK ||
			global == NULL)
			return false;
		const SIZE_T length = ::GlobalSize(global);
		const void* data = ::GlobalLock(global);
		if (data == NULL || length == 0 || length > MAXDWORD)
		{
			if (data != NULL) ::GlobalUnlock(global);
			return false;
		}
		bytes.assign(static_cast<const unsigned char*>(data),
			static_cast<const unsigned char*>(data) + length);
		::GlobalUnlock(global);
		return true;
	}
}

namespace pcremote
{
	class CameraCaptureSession::Impl
	{
	public:
		Impl() : window(NULL), event(NULL), device(MAXDWORD), width(0),
			height(0), ready(false), token(0), gdiReady(false)
		{
			event = ::CreateEventW(NULL, FALSE, FALSE, NULL);
			Gdiplus::GdiplusStartupInput input;
			gdiReady = Gdiplus::GdiplusStartup(&token, &input, NULL) ==
				Gdiplus::Ok;
		}

		~Impl()
		{
			Close();
			if (gdiReady) Gdiplus::GdiplusShutdown(token);
			if (event != NULL) ::CloseHandle(event);
		}

		static LRESULT CALLBACK FrameCallback(HWND window, LPVIDEOHDR header)
		{
			Impl* self = reinterpret_cast<Impl*>(capGetUserData(window));
			if (self != NULL && header != NULL && header->lpData != NULL &&
				header->dwBytesUsed > 0)
			{
				const unsigned char* begin =
					reinterpret_cast<const unsigned char*>(header->lpData);
				self->pixels.assign(begin, begin + header->dwBytesUsed);
				self->ready = true;
				::SetEvent(self->event);
			}
			return TRUE;
		}

		void Close()
		{
			if (window != NULL)
			{
				capSetCallbackOnFrame(window, NULL);
				capDriverDisconnect(window);
				::DestroyWindow(window);
				window = NULL;
			}
			format.clear();
			pixels.clear();
			device = MAXDWORD;
			width = height = 0;
			ready = false;
		}

		bool Open(DWORD requestedDevice, DWORD requestedWidth,
			DWORD requestedHeight, DWORD& status)
		{
			if (window != NULL && device == requestedDevice &&
				width == requestedWidth && height == requestedHeight)
				return true;
			Close();
			if (event == NULL || !gdiReady || requestedDevice > 9)
			{
				status = ERROR_NOT_SUPPORTED;
				return false;
			}
			char name[128] = {};
			char version[64] = {};
			if (!::capGetDriverDescriptionA(requestedDevice, name,
				_countof(name), version, _countof(version)))
			{
				status = ERROR_NOT_FOUND;
				return false;
			}
			window = ::capCreateCaptureWindowW(L"PCRemote Camera", WS_POPUP,
				0, 0, 1, 1, NULL, 0);
			if (window == NULL || !capDriverConnect(window, requestedDevice))
			{
				status = ERROR_OPEN_FAILED;
				Close();
				return false;
			}
			capSetUserData(window, this);
			capSetCallbackOnFrame(window, FrameCallback);
			capPreview(window, FALSE);
			capOverlay(window, FALSE);

			if (!ReadCurrentFormat())
			{
				status = ERROR_INVALID_DATA;
				Close();
				return false;
			}
			const std::vector<unsigned char> nativeFormat(format);
			std::vector<unsigned char> preferred(format);
			BITMAPINFOHEADER* header =
				reinterpret_cast<BITMAPINFOHEADER*>(preferred.data());
			header->biWidth = static_cast<LONG>(requestedWidth);
			header->biHeight = static_cast<LONG>(requestedHeight);
			header->biPlanes = 1;
			header->biBitCount = 24;
			header->biCompression = BI_RGB;
			header->biSizeImage = ((requestedWidth * 3 + 3) & ~3u) *
				requestedHeight;
			bool formatSelected = TrySetFormat(preferred);
			if (!formatSelected)
			{
				// Preserve the camera's compression (commonly MJPG/NV12/YUY2)
				// and ask only for the requested dimensions.
				std::vector<unsigned char> nativeRequested(nativeFormat);
				BITMAPINFOHEADER* nativeHeader =
					reinterpret_cast<BITMAPINFOHEADER*>(nativeRequested.data());
				nativeHeader->biWidth = static_cast<LONG>(requestedWidth);
				nativeHeader->biHeight = nativeHeader->biHeight < 0
					? -static_cast<LONG>(requestedHeight)
					: static_cast<LONG>(requestedHeight);
				nativeHeader->biSizeImage = 0;
				formatSelected = TrySetFormat(nativeRequested);
			}
			if (!formatSelected)
				format = nativeFormat;
			const BITMAPINFOHEADER* selected =
				reinterpret_cast<const BITMAPINFOHEADER*>(format.data());
			if (!IsSupportedFormat(selected))
			{
				status = ERROR_NOT_SUPPORTED;
				Close();
				return false;
			}
			device = requestedDevice;
			width = requestedWidth;
			height = requestedHeight;
			status = ERROR_SUCCESS;
			return true;
		}

		bool Encode(DWORD quality, VideoFrameData& frame, DWORD& status)
		{
			const BITMAPINFOHEADER* header = format.size() >=
				sizeof(BITMAPINFOHEADER) ?
				reinterpret_cast<const BITMAPINFOHEADER*>(format.data()) : NULL;
			const DWORD yuy2 = mmioFOURCC('Y', 'U', 'Y', '2');
			const DWORD uyvy = mmioFOURCC('U', 'Y', 'V', 'Y');
			const DWORD nv12 = mmioFOURCC('N', 'V', '1', '2');
			const DWORD i420 = mmioFOURCC('I', '4', '2', '0');
			const DWORD iyuv = mmioFOURCC('I', 'Y', 'U', 'V');
			const DWORD yv12 = mmioFOURCC('Y', 'V', '1', '2');
			const DWORD mjpg = mmioFOURCC('M', 'J', 'P', 'G');
			const DWORD jpeg = mmioFOURCC('J', 'P', 'E', 'G');
			const bool rgb = header != NULL && header->biCompression == BI_RGB &&
				(header->biBitCount == 24 || header->biBitCount == 32);
			const bool packedYuy2 = header != NULL &&
				header->biCompression == yuy2 && header->biBitCount == 16;
			const bool packedUyvy = header != NULL &&
				header->biCompression == uyvy;
			const bool planarNv12 = header != NULL &&
				header->biCompression == nv12;
			const bool planarI420 = header != NULL &&
				(header->biCompression == i420 || header->biCompression == iyuv);
			const bool planarYv12 = header != NULL &&
				header->biCompression == yv12;
			const bool compressedJpeg = header != NULL &&
				(header->biCompression == mjpg || header->biCompression == jpeg ||
				header->biCompression == BI_JPEG);
			if (header == NULL ||
				(!rgb && !packedYuy2 && !packedUyvy && !planarNv12 &&
					!planarI420 && !planarYv12 && !compressedJpeg) ||
				header->biWidth <= 0 || header->biHeight == 0)
			{
				status = ERROR_NOT_SUPPORTED;
				return false;
			}
			const UINT imageWidth = static_cast<UINT>(header->biWidth);
			const UINT imageHeight = static_cast<UINT>(
				header->biHeight < 0 ? -header->biHeight : header->biHeight);
			if (compressedJpeg)
			{
				size_t begin = 0;
				while (begin + 1 < pixels.size() &&
					!(pixels[begin] == 0xFF && pixels[begin + 1] == 0xD8))
					++begin;
				size_t end = pixels.size();
				while (end >= begin + 2 &&
					!(pixels[end - 2] == 0xFF && pixels[end - 1] == 0xD9))
					--end;
				if (begin + 4 > end)
				{
					status = ERROR_INVALID_DATA;
					return false;
				}
				frame.deviceIndex = device;
				frame.width = imageWidth;
				frame.height = imageHeight;
				frame.jpeg.assign(pixels.begin() + begin, pixels.begin() + end);
				status = ERROR_SUCCESS;
				return true;
			}
			const bool packedYuv = packedYuy2 || packedUyvy;
			const size_t sourceStride = packedYuv ?
				static_cast<size_t>(imageWidth) * 2 :
				(static_cast<size_t>(imageWidth) * header->biBitCount / 8 + 3) &
					~size_t(3);
			const size_t requiredBytes = planarNv12 || planarI420 || planarYv12
				? static_cast<size_t>(imageWidth) * imageHeight * 3 / 2
				: sourceStride * imageHeight;
			if (requiredBytes > pixels.size())
			{
				status = ERROR_INVALID_DATA;
				return false;
			}

			Gdiplus::Bitmap image(imageWidth, imageHeight,
				PixelFormat24bppRGB);
			Gdiplus::Rect bounds(0, 0, imageWidth, imageHeight);
			Gdiplus::BitmapData target = {};
			if (image.LockBits(&bounds, Gdiplus::ImageLockModeWrite,
				PixelFormat24bppRGB, &target) != Gdiplus::Ok)
			{
				status = ERROR_WRITE_FAULT;
				return false;
			}
			const auto clamp = [](int value) -> unsigned char
			{
				return static_cast<unsigned char>((std::max)(0,
					(std::min)(255, value)));
			};
			const auto writeYuvPixel = [&clamp](unsigned char* output,
				UINT at, int y, int u, int v)
			{
				const int c = (std::max)(0, y - 16);
				u -= 128;
				v -= 128;
				output[at * 3] = clamp((298 * c + 516 * u + 128) >> 8);
				output[at * 3 + 1] = clamp(
					(298 * c - 100 * u - 208 * v + 128) >> 8);
				output[at * 3 + 2] = clamp((298 * c + 409 * v + 128) >> 8);
			};
			for (UINT row = 0; row < imageHeight; ++row)
			{
				const UINT sourceRow = rgb && header->biHeight > 0 ?
					imageHeight - 1 - row : row;
				unsigned char* output = static_cast<unsigned char*>(target.Scan0) +
					static_cast<ptrdiff_t>(row) * target.Stride;
				const unsigned char* source = pixels.data() +
					sourceRow * sourceStride;
				if (header->biCompression == BI_RGB && header->biBitCount == 24)
					::CopyMemory(output, source, imageWidth * 3);
				else if (header->biCompression == BI_RGB)
				{
					for (UINT x = 0; x < imageWidth; ++x)
						::CopyMemory(output + x * 3, source + x * 4, 3);
				}
				else if (packedYuv)
				{
					for (UINT x = 0; x + 1 < imageWidth; x += 2)
					{
						const int y0 = source[x * 2 + (packedUyvy ? 1 : 0)];
						const int u = source[x * 2 + (packedUyvy ? 0 : 1)];
						const int y1 = source[x * 2 + (packedUyvy ? 3 : 2)];
						const int v = source[x * 2 + (packedUyvy ? 2 : 3)];
						writeYuvPixel(output, x, y0, u, v);
						writeYuvPixel(output, x + 1, y1, u, v);
					}
				}
				else
				{
					const size_t yPlaneBytes =
						static_cast<size_t>(imageWidth) * imageHeight;
					const unsigned char* yPlane = pixels.data();
					const unsigned char* firstChroma = yPlane + yPlaneBytes;
					const unsigned char* secondChroma = firstChroma +
						yPlaneBytes / 4;
					for (UINT x = 0; x < imageWidth; ++x)
					{
						const int y = yPlane[static_cast<size_t>(sourceRow) *
							imageWidth + x];
						int u = 128;
						int v = 128;
						if (planarNv12)
						{
							const size_t uv = yPlaneBytes +
								static_cast<size_t>(sourceRow / 2) * imageWidth +
								(x & ~1u);
							u = pixels[uv];
							v = pixels[uv + 1];
						}
						else
						{
							const size_t chroma = static_cast<size_t>(sourceRow / 2) *
								(imageWidth / 2) + x / 2;
							u = planarYv12 ? secondChroma[chroma] :
								firstChroma[chroma];
							v = planarYv12 ? firstChroma[chroma] :
								secondChroma[chroma];
						}
						writeYuvPixel(output, x, y, u, v);
					}
				}
			}
			image.UnlockBits(&target);

			CLSID encoder = {};
			IStream* stream = NULL;
			quality = (std::max<DWORD>)(20,
				(std::min<DWORD>)(quality, 95));
			Gdiplus::EncoderParameters parameters = {};
			parameters.Count = 1;
			parameters.Parameter[0].Guid = Gdiplus::EncoderQuality;
			parameters.Parameter[0].Type =
				Gdiplus::EncoderParameterValueTypeLong;
			parameters.Parameter[0].NumberOfValues = 1;
			ULONG encodedQuality = quality;
			parameters.Parameter[0].Value = &encodedQuality;
			const bool success = FindJpegEncoder(encoder) &&
				::CreateStreamOnHGlobal(NULL, TRUE, &stream) == S_OK &&
				image.Save(stream, &encoder, &parameters) == Gdiplus::Ok &&
				CopyStream(stream, frame.jpeg);
			if (stream != NULL) stream->Release();
			if (!success)
			{
				status = ERROR_GEN_FAILURE;
				return false;
			}
			frame.deviceIndex = device;
			frame.width = imageWidth;
			frame.height = imageHeight;
			status = ERROR_SUCCESS;
			return true;
		}

		bool Capture(DWORD requestedDevice, DWORD requestedWidth,
			DWORD requestedHeight, DWORD quality, VideoFrameData& frame,
			DWORD& status)
		{
			requestedWidth = requestedWidth == 0 ? 640 : requestedWidth;
			requestedHeight = requestedHeight == 0 ? 480 : requestedHeight;
			if (requestedWidth < 160 || requestedHeight < 120 ||
				requestedWidth > 1920 || requestedHeight > 1080)
			{
				status = ERROR_INVALID_PARAMETER;
				return false;
			}
			if (!Open(requestedDevice, requestedWidth, requestedHeight, status))
				return false;
			frame = {};
			ready = false;
			::ResetEvent(event);
			if (!capGrabFrameNoStop(window))
			{
				status = ERROR_READ_FAULT;
				return false;
			}
			if (!ready && ::WaitForSingleObject(event, 3000) != WAIT_OBJECT_0)
			{
				status = ERROR_TIMEOUT;
				return false;
			}
			return Encode(quality, frame, status);
		}

		bool ReadCurrentFormat()
		{
			const LRESULT length = ::SendMessage(window,
				WM_CAP_GET_VIDEOFORMAT, 0, 0);
			if (length < static_cast<LRESULT>(sizeof(BITMAPINFOHEADER)))
				return false;
			format.resize(static_cast<size_t>(length));
			return ::SendMessage(window, WM_CAP_GET_VIDEOFORMAT,
				static_cast<WPARAM>(format.size()),
				reinterpret_cast<LPARAM>(format.data())) != FALSE;
		}

		bool TrySetFormat(const std::vector<unsigned char>& candidate)
		{
			if (!::SendMessage(window, WM_CAP_SET_VIDEOFORMAT,
				static_cast<WPARAM>(candidate.size()),
				reinterpret_cast<LPARAM>(candidate.data())))
				return false;
			return ReadCurrentFormat();
		}

		static bool IsSupportedFormat(const BITMAPINFOHEADER* header)
		{
			if (header == NULL || header->biWidth <= 0 || header->biHeight == 0)
				return false;
			const DWORD compression = header->biCompression;
			return (compression == BI_RGB &&
				(header->biBitCount == 24 || header->biBitCount == 32)) ||
				compression == mmioFOURCC('Y', 'U', 'Y', '2') ||
				compression == mmioFOURCC('U', 'Y', 'V', 'Y') ||
				compression == mmioFOURCC('N', 'V', '1', '2') ||
				compression == mmioFOURCC('I', '4', '2', '0') ||
				compression == mmioFOURCC('I', 'Y', 'U', 'V') ||
				compression == mmioFOURCC('Y', 'V', '1', '2') ||
				compression == mmioFOURCC('M', 'J', 'P', 'G') ||
				compression == mmioFOURCC('J', 'P', 'E', 'G') ||
				compression == BI_JPEG;
		}

		HWND window;
		HANDLE event;
		DWORD device;
		DWORD width;
		DWORD height;
		bool ready;
		ULONG_PTR token;
		bool gdiReady;
		std::vector<unsigned char> format;
		std::vector<unsigned char> pixels;
	};

	CameraCaptureSession::CameraCaptureSession() : m_Impl(new Impl()) {}
	CameraCaptureSession::~CameraCaptureSession() = default;

	bool CameraCaptureSession::CaptureFrame(DWORD deviceIndex, DWORD width,
		DWORD height, DWORD jpegQuality, VideoFrameData& frame, DWORD& status)
	{
		return m_Impl->Capture(deviceIndex, width, height, jpegQuality, frame,
			status);
	}

	void CameraCaptureSession::Close()
	{
		m_Impl->Close();
	}
}
