// OCR loop exposed through capture_api.h (Phase 3).
//
// The capture session owns the frame and the log queue; this file owns the inference pipeline and
// the frame counter. Keeping them apart means the capture API stays usable without the OCR models
// (a preview-only consumer never calls CaptureCreateOcr) and the pipeline can be rebuilt without
// restarting the capture.
//
// The pipeline is x64 only: src/ocr/inference.cpp is excluded from the Win32 build, so the Win32
// exports below return E_NOTIMPL instead of failing to link.
//
// Spec: PROJECT_STATUS.md section 5 "Phase 3".

#include "pch.h"
#include "capture_api.h"
#include "capture_internal.h"

#include <winrt/base.h>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>

#if defined(_M_X64)
#include "inference.h"
#include "ep_select.h"
#endif

namespace {

HRESULT ExceptionResult() noexcept {
	try { throw; }
	catch (winrt::hresult_error const& e) { return e.code(); }
	catch (std::bad_alloc const&) { return E_OUTOFMEMORY; }
	catch (...) { OutputDebugStringW(L"ff14dpsdll: unexpected native exception\n"); return E_FAIL; }
}

uint64_t NowMs() {
	using namespace std::chrono;
	return static_cast<uint64_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

// Copies `text` into the caller's buffer using the two-pass convention of capture_api.h.
void WriteReport(const std::string& text, char* report, uint32_t capacity, uint32_t* required) {
	const uint32_t size = static_cast<uint32_t>(text.size()) + 1;
	if (required) *required = size;
	if (!report || capacity == 0) return;
	const uint32_t copy = std::min<uint32_t>(capacity - 1, static_cast<uint32_t>(text.size()));
	if (copy > 0) std::memcpy(report, text.data(), copy);
	report[copy] = '\0';
}

#if defined(_M_X64)

struct OcrSession {
	void* capture = nullptr;              // borrowed: the caller owns the capture session
	ff14dps::LogQueue* logs = nullptr;    // borrowed: owned by the capture session
	std::unique_ptr<ocr::inference::Pipeline> pipeline;
	std::unique_ptr<std::ofstream> debug_frames;
	std::filesystem::path debug_frame_directory;
	std::mutex mutex;                     // one ProcessFrame at a time
	uint64_t frame_id = 0;
	uint64_t last_time_ms = 0;
	uint32_t width = 0;
	uint32_t height = 0;
};

using OcrHandle = std::shared_ptr<OcrSession>;

// Queues the records a frame committed. Returns how many were accepted; the rest are counted in
// CaptureStatus::logs_dropped by the queue itself.
uint32_t QueueLogs(ff14dps::LogQueue& logs, const ocr::log::FrameOutput& output) {
	if (output.report.logs.empty()) return 0;
	return static_cast<uint32_t>(logs.Push(output.report.logs.data(), output.report.logs.size()));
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
		default: out.push_back(static_cast<char>(ch)); break;
		}
	}
	return out;
}

template <typename T>
void WriteLittleEndian(std::ofstream& stream, T value) {
	stream.write(reinterpret_cast<const char*>(&value), sizeof(value));
}

std::string WriteNativeInputFrame(OcrSession& self, ID3D11Texture2D* texture, uint64_t frame_id) {
	if (!self.debug_frames || frame_id % 60 != 0 || self.debug_frame_directory.empty()) return {};

	D3D11_TEXTURE2D_DESC desc{};
	texture->GetDesc(&desc);
	winrt::com_ptr<ID3D11Device> device;
	texture->GetDevice(device.put());
	winrt::com_ptr<ID3D11DeviceContext> context;
	device->GetImmediateContext(context.put());
	D3D11_TEXTURE2D_DESC staging_desc = desc;
	staging_desc.Usage = D3D11_USAGE_STAGING;
	staging_desc.BindFlags = 0;
	staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	staging_desc.MiscFlags = 0;
	winrt::com_ptr<ID3D11Texture2D> staging;
	winrt::check_hresult(device->CreateTexture2D(&staging_desc, nullptr, staging.put()));
	context->CopyResource(staging.get(), texture);
	D3D11_MAPPED_SUBRESOURCE mapped{};
	winrt::check_hresult(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped));

	const uint32_t row_stride = ((desc.Width * 3u + 3u) / 4u) * 4u;
	const uint32_t pixels_size = row_stride * desc.Height;
	const std::string name = "native-" + std::to_string(frame_id) + ".bmp";
	const std::filesystem::path path = self.debug_frame_directory / "native-frames" / name;
	std::filesystem::create_directories(path.parent_path());
	std::ofstream file(path, std::ios::binary | std::ios::trunc);
	if (!file) {
		context->Unmap(staging.get(), 0);
		throw std::runtime_error("Cannot open native debug frame");
	}

	WriteLittleEndian(file, uint16_t{0x4D42});
	WriteLittleEndian(file, uint32_t{54u + pixels_size});
	WriteLittleEndian(file, uint16_t{0});
	WriteLittleEndian(file, uint16_t{0});
	WriteLittleEndian(file, uint32_t{54});
	WriteLittleEndian(file, uint32_t{40});
	WriteLittleEndian(file, int32_t(desc.Width));
	WriteLittleEndian(file, int32_t(desc.Height));
	WriteLittleEndian(file, uint16_t{1});
	WriteLittleEndian(file, uint16_t{24});
	WriteLittleEndian(file, uint32_t{0});
	WriteLittleEndian(file, pixels_size);
	WriteLittleEndian(file, int32_t{2835});
	WriteLittleEndian(file, int32_t{2835});
	WriteLittleEndian(file, uint32_t{0});
	WriteLittleEndian(file, uint32_t{0});
	for (int32_t y = static_cast<int32_t>(desc.Height) - 1; y >= 0; --y) {
		const auto* row = static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch;
		for (uint32_t x = 0; x < desc.Width; ++x) {
			const uint8_t red = row[x * 4 + 0];
			const uint8_t green = row[x * 4 + 1];
			const uint8_t blue = row[x * 4 + 2];
			file.put(static_cast<char>(blue));
			file.put(static_cast<char>(green));
			file.put(static_cast<char>(red));
		}
		for (uint32_t padding = desc.Width * 3u; padding < row_stride; ++padding) file.put(0);
	}
	context->Unmap(staging.get(), 0);
	return (std::filesystem::path("native-frames") / name).string();
}

void WriteFrameDiagnostics(OcrSession& self, uint64_t frame_id, uint64_t time_ms,
	const ocr::log::FrameOutput& output, const std::string& native_image) {
	if (!self.debug_frames) return;
	std::string json = "{\"frame\":" + std::to_string(frame_id) +
		",\"timeMs\":" + std::to_string(time_ms) +
		",\"droppedLowConfidence\":" + std::to_string(output.dropped_low_confidence) +
		",\"droppedDuplicate\":" + std::to_string(output.dropped_duplicate) +
		",\"detectorInputHash\":" + std::to_string(output.detector_input_hash) +
		(native_image.empty() ? std::string{} : ",\"nativeImage\":\"" + JsonEscape(native_image) + "\"") + ",\"yolo\":[";
	bool first_yolo = true;
	for (const auto& d : output.yolo_candidates) {
		if (d.confidence <= 0.1f) continue;
		if (!first_yolo) json += ',';
		first_yolo = false;
		json += "{\"classId\":" + std::to_string(d.class_id) +
			",\"confidence\":" + std::to_string(d.confidence) +
			",\"box\":[" + std::to_string(d.x1) + ',' + std::to_string(d.y1) + ',' +
			std::to_string(d.x2) + ',' + std::to_string(d.y2) + "]}";
	}
	json += "],\"ocr\":[";
	for (size_t i = 0; i < output.items.size(); ++i) {
		if (i) json += ',';
		const auto& item = output.items[i];
		json += "{\"kind\":" + std::to_string(static_cast<int>(item.kind)) +
			",\"trackingId\":" + std::to_string(item.provisional_id) +
			",\"box\":[" + std::to_string(item.box.x1) + ',' + std::to_string(item.box.y1) + ',' +
			std::to_string(item.box.x2) + ',' + std::to_string(item.box.y2) +
			"],\"yoloConfidence\":" + std::to_string(item.detection_confidence) +
			",\"ocrConfidence\":" + std::to_string(item.confidence) +
			",\"ocrOk\":" + (item.ocr_ok ? "true" : "false") +
			",\"observations\":" + std::to_string(item.observations) +
			",\"text\":\"" + JsonEscape(item.text) + "\"}";
	}
	json += "],\"sentLogs\":[";
	for (size_t i = 0; i < output.report.logs.size(); ++i) {
		if (i) json += ',';
		const auto& log = output.report.logs[i];
		json += "{\"sendId\":" + std::to_string(log.send_id) +
			",\"parentRowId\":" + std::to_string(log.parent_row_id) +
			",\"rowIds\":[";
		for (size_t j = 0; j < log.row_ids.size(); ++j) {
			if (j) json += ',';
			json += std::to_string(log.row_ids[j]);
		}
		json += "],\"text\":\"" + JsonEscape(log.text) + "\"}";
	}
	json += "]}\n";
	self.debug_frames->write(json.data(), static_cast<std::streamsize>(json.size()));
	self.debug_frames->flush();
}

const char* ReadyStateName(WinMLEpReadyState state) {
	switch (state) {
	case WinMLEpReadyState_Ready: return "ready";
	case WinMLEpReadyState_NotReady: return "not-ready";
	default: return "not-present";
	}
}

BOOL CALLBACK AppendProvider(WinMLEpHandle, const WinMLEpInfo* info, void* context) {
	if (!info || !context) return TRUE;
	auto& text = *static_cast<std::string*>(context);
	text += "catalog ";
	text += info->name ? info->name : "(unknown)";
	text += " state=";
	text += ReadyStateName(info->readyState);
	if (info->certification == WinMLEpCertification_Certified) text += " certified";
	text += "\n";
	return TRUE;
}

// The adapter the pipeline would prefer when no capture session exists yet: the first discrete
// GPU, otherwise the first hardware adapter.
int PreferredAdapterIndex(const std::vector<ocr::ep_select::Adapter>& adapters) {
	for (const auto& adapter : adapters) {
		if (adapter.discrete) return static_cast<int>(adapter.index);
	}
	return adapters.empty() ? -1 : static_cast<int>(adapters.front().index);
}

#endif

}

#if defined(_M_X64)

HRESULT __cdecl CaptureCreateOcr(void* session, const CaptureOcrConfig* config, void** ocr) {
	if (!session || !config || !ocr) return E_INVALIDARG;
	*ocr = nullptr;
	if (!config->model_directory) return E_INVALIDARG;
	ff14dps::LogQueue* logs = ff14dps::internal::SessionLogQueue(session);
	if (!logs) return E_INVALIDARG;
	CaptureStatus status{};
	const HRESULT statusResult = CaptureGetStatus(session, &status);
	if (FAILED(statusResult)) return statusResult;
	// The pipeline is built for one frame size, so the capture must have produced a frame already.
	if (status.content_width <= 0 || status.content_height <= 0) return HRESULT_FROM_WIN32(ERROR_INVALID_STATE);
	try {
		ocr::inference::Config pipelineConfig;
		pipelineConfig.model_directory = config->model_directory;
		pipelineConfig.gpu = config->gpu != 0;
		pipelineConfig.gpu_ocr = config->gpu_ocr != 0;
		pipelineConfig.ocr_batch = config->ocr_batch;
		pipelineConfig.ocr_crop_margin = (std::min)(config->ocr_crop_margin, 16u);
		pipelineConfig.debug_input_hash = config->debug_frame_log_path && *config->debug_frame_log_path;
		if (config->ep_policy && *config->ep_policy) pipelineConfig.ep_policy = config->ep_policy;
		const unsigned width = static_cast<unsigned>(status.content_width);
		const unsigned height = static_cast<unsigned>(status.content_height);
		pipelineConfig.log.frame_width = static_cast<float>(width);
		pipelineConfig.log.frame_height = static_cast<float>(height);

		auto self = std::make_shared<OcrSession>();
		self->capture = session;
		self->logs = logs;
		self->width = width;
		self->height = height;
		self->pipeline = std::make_unique<ocr::inference::Pipeline>(pipelineConfig, status.adapter_luid, width, height);
		if (config->debug_frame_log_path && *config->debug_frame_log_path) {
			const std::filesystem::path frame_log_path(config->debug_frame_log_path);
			self->debug_frame_directory = frame_log_path.parent_path();
			self->debug_frames = std::make_unique<std::ofstream>(
				frame_log_path, std::ios::binary | std::ios::trunc);
			if (!self->debug_frames->is_open()) {
				return HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED);
			}
		}
		if (!self->pipeline->valid()) {
			const std::string message = "ff14dpsdll: OCR pipeline unavailable: " + self->pipeline->error() + "\n";
			OutputDebugStringA(message.c_str());
			return E_FAIL;
		}
		*ocr = new OcrHandle(std::move(self));
		return S_OK;
	} catch (...) { return ExceptionResult(); }
}

HRESULT __cdecl CaptureCreateReplayOcr(void* session, const CaptureOcrConfig* config,
	uint32_t width, uint32_t height, void** ocr) {
	if (!session || !config || !ocr || width == 0 || height == 0) return E_INVALIDARG;
	*ocr = nullptr;
	if (!config->model_directory) return E_INVALIDARG;
	ff14dps::LogQueue* logs = ff14dps::internal::SessionLogQueue(session);
	if (!logs) return E_INVALIDARG;
	try {
		ocr::inference::Config pipelineConfig;
		pipelineConfig.model_directory = config->model_directory;
		pipelineConfig.gpu = config->gpu != 0;
		pipelineConfig.gpu_ocr = config->gpu_ocr != 0;
		pipelineConfig.ocr_batch = config->ocr_batch;
		pipelineConfig.ocr_crop_margin = (std::min)(config->ocr_crop_margin, 16u);
		pipelineConfig.debug_input_hash = config->debug_frame_log_path && *config->debug_frame_log_path;
		if (config->ep_policy && *config->ep_policy) pipelineConfig.ep_policy = config->ep_policy;
		pipelineConfig.log.frame_width = static_cast<float>(width);
		pipelineConfig.log.frame_height = static_cast<float>(height);

		auto self = std::make_shared<OcrSession>();
		self->logs = logs;
		self->width = width;
		self->height = height;
		const std::vector<ocr::ep_select::Adapter> adapters = ocr::ep_select::EnumerateAdapters();
		pipelineConfig.adapter_index = PreferredAdapterIndex(adapters);
		self->pipeline = std::make_unique<ocr::inference::Pipeline>(
			pipelineConfig, LUID{}, static_cast<unsigned>(width), static_cast<unsigned>(height));
		if (config->debug_frame_log_path && *config->debug_frame_log_path) {
			const std::filesystem::path frame_log_path(config->debug_frame_log_path);
			self->debug_frame_directory = frame_log_path.parent_path();
			self->debug_frames = std::make_unique<std::ofstream>(frame_log_path, std::ios::binary | std::ios::trunc);
			if (!self->debug_frames->is_open()) return HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED);
		}
		if (!self->pipeline->valid()) {
			OutputDebugStringA(("ff14dpsdll: replay OCR pipeline unavailable: " + self->pipeline->error() + "\n").c_str());
			return E_FAIL;
		}
		*ocr = new OcrHandle(std::move(self));
		return S_OK;
	} catch (...) { return ExceptionResult(); }
}

HRESULT __cdecl CaptureProcessFrame(void* ocr, uint32_t* logs_pushed) {
	if (!ocr) return E_INVALIDARG;
	if (logs_pushed) *logs_pushed = 0;
	try {
		auto& self = **static_cast<OcrHandle*>(ocr);
		std::lock_guard lock(self.mutex);
		winrt::com_ptr<ID3D11Texture2D> texture;
		CaptureFrameInfo info{};
		if (!ff14dps::internal::AcquireLatestFrame(self.capture, texture.put(), &info)) return S_FALSE;
		const uint64_t frameId = ++self.frame_id;
		const uint64_t timeMs = NowMs();
		self.last_time_ms = timeMs;
		const std::string nativeImage = WriteNativeInputFrame(self, texture.get(), frameId);
		const ocr::log::FrameOutput output = self.pipeline->ProcessFrame(texture.get(), frameId, timeMs);
		WriteFrameDiagnostics(self, frameId, timeMs, output, nativeImage);
		if (logs_pushed) *logs_pushed = QueueLogs(*self.logs, output);
		return S_OK;
	} catch (...) { return ExceptionResult(); }
}

HRESULT __cdecl CaptureProcessRgbaFrame(void* ocr, const uint8_t* rgba, uint32_t width,
	uint32_t height, uint32_t row_stride, uint64_t time_ms, uint32_t* logs_pushed) {
	if (!ocr || !rgba || row_stride < width * 4u) return E_INVALIDARG;
	if (logs_pushed) *logs_pushed = 0;
	try {
		auto& self = **static_cast<OcrHandle*>(ocr);
		std::lock_guard lock(self.mutex);
		if (self.capture || width != self.width || height != self.height) return E_INVALIDARG;
		const uint64_t frameId = ++self.frame_id;
		self.last_time_ms = time_ms;
		const ocr::log::FrameOutput output = self.pipeline->ProcessFrame(rgba, row_stride, frameId, time_ms);
		WriteFrameDiagnostics(self, frameId, time_ms, output, {});
		if (logs_pushed) *logs_pushed = QueueLogs(*self.logs, output);
		return S_OK;
	} catch (...) { return ExceptionResult(); }
}

HRESULT __cdecl CaptureFlushOcr(void* ocr, uint32_t* logs_pushed) {
	if (!ocr) return E_INVALIDARG;
	if (logs_pushed) *logs_pushed = 0;
	try {
		auto& self = **static_cast<OcrHandle*>(ocr);
		std::lock_guard lock(self.mutex);
		const ocr::log::FrameOutput output = self.pipeline->Flush();
		WriteFrameDiagnostics(self, self.frame_id + 1, self.last_time_ms, output, {});
		if (logs_pushed) *logs_pushed = QueueLogs(*self.logs, output);
		return S_OK;
	} catch (...) { return ExceptionResult(); }
}

HRESULT __cdecl CaptureFinishOcr(void* ocr, uint32_t* logs_pushed) {
	if (!ocr) return E_INVALIDARG;
	if (logs_pushed) *logs_pushed = 0;
	try {
		auto& self = **static_cast<OcrHandle*>(ocr);
		std::lock_guard lock(self.mutex);
		const ocr::log::FrameOutput output = self.pipeline->Finish();
		WriteFrameDiagnostics(self, self.frame_id + 1, self.last_time_ms, output, {});
		if (logs_pushed) *logs_pushed = QueueLogs(*self.logs, output);
		return S_OK;
	} catch (...) { return ExceptionResult(); }
}

HRESULT __cdecl CaptureDestroyOcr(void* ocr) {
	if (!ocr) return E_INVALIDARG;
	delete static_cast<OcrHandle*>(ocr);
	return S_OK;
}

HRESULT __cdecl CaptureProbeOcr(char* report, uint32_t capacity, uint32_t* required) {
	if (required) *required = 0;
	if (!report && capacity != 0) return E_INVALIDARG;
	try {
		std::string text;
		const std::vector<ocr::ep_select::Adapter> adapters = ocr::ep_select::EnumerateAdapters();
		text += "adapters\n";
		if (adapters.empty()) {
			text += "  (none)\n";
		}
		for (const auto& adapter : adapters) {
			text += "  [";
			text += std::to_string(adapter.index);
			text += "] ";
			text += ocr::ep_select::DeviceClassName(adapter.discrete
				? ocr::ep_select::DeviceClass::DiscreteGpu
				: ocr::ep_select::DeviceClass::IntegratedGpu);
			text += ' ';
			text += adapter.name;
			text += '\n';
		}
		text += "catalog\n";
		WinMLEpCatalogHandle catalog = nullptr;
		if (SUCCEEDED(WinMLEpCatalogCreate(&catalog)) && catalog != nullptr) {
			WinMLEpCatalogEnumProviders(catalog, AppendProvider, &text);
			WinMLEpCatalogRelease(catalog);
		} else {
			text += "  (Windows ML EP catalog unavailable)\n";
		}
		text += "onnxruntime\n";
		for (const auto& provider : Ort::GetAvailableProviders()) {
			text += "  ";
			text += provider;
			text += '\n';
		}
		text += "order\n";
		const auto candidates = ocr::ep_select::BuildCandidates(adapters, PreferredAdapterIndex(adapters));
		for (size_t i = 0; i < candidates.size(); ++i) {
			text += "  ";
			text += std::to_string(i + 1);
			text += ". ";
			text += ocr::ep_select::Describe(candidates[i]);
			text += '\n';
		}
		WriteReport(text, report, capacity, required);
		return S_OK;
	} catch (...) { return ExceptionResult(); }
}

HRESULT __cdecl CaptureWarmUpOcr(const wchar_t* model_directory, uint32_t width, uint32_t height,
	CaptureOcrProgressCallback progress, char* report, uint32_t capacity, uint32_t* required) {
	if (required) *required = 0;
	if (!report && capacity != 0) return E_INVALIDARG;
	if (!model_directory || width == 0 || height == 0) return E_INVALIDARG;
	try {
		std::string text;
		const std::vector<ocr::ep_select::Adapter> adapters = ocr::ep_select::EnumerateAdapters();
		const int adapter = PreferredAdapterIndex(adapters);
		ocr::inference::Config config;
		config.model_directory = model_directory;
		config.gpu = true;
		config.gpu_ocr = true;
		config.adapter_index = adapter;
		config.log.frame_width = static_cast<float>(width);
		config.log.frame_height = static_cast<float>(height);
		config.ep_download_started = [progress](const std::string& provider) {
			if (progress) progress(provider.c_str());
		};
		const uint64_t started = NowMs();
		{
			// Building the pipeline reuses a valid compiled model or creates it if missing, so the
			// first real measurement does not pay for a compile.
			ocr::inference::Pipeline pipeline(config, LUID{}, width, height);
			const uint64_t elapsed = NowMs() - started;
			if (!pipeline.valid()) {
				text += "failed\n";
				text += pipeline.error();
				text += '\n';
				WriteReport(text, report, capacity, required);
				return S_OK;
			}
			const ocr::inference::MemoryReport& memory = pipeline.memory_report();
			text += "ready\n";
			text += "detector=";
			text += memory.detector_provider;
			text += "\ndetector_cache=";
			text += memory.detector_cache_status;
			text += "\nrecognizer=";
			text += memory.recognizer_provider;
			text += "\nrecognizer_cache=";
			text += memory.recognizer_cache_status;
			text += "\nadapter=";
			text += memory.adapter_name;
			text += "\nelapsed_ms=";
			text += std::to_string(elapsed);
			text += '\n';
			if (!memory.note.empty()) {
				text += "note=";
				text += memory.note;
				text += '\n';
			}
			if (!memory.ep_trace.empty()) {
				text += "trace\n";
				text += memory.ep_trace;
				if (text.back() != '\n') text += '\n';
			}
		}
		WriteReport(text, report, capacity, required);
		return S_OK;
	} catch (...) { return ExceptionResult(); }
}

#else

HRESULT __cdecl CaptureCreateOcr(void*, const CaptureOcrConfig*, void** ocr) {
	if (ocr) *ocr = nullptr;
	return E_NOTIMPL;
}

HRESULT __cdecl CaptureCreateReplayOcr(void*, const CaptureOcrConfig*, uint32_t, uint32_t, void** ocr) {
	if (ocr) *ocr = nullptr;
	return E_NOTIMPL;
}

HRESULT __cdecl CaptureProcessFrame(void*, uint32_t* logs_pushed) {
	if (logs_pushed) *logs_pushed = 0;
	return E_NOTIMPL;
}

HRESULT __cdecl CaptureProcessRgbaFrame(void*, const uint8_t*, uint32_t, uint32_t, uint32_t,
	uint64_t, uint32_t* logs_pushed) {
	if (logs_pushed) *logs_pushed = 0;
	return E_NOTIMPL;
}

HRESULT __cdecl CaptureFlushOcr(void*, uint32_t* logs_pushed) {
	if (logs_pushed) *logs_pushed = 0;
	return E_NOTIMPL;
}

HRESULT __cdecl CaptureFinishOcr(void*, uint32_t* logs_pushed) {
	if (logs_pushed) *logs_pushed = 0;
	return E_NOTIMPL;
}

HRESULT __cdecl CaptureDestroyOcr(void*) { return E_NOTIMPL; }

HRESULT __cdecl CaptureProbeOcr(char*, uint32_t, uint32_t* required) {
	if (required) *required = 0;
	return E_NOTIMPL;
}

HRESULT __cdecl CaptureWarmUpOcr(const wchar_t*, uint32_t, uint32_t, CaptureOcrProgressCallback,
	char*, uint32_t, uint32_t* required) {
	if (required) *required = 0;
	return E_NOTIMPL;
}

#endif
