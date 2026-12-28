#include "capture_api.h"
#include <d3d11.h>
#include <windows.h>
#include <cstdio>
#include <dbghelp.h>
#include <vector>

#pragma comment(lib, "d3d11.lib")

static LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
	if (message == WM_PAINT) {
		PAINTSTRUCT ps{};
		HDC dc = BeginPaint(hwnd, &ps);
		RECT client{};
		GetClientRect(hwnd, &client);
		HBRUSH brush = CreateSolidBrush(RGB(201, 37, 19));
		FillRect(dc, &client, brush);
		DeleteObject(brush);
		EndPaint(hwnd, &ps);
		return 0;
	}
	return DefWindowProcW(hwnd, message, wparam, lparam);
}

static void Pump() {
	MSG msg{};
	while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
		TranslateMessage(&msg);
		DispatchMessageW(&msg);
	}
}

static bool WaitFrame(void* session, HWND hwnd, ID3D11Texture2D** texture, CaptureFrameInfo* info) {
	for (int i = 0; i < 100; ++i) {
		InvalidateRect(hwnd, nullptr, FALSE);
		Pump();
		HRESULT hr = CaptureAcquireFrame(session, reinterpret_cast<void**>(texture), info);
		if (hr == S_OK) return true;
		CaptureStatus status{};
		CaptureGetStatus(session, &status);
		if (FAILED(status.error)) {
			std::printf("frame error: 0x%08lx\n", static_cast<unsigned long>(status.error));
			return false;
		}
		Sleep(50);
	}
	std::puts("timed out waiting for a frame");
	return false;
}

LONG WINAPI OnCrash(EXCEPTION_POINTERS* e) { SymInitialize(GetCurrentProcess(), nullptr, TRUE); char b[sizeof(SYMBOL_INFO)+256]{}; auto sym = reinterpret_cast<SYMBOL_INFO*>(b); sym->SizeOfStruct = sizeof(SYMBOL_INFO); sym->MaxNameLen = 255; DWORD64 displacement = 0; if (SymFromAddr(GetCurrentProcess(), reinterpret_cast<DWORD64>(e->ExceptionRecord->ExceptionAddress), &displacement, sym)) std::printf("crash: %s + %llu\n", sym->Name, displacement); else std::printf("symbol error: %lu\n", GetLastError()); return EXCEPTION_EXECUTE_HANDLER; }
int main() { SetUnhandledExceptionFilter(OnCrash); setvbuf(stdout, nullptr, _IONBF, 0); std::puts("begin");
	WNDCLASSW wc{};
	wc.lpfnWndProc = WindowProc;
	wc.hInstance = GetModuleHandleW(nullptr);
	wc.lpszClassName = L"CaptureSmokeWindow";
	if (!RegisterClassW(&wc)) return 1;
	HWND window = CreateWindowExW(0, wc.lpszClassName, L"Capture smoke test", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
		100, 100, 500, 400, nullptr, nullptr, wc.hInstance, nullptr);
	if (!window) return 2;
	Pump();
	void* session = nullptr;
	if (FAILED(CaptureCreate(&session))) return 3;
	uint32_t count = 0;
	if (FAILED(CaptureEnumerateWindows(nullptr, 0, &count)) || count == 0) return 4;
	std::vector<CaptureWindow> windows(count);
	if (FAILED(CaptureEnumerateWindows(windows.data(), count, &count))) return 5;
	bool found = false;
	for (auto const& candidate : windows) if (candidate.hwnd == window) found = true;
	if (!found) return 6;
	CaptureRect rect{ 100, 100, 80, 60 };
	if (CaptureSetFrameRate(session, 5) != S_OK || CaptureSetFrameRate(session, 241) != E_INVALIDARG) return 23;
	std::puts("starting capture"); HRESULT hr = CaptureStart(session, window, rect);
	if (FAILED(hr)) { std::printf("start error: 0x%08lx\n", static_cast<unsigned long>(hr)); return 7; }
	std::puts("starting again"); if (SUCCEEDED(CaptureStart(session, window, rect))) return 8;
	ID3D11Texture2D* texture = nullptr;
	CaptureFrameInfo info{};
	std::puts("waiting for frame"); if (!WaitFrame(session, window, &texture, &info)) return 9;
	D3D11_TEXTURE2D_DESC desc{};
	texture->GetDesc(&desc);
	if (desc.Width != 80 || desc.Height != 60 || desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM || info.sequence == 0) return 10;
	ID3D11Device* device = nullptr;
	texture->GetDevice(&device);
	ID3D11DeviceContext* context = nullptr;
	device->GetImmediateContext(&context);
	desc.BindFlags = 0;
	desc.Usage = D3D11_USAGE_STAGING;
	desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	ID3D11Texture2D* staging = nullptr;
	if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) return 11;
	context->CopyResource(staging, texture);
	D3D11_MAPPED_SUBRESOURCE mapped{};
	if (FAILED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) return 12;
	auto pixel = static_cast<unsigned char*>(mapped.pData);
	bool color = pixel[0] == 201 && pixel[1] == 37 && pixel[2] == 19;
	std::printf("first pixel RGB=%u,%u,%u\n", pixel[0], pixel[1], pixel[2]);
	context->Unmap(staging, 0);
	staging->Release(); context->Release(); device->Release(); texture->Release();
	if (!color) return 13;
	std::puts("stopping"); if (FAILED(CaptureStop(session))) return 14; std::puts("stopped");
	rect.width = 10000;
	std::puts("invalid rect"); if (SUCCEEDED(CaptureStart(session, window, rect))) return 15; std::puts("invalid rect handled");
	rect.width = 80;
	std::puts("restart"); if (FAILED(CaptureStart(session, window, rect))) return 16; std::puts("restarted");
	texture = nullptr;
	if (!WaitFrame(session, window, &texture, &info)) return 17;
	texture->Release();
	CaptureStatus before{}, after{};
	if (FAILED(CaptureGetStatus(session, &before))) return 24;
	ULONGLONG until = GetTickCount64() + 2200;
	while (GetTickCount64() < until) {
		InvalidateRect(window, nullptr, FALSE);
		Pump();
		Sleep(5);
	}
	if (FAILED(CaptureGetStatus(session, &after)) || FAILED(after.error)) return 25;
	auto count5 = after.frames_received - before.frames_received;
	std::printf("5 FPS: %llu frames in 2.2 seconds\n", count5);
	if (count5 < 3 || count5 > 12) return 26;
	if (CaptureSetFrameRate(session, 1) != S_OK) return 27;
	if (FAILED(CaptureGetStatus(session, &before))) return 28;
	until = GetTickCount64() + 2200;
	while (GetTickCount64() < until) {
		InvalidateRect(window, nullptr, FALSE);
		Pump();
		Sleep(5);
	}
	if (FAILED(CaptureGetStatus(session, &after)) || FAILED(after.error)) return 29;
	auto count1 = after.frames_received - before.frames_received;
	std::printf("1 FPS after live change: %llu frames in 2.2 seconds\n", count1);
	if (count1 < 2 || count1 > 3) return 30;
	if (CaptureSetFrameRate(session, 60) != S_OK || CaptureSetFrameRate(session, 0) != S_OK) return 31;
	std::puts("destroy"); if (FAILED(CaptureDestroy(session))) return 18; session = nullptr; if (FAILED(CaptureCreate(&session))) return 19; if (FAILED(CaptureStart(session, window, rect))) return 20; texture = nullptr; if (!WaitFrame(session, window, &texture, &info)) return 21; texture->Release(); if (FAILED(CaptureDestroy(session))) return 22;
	DestroyWindow(window);
	std::puts("capture smoke test passed");
	return 0;
}
