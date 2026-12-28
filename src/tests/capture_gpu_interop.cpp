#define NOMINMAX
#include "capture_api.h"
#include <d3d11_4.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <winml/onnxruntime_cxx_api.h>
#include <winml/dml_provider_factory.h>
#ifdef CAPTURE_OCR_INTEGRATION
#include <wincodec.h>
#include <WinMLEpCatalog.h>
#include <opencv2/imgproc.hpp>
#include "ocr_core.h"
#include "yolo_rows.h"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

#ifdef CAPTURE_OCR_INTEGRATION
#include "../ocr/ep_auto.h"
#endif

using Microsoft::WRL::ComPtr;

namespace {
void Check(HRESULT hr, const char* operation) {
	if (FAILED(hr)) {
		char message[256];
		std::snprintf(message, sizeof(message), "%s failed: 0x%08lx", operation, static_cast<unsigned long>(hr));
		throw std::runtime_error(message);
	}
}
struct HandleCloser { void operator()(void* h) const { if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); } };
using Handle = std::unique_ptr<void, HandleCloser>;

#include "gpu_submit_wait.h"
#include "gpu_preprocess_check.h"
#include "gpu_yolo_inference.h"
#ifdef CAPTURE_OCR_INTEGRATION
#include "gpu_ocr_preprocess.h"
#include "capture_yolo_ocr.h"
#endif

LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
	if (message == WM_PAINT) {
		PAINTSTRUCT ps{};
		HDC dc = BeginPaint(hwnd, &ps);
#ifdef CAPTURE_OCR_INTEGRATION
		if (!image_to_display.bgra.empty()) {
			BITMAPINFO bitmap{};
			bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
			bitmap.bmiHeader.biWidth = static_cast<LONG>(image_to_display.width);
			bitmap.bmiHeader.biHeight = -static_cast<LONG>(image_to_display.height);
			bitmap.bmiHeader.biPlanes = 1;
			bitmap.bmiHeader.biBitCount = 32;
			bitmap.bmiHeader.biCompression = BI_RGB;
			StretchDIBits(dc, 0, 0, image_to_display.width, image_to_display.height, 0, 0,
				image_to_display.width, image_to_display.height, image_to_display.bgra.data(), &bitmap, DIB_RGB_COLORS, SRCCOPY);
			EndPaint(hwnd, &ps);
			return 0;
		}
#endif
		RECT client{};
		GetClientRect(hwnd, &client);
		HBRUSH brush = CreateSolidBrush(RGB(201, 37, 19));
		if (brush) { FillRect(dc, &client, brush); DeleteObject(brush); }
		HBRUSH accent = CreateSolidBrush(RGB(11, 177, 235));
		RECT stripe{120, 0, 144, client.bottom};
		if (accent) { FillRect(dc, &stripe, accent); DeleteObject(accent); }
		HBRUSH band = CreateSolidBrush(RGB(83, 91, 13));
		RECT horizontal{0, 120, client.right, 144};
		if (band) { FillRect(dc, &horizontal, band); DeleteObject(band); }
		EndPaint(hwnd, &ps);
		return 0;
	}
	return DefWindowProcW(hwnd, message, wparam, lparam);
}
void Pump() {
	MSG msg{};
	while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
}

struct CaptureApi {
	HMODULE module = nullptr;
	decltype(&CaptureCreate) create = nullptr;
	decltype(&CaptureStart) start = nullptr;
	decltype(&CaptureAcquireFrame) acquire = nullptr;
	decltype(&CaptureGetStatus) status = nullptr;
	decltype(&CaptureDestroy) destroy = nullptr;
	~CaptureApi() { if (module) FreeLibrary(module); }
	template<typename T> T Load(const char* name) {
		auto proc = GetProcAddress(module, name);
		if (!proc) throw std::runtime_error(std::string("Missing capture export: ") + name);
		return reinterpret_cast<T>(proc);
	}
	explicit CaptureApi(const wchar_t* path) {
		module = LoadLibraryW(path);
		if (!module) throw std::runtime_error("Failed to load capture DLL");
		create = Load<decltype(create)>("CaptureCreate");
		start = Load<decltype(start)>("CaptureStart");
		acquire = Load<decltype(acquire)>("CaptureAcquireFrame");
		status = Load<decltype(status)>("CaptureGetStatus");
		destroy = Load<decltype(destroy)>("CaptureDestroy");
	}
};
struct CaptureSession {
	CaptureApi& api;
	void* session = nullptr;
	explicit CaptureSession(CaptureApi& a) : api(a) { Check(api.create(&session), "CaptureCreate"); }
	void Close() {
		if (session) {
			Check(api.destroy(session), "CaptureDestroy");
			session = nullptr;
		}
	}
	~CaptureSession() {
		if (session) {
			const HRESULT hr = api.destroy(session);
			if (FAILED(hr)) std::fprintf(stderr, "CaptureDestroy failed: 0x%08lx\n", static_cast<unsigned long>(hr));
		}
	}
};

void Run(const wchar_t* dll, const wchar_t* model, const wchar_t* model_dir = nullptr, const wchar_t* image_path = nullptr,
	HWND external = nullptr, CaptureRect live_rect = {}, bool gpu_only = false, unsigned frame_count = 1, int auto_ep = 0) {
#ifdef CAPTURE_OCR_INTEGRATION
	if (!external) LoadTestImage(image_path);
	if (external && (!IsWindow(external) || live_rect.x < 0 || live_rect.y < 0 || live_rect.width <= 0 || live_rect.height <= 0))
		throw std::invalid_argument("Invalid live capture window or rectangle");
	const UINT width = external ? static_cast<UINT>(live_rect.width) : image_to_display.width;
	const UINT height = external ? static_cast<UINT>(live_rect.height) : image_to_display.height;
	const bool verify_pixels = !external && !gpu_only;
	const bool readback_pixels = verify_pixels || auto_ep != 0;
#else
	const UINT width = 80, height = 60;
	const bool verify_pixels = true;
	const bool readback_pixels = true;
#endif
	CaptureApi api(dll);
	WNDCLASSW wc{};
	wc.lpfnWndProc = WindowProc;
	wc.hInstance = GetModuleHandleW(nullptr);
	wc.lpszClassName = L"GpuInteropSmokeWindow";
	if (!RegisterClassW(&wc)) throw std::runtime_error("RegisterClass failed");
	#ifdef CAPTURE_OCR_INTEGRATION
		HWND hwnd = external ? external : CreateWindowExW(0, wc.lpszClassName, L"GPU OCR integration test", WS_POPUP | WS_VISIBLE,
			100, 100, width, height, nullptr, nullptr, wc.hInstance, nullptr);
	#else
		HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"GPU interop smoke test", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
			100, 100, 500, 400, nullptr, nullptr, wc.hInstance, nullptr);
	#endif
		if (!hwnd) throw std::runtime_error("CreateWindow failed");
		CaptureSession capture(api);
		Pump();
	#ifdef CAPTURE_OCR_INTEGRATION
		const CaptureRect capture_rect = external ? live_rect : CaptureRect{0, 0, static_cast<int32_t>(width), static_cast<int32_t>(height)};
		Check(api.start(capture.session, hwnd, capture_rect), "CaptureStart");
	#else
		Check(api.start(capture.session, hwnd, CaptureRect{100, 100, 80, 60}), "CaptureStart");
	#endif
#ifdef CAPTURE_OCR_INTEGRATION
	ComPtr<ID3D12Device> persistent_device;
	ComPtr<ID3D12CommandQueue> persistent_queue;
	std::unique_ptr<GpuYoloSession> yolo_session;
	std::unique_ptr<OcrSessions> ocr_sessions;
	std::unique_ptr<GpuYoloPreprocessor> yolo_preprocessor;
	std::unique_ptr<Ort::Env> auto_env;
	std::unique_ptr<ep_auto::Runner> auto_runner;
	std::unique_ptr<ocr::Recognizer> auto_decoder;
	const std::filesystem::path ocr_model = model_dir ? std::filesystem::path(model_dir) / L"PP-OCRv6_small_rec_fp16.onnx" : std::filesystem::path{};
	if (auto_ep) {
		std::puts("Automatic EP mode: capture image and YOLO tensor are read back to CPU; OCR preprocessing and EP input/output use CPU memory");
		auto_env = std::make_unique<Ort::Env>(ORT_LOGGING_LEVEL_WARNING, "capture-auto-ep");
		auto_runner = std::make_unique<ep_auto::Runner>(*auto_env, auto_ep == 2);
		Ort::SessionOptions options;
		options.SetIntraOpNumThreads(4);
		auto_decoder = std::make_unique<ocr::Recognizer>(ocr_model, std::filesystem::path(model_dir) / L"ppocrv6_dict.txt", options);
	}
#endif
	uint64_t previous_sequence = 0;
	for (unsigned frame_index = 0; frame_index < frame_count; ++frame_index) {
	ComPtr<ID3D11Texture2D> source;
	CaptureFrameInfo info{};
	for (int i = 0; i < 100; ++i) {
		if (!external) InvalidateRect(hwnd, nullptr, FALSE);
		Pump();
		void* raw = nullptr;
		HRESULT hr = api.acquire(capture.session, &raw, &info);
		if (hr == S_OK) { source.Attach(static_cast<ID3D11Texture2D*>(raw)); break; }
		if (FAILED(hr)) Check(hr, "CaptureAcquireFrame");
		if (hr != S_FALSE) throw std::runtime_error("Unexpected CaptureAcquireFrame result");
		CaptureStatus status{};
		Check(api.status(capture.session, &status), "CaptureGetStatus");
		Check(status.error, "capture frame processing");
		Sleep(50);
	}
	if (!source) throw std::runtime_error("Timed out waiting for capture frame");
	if (!info.sequence || info.sequence <= previous_sequence) throw std::runtime_error("Capture frame sequence did not advance");
	std::printf("FRAME index=%u sequence=%llu skipped=%llu timestamp_100ns=%lld\n", frame_index + 1,
		static_cast<unsigned long long>(info.sequence),
		static_cast<unsigned long long>(previous_sequence ? info.sequence - previous_sequence - 1 : 0),
		static_cast<long long>(info.system_relative_time_100ns));
	previous_sequence = info.sequence;
	D3D11_TEXTURE2D_DESC desc{};
	source->GetDesc(&desc);
	if (desc.Width != width || desc.Height != height || desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM)
		throw std::runtime_error("Unexpected capture texture format");
	ComPtr<ID3D11Device> d11;
	source->GetDevice(&d11);
	ComPtr<IDXGIDevice> dxgi_device;
	Check(d11.As(&dxgi_device), "Query capture IDXGIDevice");
	ComPtr<IDXGIAdapter> capture_adapter;
	Check(dxgi_device->GetAdapter(&capture_adapter), "Get capture adapter");
	DXGI_ADAPTER_DESC capture_desc{};
	Check(capture_adapter->GetDesc(&capture_desc), "Get capture adapter description");
	if (capture_desc.AdapterLuid.LowPart != info.adapter_luid.LowPart || capture_desc.AdapterLuid.HighPart != info.adapter_luid.HighPart)
		throw std::runtime_error("Capture metadata and D3D11 adapter LUID differ");
	ComPtr<ID3D11DeviceContext> context;
	d11->GetImmediateContext(&context);
	ComPtr<IDXGIFactory4> factory;
	Check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");
	ComPtr<IDXGIAdapter1> adapter;
	Check(factory->EnumAdapterByLuid(info.adapter_luid, IID_PPV_ARGS(&adapter)), "EnumAdapterByLuid");
	ComPtr<ID3D12Device> d12;
#ifdef CAPTURE_OCR_INTEGRATION
	if (!persistent_device) {
		Check(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&persistent_device)), "D3D12CreateDevice");
		D3D12_COMMAND_QUEUE_DESC queue_desc{};
		queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
		Check(persistent_device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&persistent_queue)), "Create D3D12 queue");
		if (!auto_ep) {
			yolo_session = std::make_unique<GpuYoloSession>(persistent_device.Get(), persistent_queue.Get(), model);
			ocr_sessions = std::make_unique<OcrSessions>(persistent_device.Get(), yolo_session->Device(), yolo_session->Api(), persistent_queue.Get(), model_dir, verify_pixels);
		}
		yolo_preprocessor = std::make_unique<GpuYoloPreprocessor>(persistent_device.Get());
	}
	d12 = persistent_device;
#else
	Check(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&d12)), "D3D12CreateDevice");
#endif
	const LUID actual = d12->GetAdapterLuid();
	if (actual.LowPart != info.adapter_luid.LowPart || actual.HighPart != info.adapter_luid.HighPart)
		throw std::runtime_error("D3D11 capture and D3D12 adapter LUID differ");
	std::printf("capture/D3D12 LUID: %08lx:%08lx\n", static_cast<unsigned long>(actual.HighPart), static_cast<unsigned long>(actual.LowPart));

	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
	desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
	ComPtr<ID3D11Texture2D> shared11;
	Check(d11->CreateTexture2D(&desc, nullptr, &shared11), "Create shared D3D11 texture");
	ComPtr<IDXGIResource1> dxgi_resource;
	Check(shared11.As(&dxgi_resource), "Query IDXGIResource1");
	HANDLE raw_texture = nullptr;
	Check(dxgi_resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &raw_texture), "Create shared texture handle");
	Handle texture_handle(raw_texture);
	ComPtr<ID3D12Resource> shared12;
	Check(d12->OpenSharedHandle(texture_handle.get(), IID_PPV_ARGS(&shared12)), "Open D3D12 shared texture");

	ComPtr<ID3D12Fence> fence;
	Check(d12->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fence)), "Create shared fence");
	HANDLE raw_fence = nullptr;
	Check(d12->CreateSharedHandle(fence.Get(), nullptr, GENERIC_ALL, nullptr, &raw_fence), "Create shared fence handle");
	Handle fence_handle(raw_fence);
	ComPtr<ID3D11Device5> d11_5;
	ComPtr<ID3D11DeviceContext4> context4;
	Check(d11.As(&d11_5), "Query ID3D11Device5");
	Check(context.As(&context4), "Query ID3D11DeviceContext4");
	ComPtr<ID3D11Fence> fence11;
	Check(d11_5->OpenSharedFence(fence_handle.get(), IID_PPV_ARGS(&fence11)), "Open shared fence");
	ComPtr<ID3D11Multithread> lock;
	Check(context.As(&lock), "Query ID3D11Multithread");
	lock->Enter();
	context->CopyResource(shared11.Get(), source.Get());
	HRESULT signal = context4->Signal(fence11.Get(), 1);
	context->Flush();
	lock->Leave();
	Check(signal, "Signal D3D11 shared fence");

	ComPtr<ID3D12CommandQueue> queue;
#ifdef CAPTURE_OCR_INTEGRATION
	queue = persistent_queue;
#else
	D3D12_COMMAND_QUEUE_DESC queue_desc{};
	queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
	Check(d12->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)), "Create D3D12 queue");
#endif
	Check(queue->Wait(fence.Get(), 1), "Queue wait for D3D11 fence");
	D3D12_RESOURCE_DESC texture_desc = shared12->GetDesc();
	D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
	UINT rows = 0;
	UINT64 row_bytes = 0, total = 0;
	d12->GetCopyableFootprints(&texture_desc, 0, 1, 0, &footprint, &rows, &row_bytes, &total);
	D3D12_HEAP_PROPERTIES heap{};
	heap.Type = D3D12_HEAP_TYPE_READBACK;
	D3D12_RESOURCE_DESC read_desc{};
	read_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	read_desc.Width = total;
	read_desc.Height = 1;
	read_desc.DepthOrArraySize = 1;
	read_desc.MipLevels = 1;
	read_desc.SampleDesc.Count = 1;
	read_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	ComPtr<ID3D12Resource> readback;
	if (readback_pixels)
		Check(d12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &read_desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)), "Create verification readback");
	ComPtr<ID3D12CommandAllocator> allocator;
	ComPtr<ID3D12GraphicsCommandList> list;
	Check(d12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "Create command allocator");
	Check(d12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)), "Create command list");
	D3D12_RESOURCE_BARRIER barrier{};
	barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	barrier.Transition.pResource = shared12.Get();
	barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
	barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
	barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
	list->ResourceBarrier(1, &barrier);
	if (readback_pixels) {
		D3D12_TEXTURE_COPY_LOCATION src{};
		src.pResource = shared12.Get(); src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		D3D12_TEXTURE_COPY_LOCATION dst{};
		dst.pResource = readback.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; dst.PlacedFootprint = footprint;
		list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
	}
	Check(list->Close(), "Close command list");
	SubmitAndWait(d12.Get(), queue.Get(), list.Get());
	void* mapped = nullptr;
	const unsigned char* pixels = nullptr;
	if (readback) {
		D3D12_RANGE read_range{0, static_cast<SIZE_T>(total)};
		Check(readback->Map(0, &read_range, &mapped), "Map verification readback");
		pixels = static_cast<const unsigned char*>(mapped) + footprint.Offset;
	}
#ifdef CAPTURE_OCR_INTEGRATION
	bool correct = rows == height && row_bytes >= width * 4;
	for (UINT y = 0; verify_pixels && correct && y < height; ++y) {
		for (UINT x = 0; x < width; ++x) {
			const auto* p = pixels + y * footprint.Footprint.RowPitch + x * 4;
			const auto* expected = image_to_display.bgra.data() + (static_cast<size_t>(y) * width + x) * 4;
			if (p[0] != expected[2] || p[1] != expected[1] || p[2] != expected[0]) { correct = false; break; }
		}
	}
	if (!correct) throw std::runtime_error("Captured image pixels or dimensions differ from the expected image");
	if (verify_pixels) std::puts("PASS: displayed image captured and verified");
	else if (!pixels) std::puts("No application image/tensor readback; outputs use CPU memory and provider fallback may transfer data");
	yolo_preprocessor->Run(d12.Get(), queue.Get(), shared12.Get(), pixels, footprint.Footprint.RowPitch, width, height,
		[&](ID3D12Resource* tensor, const std::vector<float>& cpu_tensor) {
			std::vector<float> detections;
			OcrFunction recognize, reference;
			if (auto_ep) {
				auto input = cpu_tensor;
				detections = auto_runner->Run(model, input, {1, 3, 640, 640});
				recognize = [&](const cv::Mat& image, const ocr::Detection& box) {
					auto input = ocr::PrepareRecognitionInput(image, box);
					return auto_decoder->DecodeProbabilities(auto_runner->Run(ocr_model.c_str(), input.data, input.shape));
				};
			} else {
				detections = yolo_session->Infer(tensor);
				recognize = [&](const cv::Mat&, const ocr::Detection& box) {
					return ocr_sessions->preprocessor.Recognize(d12.Get(), queue.Get(), shared12.Get(), yolo_session->Api(), *ocr_sessions->gpu,
						box.box[0].x, box.box[0].y, box.box[2].x, box.box[2].y, width, height);
				};
				if (ocr_sessions->cpu) reference = [&](const cv::Mat& image, const ocr::Detection& box) { return ocr_sessions->cpu->RecognizeRegion(image, box); };
			}
			if (detections.size() != 300 * 6 || !std::all_of(detections.begin(), detections.end(), [](float v) { return std::isfinite(v); }))
				throw std::runtime_error("YOLO output has unexpected size or non-finite values");
			const auto output = RecognizeYoloResults(detections, recognize, reference, pixels, footprint.Footprint.RowPitch, width, height);
			PrintRecognitions(output, auto_ep != 0);
		});
#else
	bool correct = rows == 60 && row_bytes >= 80 * 4;
	size_t base_count = 0, accent_count = 0, band_count = 0;
	for (UINT y = 0; correct && y < 60; ++y) {
		for (UINT x = 0; x < 80; ++x) {
			const auto p = pixels + y * footprint.Footprint.RowPitch + x * 4;
			if (p[0] == 201 && p[1] == 37 && p[2] == 19) ++base_count;
			else if (p[0] == 11 && p[1] == 177 && p[2] == 235) ++accent_count;
			else if (p[0] == 83 && p[1] == 91 && p[2] == 13) ++band_count;
			else { correct = false; break; }
		}
	}
	if (!correct || !base_count || !accent_count || !band_count) {
		D3D12_RANGE written{0, 0};
		readback->Unmap(0, &written);
		throw std::runtime_error("Shared texture pixels differ from expected test pattern");
	}
	std::puts("PASS: capture D3D11 texture -> shared GPU texture -> D3D12; all pixels verified using CPU readback");
	VerifyGpuPreprocess(d12.Get(), queue.Get(), shared12.Get(), pixels, footprint.Footprint.RowPitch, 80, 60,
		[&](ID3D12Resource* tensor, const std::vector<float>&) {
			if (!model) return;
			const auto result = InferGpuYolo(d12.Get(), queue.Get(), tensor, model);
			if (!std::all_of(result.begin(), result.end(), [](float v) { return std::isfinite(v); }))
				throw std::runtime_error("YOLO output contains non-finite values");
			std::puts("PASS: captured texture -> GPU preprocessing -> DirectML YOLO output");
		});
	VerifyGpuPreprocess(d12.Get(), queue.Get(), shared12.Get(), pixels, footprint.Footprint.RowPitch, 40, 60);
	VerifyGpuPreprocess(d12.Get(), queue.Get(), shared12.Get(), pixels, footprint.Footprint.RowPitch, 79, 59);
#endif
	if (readback) {
		D3D12_RANGE written{0, 0};
		readback->Unmap(0, &written);
	}
	}
#ifdef CAPTURE_OCR_INTEGRATION
	yolo_preprocessor.reset();
	ocr_sessions.reset();
	yolo_session.reset();
	auto_decoder.reset();
	auto_runner.reset();
	auto_env.reset();
	persistent_queue.Reset();
	persistent_device.Reset();
#endif
	capture.Close();
	std::puts("Capture session closed");
	if (!external && !DestroyWindow(hwnd)) throw std::runtime_error("DestroyWindow failed");
}
}

int wmain(int argc, wchar_t** argv) {
	setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef CAPTURE_OCR_INTEGRATION
	if (argc < 5) {
		std::fprintf(stderr, "Usage: ffxiv_dx11.exe <capture DLL> <YOLO model> <model directory> <image> [--gpu-only | --ep-auto | --ep-auto-install] [--frames N]\n"
			"   or: ffxiv_dx11.exe <capture DLL> <YOLO model> <model directory> --window <HWND> <x> <y> <width> <height> [--ep-auto | --ep-auto-install] [--frames N]\n");
		return 2;
	}
	const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	if (FAILED(hr)) { std::fprintf(stderr, "COM initialization failed\n"); return 1; }
	int result = 0;
	try {
		const bool live = std::wstring(argv[4]) == L"--window";
		if (live && argc < 10) throw std::invalid_argument("Expected HWND and four rectangle coordinates");
		HWND hwnd = nullptr;
		CaptureRect rect{};
		if (live) {
			hwnd = reinterpret_cast<HWND>(static_cast<uintptr_t>(std::stoull(argv[5], nullptr, 0)));
			if (!hwnd) throw std::invalid_argument("Window handle must be nonzero");
			rect = {std::stoi(argv[6]), std::stoi(argv[7]), std::stoi(argv[8]), std::stoi(argv[9])};
		}
		bool gpu_only = live;
		bool gpu_only_explicit = false;
		int auto_ep = 0;
		unsigned frames = 1;
		bool frames_set = false;
		for (int i = live ? 10 : 5; i < argc; ++i) {
			const std::wstring option(argv[i]);
			if (option == L"--gpu-only" && !gpu_only_explicit) { gpu_only = true; gpu_only_explicit = true; }
			else if ((option == L"--ep-auto" || option == L"--ep-auto-install") && !auto_ep) auto_ep = option == L"--ep-auto-install" ? 2 : 1;
			else if (option == L"--frames" && !frames_set && i + 1 < argc) {
				size_t end = 0;
				const std::wstring value(argv[++i]);
				const unsigned long count = std::stoul(value, &end);
				if (end != value.size() || count == 0 || count > 1000) throw std::invalid_argument("Frame count must be 1-1000");
				frames = static_cast<unsigned>(count);
				frames_set = true;
			} else throw std::invalid_argument("Unknown or duplicate option");
		}
		if (auto_ep && gpu_only_explicit) throw std::invalid_argument("Automatic EP mode requires CPU readback and cannot be combined with --gpu-only");
		Run(argv[1], argv[2], argv[3], live ? nullptr : argv[4], hwnd, rect, gpu_only, frames, auto_ep);
	}
	catch (const std::exception& e) { std::fprintf(stderr, "capture_yolo_ocr: %s\n", e.what()); result = 1; }
	CoUninitialize();
	return result;
#else
	if (argc < 2 || argc > 3) { std::fprintf(stderr, "Usage: ffxiv_dx11.exe <absolute path to capture DLL> [YOLO model]\n"); return 2; }
	try { Run(argv[1], argc == 3 ? argv[2] : nullptr); return 0; }
	catch (const std::exception& e) { std::fprintf(stderr, "capture_gpu_interop: %s\n", e.what()); return 1; }
#endif
}
