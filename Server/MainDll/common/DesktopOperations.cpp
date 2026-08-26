#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <d3d11.h>
#include <dxgi1_2.h>

#include "DesktopOperations.h"
#include "../../../shared/DiagnosticProtocol.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <map>
#include <mutex>
#include <cwchar>
#include <string>
#include <vector>

namespace
{
	class GdiPlusRuntime
	{
	public:
		GdiPlusRuntime() : token(0), ready(false)
		{
			Gdiplus::GdiplusStartupInput input;
			ready = Gdiplus::GdiplusStartup(&token, &input, NULL) ==
				Gdiplus::Ok;
		}
		~GdiPlusRuntime()
		{
			if (ready)
				Gdiplus::GdiplusShutdown(token);
		}
		ULONG_PTR token;
		bool ready;
	};

	GdiPlusRuntime& Runtime()
	{
		static GdiPlusRuntime runtime;
		return runtime;
	}

	bool FindJpegEncoder(CLSID& encoder)
	{
		UINT count = 0;
		UINT bytes = 0;
		if (Gdiplus::GetImageEncodersSize(&count, &bytes) != Gdiplus::Ok ||
			count == 0 || bytes == 0)
			return false;
		std::vector<unsigned char> buffer(bytes);
		Gdiplus::ImageCodecInfo* codecs =
			reinterpret_cast<Gdiplus::ImageCodecInfo*>(buffer.data());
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

	bool SendSingleInput(INPUT& input, DWORD& status)
	{
		if (::SendInput(1, &input, sizeof(input)) == 1)
		{
			status = ERROR_SUCCESS;
			return true;
		}
		status = ::GetLastError();
		if (status == ERROR_SUCCESS)
			status = ERROR_ACCESS_DENIED;
		return false;
	}

	std::atomic<LONG> g_InputBlockGeneration(0);
	std::mutex g_PrivacyMutex;
	HANDLE g_PrivacyThread = NULL;
	DWORD g_PrivacyThreadId = 0;
	struct InputBlockWatchdogData
	{
		DWORD milliseconds;
		LONG generation;
	};

	DWORD WINAPI InputBlockWatchdog(void* value)
	{
		InputBlockWatchdogData* data =
			static_cast<InputBlockWatchdogData*>(value);
		if (data == NULL) return 0;
		const DWORD milliseconds = data->milliseconds;
		const LONG generation = data->generation;
		delete data;
		::Sleep(milliseconds);
		if (g_InputBlockGeneration.load() == generation)
		{
			::BlockInput(FALSE);
			++g_InputBlockGeneration;
		}
		return 0;
	}

	struct PrivacyThreadStart
	{
		HANDLE readyEvent;
		bool success;
	};

	struct PrivacyWindowContext
	{
		std::vector<HWND>* windows;
		bool success;
	};

	BOOL CALLBACK CreatePrivacyWindow(HMONITOR, HDC, LPRECT rect,
		LPARAM value)
	{
		PrivacyWindowContext* context =
			reinterpret_cast<PrivacyWindowContext*>(value);
		if (context == NULL || rect == NULL) return FALSE;
		HWND window = ::CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW |
			WS_EX_NOACTIVATE, L"STATIC", L"PCRemote 隐私屏幕",
			WS_POPUP | SS_BLACKRECT, rect->left, rect->top,
			rect->right - rect->left, rect->bottom - rect->top, NULL, NULL,
			::GetModuleHandleW(NULL), NULL);
		if (window == NULL || !::SetWindowDisplayAffinity(window, 0x00000011))
		{
			if (window != NULL) ::DestroyWindow(window);
			context->success = false;
			return FALSE;
		}
		::SetWindowPos(window, HWND_TOPMOST, rect->left, rect->top,
			rect->right - rect->left, rect->bottom - rect->top,
			SWP_NOACTIVATE | SWP_SHOWWINDOW);
		context->windows->push_back(window);
		return TRUE;
	}

	DWORD WINAPI PrivacyScreenThread(void* value)
	{
		PrivacyThreadStart* start = static_cast<PrivacyThreadStart*>(value);
		MSG message = {};
		::PeekMessageW(&message, NULL, WM_USER, WM_USER, PM_NOREMOVE);
		std::vector<HWND> windows;
		PrivacyWindowContext context = { &windows, true };
		if (!::EnumDisplayMonitors(NULL, NULL, CreatePrivacyWindow,
			reinterpret_cast<LPARAM>(&context)) || windows.empty())
			context.success = false;
		if (!context.success)
		{
			for (HWND window : windows) ::DestroyWindow(window);
			windows.clear();
		}
		start->success = context.success;
		::SetEvent(start->readyEvent);
		if (!context.success) return 1;
		while (::GetMessageW(&message, NULL, 0, 0) > 0)
		{
			::TranslateMessage(&message);
			::DispatchMessageW(&message);
		}
		for (HWND window : windows) ::DestroyWindow(window);
		return 0;
	}

	bool SetPrivacyScreen(bool enabled, DWORD& status)
	{
		std::lock_guard<std::mutex> lock(g_PrivacyMutex);
		if (!enabled)
		{
			if (g_PrivacyThread != NULL)
			{
				::PostThreadMessageW(g_PrivacyThreadId, WM_QUIT, 0, 0);
				::WaitForSingleObject(g_PrivacyThread, 3000);
				::CloseHandle(g_PrivacyThread);
				g_PrivacyThread = NULL;
				g_PrivacyThreadId = 0;
			}
			status = ERROR_SUCCESS;
			return true;
		}
		if (g_PrivacyThread != NULL)
		{
			status = ERROR_SUCCESS;
			return true;
		}
		HANDLE ready = ::CreateEventW(NULL, TRUE, FALSE, NULL);
		if (ready == NULL) { status = ::GetLastError(); return false; }
		PrivacyThreadStart* start = new PrivacyThreadStart();
		start->readyEvent = ready;
		start->success = false;
		g_PrivacyThread = ::CreateThread(NULL, 0, PrivacyScreenThread,
			start, 0, &g_PrivacyThreadId);
		if (g_PrivacyThread == NULL)
		{
			status = ::GetLastError();
			delete start;
			::CloseHandle(ready);
			return false;
		}
		const DWORD wait = ::WaitForSingleObject(ready, 5000);
		const bool started = wait == WAIT_OBJECT_0 && start->success;
		::CloseHandle(ready);
		if (!started)
		{
			::PostThreadMessageW(g_PrivacyThreadId, WM_QUIT, 0, 0);
			const DWORD stopped = ::WaitForSingleObject(g_PrivacyThread, 3000);
			::CloseHandle(g_PrivacyThread);
			g_PrivacyThread = NULL;
			g_PrivacyThreadId = 0;
			if (stopped == WAIT_OBJECT_0) delete start;
			status = ERROR_NOT_SUPPORTED;
			return false;
		}
		delete start;
		status = ERROR_SUCCESS;
		return true;
	}

	struct DisplayEnumerationContext
	{
		std::vector<pcremote::DesktopDisplayInfo>* displays;
	};

	BOOL CALLBACK EnumerateDisplayMonitor(HMONITOR monitor, HDC, LPRECT rect,
		LPARAM contextValue)
	{
		DisplayEnumerationContext* context =
			reinterpret_cast<DisplayEnumerationContext*>(contextValue);
		if (context == NULL || context->displays == NULL || rect == NULL)
			return FALSE;
		MONITORINFOEXW info = {};
		info.cbSize = sizeof(info);
		if (!::GetMonitorInfoW(monitor, &info))
			return TRUE;
		pcremote::DesktopDisplayInfo display = {};
		display.displayId = static_cast<DWORD>(context->displays->size() + 1);
		display.screenLeft = rect->left;
		display.screenTop = rect->top;
		display.screenWidth = static_cast<DWORD>(rect->right - rect->left);
		display.screenHeight = static_cast<DWORD>(rect->bottom - rect->top);
		display.flags = (info.dwFlags & MONITORINFOF_PRIMARY) != 0 ?
			pcremote_diag::kDesktopDisplayPrimary : 0;
		display.name = info.szDevice;
		context->displays->push_back(display);
		return TRUE;
	}

	bool ResolveCaptureRectangle(DWORD displayId, LONG& left, LONG& top,
		int& width, int& height, DWORD& status)
	{
		if (displayId == 0)
		{
			left = ::GetSystemMetrics(SM_XVIRTUALSCREEN);
			top = ::GetSystemMetrics(SM_YVIRTUALSCREEN);
			width = ::GetSystemMetrics(SM_CXVIRTUALSCREEN);
			height = ::GetSystemMetrics(SM_CYVIRTUALSCREEN);
			if (width > 0 && height > 0)
			{
				status = ERROR_SUCCESS;
				return true;
			}
			status = ERROR_INVALID_DATA;
			return false;
		}
		std::vector<pcremote::DesktopDisplayInfo> displays;
		DisplayEnumerationContext context = { &displays };
		if (!::EnumDisplayMonitors(NULL, NULL, EnumerateDisplayMonitor,
			reinterpret_cast<LPARAM>(&context)))
		{
			status = ::GetLastError();
			return false;
		}
		for (const pcremote::DesktopDisplayInfo& display : displays)
		{
			if (display.displayId == displayId)
			{
				left = display.screenLeft;
				top = display.screenTop;
				width = static_cast<int>(display.screenWidth);
				height = static_cast<int>(display.screenHeight);
				status = ERROR_SUCCESS;
				return true;
			}
		}
		status = ERROR_NOT_FOUND;
		return false;
	}

	void DrawCapturedCursor(HDC memory, LONG left, LONG top)
	{
		CURSORINFO cursor = {};
		cursor.cbSize = sizeof(cursor);
		if (!::GetCursorInfo(&cursor) ||
			(cursor.flags & CURSOR_SHOWING) == 0 || cursor.hCursor == NULL)
			return;
		ICONINFO icon = {};
		if (!::GetIconInfo(cursor.hCursor, &icon))
			return;
		const int x = cursor.ptScreenPos.x - left -
			static_cast<int>(icon.xHotspot);
		const int y = cursor.ptScreenPos.y - top -
			static_cast<int>(icon.yHotspot);
		::DrawIconEx(memory, x, y, cursor.hCursor, 0, 0, 0, NULL,
			DI_NORMAL);
		if (icon.hbmColor != NULL) ::DeleteObject(icon.hbmColor);
		if (icon.hbmMask != NULL) ::DeleteObject(icon.hbmMask);
	}

	struct MonitorLookupContext
	{
		DWORD wantedId;
		DWORD currentId;
		HMONITOR result;
	};

	BOOL CALLBACK FindDisplayMonitor(HMONITOR monitor, HDC, LPRECT, LPARAM value)
	{
		MonitorLookupContext* context =
			reinterpret_cast<MonitorLookupContext*>(value);
		++context->currentId;
		if (context->currentId == context->wantedId)
		{
			context->result = monitor;
			return FALSE;
		}
		return TRUE;
	}

	bool CaptureDxgiBitmap(DWORD displayId, bool includeCursor, HBITMAP& bitmap,
		LONG& left, LONG& top, int& width, int& height, DWORD& status)
	{
		bitmap = NULL;
		std::vector<pcremote::DesktopDisplayInfo> displays;
		DisplayEnumerationContext enumeration = { &displays };
		::EnumDisplayMonitors(NULL, NULL, EnumerateDisplayMonitor,
			reinterpret_cast<LPARAM>(&enumeration));
		if (displays.empty()) { status = ERROR_NOT_FOUND; return false; }
		if (displayId == 0)
		{
			if (displays.size() != 1)
			{
				status = ERROR_NOT_SUPPORTED;
				return false;
			}
			displayId = displays[0].displayId;
		}
		MonitorLookupContext lookup = { displayId, 0, NULL };
		::EnumDisplayMonitors(NULL, NULL, FindDisplayMonitor,
			reinterpret_cast<LPARAM>(&lookup));
		if (lookup.result == NULL) { status = ERROR_NOT_FOUND; return false; }

		IDXGIFactory1* factory = NULL;
		HRESULT hr = ::CreateDXGIFactory1(__uuidof(IDXGIFactory1),
			reinterpret_cast<void**>(&factory));
		IDXGIAdapter1* matchedAdapter = NULL;
		IDXGIOutput* matchedOutput = NULL;
		if (SUCCEEDED(hr))
		{
			for (UINT adapterIndex = 0; ; ++adapterIndex)
			{
				IDXGIAdapter1* adapter = NULL;
				if (factory->EnumAdapters1(adapterIndex, &adapter) ==
					DXGI_ERROR_NOT_FOUND) break;
				for (UINT outputIndex = 0; ; ++outputIndex)
				{
					IDXGIOutput* output = NULL;
					if (adapter->EnumOutputs(outputIndex, &output) ==
						DXGI_ERROR_NOT_FOUND) break;
					DXGI_OUTPUT_DESC description = {};
					if (SUCCEEDED(output->GetDesc(&description)) &&
						description.Monitor == lookup.result)
					{
						matchedAdapter = adapter;
						matchedAdapter->AddRef();
						matchedOutput = output;
						break;
					}
					output->Release();
				}
				adapter->Release();
				if (matchedOutput != NULL) break;
			}
		}
		if (factory != NULL) factory->Release();
		if (matchedAdapter == NULL || matchedOutput == NULL)
		{
			if (matchedAdapter != NULL) matchedAdapter->Release();
			if (matchedOutput != NULL) matchedOutput->Release();
			status = ERROR_NOT_FOUND;
			return false;
		}

		ID3D11Device* device = NULL;
		ID3D11DeviceContext* deviceContext = NULL;
		D3D_FEATURE_LEVEL featureLevel = D3D_FEATURE_LEVEL_11_0;
		hr = ::D3D11CreateDevice(matchedAdapter, D3D_DRIVER_TYPE_UNKNOWN,
			NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT, NULL, 0,
			D3D11_SDK_VERSION, &device, &featureLevel, &deviceContext);
		IDXGIOutput1* output1 = NULL;
		IDXGIOutputDuplication* duplication = NULL;
		if (SUCCEEDED(hr)) hr = matchedOutput->QueryInterface(
			__uuidof(IDXGIOutput1), reinterpret_cast<void**>(&output1));
		if (SUCCEEDED(hr)) hr = output1->DuplicateOutput(device, &duplication);
		matchedAdapter->Release();
		matchedOutput->Release();
		if (output1 != NULL) output1->Release();
		if (FAILED(hr) || duplication == NULL)
		{
			if (deviceContext != NULL) deviceContext->Release();
			if (device != NULL) device->Release();
			status = HRESULT_CODE(hr) != 0 ? HRESULT_CODE(hr) :
				ERROR_NOT_SUPPORTED;
			return false;
		}

		DXGI_OUTDUPL_FRAME_INFO frameInfo = {};
		IDXGIResource* resource = NULL;
		hr = duplication->AcquireNextFrame(500, &frameInfo, &resource);
		const bool frameAcquired = SUCCEEDED(hr);
		ID3D11Texture2D* source = NULL;
		ID3D11Texture2D* staging = NULL;
		D3D11_MAPPED_SUBRESOURCE mapped = {};
		bool mappedReady = false;
		if (SUCCEEDED(hr)) hr = resource->QueryInterface(__uuidof(ID3D11Texture2D),
			reinterpret_cast<void**>(&source));
		D3D11_TEXTURE2D_DESC description = {};
		if (SUCCEEDED(hr))
		{
			source->GetDesc(&description);
			D3D11_TEXTURE2D_DESC stagingDescription = description;
			stagingDescription.BindFlags = 0;
			stagingDescription.MiscFlags = 0;
			stagingDescription.Usage = D3D11_USAGE_STAGING;
			stagingDescription.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			hr = device->CreateTexture2D(&stagingDescription, NULL, &staging);
		}
		if (SUCCEEDED(hr))
		{
			deviceContext->CopyResource(staging, source);
			hr = deviceContext->Map(staging, 0, D3D11_MAP_READ, 0, &mapped);
			mappedReady = SUCCEEDED(hr);
		}
		bool visiblePixels = false;
		if (mappedReady)
		{
			const UINT stepX = (std::max<UINT>)(1, description.Width / 48);
			const UINT stepY = (std::max<UINT>)(1, description.Height / 32);
			for (UINT y = 0; y < description.Height && !visiblePixels; y += stepY)
			{
				const unsigned char* row =
					static_cast<const unsigned char*>(mapped.pData) +
					y * mapped.RowPitch;
				for (UINT x = 0; x < description.Width; x += stepX)
				{
					const unsigned char* pixel = row + x * 4;
					if (static_cast<UINT>(pixel[0]) + pixel[1] + pixel[2] > 24)
					{
						visiblePixels = true;
						break;
					}
				}
			}
		}
		if (mappedReady && visiblePixels)
		{
			BITMAPINFO info = {};
			info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
			info.bmiHeader.biWidth = static_cast<LONG>(description.Width);
			info.bmiHeader.biHeight = -static_cast<LONG>(description.Height);
			info.bmiHeader.biPlanes = 1;
			info.bmiHeader.biBitCount = 32;
			info.bmiHeader.biCompression = BI_RGB;
			void* target = NULL;
			HDC screen = ::GetDC(NULL);
			bitmap = ::CreateDIBSection(screen, &info, DIB_RGB_COLORS,
				&target, NULL, 0);
			::ReleaseDC(NULL, screen);
			if (bitmap != NULL && target != NULL)
			{
				const size_t rowBytes = static_cast<size_t>(description.Width) * 4;
				for (UINT row = 0; row < description.Height; ++row)
					::CopyMemory(static_cast<unsigned char*>(target) + row * rowBytes,
						static_cast<const unsigned char*>(mapped.pData) +
						row * mapped.RowPitch, rowBytes);
			}
		}
		if (mappedReady) deviceContext->Unmap(staging, 0);
		if (staging != NULL) staging->Release();
		if (source != NULL) source->Release();
		if (resource != NULL) resource->Release();
		if (frameAcquired) duplication->ReleaseFrame();
		duplication->Release();
		deviceContext->Release();
		device->Release();
		if (bitmap == NULL)
		{
			status = mappedReady && !visiblePixels ? ERROR_INVALID_DATA :
				FAILED(hr) && HRESULT_CODE(hr) != 0 ? HRESULT_CODE(hr) :
				ERROR_GEN_FAILURE;
			return false;
		}
		MONITORINFO info = {};
		info.cbSize = sizeof(info);
		::GetMonitorInfoW(lookup.result, &info);
		left = info.rcMonitor.left;
		top = info.rcMonitor.top;
		width = info.rcMonitor.right - info.rcMonitor.left;
		height = info.rcMonitor.bottom - info.rcMonitor.top;
		if (includeCursor)
		{
			HDC memory = ::CreateCompatibleDC(NULL);
			HGDIOBJ previous = ::SelectObject(memory, bitmap);
			DrawCapturedCursor(memory, left, top);
			::SelectObject(memory, previous);
			::DeleteDC(memory);
		}
		status = ERROR_SUCCESS;
		return true;
	}

	struct DesktopCaptureState
	{
		std::vector<unsigned char> previousPixels;
		DWORD quality;
		DWORD displayId;
		DWORD requestedBackend;
		DWORD actualBackend;
		bool includeCursor;
		LONG screenLeft;
		LONG screenTop;
		DWORD screenWidth;
		DWORD screenHeight;

		DesktopCaptureState() : quality(0), displayId(MAXDWORD),
			requestedBackend(MAXDWORD), actualBackend(0), includeCursor(false),
			screenLeft(0), screenTop(0), screenWidth(0), screenHeight(0)
		{
		}

		void Reset()
		{
			previousPixels.clear();
			quality = 0;
			displayId = MAXDWORD;
			requestedBackend = MAXDWORD;
			actualBackend = 0;
			screenLeft = 0;
			screenTop = 0;
			screenWidth = 0;
			screenHeight = 0;
		}
	};

	struct ChangedRectangle
	{
		LONG left;
		LONG top;
		LONG right;
		LONG bottom;
	};

	bool CopyBitmapPixels(HBITMAP bitmap, int width, int height,
		std::vector<unsigned char>& pixels, DWORD& status)
	{
		if (bitmap == NULL || width <= 0 || height <= 0 ||
			static_cast<size_t>(width) > SIZE_MAX / 4 / static_cast<size_t>(height))
		{
			status = ERROR_INVALID_PARAMETER;
			return false;
		}
		BITMAPINFO info = {};
		info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
		info.bmiHeader.biWidth = width;
		info.bmiHeader.biHeight = -height;
		info.bmiHeader.biPlanes = 1;
		info.bmiHeader.biBitCount = 32;
		info.bmiHeader.biCompression = BI_RGB;
		pixels.resize(static_cast<size_t>(width) * height * 4);
		HDC screen = ::GetDC(NULL);
		const int rows = screen == NULL ? 0 : ::GetDIBits(screen, bitmap, 0,
			static_cast<UINT>(height), pixels.data(), &info, DIB_RGB_COLORS);
		if (screen != NULL) ::ReleaseDC(NULL, screen);
		if (rows != height)
		{
			status = ::GetLastError();
			if (status == ERROR_SUCCESS) status = ERROR_INVALID_DATA;
			pixels.clear();
			return false;
		}
		status = ERROR_SUCCESS;
		return true;
	}

	bool CaptureGdiPixels(DWORD displayId, bool includeCursor,
		std::vector<unsigned char>& pixels, LONG& left, LONG& top, int& width,
		int& height, DWORD& status)
	{
		if (!ResolveCaptureRectangle(displayId, left, top, width, height,
			status)) return false;
		BITMAPINFO info = {};
		info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
		info.bmiHeader.biWidth = width;
		info.bmiHeader.biHeight = -height;
		info.bmiHeader.biPlanes = 1;
		info.bmiHeader.biBitCount = 32;
		info.bmiHeader.biCompression = BI_RGB;
		HDC screen = ::GetDC(NULL);
		HDC memory = screen != NULL ? ::CreateCompatibleDC(screen) : NULL;
		void* target = NULL;
		HBITMAP bitmap = memory != NULL ? ::CreateDIBSection(screen, &info,
			DIB_RGB_COLORS, &target, NULL, 0) : NULL;
		if (screen == NULL || memory == NULL || bitmap == NULL || target == NULL)
		{
			status = ::GetLastError();
			if (bitmap != NULL) ::DeleteObject(bitmap);
			if (memory != NULL) ::DeleteDC(memory);
			if (screen != NULL) ::ReleaseDC(NULL, screen);
			return false;
		}
		HGDIOBJ previous = ::SelectObject(memory, bitmap);
		const BOOL captured = ::BitBlt(memory, 0, 0, width, height, screen,
			left, top, SRCCOPY | CAPTUREBLT);
		if (captured && includeCursor)
			DrawCapturedCursor(memory, left, top);
		if (captured)
		{
			const size_t length = static_cast<size_t>(width) * height * 4;
			pixels.assign(static_cast<const unsigned char*>(target),
				static_cast<const unsigned char*>(target) + length);
		}
		::SelectObject(memory, previous);
		::DeleteObject(bitmap);
		::DeleteDC(memory);
		::ReleaseDC(NULL, screen);
		if (!captured)
		{
			status = ::GetLastError();
			return false;
		}
		status = ERROR_SUCCESS;
		return true;
	}

	bool CaptureDesktopPixels(DWORD displayId, DWORD requestedBackend,
		bool includeCursor, std::vector<unsigned char>& pixels, LONG& left,
		LONG& top, int& width, int& height, DWORD& actualBackend, DWORD& status)
	{
		HBITMAP bitmap = NULL;
		actualBackend = static_cast<DWORD>(
			pcremote_diag::DesktopCaptureBackend::Gdi);
		// The reference quick-screen implementation is based on one BitBlt
		// into reusable raw frame buffers.  Prefer that low-latency path for
		// Automatic; DXGI remains available as an explicit single-display
		// compatibility option.
		if (requestedBackend == static_cast<DWORD>(
			pcremote_diag::DesktopCaptureBackend::Dxgi))
		{
			if (CaptureDxgiBitmap(displayId, includeCursor, bitmap, left, top,
				width, height, status))
			{
				actualBackend = static_cast<DWORD>(
					pcremote_diag::DesktopCaptureBackend::Dxgi);
				const bool copied = CopyBitmapPixels(bitmap, width, height, pixels,
					status);
				::DeleteObject(bitmap);
				return copied;
			}
			return false;
		}
		return CaptureGdiPixels(displayId, includeCursor, pixels, left, top,
			width, height, status);
	}

	bool EncodeJpegRectangle(const std::vector<unsigned char>& pixels,
		int frameWidth, const ChangedRectangle& rectangle, DWORD quality,
		std::vector<unsigned char>& encoded)
	{
		const int width = rectangle.right - rectangle.left;
		const int height = rectangle.bottom - rectangle.top;
		if (width <= 0 || height <= 0 || frameWidth <= 0) return false;
		CLSID encoder = {};
		IStream* stream = NULL;
		if (!FindJpegEncoder(encoder) ||
			::CreateStreamOnHGlobal(NULL, TRUE, &stream) != S_OK)
			return false;
		const size_t pixelOffset = (static_cast<size_t>(rectangle.top) *
			frameWidth + rectangle.left) * 4;
		Gdiplus::Bitmap image(width, height, frameWidth * 4,
			PixelFormat32bppRGB,
			const_cast<BYTE*>(pixels.data() + pixelOffset));
		Gdiplus::EncoderParameters parameters = {};
		parameters.Count = 1;
		parameters.Parameter[0].Guid = Gdiplus::EncoderQuality;
		parameters.Parameter[0].Type =
			Gdiplus::EncoderParameterValueTypeLong;
		parameters.Parameter[0].NumberOfValues = 1;
		ULONG encodedQuality = quality;
		parameters.Parameter[0].Value = &encodedQuality;
		const bool saved = image.GetLastStatus() == Gdiplus::Ok &&
			image.Save(stream, &encoder, &parameters) == Gdiplus::Ok;
		if (!saved)
		{
			stream->Release();
			return false;
		}
		HGLOBAL global = NULL;
		const bool hasGlobal = ::GetHGlobalFromStream(stream, &global) == S_OK &&
			global != NULL;
		const SIZE_T length = hasGlobal ? ::GlobalSize(global) : 0;
		const void* bytes = length != 0 ? ::GlobalLock(global) : NULL;
		if (bytes == NULL || length > MAXDWORD)
		{
			if (bytes != NULL) ::GlobalUnlock(global);
			stream->Release();
			return false;
		}
		encoded.assign(static_cast<const unsigned char*>(bytes),
			static_cast<const unsigned char*>(bytes) + length);
		::GlobalUnlock(global);
		stream->Release();
		return true;
	}

	void FindChangedRectangles(const std::vector<unsigned char>& previous,
		const std::vector<unsigned char>& current, int width, int height,
		std::vector<ChangedRectangle>& rectangles, size_t& changedTiles,
		size_t& totalTiles)
	{
		const int tileWidth = 64;
		const int tileHeight = 64;
		const int columns = (width + tileWidth - 1) / tileWidth;
		const int rows = (height + tileHeight - 1) / tileHeight;
		totalTiles = static_cast<size_t>(columns) * rows;
		changedTiles = 0;
		std::map<std::pair<LONG, LONG>, size_t> active;
		const size_t stride = static_cast<size_t>(width) * 4;
		for (int row = 0; row < rows; ++row)
		{
			std::vector<bool> changed(static_cast<size_t>(columns), false);
			const int top = row * tileHeight;
			const int bottom = (std::min)(height, top + tileHeight);
			for (int column = 0; column < columns; ++column)
			{
				const int left = column * tileWidth;
				const int right = (std::min)(width, left + tileWidth);
				const size_t rowBytes = static_cast<size_t>(right - left) * 4;
				for (int y = top; y < bottom; ++y)
				{
					const size_t offset = static_cast<size_t>(y) * stride +
						static_cast<size_t>(left) * 4;
					if (::memcmp(previous.data() + offset,
						current.data() + offset, rowBytes) != 0)
					{
						changed[static_cast<size_t>(column)] = true;
						++changedTiles;
						break;
					}
				}
			}
			std::map<std::pair<LONG, LONG>, size_t> nextActive;
			for (int column = 0; column < columns; )
			{
				if (!changed[static_cast<size_t>(column)]) { ++column; continue; }
				const int first = column;
				while (column < columns && changed[static_cast<size_t>(column)])
					++column;
				const LONG left = first * tileWidth;
				const LONG right = (std::min)(width, column * tileWidth);
				const std::pair<LONG, LONG> key(left, right);
				std::map<std::pair<LONG, LONG>, size_t>::const_iterator found =
					active.find(key);
				if (found != active.end() &&
					rectangles[found->second].bottom == top)
				{
					rectangles[found->second].bottom = bottom;
					nextActive[key] = found->second;
				}
				else
				{
					ChangedRectangle rectangle = { left, top, right, bottom };
					rectangles.push_back(rectangle);
					nextActive[key] = rectangles.size() - 1;
				}
			}
			active.swap(nextActive);
		}
	}

	template<typename T>
	void AppendValue(std::vector<unsigned char>& output, const T& value)
	{
		const size_t offset = output.size();
		output.resize(offset + sizeof(value));
		::CopyMemory(output.data() + offset, &value, sizeof(value));
	}

	struct BackgroundDesktopState;

	LRESULT CALLBACK BackgroundIndicatorProc(HWND window, UINT message,
		WPARAM wParam, LPARAM lParam);

	struct BackgroundDesktopState
	{
		enum Operation
		{
			OperationNone,
			OperationCapture,
			OperationInput,
			OperationLaunch
		};

		HANDLE stopEvent;
		HANDLE requestEvent;
		HANDLE doneEvent;
		HANDLE readyEvent;
		HANDLE workerThread;
		HANDLE indicatorThread;
		DWORD indicatorThreadId;
		HDESK desktop;
		HANDLE processJob;
		std::atomic<bool> active;
		std::atomic<bool> consentGranted;
		std::atomic<bool> indicatorVisible;
		DWORD indicatorStatus;
		std::mutex callMutex;
		Operation operation;
		DWORD operationStatus;
		DWORD quality;
		DWORD displayId;
		bool includeCursor;
		bool forceKeyFrame;
		std::uint32_t inputType;
		LONG inputX;
		LONG inputY;
		LONG inputData;
		std::uint32_t application;
		POINT cursor;
		bool leftButtonDown;
		bool rightButtonDown;
		std::wstring name;
		std::vector<HANDLE> fallbackProcesses;
		std::vector<unsigned char> backgroundBasePixels;
		LONG backgroundBaseLeft;
		LONG backgroundBaseTop;
		DWORD backgroundBaseWidth;
		DWORD backgroundBaseHeight;
		pcremote::DesktopCaptureSession captureSession;
		pcremote::DesktopFrameData frame;

		BackgroundDesktopState()
			: stopEvent(NULL), requestEvent(NULL), doneEvent(NULL),
			  readyEvent(NULL), workerThread(NULL), indicatorThread(NULL),
			  indicatorThreadId(0), desktop(NULL), processJob(NULL),
			  active(false), consentGranted(false), indicatorVisible(false),
			  indicatorStatus(ERROR_SUCCESS), operation(OperationNone),
			  operationStatus(ERROR_SUCCESS), quality(55), displayId(0),
			  includeCursor(true), forceKeyFrame(true), inputType(0),
			  inputX(0), inputY(0), inputData(0), application(0),
			  leftButtonDown(false), rightButtonDown(false),
			  backgroundBaseLeft(0), backgroundBaseTop(0),
			  backgroundBaseWidth(0), backgroundBaseHeight(0)
		{
			cursor.x = 100;
			cursor.y = 100;
		}
	};

	bool TestConsentOverride()
	{
		wchar_t value[8] = {};
		return ::GetEnvironmentVariableW(
			L"PCREMOTE_TEST_ALLOW_BACKGROUND_DESKTOP", value,
			_countof(value)) != 0 && ::wcscmp(value, L"1") == 0;
	}

	bool RequestBackgroundConsent()
	{
		if (TestConsentOverride()) return true;
		const int result = ::MessageBoxW(NULL,
			L"远程协助管理端请求创建一个隔离协助桌面。\n\n"
			L"该桌面不会复制浏览器资料，也不会隐藏本机提示。会话运行时"
			L"屏幕右上角会显示提示窗，关闭提示窗可立即结束会话。\n\n"
			L"是否允许本次会话？",
			L"PCRemote 隔离协助桌面授权",
			MB_OKCANCEL | MB_ICONINFORMATION | MB_TOPMOST | MB_SETFOREGROUND);
		return result == IDOK;
	}

	DWORD WINAPI BackgroundIndicatorThread(void* value)
	{
		BackgroundDesktopState* state =
			static_cast<BackgroundDesktopState*>(value);
		if (state == NULL) return 1;
		WNDCLASSW windowClass = {};
		windowClass.lpfnWndProc = BackgroundIndicatorProc;
		windowClass.hInstance = ::GetModuleHandleW(NULL);
		windowClass.hCursor = ::LoadCursor(NULL, IDC_ARROW);
		windowClass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_INFOBK + 1);
		windowClass.lpszClassName = L"PCRemoteBackgroundConsentIndicator";
		::RegisterClassW(&windowClass);
		const int width = 470;
		const int height = 92;
		const int x = (std::max)(0, ::GetSystemMetrics(SM_CXSCREEN) - width - 20);
		HWND window = ::CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
			windowClass.lpszClassName,
			L"PCRemote：隔离协助桌面运行中（关闭此窗口可停止）",
			WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
			x, 20, width, height, NULL, NULL, windowClass.hInstance, state);
		if (window == NULL)
		{
			state->indicatorStatus = ::GetLastError();
			return 2;
		}
		state->indicatorVisible.store(true);
		::SetWindowPos(window, HWND_TOPMOST, x, 20, width, height,
			SWP_SHOWWINDOW);
		MSG message = {};
		while (::GetMessageW(&message, NULL, 0, 0) > 0)
		{
			::TranslateMessage(&message);
			::DispatchMessageW(&message);
		}
		if (::IsWindow(window)) ::DestroyWindow(window);
		state->indicatorVisible.store(false);
		return 0;
	}

	LRESULT CALLBACK BackgroundIndicatorProc(HWND window, UINT message,
		WPARAM wParam, LPARAM lParam)
	{
		BackgroundDesktopState* state = reinterpret_cast<BackgroundDesktopState*>(
			::GetWindowLongPtrW(window, GWLP_USERDATA));
		if (message == WM_NCCREATE)
		{
			CREATESTRUCTW* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
			state = static_cast<BackgroundDesktopState*>(create->lpCreateParams);
			::SetWindowLongPtrW(window, GWLP_USERDATA,
				reinterpret_cast<LONG_PTR>(state));
		}
		if (message == WM_CLOSE)
		{
			if (state != NULL && state->stopEvent != NULL)
				::SetEvent(state->stopEvent);
			::DestroyWindow(window);
			return 0;
		}
		if (message == WM_DESTROY)
		{
			::PostQuitMessage(0);
			return 0;
		}
		return ::DefWindowProcW(window, message, wParam, lParam);
	}

	bool AssignToBackgroundJob(BackgroundDesktopState* state,
		PROCESS_INFORMATION& process)
	{
		if (process.hThread != NULL) ::CloseHandle(process.hThread);
		if (process.hProcess == NULL) return false;
		const bool assigned = state->processJob != NULL &&
			::AssignProcessToJobObject(state->processJob, process.hProcess) != FALSE;
		if (assigned)
			::CloseHandle(process.hProcess);
		else
			state->fallbackProcesses.push_back(process.hProcess);
		return assigned;
	}

	bool LaunchOnBackgroundDesktop(BackgroundDesktopState* state,
		std::uint32_t application, DWORD& status)
	{
		wchar_t executable[32768] = {};
		std::wstring arguments;
		if (application == pcremote_diag::kBackgroundLaunchExplorer)
		{
			::GetWindowsDirectoryW(executable, _countof(executable));
			::wcscat_s(executable, L"\\explorer.exe");
		}
		else if (application == pcremote_diag::kBackgroundLaunchNotepad ||
			application == pcremote_diag::kBackgroundLaunchCalculator)
		{
			::GetSystemDirectoryW(executable, _countof(executable));
			::wcscat_s(executable, application ==
				pcremote_diag::kBackgroundLaunchNotepad ? L"\\notepad.exe" :
				L"\\calc.exe");
		}
		else if (application == pcremote_diag::kBackgroundLaunchEdgePrivate ||
			application == pcremote_diag::kBackgroundLaunchChromeGuest)
		{
			wchar_t programFiles[32768] = {};
			const wchar_t* variable = application ==
				pcremote_diag::kBackgroundLaunchEdgePrivate ?
				L"ProgramFiles(x86)" : L"ProgramFiles";
			::GetEnvironmentVariableW(variable, programFiles,
				_countof(programFiles));
			std::wstring path(programFiles);
			path += application == pcremote_diag::kBackgroundLaunchEdgePrivate ?
				L"\\Microsoft\\Edge\\Application\\msedge.exe" :
				L"\\Google\\Chrome\\Application\\chrome.exe";
			if (::GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES &&
				application == pcremote_diag::kBackgroundLaunchChromeGuest)
			{
				::GetEnvironmentVariableW(L"ProgramFiles(x86)", programFiles,
					_countof(programFiles));
				path.assign(programFiles);
				path += L"\\Google\\Chrome\\Application\\chrome.exe";
			}
			::wcsncpy_s(executable, path.c_str(), _TRUNCATE);
			wchar_t temporary[32768] = {};
			::GetTempPathW(_countof(temporary), temporary);
			std::wstring profile(temporary);
			profile += L"PCRemoteSupport_" + state->name;
			::CreateDirectoryW(profile.c_str(), NULL);
			profile += application == pcremote_diag::kBackgroundLaunchEdgePrivate ?
				L"\\Edge" : L"\\Chrome";
			::CreateDirectoryW(profile.c_str(), NULL);
			arguments = application == pcremote_diag::kBackgroundLaunchEdgePrivate ?
				L" --inprivate --no-first-run" : L" --guest --no-first-run";
			arguments += L" --user-data-dir=\"" + profile + L"\"";
		}
		else
		{
			status = ERROR_INVALID_PARAMETER;
			return false;
		}
		if (executable[0] == L'\0' ||
			::GetFileAttributesW(executable) == INVALID_FILE_ATTRIBUTES)
		{
			status = ERROR_FILE_NOT_FOUND;
			return false;
		}
		std::wstring command = L"\"" + std::wstring(executable) + L"\"" +
			arguments;
		std::vector<wchar_t> mutableCommand(command.begin(), command.end());
		mutableCommand.push_back(L'\0');
		STARTUPINFOW startup = {};
		startup.cb = sizeof(startup);
		std::wstring desktopPath = L"WinSta0\\" + state->name;
		startup.lpDesktop = const_cast<LPWSTR>(desktopPath.c_str());
		PROCESS_INFORMATION process = {};
		if (!::CreateProcessW(executable, mutableCommand.data(), NULL, NULL,
			FALSE, CREATE_UNICODE_ENVIRONMENT, NULL, NULL, &startup, &process))
		{
			status = ::GetLastError();
			return false;
		}
		AssignToBackgroundJob(state, process);
		status = ERROR_SUCCESS;
		return true;
	}

	void PaintBackgroundWindow(HWND window, HDC target, LONG left, LONG top,
		HDC reference)
	{
		if (!::IsWindowVisible(window)) return;
		RECT rectangle = {};
		if (!::GetWindowRect(window, &rectangle) ||
			rectangle.right <= rectangle.left || rectangle.bottom <= rectangle.top)
			return;
		HDC memory = ::CreateCompatibleDC(reference);
		HBITMAP bitmap = memory == NULL ? NULL : ::CreateCompatibleBitmap(reference,
			rectangle.right - rectangle.left, rectangle.bottom - rectangle.top);
		if (memory == NULL || bitmap == NULL)
		{
			if (bitmap != NULL) ::DeleteObject(bitmap);
			if (memory != NULL) ::DeleteDC(memory);
			return;
		}
		HGDIOBJ previous = ::SelectObject(memory, bitmap);
		if (::PrintWindow(window, memory, 2))
			::BitBlt(target, rectangle.left - left, rectangle.top - top,
				rectangle.right - rectangle.left, rectangle.bottom - rectangle.top,
				memory, 0, 0, SRCCOPY);
		::SelectObject(memory, previous);
		::DeleteObject(bitmap);
		::DeleteDC(memory);
	}

	bool HasBackgroundVariation(const unsigned char* pixels, int width,
		int height)
	{
		if (pixels == NULL || width <= 0 || height <= 0) return false;
		const int stepX = (std::max)(1, width / 64);
		const int stepY = (std::max)(1, height / 36);
		unsigned int minimum = 255 * 3;
		unsigned int maximum = 0;
		size_t visible = 0;
		for (int y = 0; y < height; y += stepY)
		{
			const unsigned char* row = pixels +
				static_cast<size_t>(y) * width * 4;
			for (int x = 0; x < width; x += stepX)
			{
				const unsigned char* pixel = row + static_cast<size_t>(x) * 4;
				const unsigned int value = static_cast<unsigned int>(pixel[0]) +
					pixel[1] + pixel[2];
				minimum = (std::min)(minimum, value);
				maximum = (std::max)(maximum, value);
				if (value > 24) ++visible;
			}
		}
		return visible > 32 && maximum > minimum + 48;
	}

	bool IsBackgroundShellWindow(HWND window)
	{
		wchar_t className[64] = {};
		::GetClassNameW(window, className, _countof(className));
		return ::wcscmp(className, L"Progman") == 0 ||
			::wcscmp(className, L"WorkerW") == 0;
	}

	bool CaptureBackgroundPixels(BackgroundDesktopState* state,
		std::vector<unsigned char>& pixels, LONG& left, LONG& top,
		DWORD& width, DWORD& height, DWORD& status)
	{
		left = ::GetSystemMetrics(SM_XVIRTUALSCREEN);
		top = ::GetSystemMetrics(SM_YVIRTUALSCREEN);
		const int captureWidth = ::GetSystemMetrics(SM_CXVIRTUALSCREEN);
		const int captureHeight = ::GetSystemMetrics(SM_CYVIRTUALSCREEN);
		if (captureWidth <= 0 || captureHeight <= 0)
		{
			status = ERROR_INVALID_DATA;
			return false;
		}
		BITMAPINFO info = {};
		info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
		info.bmiHeader.biWidth = captureWidth;
		info.bmiHeader.biHeight = -captureHeight;
		info.bmiHeader.biPlanes = 1;
		info.bmiHeader.biBitCount = 32;
		info.bmiHeader.biCompression = BI_RGB;
		HDC screen = ::GetDC(NULL);
		HDC memory = screen == NULL ? NULL : ::CreateCompatibleDC(screen);
		void* bits = NULL;
		HBITMAP bitmap = memory == NULL ? NULL : ::CreateDIBSection(screen,
			&info, DIB_RGB_COLORS, &bits, NULL, 0);
		if (screen == NULL || memory == NULL || bitmap == NULL || bits == NULL)
		{
			status = ::GetLastError();
			if (bitmap != NULL) ::DeleteObject(bitmap);
			if (memory != NULL) ::DeleteDC(memory);
			if (screen != NULL) ::ReleaseDC(NULL, screen);
			return false;
		}
		HGDIOBJ previous = ::SelectObject(memory, bitmap);
		RECT fill = { 0, 0, captureWidth, captureHeight };
		HBRUSH background = ::CreateSolidBrush(RGB(36, 42, 50));
		::FillRect(memory, &fill, background);
		::DeleteObject(background);
		const BOOL copied = ::BitBlt(memory, 0, 0, captureWidth, captureHeight,
			screen, left, top, SRCCOPY | CAPTUREBLT);
		// Hidden desktops on some Windows builds expose a complete composited
		// surface through BitBlt.  Use it directly when it contains real image
		// variation; PrintWindow is the compatibility fallback for black or
		// uniform hidden surfaces and is much slower.
		if (!copied || !HasBackgroundVariation(
			static_cast<const unsigned char*>(bits), captureWidth, captureHeight))
		{
			const size_t pixelBytes = static_cast<size_t>(captureWidth) *
				captureHeight * 4;
			const bool cachedBase = state->backgroundBaseLeft == left &&
				state->backgroundBaseTop == top &&
				state->backgroundBaseWidth == static_cast<DWORD>(captureWidth) &&
				state->backgroundBaseHeight == static_cast<DWORD>(captureHeight) &&
				state->backgroundBasePixels.size() == pixelBytes;
			if (cachedBase)
				::CopyMemory(bits, state->backgroundBasePixels.data(), pixelBytes);
			else
			{
				HBRUSH baseBrush = ::CreateSolidBrush(RGB(36, 42, 50));
				::FillRect(memory, &fill, baseBrush);
				::DeleteObject(baseBrush);
				HWND shell = ::GetTopWindow(NULL);
				if (shell != NULL) shell = ::GetWindow(shell, GW_HWNDLAST);
				while (shell != NULL)
				{
					if (IsBackgroundShellWindow(shell))
						PaintBackgroundWindow(shell, memory, left, top, screen);
					shell = ::GetWindow(shell, GW_HWNDPREV);
				}
				state->backgroundBasePixels.assign(
					static_cast<const unsigned char*>(bits),
					static_cast<const unsigned char*>(bits) + pixelBytes);
				state->backgroundBaseLeft = left;
				state->backgroundBaseTop = top;
				state->backgroundBaseWidth = static_cast<DWORD>(captureWidth);
				state->backgroundBaseHeight = static_cast<DWORD>(captureHeight);
			}
			HWND current = ::GetTopWindow(NULL);
			if (current != NULL) current = ::GetWindow(current, GW_HWNDLAST);
			while (current != NULL)
			{
				if (!IsBackgroundShellWindow(current))
					PaintBackgroundWindow(current, memory, left, top, screen);
				current = ::GetWindow(current, GW_HWNDPREV);
			}
		}
		if (state->includeCursor)
		{
			HCURSOR cursor = ::LoadCursor(NULL, IDC_ARROW);
			::DrawIconEx(memory, state->cursor.x - left, state->cursor.y - top,
				cursor, 0, 0, 0, NULL, DI_NORMAL);
		}
		pixels.assign(static_cast<unsigned char*>(bits),
			static_cast<unsigned char*>(bits) +
			static_cast<size_t>(captureWidth) * captureHeight * 4);
		::SelectObject(memory, previous);
		::DeleteObject(bitmap);
		::DeleteDC(memory);
		::ReleaseDC(NULL, screen);
		width = static_cast<DWORD>(captureWidth);
		height = static_cast<DWORD>(captureHeight);
		if (state->displayId != 0)
		{
			LONG selectedLeft = 0;
			LONG selectedTop = 0;
			int selectedWidth = 0;
			int selectedHeight = 0;
			if (!ResolveCaptureRectangle(state->displayId, selectedLeft,
				selectedTop, selectedWidth, selectedHeight, status) ||
				selectedLeft < left || selectedTop < top ||
				selectedLeft + selectedWidth > left + captureWidth ||
				selectedTop + selectedHeight > top + captureHeight)
				return false;
			std::vector<unsigned char> cropped(static_cast<size_t>(selectedWidth) *
				selectedHeight * 4);
			for (int row = 0; row < selectedHeight; ++row)
			{
				const size_t source = (static_cast<size_t>(selectedTop - top + row) *
					captureWidth + selectedLeft - left) * 4;
				::CopyMemory(cropped.data() + static_cast<size_t>(row) *
					selectedWidth * 4, pixels.data() + source,
					static_cast<size_t>(selectedWidth) * 4);
			}
			pixels.swap(cropped);
			left = selectedLeft;
			top = selectedTop;
			width = static_cast<DWORD>(selectedWidth);
			height = static_cast<DWORD>(selectedHeight);
		}
		status = ERROR_SUCCESS;
		return true;
	}

	HWND DeepestBackgroundWindow(POINT screenPoint, POINT& clientPoint)
	{
		HWND window = ::WindowFromPoint(screenPoint);
		if (window == NULL) return NULL;
		clientPoint = screenPoint;
		for (;;)
		{
			POINT local = clientPoint;
			::ScreenToClient(window, &local);
			HWND child = ::ChildWindowFromPointEx(window, local,
				CWP_SKIPINVISIBLE | CWP_SKIPDISABLED | CWP_SKIPTRANSPARENT);
			if (child == NULL || child == window)
			{
				clientPoint = local;
				return window;
			}
			window = child;
		}
	}

	bool ApplyBackgroundInput(BackgroundDesktopState* state, DWORD& status)
	{
		using pcremote_diag::DesktopInputType;
		const DesktopInputType type = static_cast<DesktopInputType>(
			state->inputType);
		if (type == DesktopInputType::KeyDown || type == DesktopInputType::KeyUp)
		{
			HWND target = ::GetForegroundWindow();
			if (target == NULL)
			{
				POINT local = state->cursor;
				target = DeepestBackgroundWindow(state->cursor, local);
			}
			if (target == NULL || state->inputData < 1 || state->inputData > 0xFF)
			{
				status = ERROR_INVALID_PARAMETER;
				return false;
			}
			const UINT message = type == DesktopInputType::KeyDown ? WM_KEYDOWN :
				WM_KEYUP;
			if (!::PostMessageW(target, message,
				static_cast<WPARAM>(state->inputData), 0))
			{
				status = ::GetLastError();
				return false;
			}
			status = ERROR_SUCCESS;
			return true;
		}
		state->cursor.x = state->inputX;
		state->cursor.y = state->inputY;
		POINT local = state->cursor;
		HWND target = DeepestBackgroundWindow(state->cursor, local);
		if (target == NULL)
		{
			status = ERROR_NOT_FOUND;
			return false;
		}
		HWND root = ::GetAncestor(target, GA_ROOT);
		const LRESULT hit = root == NULL ? HTCLIENT : ::SendMessageW(root,
			WM_NCHITTEST, 0, MAKELPARAM(state->cursor.x, state->cursor.y));
		if (root != NULL && hit != HTCLIENT && hit != HTNOWHERE &&
			(type == DesktopInputType::MouseLeftDown ||
			 type == DesktopInputType::MouseLeftUp ||
			 type == DesktopInputType::MouseRightDown ||
			 type == DesktopInputType::MouseRightUp))
		{
			UINT nonClientMessage = 0;
			if (type == DesktopInputType::MouseLeftDown)
			{
				state->leftButtonDown = true;
				nonClientMessage = WM_NCLBUTTONDOWN;
			}
			else if (type == DesktopInputType::MouseLeftUp)
			{
				state->leftButtonDown = false;
				nonClientMessage = WM_NCLBUTTONUP;
			}
			else if (type == DesktopInputType::MouseRightDown)
			{
				state->rightButtonDown = true;
				nonClientMessage = WM_NCRBUTTONDOWN;
			}
			else
			{
				state->rightButtonDown = false;
				nonClientMessage = WM_NCRBUTTONUP;
			}
			if (!::PostMessageW(root, nonClientMessage, hit,
				MAKELPARAM(state->cursor.x, state->cursor.y)))
			{
				status = ::GetLastError();
				return false;
			}
			status = ERROR_SUCCESS;
			return true;
		}
		UINT message = WM_MOUSEMOVE;
		WPARAM keys = (state->leftButtonDown ? MK_LBUTTON : 0) |
			(state->rightButtonDown ? MK_RBUTTON : 0);
		if (type == DesktopInputType::MouseLeftDown)
		{
			state->leftButtonDown = true;
			message = WM_LBUTTONDOWN;
			keys |= MK_LBUTTON;
			::SetForegroundWindow(::GetAncestor(target, GA_ROOT));
			::SetFocus(target);
		}
		else if (type == DesktopInputType::MouseLeftUp)
		{
			state->leftButtonDown = false;
			message = WM_LBUTTONUP;
			keys &= ~MK_LBUTTON;
		}
		else if (type == DesktopInputType::MouseRightDown)
		{
			state->rightButtonDown = true;
			message = WM_RBUTTONDOWN;
			keys |= MK_RBUTTON;
			::SetForegroundWindow(::GetAncestor(target, GA_ROOT));
			::SetFocus(target);
		}
		else if (type == DesktopInputType::MouseRightUp)
		{
			state->rightButtonDown = false;
			message = WM_RBUTTONUP;
			keys &= ~MK_RBUTTON;
		}
		else if (type == DesktopInputType::MouseWheel)
		{
			message = WM_MOUSEWHEEL;
			keys = MAKEWPARAM(keys, static_cast<SHORT>(state->inputData));
			local = state->cursor;
		}
		else if (type != DesktopInputType::MouseMove)
		{
			status = ERROR_INVALID_PARAMETER;
			return false;
		}
		if (!::PostMessageW(target, message, keys,
			MAKELPARAM(local.x, local.y)))
		{
			status = ::GetLastError();
			return false;
		}
		status = ERROR_SUCCESS;
		return true;
	}

	DWORD WINAPI BackgroundDesktopThread(void* value)
	{
		BackgroundDesktopState* state =
			static_cast<BackgroundDesktopState*>(value);
		if (state == NULL) return 1;
		state->operationStatus = ERROR_SUCCESS;
		state->desktop = ::CreateDesktopW(state->name.c_str(), NULL, NULL, 0,
			GENERIC_ALL, NULL);
		if (state->desktop == NULL || !::SetThreadDesktop(state->desktop))
		{
			state->operationStatus = ::GetLastError();
			::SetEvent(state->readyEvent);
			return 2;
		}
		state->processJob = ::CreateJobObjectW(NULL, NULL);
		if (state->processJob != NULL)
		{
			JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
			limits.BasicLimitInformation.LimitFlags =
				JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
			::SetInformationJobObject(state->processJob,
				JobObjectExtendedLimitInformation, &limits, sizeof(limits));
		}
		DWORD launchStatus = ERROR_SUCCESS;
		LaunchOnBackgroundDesktop(state,
			pcremote_diag::kBackgroundLaunchExplorer, launchStatus);
		state->active.store(true);
		::SetEvent(state->readyEvent);
		HANDLE events[] = { state->stopEvent, state->requestEvent };
		for (;;)
		{
			const DWORD wait = ::WaitForMultipleObjects(_countof(events), events,
				FALSE, INFINITE);
			if (wait == WAIT_OBJECT_0) break;
			if (wait != WAIT_OBJECT_0 + 1) break;
			state->operationStatus = ERROR_INVALID_FUNCTION;
			if (state->operation == BackgroundDesktopState::OperationCapture)
			{
				std::vector<unsigned char> pixels;
				LONG left = 0;
				LONG top = 0;
				DWORD width = 0;
				DWORD height = 0;
				if (CaptureBackgroundPixels(state, pixels, left, top, width, height,
					state->operationStatus))
					pcremote::EncodeDesktopPixels(pixels, left, top, width, height,
						state->quality, state->displayId, 3, state->includeCursor,
						state->forceKeyFrame, state->captureSession, state->frame,
						state->operationStatus);
			}
			else if (state->operation == BackgroundDesktopState::OperationInput)
				ApplyBackgroundInput(state, state->operationStatus);
			else if (state->operation == BackgroundDesktopState::OperationLaunch)
				LaunchOnBackgroundDesktop(state, state->application,
					state->operationStatus);
			state->operation = BackgroundDesktopState::OperationNone;
			::SetEvent(state->doneEvent);
		}
		state->active.store(false);
		state->captureSession.Reset();
		if (state->processJob != NULL)
		{
			::CloseHandle(state->processJob);
			state->processJob = NULL;
		}
		for (HANDLE process : state->fallbackProcesses)
		{
			::TerminateProcess(process, ERROR_OPERATION_ABORTED);
			::CloseHandle(process);
		}
		state->fallbackProcesses.clear();
		if (state->desktop != NULL)
		{
			::CloseDesktop(state->desktop);
			state->desktop = NULL;
		}
		return 0;
	}

	bool InvokeBackground(BackgroundDesktopState* state,
		BackgroundDesktopState::Operation operation, DWORD& status)
	{
		if (state == NULL || !state->active.load())
		{
			status = ERROR_INVALID_STATE;
			return false;
		}
		std::lock_guard<std::mutex> lock(state->callMutex);
		::ResetEvent(state->doneEvent);
		state->operation = operation;
		::SetEvent(state->requestEvent);
		HANDLE events[] = { state->doneEvent, state->stopEvent };
		const DWORD wait = ::WaitForMultipleObjects(_countof(events), events,
			FALSE, 10000);
		if (wait != WAIT_OBJECT_0)
		{
			status = wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : ERROR_OPERATION_ABORTED;
			return false;
		}
		status = state->operationStatus;
		return status == ERROR_SUCCESS;
	}
}

namespace pcremote
{
	DesktopCaptureSession::DesktopCaptureSession()
		: implementation_(new DesktopCaptureState())
	{
	}

	DesktopCaptureSession::~DesktopCaptureSession()
	{
		delete static_cast<DesktopCaptureState*>(implementation_);
		implementation_ = NULL;
	}

	void DesktopCaptureSession::Reset()
	{
		DesktopCaptureState* state =
			static_cast<DesktopCaptureState*>(implementation_);
		if (state != NULL) state->Reset();
	}

	BackgroundDesktopSession::BackgroundDesktopSession()
		: implementation_(new BackgroundDesktopState())
	{
	}

	BackgroundDesktopSession::~BackgroundDesktopSession()
	{
		Stop();
		delete static_cast<BackgroundDesktopState*>(implementation_);
		implementation_ = NULL;
	}

	bool BackgroundDesktopSession::Start(DWORD& status)
	{
		BackgroundDesktopState* state =
			static_cast<BackgroundDesktopState*>(implementation_);
		if (state == NULL)
		{
			status = ERROR_INVALID_HANDLE;
			return false;
		}
		if (state->active.load())
		{
			status = ERROR_SUCCESS;
			return true;
		}
		Stop();
		if (!RequestBackgroundConsent())
		{
			status = ERROR_CANCELLED;
			return false;
		}
		state->consentGranted.store(true);
		wchar_t name[96] = {};
		::swprintf_s(name, L"PCRemoteSupport_%lu_%llu", ::GetCurrentProcessId(),
			static_cast<unsigned long long>(::GetTickCount64()));
		state->name = name;
		state->stopEvent = ::CreateEventW(NULL, TRUE, FALSE, NULL);
		state->requestEvent = ::CreateEventW(NULL, FALSE, FALSE, NULL);
		state->doneEvent = ::CreateEventW(NULL, FALSE, FALSE, NULL);
		state->readyEvent = ::CreateEventW(NULL, TRUE, FALSE, NULL);
		if (state->stopEvent == NULL || state->requestEvent == NULL ||
			state->doneEvent == NULL || state->readyEvent == NULL)
		{
			status = ::GetLastError();
			Stop();
			return false;
		}
		state->indicatorThread = ::CreateThread(NULL, 0,
			BackgroundIndicatorThread, state, 0, &state->indicatorThreadId);
		state->workerThread = ::CreateThread(NULL, 0, BackgroundDesktopThread,
			state, 0, NULL);
		if (state->workerThread == NULL)
		{
			status = ::GetLastError();
			Stop();
			return false;
		}
		const DWORD wait = ::WaitForSingleObject(state->readyEvent, 10000);
		if (wait != WAIT_OBJECT_0 || !state->active.load())
		{
			status = wait == WAIT_TIMEOUT ? ERROR_TIMEOUT :
				state->operationStatus;
			Stop();
			return false;
		}
		const ULONGLONG indicatorDeadline = ::GetTickCount64() + 3000;
		while (!state->indicatorVisible.load() && state->indicatorThread != NULL &&
			::WaitForSingleObject(state->indicatorThread, 0) == WAIT_TIMEOUT &&
			::GetTickCount64() < indicatorDeadline)
			::Sleep(20);
		if (!state->indicatorVisible.load())
		{
			status = state->indicatorStatus == ERROR_SUCCESS ?
				ERROR_NOT_SUPPORTED : state->indicatorStatus;
			Stop();
			return false;
		}
		status = ERROR_SUCCESS;
		return true;
	}

	void BackgroundDesktopSession::Stop()
	{
		BackgroundDesktopState* state =
			static_cast<BackgroundDesktopState*>(implementation_);
		if (state == NULL) return;
		if (state->stopEvent != NULL) ::SetEvent(state->stopEvent);
		if (state->workerThread != NULL)
		{
			::WaitForSingleObject(state->workerThread, 5000);
			::CloseHandle(state->workerThread);
			state->workerThread = NULL;
		}
		if (state->indicatorThreadId != 0)
			::PostThreadMessageW(state->indicatorThreadId, WM_QUIT, 0, 0);
		if (state->indicatorThread != NULL)
		{
			::WaitForSingleObject(state->indicatorThread, 3000);
			::CloseHandle(state->indicatorThread);
			state->indicatorThread = NULL;
		}
		state->indicatorThreadId = 0;
		state->indicatorVisible.store(false);
		HANDLE* handles[] = { &state->readyEvent, &state->doneEvent,
			&state->requestEvent, &state->stopEvent };
		for (HANDLE* handle : handles)
		{
			if (*handle != NULL) ::CloseHandle(*handle);
			*handle = NULL;
		}
		state->active.store(false);
		state->consentGranted.store(false);
		state->name.clear();
		state->backgroundBasePixels.clear();
		state->backgroundBaseWidth = 0;
		state->backgroundBaseHeight = 0;
		state->frame = {};
		state->captureSession.Reset();
	}

	bool BackgroundDesktopSession::IsActive() const
	{
		const BackgroundDesktopState* state =
			static_cast<const BackgroundDesktopState*>(implementation_);
		return state != NULL && state->active.load();
	}

	DWORD BackgroundDesktopSession::StatusFlags() const
	{
		const BackgroundDesktopState* state =
			static_cast<const BackgroundDesktopState*>(implementation_);
		if (state == NULL) return 0;
		DWORD flags = state->active.load() ?
			pcremote_diag::kBackgroundSessionActive : 0;
		if (state->consentGranted.load())
			flags |= pcremote_diag::kBackgroundSessionConsentGranted;
		if (state->indicatorVisible.load())
			flags |= pcremote_diag::kBackgroundSessionLocalIndicator;
		return flags;
	}

	std::wstring BackgroundDesktopSession::DesktopName() const
	{
		const BackgroundDesktopState* state =
			static_cast<const BackgroundDesktopState*>(implementation_);
		return state == NULL ? std::wstring() : state->name;
	}

	bool BackgroundDesktopSession::Capture(DWORD quality, DWORD displayId,
		bool includeCursor, bool forceKeyFrame, DesktopFrameData& frame,
		DWORD& status)
	{
		BackgroundDesktopState* state =
			static_cast<BackgroundDesktopState*>(implementation_);
		if (state == NULL) { status = ERROR_INVALID_HANDLE; return false; }
		state->quality = quality;
		state->displayId = displayId;
		state->includeCursor = includeCursor;
		state->forceKeyFrame = forceKeyFrame;
		if (!InvokeBackground(state,
			BackgroundDesktopState::OperationCapture, status)) return false;
		frame = state->frame;
		return true;
	}

	bool BackgroundDesktopSession::ApplyInput(std::uint32_t inputType, LONG x,
		LONG y, LONG data, DWORD& status)
	{
		BackgroundDesktopState* state =
			static_cast<BackgroundDesktopState*>(implementation_);
		if (state == NULL) { status = ERROR_INVALID_HANDLE; return false; }
		state->inputType = inputType;
		state->inputX = x;
		state->inputY = y;
		state->inputData = data;
		return InvokeBackground(state,
			BackgroundDesktopState::OperationInput, status);
	}

	bool BackgroundDesktopSession::Launch(std::uint32_t application,
		DWORD& status)
	{
		BackgroundDesktopState* state =
			static_cast<BackgroundDesktopState*>(implementation_);
		if (state == NULL) { status = ERROR_INVALID_HANDLE; return false; }
		state->application = application;
		return InvokeBackground(state,
			BackgroundDesktopState::OperationLaunch, status);
	}

	bool EnumerateDesktopDisplays(std::vector<DesktopDisplayInfo>& displays,
		DWORD& status)
	{
		displays.clear();
		DisplayEnumerationContext context = { &displays };
		if (!::EnumDisplayMonitors(NULL, NULL, EnumerateDisplayMonitor,
			reinterpret_cast<LPARAM>(&context)))
		{
			status = ::GetLastError();
			return false;
		}
		status = displays.empty() ? ERROR_NOT_FOUND : ERROR_SUCCESS;
		return !displays.empty();
	}

	bool CaptureDesktopJpeg(DWORD quality, DWORD displayId,
		DWORD requestedBackend, bool includeCursor, bool forceKeyFrame,
		DesktopCaptureSession& session, DesktopFrameData& frame, DWORD& status)
	{
		if (requestedBackend > static_cast<DWORD>(
			pcremote_diag::DesktopCaptureBackend::Dxgi))
		{
			status = ERROR_INVALID_PARAMETER;
			return false;
		}
		LONG left = 0;
		LONG top = 0;
		int width = 0;
		int height = 0;
		DWORD actualBackend = 0;
		std::vector<unsigned char> currentPixels;
		if (!CaptureDesktopPixels(displayId, requestedBackend, includeCursor,
			currentPixels, left, top, width, height, actualBackend, status))
			return false;
		return EncodeDesktopPixels(currentPixels, left, top,
			static_cast<DWORD>(width), static_cast<DWORD>(height), quality,
			displayId, actualBackend, includeCursor, forceKeyFrame, session,
			frame, status);
	}

	bool EncodeDesktopPixels(const std::vector<unsigned char>& currentPixels,
		LONG left, LONG top, DWORD frameWidth, DWORD frameHeight, DWORD quality,
		DWORD displayId, DWORD captureBackend, bool includeCursor,
		bool forceKeyFrame, DesktopCaptureSession& session,
		DesktopFrameData& frame, DWORD& status)
	{
		frame = {};
		if (!Runtime().ready)
		{
			status = ERROR_DLL_INIT_FAILED;
			return false;
		}
		if (frameWidth == 0 || frameHeight == 0 || frameWidth > 32768 ||
			frameHeight > 32768 || currentPixels.size() !=
			static_cast<size_t>(frameWidth) * frameHeight * 4)
		{
			status = ERROR_INVALID_DATA;
			return false;
		}
		quality = (std::max<DWORD>)(10, (std::min<DWORD>)(quality, 95));
		DesktopCaptureState* state = static_cast<DesktopCaptureState*>(
			session.implementation_);
		if (state == NULL)
		{
			status = ERROR_INVALID_HANDLE;
			return false;
		}
		const int width = static_cast<int>(frameWidth);
		const int height = static_cast<int>(frameHeight);
		const DWORD requestedBackend = captureBackend;
		const DWORD actualBackend = captureBackend;
		const bool chainChanged = state->quality != quality ||
			state->displayId != displayId ||
			state->requestedBackend != requestedBackend ||
			state->actualBackend != actualBackend ||
			state->includeCursor != includeCursor ||
			state->screenLeft != left || state->screenTop != top ||
			state->screenWidth != static_cast<DWORD>(width) ||
			state->screenHeight != static_cast<DWORD>(height) ||
			state->previousPixels.size() != currentPixels.size();
		bool keyFrame = forceKeyFrame || chainChanged ||
			state->previousPixels.empty();
		std::vector<ChangedRectangle> rectangles;
		size_t changedTiles = 0;
		size_t totalTiles = 0;
		if (!keyFrame)
		{
			FindChangedRectangles(state->previousPixels, currentPixels, width,
				height, rectangles, changedTiles, totalTiles);
			// Large motion is cheaper and visually cleaner as one complete JPEG.
			keyFrame = totalTiles == 0 || changedTiles * 100 >= totalTiles * 45 ||
				rectangles.size() > 256;
		}

		if (keyFrame)
		{
			const ChangedRectangle whole = { 0, 0, width, height };
			if (!EncodeJpegRectangle(currentPixels, width, whole, quality,
				frame.jpeg))
			{
				status = ERROR_GEN_FAILURE;
				return false;
			}
			frame.flags = pcremote_diag::kDesktopFrameKeyFrame;
		}
		else
		{
			const pcremote_diag::DesktopDeltaFrameHeader deltaHeader = { 0 };
			AppendValue(frame.jpeg, deltaHeader);
			std::uint32_t encodedCount = 0;
			for (const ChangedRectangle& rectangle : rectangles)
			{
				std::vector<unsigned char> patch;
				if (!EncodeJpegRectangle(currentPixels, width, rectangle, quality,
					patch) || patch.size() > MAXDWORD)
				{
					status = ERROR_GEN_FAILURE;
					return false;
				}
				const pcremote_diag::DesktopDeltaRectHeader patchHeader = {
					rectangle.left, rectangle.top,
					static_cast<std::uint32_t>(rectangle.right - rectangle.left),
					static_cast<std::uint32_t>(rectangle.bottom - rectangle.top),
					static_cast<std::uint32_t>(patch.size())
				};
				AppendValue(frame.jpeg, patchHeader);
				frame.jpeg.insert(frame.jpeg.end(), patch.begin(), patch.end());
				++encodedCount;
			}
			::CopyMemory(frame.jpeg.data(), &encodedCount, sizeof(encodedCount));
			frame.flags = pcremote_diag::kDesktopFrameDelta;
		}
		frame.screenLeft = left;
		frame.screenTop = top;
		frame.screenWidth = static_cast<DWORD>(width);
		frame.screenHeight = static_cast<DWORD>(height);
		frame.captureBackend = actualBackend;
		state->previousPixels = currentPixels;
		state->quality = quality;
		state->displayId = displayId;
		state->requestedBackend = requestedBackend;
		state->actualBackend = actualBackend;
		state->includeCursor = includeCursor;
		state->screenLeft = left;
		state->screenTop = top;
		state->screenWidth = static_cast<DWORD>(width);
		state->screenHeight = static_cast<DWORD>(height);
		status = ERROR_SUCCESS;
		return true;
	}

	bool ApplyDesktopInput(std::uint32_t inputType, LONG x, LONG y,
		LONG data, DWORD& status)
	{
		using pcremote_diag::DesktopInputType;
		const DesktopInputType type = static_cast<DesktopInputType>(inputType);
		if (type == DesktopInputType::MouseMove ||
			type == DesktopInputType::MouseLeftDown ||
			type == DesktopInputType::MouseLeftUp ||
			type == DesktopInputType::MouseRightDown ||
			type == DesktopInputType::MouseRightUp ||
			type == DesktopInputType::MouseWheel)
		{
			if (!::SetCursorPos(x, y))
			{
				status = ::GetLastError();
				return false;
			}
			if (type == DesktopInputType::MouseMove)
			{
				status = ERROR_SUCCESS;
				return true;
			}
			INPUT input = {};
			input.type = INPUT_MOUSE;
			switch (type)
			{
			case DesktopInputType::MouseLeftDown:
				input.mi.dwFlags = MOUSEEVENTF_LEFTDOWN; break;
			case DesktopInputType::MouseLeftUp:
				input.mi.dwFlags = MOUSEEVENTF_LEFTUP; break;
			case DesktopInputType::MouseRightDown:
				input.mi.dwFlags = MOUSEEVENTF_RIGHTDOWN; break;
			case DesktopInputType::MouseRightUp:
				input.mi.dwFlags = MOUSEEVENTF_RIGHTUP; break;
			case DesktopInputType::MouseWheel:
				input.mi.dwFlags = MOUSEEVENTF_WHEEL;
				input.mi.mouseData = static_cast<DWORD>(data);
				break;
			default: break;
			}
			return SendSingleInput(input, status);
		}
		if ((type == DesktopInputType::KeyDown ||
			type == DesktopInputType::KeyUp) && data >= 1 && data <= 0xFF)
		{
			INPUT input = {};
			input.type = INPUT_KEYBOARD;
			input.ki.wVk = static_cast<WORD>(data);
			if (type == DesktopInputType::KeyUp)
				input.ki.dwFlags = KEYEVENTF_KEYUP;
			return SendSingleInput(input, status);
		}
		status = ERROR_INVALID_PARAMETER;
		return false;
	}

	bool GetDesktopClipboardText(std::wstring& text, DWORD& status)
	{
		text.clear();
		if (!::OpenClipboard(NULL))
		{
			status = ::GetLastError();
			return false;
		}
		HANDLE data = ::GetClipboardData(CF_UNICODETEXT);
		if (data == NULL)
		{
			::CloseClipboard();
			status = ERROR_NOT_FOUND;
			return false;
		}
		const wchar_t* value = static_cast<const wchar_t*>(::GlobalLock(data));
		if (value == NULL)
		{
			::CloseClipboard();
			status = ::GetLastError();
			return false;
		}
		text.assign(value);
		::GlobalUnlock(data);
		::CloseClipboard();
		status = ERROR_SUCCESS;
		return true;
	}

	bool SetDesktopClipboardText(const std::wstring& text, DWORD& status)
	{
		if (!::OpenClipboard(NULL))
		{
			status = ::GetLastError();
			return false;
		}
		if (!::EmptyClipboard())
		{
			status = ::GetLastError();
			::CloseClipboard();
			return false;
		}
		const SIZE_T bytes = (text.size() + 1) * sizeof(wchar_t);
		HGLOBAL memory = ::GlobalAlloc(GMEM_MOVEABLE, bytes);
		if (memory == NULL)
		{
			status = ERROR_NOT_ENOUGH_MEMORY;
			::CloseClipboard();
			return false;
		}
		void* target = ::GlobalLock(memory);
		if (target == NULL)
		{
			status = ::GetLastError();
			::GlobalFree(memory);
			::CloseClipboard();
			return false;
		}
		::CopyMemory(target, text.c_str(), bytes);
		::GlobalUnlock(memory);
		if (::SetClipboardData(CF_UNICODETEXT, memory) == NULL)
		{
			status = ::GetLastError();
			::GlobalFree(memory);
			::CloseClipboard();
			return false;
		}
		::CloseClipboard();
		status = ERROR_SUCCESS;
		return true;
	}

	bool ApplyDesktopSessionOptions(DWORD flags, DWORD inputWatchdogMilliseconds,
		DWORD& status)
	{
		if (!SetPrivacyScreen((flags &
			pcremote_diag::kDesktopSessionPrivacyScreen) != 0, status))
			return false;
		++g_InputBlockGeneration;
		if ((flags & pcremote_diag::kDesktopSessionBlockLocalInput) == 0)
		{
			::BlockInput(FALSE);
			status = ERROR_SUCCESS;
			return true;
		}
		inputWatchdogMilliseconds = (std::max<DWORD>)(5000,
			(std::min<DWORD>)(inputWatchdogMilliseconds, 30000));
		if (!::BlockInput(TRUE))
		{
			status = ::GetLastError();
			if (status == ERROR_SUCCESS) status = ERROR_ACCESS_DENIED;
			return false;
		}
		InputBlockWatchdogData* watchdog = new InputBlockWatchdogData();
		watchdog->milliseconds = inputWatchdogMilliseconds;
		watchdog->generation = g_InputBlockGeneration.load();
		HANDLE thread = ::CreateThread(NULL, 0, InputBlockWatchdog,
			watchdog, 0, NULL);
		if (thread != NULL)
			::CloseHandle(thread);
		else
		{
			status = ::GetLastError();
			delete watchdog;
			++g_InputBlockGeneration;
			::BlockInput(FALSE);
			return false;
		}
		status = ERROR_SUCCESS;
		return true;
	}

	void ResetDesktopSessionOptions()
	{
		DWORD status = ERROR_SUCCESS;
		SetPrivacyScreen(false, status);
		++g_InputBlockGeneration;
		::BlockInput(FALSE);
	}
}
