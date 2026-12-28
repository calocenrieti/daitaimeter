#include "pch.h"
#include "capture_api.h"
#include "capture_internal.h"
#include "frame_rate_limiter.h"
#include "log_queue.h"

#include <d3d11.h>
#include <d3d11_4.h>
#include <roapi.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <dxgi1_6.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <algorithm>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "runtimeobject.lib")
#pragma comment(lib, "windowsapp.lib")

using namespace winrt;
using namespace winrt::Windows::Foundation::Metadata;
using namespace winrt::Windows::Graphics;
using namespace winrt::Windows::Graphics::Capture;
using namespace winrt::Windows::Graphics::DirectX;
using namespace winrt::Windows::Graphics::DirectX::Direct3D11;

namespace {
constexpr auto PixelFormat = DirectXPixelFormat::B8G8R8A8UIntNormalized;
constexpr char Shader[] = R"(
Texture2D<float4> source : register(t0);
RWTexture2D<float4> outputTexture : register(u0);
[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID) {
	uint width, height;
	outputTexture.GetDimensions(width, height);
	if (id.x < width && id.y < height)
		outputTexture[id.xy] = source.Load(int3(id.xy, 0));
}
)";

struct Apartment {
	HRESULT result = RoInitialize(RO_INIT_MULTITHREADED);
	~Apartment() { if (SUCCEEDED(result)) RoUninitialize(); }
	void check() const { if (result != RPC_E_CHANGED_MODE) check_hresult(result); }
};

HRESULT ExceptionResult() noexcept {
	try { throw; }
	catch (winrt::hresult_error const& e) { return e.code(); }
	catch (std::bad_alloc const&) { return E_OUTOFMEMORY; }
	catch (...) { OutputDebugStringW(L"ff14dpsdll: unexpected native exception\n"); return E_FAIL; }
}

// Copies into a fixed ABI buffer and returns the untruncated source length, so the caller can
// tell a complete string from a truncated one.
size_t CopyString(char* destination, size_t capacity, const std::string& source) {
	if (!capacity) return source.size();
	const size_t copied = (std::min)(source.size(), capacity - 1);
	if (copied) std::memcpy(destination, source.data(), copied);
	destination[copied] = '\0';
	return source.size();
}

std::string ReadString(const char* source, size_t capacity) {
	size_t length = 0;
	while (length < capacity && source[length]) ++length;
	return std::string(source, length);
}

std::string JsonEscape(const std::string& value) {
	std::string out;
	for (const unsigned char ch : value) {
		switch (ch) {
		case '"': out += "\\\""; break;
		case '\\': out += "\\\\"; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default:
			if (ch < 0x20) {
				char escaped[8];
				std::snprintf(escaped, sizeof(escaped), "\\u%04x", ch);
				out += escaped;
			} else {
				out.push_back(static_cast<char>(ch));
			}
		}
	}
	return out;
}

std::string DiagnosticJson(const ocr::offline::RawLogRecord& record) {
	if (!record.diagnostic_json.empty()) return record.diagnostic_json;
	std::string json = "[";
	for (size_t i = 0; i < record.diagnostics.size(); ++i) {
		if (i != 0) json += ',';
		const auto& diagnostic = record.diagnostics[i];
		json += "{\"kind\":" + std::to_string(static_cast<int>(diagnostic.kind));
		json += ",\"trackingId\":" + std::to_string(diagnostic.tracking_id);
		json += ",\"box\":[" + std::to_string(diagnostic.box.x1) + ',' +
			std::to_string(diagnostic.box.y1) + ',' + std::to_string(diagnostic.box.x2) + ',' +
			std::to_string(diagnostic.box.y2) + ']';
		json += ",\"yoloConfidence\":" + std::to_string(diagnostic.detection_confidence);
		json += ",\"ocrConfidence\":" + std::to_string(diagnostic.ocr_confidence);
		json += ",\"ocrOk\":";
		json += diagnostic.ocr_ok ? "true" : "false";
		json += ",\"observations\":" + std::to_string(diagnostic.observations);
		json += ",\"text\":\"";
		json += JsonEscape(diagnostic.text);
		json += "\"}";
	}
	json += ']';
	return json;
}

void ToNative(const ocr::offline::RawLogRecord& source, CaptureLogRecord& target) {
	std::memset(&target, 0, sizeof(target));
	target.send_id = source.send_id;
	target.frame_id = source.frame_id;
	target.capture_time_ms = source.capture_time_ms;
	target.first_seen_ms = source.first_seen_ms;
	target.text_length = static_cast<uint32_t>(CopyString(target.text, sizeof(target.text), source.text));
	target.has_timestamp = source.has_timestamp ? 1u : 0u;
	target.damage_type = source.damage_type;
	target.reason = static_cast<int32_t>(source.reason);
	target.uncertain = source.uncertain ? 1u : 0u;
	target.note_count = static_cast<uint32_t>((std::min)(source.notes.size(), size_t{ CAPTURE_LOG_NOTE_COUNT }));
	for (uint32_t i = 0; i < target.note_count; ++i)
		CopyString(target.notes[i], CAPTURE_LOG_NOTE_CAPACITY, source.notes[i]);
	target.row_id_count = static_cast<uint32_t>((std::min)(source.row_ids.size(), size_t{ CAPTURE_LOG_ROW_ID_COUNT }));
	for (uint32_t i = 0; i < target.row_id_count; ++i) target.row_ids[i] = source.row_ids[i];
	target.parent_row_id = source.parent_row_id;
	target.confidence = source.confidence;
	target.status = static_cast<int32_t>(source.status);
	CopyString(target.session_id, sizeof(target.session_id), source.session_id);
	const std::string diagnostics = DiagnosticJson(source);
	if (diagnostics.size() >= CAPTURE_LOG_DIAGNOSTIC_CAPACITY) {
		const std::string truncated = "[{\"error\":\"diagnostics_too_large\"}]";
		target.diagnostic_length = static_cast<uint32_t>(CopyString(target.diagnostics, sizeof(target.diagnostics), truncated));
	} else {
		target.diagnostic_length = static_cast<uint32_t>(CopyString(target.diagnostics, sizeof(target.diagnostics), diagnostics));
	}
}

ocr::offline::RawLogRecord FromNative(const CaptureLogRecord& source) {
	ocr::offline::RawLogRecord record;
	record.send_id = source.send_id;
	record.frame_id = source.frame_id;
	record.capture_time_ms = source.capture_time_ms;
	record.first_seen_ms = source.first_seen_ms;
	record.text = ReadString(source.text, sizeof(source.text));
	record.has_timestamp = source.has_timestamp != 0;
	record.damage_type = source.damage_type;
	record.reason = static_cast<ocr::offline::CommitReason>((std::clamp)(source.reason, 0, 2));
	record.uncertain = source.uncertain != 0;
	const uint32_t notes = (std::min)(source.note_count, uint32_t{ CAPTURE_LOG_NOTE_COUNT });
	record.notes.reserve(notes);
	for (uint32_t i = 0; i < notes; ++i)
		record.notes.push_back(ReadString(source.notes[i], CAPTURE_LOG_NOTE_CAPACITY));
	const uint32_t rowIds = (std::min)(source.row_id_count, uint32_t{ CAPTURE_LOG_ROW_ID_COUNT });
	record.row_ids.assign(source.row_ids, source.row_ids + rowIds);
	record.parent_row_id = source.parent_row_id;
	record.confidence = source.confidence;
	record.status = static_cast<ocr::offline::RowStatus>((std::clamp)(source.status, 0, 2));
	record.session_id = ReadString(source.session_id, sizeof(source.session_id));
	record.diagnostic_json = ReadString(source.diagnostics, sizeof(source.diagnostics));
	return record;
}

bool IsFf14Window(HWND window) {
	if (!IsWindow(window) || !IsWindowVisible(window) || GetWindow(window, GW_OWNER)) return false;
	DWORD pid = 0;
	GetWindowThreadProcessId(window, &pid);
	if (!pid) return false;
	HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
	if (!process) return false;
	wchar_t path[32768];
	DWORD length = static_cast<DWORD>(std::size(path));
	BOOL ok = QueryFullProcessImageNameW(process, 0, path, &length);
	CloseHandle(process);
	if (!ok) return false;
	const wchar_t* name = wcsrchr(path, L'\\');
	return _wcsicmp(name ? name + 1 : path, L"ffxiv_dx11.exe") == 0;
}

struct Enumeration {
	std::vector<CaptureWindow> windows;
	HRESULT error = S_OK;
};
BOOL CALLBACK EnumWindow(HWND hwnd, LPARAM parameter) noexcept {
	auto& result = *reinterpret_cast<Enumeration*>(parameter);
	try {
		if (IsFf14Window(hwnd)) {
			DWORD pid = 0;
			GetWindowThreadProcessId(hwnd, &pid);
			result.windows.push_back({ hwnd, pid });
		}
		return TRUE;
	} catch (...) {
		result.error = ExceptionResult();
		return FALSE;
	}
}

struct ContextLock {
	ID3D11Multithread* multithread;
	explicit ContextLock(ID3D11Multithread* value) : multithread(value) { multithread->Enter(); }
	~ContextLock() { multithread->Leave(); }
};

struct MtaLifetime {
	static std::mutex& Mutex() { static std::mutex mutex; return mutex; }
	static unsigned& Count() { static unsigned count = 0; return count; }
	CO_MTA_USAGE_COOKIE cookie{};
	MtaLifetime() {
		std::lock_guard lock(Mutex());
		check_hresult(CoIncrementMTAUsage(&cookie));
		++Count();
	}
	~MtaLifetime() {
		std::lock_guard lock(Mutex());
		if (--Count() == 0) winrt::clear_factory_cache();
		CoDecrementMTAUsage(cookie);
	}
};

struct Session : std::enable_shared_from_this<Session> {
	MtaLifetime mta;
	std::mutex mutex;
	CaptureRect rect{};
	CaptureStatus status{};
	// Committed battle-log records waiting for CapturePollLogs. Bounded so a stalled consumer
	// cannot grow the DLL without limit; the drop count is reported through CaptureStatus.
	ff14dps::LogQueue logs{ 4096 };
	CaptureFrameInfo latestInfo{};
	FrameRateLimiter frameRateLimiter;
	com_ptr<ID3D11Texture2D> latest;
	com_ptr<ID3D11Device> device;
	com_ptr<ID3D11DeviceContext> context;
	com_ptr<ID3D11ComputeShader> shader;
	IDirect3DDevice winDevice{ nullptr };
	GraphicsCaptureItem item{ nullptr };
	Direct3D11CaptureFramePool pool{ nullptr };
	GraphicsCaptureSession capture{ nullptr };
	SizeInt32 poolSize{};
	LUID adapterLuid{};
    uint64_t generation = 0;

	bool ValidRect(SizeInt32 size) const {
		return rect.x >= 0 && rect.y >= 0 && rect.width > 0 && rect.height > 0 &&
			static_cast<int64_t>(rect.x) + rect.width <= size.Width &&
			static_cast<int64_t>(rect.y) + rect.height <= size.Height;
	}

	void Initialize(HWND window, CaptureRect area) {
		std::lock_guard lock(mutex);
		if (status.running || pool) throw hresult_error(HRESULT_FROM_WIN32(ERROR_INVALID_STATE));
		if (!IsFf14Window(window)) throw hresult_error(HRESULT_FROM_WIN32(ERROR_NOT_FOUND));
		if (IsIconic(window)) throw hresult_error(HRESULT_FROM_WIN32(ERROR_INVALID_STATE));
		if (!GraphicsCaptureSession::IsSupported()) throw hresult_error(HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED));
		rect = area;
		auto factory = get_activation_factory<GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
		check_hresult(factory->CreateForWindow(window, guid_of<GraphicsCaptureItem>(), put_abi(item)));
		poolSize = item.Size();
		if (!ValidRect(poolSize)) throw hresult_invalid_argument();

		com_ptr<IDXGIFactory6> dxgiFactory;
		check_hresult(CreateDXGIFactory1(guid_of<IDXGIFactory6>(), dxgiFactory.put_void()));
		com_ptr<IDXGIAdapter1> selectedAdapter;
		for (UINT index = 0;; ++index) {
			com_ptr<IDXGIAdapter1> candidate;
			HRESULT hr = dxgiFactory->EnumAdapterByGpuPreference(index, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, guid_of<IDXGIAdapter1>(), candidate.put_void());
			if (hr == DXGI_ERROR_NOT_FOUND) break;
			check_hresult(hr);
			DXGI_ADAPTER_DESC1 adapterDesc{};
			check_hresult(candidate->GetDesc1(&adapterDesc));
			if (!(adapterDesc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) { selectedAdapter = std::move(candidate); break; }
		}
		if (!selectedAdapter) throw hresult_error(DXGI_ERROR_NOT_FOUND);
		D3D_FEATURE_LEVEL level{};
		check_hresult(D3D11CreateDevice(selectedAdapter.get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
			D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
			device.put(), &level, context.put()));
		if (level < D3D_FEATURE_LEVEL_11_0) throw hresult_error(HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED));
		auto multithread = context.as<ID3D11Multithread>();
		multithread->SetMultithreadProtected(TRUE);
		auto dxgi = device.as<IDXGIDevice>();
		com_ptr<IDXGIAdapter> adapter;
		check_hresult(dxgi->GetAdapter(adapter.put()));
		DXGI_ADAPTER_DESC desc{};
		check_hresult(adapter->GetDesc(&desc));
		adapterLuid = desc.AdapterLuid;
		com_ptr<IInspectable> inspectable;
		check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.get(), inspectable.put()));
		winDevice = inspectable.as<IDirect3DDevice>();
		com_ptr<ID3DBlob> code, errors;
		HRESULT compile = D3DCompile(Shader, sizeof(Shader) - 1, "CaptureCrop", nullptr, nullptr,
			"main", "cs_5_0", 0, 0, code.put(), errors.put());
		if (FAILED(compile) && errors) OutputDebugStringA(static_cast<char const*>(errors->GetBufferPointer()));
		check_hresult(compile);
		check_hresult(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, shader.put()));
		pool = Direct3D11CaptureFramePool::CreateFreeThreaded(winDevice, PixelFormat, 2, poolSize);
		capture = pool.CreateCaptureSession(item);
		if (ApiInformation::IsPropertyPresent(
			L"Windows.Graphics.Capture.GraphicsCaptureSession", L"IsBorderRequired")) {
			capture.IsBorderRequired(false);
		}
		auto weak = weak_from_this();
		auto currentGeneration = ++generation;
		pool.FrameArrived([weak, currentGeneration](auto const& sender, auto const&) {
			if (auto self = weak.lock()) self->OnFrame(sender, currentGeneration);
		});
		item.Closed([weak, currentGeneration](auto const&, auto const&) {
			if (auto self = weak.lock()) {
				std::lock_guard guard(self->mutex);
				if (self->status.running && self->generation == currentGeneration) {
					self->status.running = 0;
					self->status.error = HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE);
				}
			}
		});
		status = {};
		status.running = 1;
		status.content_width = rect.width;
		status.content_height = rect.height;
		frameRateLimiter.Reset();
		capture.StartCapture();
	}

	void OnFrame(Direct3D11CaptureFramePool const& sender, uint64_t currentGeneration) noexcept {
		std::lock_guard lock(mutex);
		if (!status.running || generation != currentGeneration) return;
		try {
			auto frame = sender.TryGetNextFrame();
			if (!frame) return;
			auto size = frame.ContentSize();
			status.content_width = rect.width;
			status.content_height = rect.height;
			if (!ValidRect(size)) throw hresult_error(HRESULT_FROM_WIN32(ERROR_INVALID_DATA));
			if (size.Width != poolSize.Width || size.Height != poolSize.Height) {
				frame.Close();
				poolSize = size;
				sender.Recreate(winDevice, PixelFormat, 2, size);
				return;
			}
			auto timestamp = frame.SystemRelativeTime().count();
			if (!frameRateLimiter.ShouldProcess(timestamp)) return;
			auto access = frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
			com_ptr<ID3D11Texture2D> source;
			check_hresult(access->GetInterface(guid_of<ID3D11Texture2D>(), source.put_void()));
			D3D11_TEXTURE2D_DESC inputDesc{};
			inputDesc.Width = static_cast<UINT>(rect.width);
			inputDesc.Height = static_cast<UINT>(rect.height);
			inputDesc.MipLevels = 1;
			inputDesc.ArraySize = 1;
			inputDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
			inputDesc.SampleDesc.Count = 1;
			inputDesc.Usage = D3D11_USAGE_DEFAULT;
			inputDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			com_ptr<ID3D11Texture2D> cropped;
			check_hresult(device->CreateTexture2D(&inputDesc, nullptr, cropped.put()));
			D3D11_BOX box{ static_cast<UINT>(rect.x), static_cast<UINT>(rect.y), 0,
				static_cast<UINT>(rect.x + rect.width), static_cast<UINT>(rect.y + rect.height), 1 };
			auto multithread = context.as<ID3D11Multithread>();
			ContextLock contextLock(multithread.get());
			context->CopySubresourceRegion(cropped.get(), 0, 0, 0, 0, source.get(), 0, &box);
			com_ptr<ID3D11ShaderResourceView> inputView;
			check_hresult(device->CreateShaderResourceView(cropped.get(), nullptr, inputView.put()));
			auto outputDesc = inputDesc;
			outputDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
			outputDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
			com_ptr<ID3D11Texture2D> output;
			check_hresult(device->CreateTexture2D(&outputDesc, nullptr, output.put()));
			com_ptr<ID3D11UnorderedAccessView> outputView;
			check_hresult(device->CreateUnorderedAccessView(output.get(), nullptr, outputView.put()));
			auto srv = inputView.get();
			auto uav = outputView.get();
			context->CSSetShader(shader.get(), nullptr, 0);
			context->CSSetShaderResources(0, 1, &srv);
			context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
			context->Dispatch((inputDesc.Width + 15) / 16, (inputDesc.Height + 15) / 16, 1);
			srv = nullptr;
			uav = nullptr;
			context->CSSetShaderResources(0, 1, &srv);
			context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
			context->CSSetShader(nullptr, nullptr, 0);
			context->Flush();
			check_hresult(device->GetDeviceRemovedReason());
			if (latest) ++status.frames_replaced;
			++status.frames_received;
			latestInfo = { status.frames_received, timestamp, inputDesc.Width,
				inputDesc.Height, static_cast<uint32_t>(outputDesc.Format), adapterLuid };
			latest = std::move(output);
		} catch (...) {
			status.error = ExceptionResult();
			status.running = 0;
		}
	}

	void Stop() {
		GraphicsCaptureSession oldCapture{ nullptr };
		Direct3D11CaptureFramePool oldPool{ nullptr };
		{
			std::lock_guard lock(mutex);
			status.running = 0;
			oldCapture = std::exchange(capture, nullptr);
			oldPool = std::exchange(pool, nullptr);
			item = nullptr;
			latest = nullptr;
		}
		if (oldCapture) oldCapture.Close();
		if (oldPool) oldPool.Close();
		std::lock_guard lock(mutex);
		winDevice = nullptr;
		shader = nullptr;
		context = nullptr;
		device = nullptr;
	}
};
using Handle = std::shared_ptr<Session>;
}

HRESULT __cdecl CaptureEnumerateWindows(CaptureWindow* windows, uint32_t capacity, uint32_t* count) {
	if (!count || (!windows && capacity)) return E_INVALIDARG;
	try {
		Enumeration result;
		SetLastError(ERROR_SUCCESS);
		if (!EnumWindows(EnumWindow, reinterpret_cast<LPARAM>(&result)) && SUCCEEDED(result.error)) {
			DWORD error = GetLastError();
			return error ? HRESULT_FROM_WIN32(error) : E_FAIL;
		}
		if (FAILED(result.error)) return result.error;
		*count = static_cast<uint32_t>(result.windows.size());
		if (capacity < *count) return windows ? HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER) : S_OK;
		std::copy(result.windows.begin(), result.windows.end(), windows);
		return S_OK;
	} catch (...) { return ExceptionResult(); }
}
HRESULT __cdecl CaptureCreate(void** session) {
	if (!session) return E_INVALIDARG;
	*session = nullptr;
	try { *session = new Handle(std::make_shared<Session>()); return S_OK; }
	catch (...) { return ExceptionResult(); }
}
HRESULT __cdecl CaptureStart(void* session, HWND window, CaptureRect rect) {
	if (!session) return E_INVALIDARG;
	try {
		Apartment apartment; apartment.check();
		auto& self = **static_cast<Handle*>(session);
		{ std::lock_guard lock(self.mutex); if (self.pool || self.status.running) return HRESULT_FROM_WIN32(ERROR_INVALID_STATE); }
		try { self.Initialize(window, rect); }
		catch (...) {
			HRESULT error = ExceptionResult();
			self.Stop();
			{ std::lock_guard lock(self.mutex); self.status.error = error; }
			return error;
		}
		return S_OK;
	} catch (...) { return ExceptionResult(); }
}
HRESULT __cdecl CaptureStop(void* session) {
	if (!session) return E_INVALIDARG;
	try { Apartment apartment; apartment.check(); (**static_cast<Handle*>(session)).Stop(); return S_OK; }
	catch (...) { return ExceptionResult(); }
}
HRESULT __cdecl CaptureSetFrameRate(void* session, uint32_t framesPerSecond) {
	if (!session) return E_INVALIDARG;
	auto& self = **static_cast<Handle*>(session);
	std::lock_guard lock(self.mutex);
	return self.frameRateLimiter.SetRate(framesPerSecond) ? S_OK : E_INVALIDARG;
}
HRESULT __cdecl CaptureGetStatus(void* session, CaptureStatus* status) {
	if (!session || !status) return E_INVALIDARG;
	auto& self = **static_cast<Handle*>(session);
	std::lock_guard lock(self.mutex);
	*status = self.status;
	status->logs_pending = self.logs.size();
	status->logs_dropped = self.logs.dropped();
	status->adapter_luid = self.adapterLuid;
	return S_OK;
}
HRESULT __cdecl CaptureAcquireFrame(void* session, void** texture, CaptureFrameInfo* info) {
	if (!session || !texture || !info) return E_INVALIDARG;
	*texture = nullptr;
	auto& self = **static_cast<Handle*>(session);
	std::lock_guard lock(self.mutex);
	if (!self.latest) return S_FALSE;
	*info = self.latestInfo;
	*texture = self.latest.detach();
	return S_OK;
}
HRESULT __cdecl CapturePollLogs(void* session, CaptureLogRecord* records, uint32_t capacity, uint32_t* count) {
	if (!session || !count || (!records && capacity)) return E_INVALIDARG;
	try {
		auto& self = **static_cast<Handle*>(session);
		if (!records) {
			*count = static_cast<uint32_t>(self.logs.size());
			return S_OK;
		}
		std::vector<ocr::offline::RawLogRecord> drained(capacity);
		const size_t taken = self.logs.Pop(drained.data(), capacity);
		for (size_t i = 0; i < taken; ++i) ToNative(drained[i], records[i]);
		*count = static_cast<uint32_t>(taken);
		return S_OK;
	} catch (...) { return ExceptionResult(); }
}
HRESULT __cdecl CapturePushLogs(void* session, const CaptureLogRecord* records, uint32_t count, uint32_t* pushed) {
	if (!session || (!records && count)) return E_INVALIDARG;
	if (pushed) *pushed = 0;
	try {
		auto& self = **static_cast<Handle*>(session);
		std::vector<ocr::offline::RawLogRecord> converted(count);
		for (uint32_t i = 0; i < count; ++i) converted[i] = FromNative(records[i]);
		const size_t accepted = self.logs.Push(converted.data(), converted.size());
		if (pushed) *pushed = static_cast<uint32_t>(accepted);
		return S_OK;
	} catch (...) { return ExceptionResult(); }
}
HRESULT __cdecl CaptureDestroy(void* session) {
	if (!session) return E_INVALIDARG;
	Apartment apartment; if (FAILED(apartment.result) && apartment.result != RPC_E_CHANGED_MODE) return apartment.result;
	HRESULT hr = CaptureStop(session);
	if (FAILED(hr)) return hr;
	delete static_cast<Handle*>(session);
	return S_OK;
}

namespace ff14dps::internal {

LogQueue* SessionLogQueue(void* session) {
	if (!session) return nullptr;
	return &(**static_cast<Handle*>(session)).logs;
}

bool AcquireLatestFrame(void* session, ID3D11Texture2D** texture, CaptureFrameInfo* info) {
	if (!session || !texture || !info) return false;
	auto& self = **static_cast<Handle*>(session);
	std::lock_guard lock(self.mutex);
	if (!self.latest) return false;
	*info = self.latestInfo;
	self.latest.copy_to(texture);
	return true;
}

}
