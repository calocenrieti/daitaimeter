// Verifies the production inference pipeline (ocr/inference.h) on real hardware.
//
// For every DXGI adapter, or only the one selected with --adapter, this tool:
//   1. creates a D3D11 device on that adapter and uploads a real battle-log frame,
//   2. builds ocr::inference::Pipeline,
//   3. runs the frame repeatedly and measures the per-stage timings,
//   4. prints the memory report so the zero-copy result is recorded per GPU.
//
// Phase 2 completion criteria (PROJECT_STATUS.md section 5): 30 FPS equivalent on real
// hardware, and the zero-copy result recorded per GPU.
//
// Usage:
//   inference_check [--image <png>] [--frames N] [--warmup N] [--adapter I]
//                   [--cpu] [--cpu-ocr] [--model-dir <dir>] [--json <path>]
//
// Exit code 0 when every tested configuration reached the target FPS, 1 otherwise.
// Source is UTF-8: compile with MSVC /utf-8.

#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "inference.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

namespace {

constexpr double kTargetFps = 30.0;
constexpr double kTargetUs = 1e6 / kTargetFps;

std::string Narrow(const wchar_t* text) {
	if (!text) return {};
	int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
	if (size <= 1) return {};
	std::string out(static_cast<size_t>(size - 1), '\0');
	WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), size, nullptr, nullptr);
	return out;
}

struct Image {
	unsigned width = 0;
	unsigned height = 0;
	std::vector<uint8_t> pixels; // RGBA8, tightly packed
};

bool LoadPng(const fs::path& path, Image& image, std::string& error) {
	ComPtr<IWICImagingFactory> factory;
	HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
		IID_PPV_ARGS(&factory));
	if (FAILED(hr)) {
		error = "CoCreateInstance(WICImagingFactory) failed";
		return false;
	}
	ComPtr<IWICBitmapDecoder> decoder;
	hr = factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
		WICDecodeMetadataCacheOnDemand, &decoder);
	if (FAILED(hr)) {
		error = "cannot open " + path.string();
		return false;
	}
	ComPtr<IWICBitmapFrameDecode> frame;
	if (FAILED(decoder->GetFrame(0, &frame))) {
		error = "cannot read the first frame of " + path.string();
		return false;
	}
	ComPtr<IWICFormatConverter> converter;
	if (FAILED(factory->CreateFormatConverter(&converter)) ||
		FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA,
			WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
		error = "cannot convert " + path.string() + " to RGBA8";
		return false;
	}
	UINT width = 0, height = 0;
	if (FAILED(converter->GetSize(&width, &height)) || width == 0 || height == 0) {
		error = "empty image " + path.string();
		return false;
	}
	image.width = width;
	image.height = height;
	image.pixels.resize(static_cast<size_t>(width) * height * 4);
	hr = converter->CopyPixels(nullptr, width * 4, static_cast<UINT>(image.pixels.size()),
		image.pixels.data());
	if (FAILED(hr)) {
		error = "CopyPixels failed for " + path.string();
		return false;
	}
	return true;
}

struct AdapterInfo {
	ComPtr<IDXGIAdapter1> adapter;
	DXGI_ADAPTER_DESC1 desc{};
};

std::vector<AdapterInfo> EnumerateAdapters() {
	std::vector<AdapterInfo> result;
	ComPtr<IDXGIFactory6> factory;
	if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return result;
	for (UINT index = 0;; ++index) {
		AdapterInfo info;
		if (factory->EnumAdapters1(index, &info.adapter) == DXGI_ERROR_NOT_FOUND) break;
		if (!info.adapter) break;
		if (FAILED(info.adapter->GetDesc1(&info.desc))) continue;
		if (info.desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
		result.push_back(std::move(info));
	}
	return result;
}

struct Options {
	fs::path image = "sample/image.png";
	fs::path model_directory;
	fs::path json;
	unsigned frames = 120;
	unsigned warmup = 10;
	int adapter = -1;
	bool cpu = false;
	bool cpu_ocr = false;
	bool dump_text = false;
	std::string ep = "auto";
	bool ep_prepare = true;
	bool ep_download = false;
	std::string ep_profile;
	unsigned ocr_batch = 0;
};

bool ParseOptions(int argc, char** argv, Options& options, std::string& error) {
	for (int i = 1; i < argc; ++i) {
		std::string arg = argv[i];
		auto value = [&](const char* name) -> const char* {
			if (i + 1 >= argc) {
				error = std::string(name) + " needs a value";
				return nullptr;
			}
			return argv[++i];
		};
		if (arg == "--image") {
			const char* v = value("--image");
			if (!v) return false;
			options.image = v;
		} else if (arg == "--model-dir") {
			const char* v = value("--model-dir");
			if (!v) return false;
			options.model_directory = v;
		} else if (arg == "--json") {
			const char* v = value("--json");
			if (!v) return false;
			options.json = v;
		} else if (arg == "--frames") {
			const char* v = value("--frames");
			if (!v) return false;
			options.frames = static_cast<unsigned>(std::strtoul(v, nullptr, 10));
		} else if (arg == "--warmup") {
			const char* v = value("--warmup");
			if (!v) return false;
			options.warmup = static_cast<unsigned>(std::strtoul(v, nullptr, 10));
		} else if (arg == "--adapter") {
			const char* v = value("--adapter");
			if (!v) return false;
			options.adapter = std::atoi(v);
		} else if (arg == "--cpu") {
			options.cpu = true;
		} else if (arg == "--cpu-ocr") {
			options.cpu_ocr = true;
		} else if (arg == "--dump-text") {
			options.dump_text = true;
		} else if (arg == "--ep") {
			const char* v = value("--ep");
			if (!v) return false;
			options.ep = v;
		} else if (arg == "--ep-prepare") {
			options.ep_prepare = true;
		} else if (arg == "--no-ep-prepare") {
			options.ep_prepare = false;
		} else if (arg == "--ep-download") {
			options.ep_download = true;
		} else if (arg == "--ep-profile") {
			const char* v = value("--ep-profile");
			if (!v) return false;
			options.ep_profile = v;
		} else if (arg == "--ocr-batch") {
			const char* v = value("--ocr-batch");
			if (!v) return false;
			options.ocr_batch = static_cast<unsigned>(std::strtoul(v, nullptr, 10));
		} else if (arg == "--help" || arg == "-h") {
			error = "help";
			return false;
		} else {
			error = "unknown argument: " + arg;
			return false;
		}
	}
	if (options.frames == 0) options.frames = 1;
	return true;
}

struct Stats {
	double mean = 0;
	double p50 = 0;
	double p95 = 0;
	double max = 0;
};

Stats Summarize(std::vector<double> values) {
	Stats stats;
	if (values.empty()) return stats;
	std::sort(values.begin(), values.end());
	double sum = 0;
	for (double v : values) sum += v;
	stats.mean = sum / static_cast<double>(values.size());
	stats.p50 = values[values.size() / 2];
	stats.p95 = values[static_cast<size_t>(std::ceil(values.size() * 0.95)) - 1];
	stats.max = values.back();
	return stats;
}

struct RunResult {
	std::string adapter;
	std::string mode;
	bool ok = false;
	std::string error;
	ocr::inference::MemoryReport memory;
	Stats total, bridge, preprocess, detect, ocr, rows;
	unsigned frames = 0;
	unsigned sends = 0;
	unsigned detections = 0;
};

void PrintMemoryReport(const ocr::inference::MemoryReport& memory) {
	std::printf("  adapter          : %s (vendor 0x%04x device 0x%04x%s)\n",
		memory.adapter_name.empty() ? "(cpu)" : memory.adapter_name.c_str(),
		memory.adapter_vendor, memory.adapter_device, memory.adapter_discrete ? " discrete" : "");
	std::printf("  detector         : %s\n", memory.detector_provider.c_str());
	for (const auto& entry : memory.detector_assignments) {
		std::printf("    assignment     : %s nodes=%zu\n", entry.first.c_str(), entry.second);
	}
	std::printf("  recognizer       : %s\n", memory.recognizer_provider.c_str());
	for (const auto& entry : memory.recognizer_assignments) {
		std::printf("    assignment     : %s nodes=%zu\n", entry.first.c_str(), entry.second);
	}
	std::printf("  frame -> D3D12   : %s\n", memory.frame_shared_gpu ? "shared (no CPU copy)" : "CPU readback");
	std::printf("  detector input   : %s\n", memory.detector_input_gpu ? "GPU" : "CPU");
	std::printf("  detector output  : %s\n", memory.detector_output_cpu ? "CPU" : "GPU");
	std::printf("  OCR input        : %s\n", memory.ocr_input_gpu ? "GPU" : "CPU");
	std::printf("  OCR output       : %s\n", memory.ocr_output_cpu ? "CPU" : "GPU");
	std::printf("  zero copy        : %s\n", memory.zero_copy ? "yes" : "no");
	std::printf("  note             : %s\n", memory.note.c_str());
	if (!memory.ep_trace.empty()) {
		std::printf("  rejected         :\n");
		std::string line;
		for (const char c : memory.ep_trace) {
			if (c == '\n') {
				std::printf("    %s\n", line.c_str());
				line.clear();
			} else {
				line += c;
			}
		}
		if (!line.empty()) std::printf("    %s\n", line.c_str());
	}
}

void PrintTiming(const RunResult& run) {
	std::printf("  frames           : %u (sends %u, detections %u)\n", run.frames, run.sends,
		run.detections);
	std::printf("  total            : mean %.2f ms  p50 %.2f  p95 %.2f  max %.2f  -> %.1f FPS\n",
		run.total.mean / 1000.0, run.total.p50 / 1000.0, run.total.p95 / 1000.0,
		run.total.max / 1000.0, run.total.mean > 0 ? 1e6 / run.total.mean : 0.0);
	std::printf("  bridge           : mean %.2f ms\n", run.bridge.mean / 1000.0);
	std::printf("  preprocess       : mean %.2f ms\n", run.preprocess.mean / 1000.0);
	std::printf("  detect           : mean %.2f ms\n", run.detect.mean / 1000.0);
	std::printf("  ocr              : mean %.2f ms\n", run.ocr.mean / 1000.0);
	std::printf("  rows             : mean %.2f ms\n", run.rows.mean / 1000.0);
}

// A hardware verification tool is expected to run on machines where a driver or an execution
// provider may fault, so report where the fault happened instead of dying silently.
LONG WINAPI ReportCrash(EXCEPTION_POINTERS* info) {
	const EXCEPTION_RECORD* record = info ? info->ExceptionRecord : nullptr;
	if (record == nullptr) return EXCEPTION_EXECUTE_HANDLER;
	HMODULE module = nullptr;
	char name[MAX_PATH] = "?";
	if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
		GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
		reinterpret_cast<LPCSTR>(record->ExceptionAddress), &module) && module != nullptr) {
		GetModuleFileNameA(module, name, MAX_PATH);
	}
	const auto address = reinterpret_cast<uintptr_t>(record->ExceptionAddress);
	const auto base = reinterpret_cast<uintptr_t>(module);
	std::fprintf(stderr, "\ninference_check: unhandled exception 0x%08lx at %p (%s+0x%llx)\n",
		record->ExceptionCode, record->ExceptionAddress, name,
		static_cast<unsigned long long>(address - base));
	return EXCEPTION_EXECUTE_HANDLER;
}

std::string JsonEscape(const std::string& text) {
	std::string out;
	for (char c : text) {
		if (c == '"' || c == '\\') {
			out.push_back('\\');
			out.push_back(c);
		} else if (static_cast<unsigned char>(c) < 0x20) {
			char buffer[8];
			std::snprintf(buffer, sizeof(buffer), "\\u%04x", static_cast<unsigned char>(c));
			out += buffer;
		} else {
			out.push_back(c);
		}
	}
	return out;
}

} // namespace
namespace {

RunResult RunOne(const AdapterInfo& info, const Image& image, const Options& options) {
	RunResult run;
	run.adapter = Narrow(info.desc.Description);
	run.mode = options.cpu ? "cpu" : (options.cpu_ocr ? "gpu-detect+cpu-ocr" : "gpu");
	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	D3D_FEATURE_LEVEL level{};
	HRESULT hr = D3D11CreateDevice(info.adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
		D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, &level, &context);
	if (FAILED(hr)) {
		run.error = "D3D11CreateDevice failed";
		return run;
	}

	D3D11_TEXTURE2D_DESC desc{};
	desc.Width = image.width;
	desc.Height = image.height;
	desc.MipLevels = 1;
	desc.ArraySize = 1;
	desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	desc.SampleDesc.Count = 1;
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	ComPtr<ID3D11Texture2D> texture;
	if (FAILED(device->CreateTexture2D(&desc, nullptr, &texture))) {
		run.error = "CreateTexture2D failed";
		return run;
	}
	context->UpdateSubresource(texture.Get(), 0, nullptr, image.pixels.data(), image.width * 4, 0);

	ocr::inference::Config config;
	config.model_directory = options.model_directory;
	config.gpu = !options.cpu;
	config.gpu_ocr = !options.cpu && !options.cpu_ocr;
	config.ep_policy = options.ep;
	config.ep_prepare = options.ep_prepare;
	config.ep_download = options.ep_download;
	config.ep_profile = options.ep_profile;
	config.ocr_batch = options.ocr_batch;
	config.debug_input_hash = true;
	// --adapter pins the measurement to one adapter, so the provider search must not escape to
	// another one. Without this a machine with a discrete GPU always reports the discrete chain.
	config.ep_adapter_only = options.adapter >= 0;
	config.log.frame_width = static_cast<float>(image.width);
	config.log.frame_height = static_cast<float>(image.height);

	ocr::inference::Pipeline pipeline(config, info.desc.AdapterLuid, image.width, image.height);
	if (!pipeline.valid()) {
		run.error = pipeline.error();
		return run;
	}
	run.memory = pipeline.memory_report();
	if (!options.cpu) run.mode = run.memory.detector_provider;

	std::vector<double> total, bridge, preprocess, detect, ocr, rows;
	total.reserve(options.frames);
	bridge.reserve(options.frames);
	preprocess.reserve(options.frames);
	detect.reserve(options.frames);
	ocr.reserve(options.frames);
	rows.reserve(options.frames);

	uint64_t frame_id = 0;
	for (unsigned i = 0; i < options.warmup; ++i) {
		++frame_id;
		pipeline.ProcessFrame(texture.Get(), frame_id, frame_id * 33);
	}
	for (unsigned i = 0; i < options.frames; ++i) {
		++frame_id;
		ocr::log::FrameOutput output = pipeline.ProcessFrame(texture.Get(), frame_id, frame_id * 33);
		const ocr::inference::Timing& timing = pipeline.last_timing();
		total.push_back(timing.total_us);
		bridge.push_back(timing.bridge_us);
		preprocess.push_back(timing.preprocess_us);
		detect.push_back(timing.detect_us);
		ocr.push_back(timing.ocr_us);
		rows.push_back(timing.rows_us);
		run.sends += static_cast<unsigned>(output.report.logs.size());
		run.detections += static_cast<unsigned>(output.tracked.size());
		if (options.dump_text && i + 1 == options.frames) {
			std::printf("  detector input hash: %016llx\n",
				static_cast<unsigned long long>(output.detector_input_hash));
			std::printf("  --- items (frame %llu) ---\n",
				static_cast<unsigned long long>(frame_id));
			for (const ocr::offline::Item& item : output.items) {
				std::printf("  [%2d] %.2f %s\n", static_cast<int>(item.kind), item.confidence,
					item.text.c_str());
			}
		}
	}
	pipeline.Finish();

	run.frames = options.frames;
	run.total = Summarize(total);
	run.bridge = Summarize(bridge);
	run.preprocess = Summarize(preprocess);
	run.detect = Summarize(detect);
	run.ocr = Summarize(ocr);
	run.rows = Summarize(rows);
	run.ok = true;
	return run;
}

void WriteJson(const fs::path& path, const std::vector<RunResult>& results) {
	FILE* file = nullptr;
	if (fopen_s(&file, path.string().c_str(), "wb") != 0 || !file) {
		std::fprintf(stderr, "inference_check: cannot write %s\n", path.string().c_str());
		return;
	}
	std::fprintf(file, "[\n");
	for (size_t i = 0; i < results.size(); ++i) {
		const RunResult& run = results[i];
		std::fprintf(file,
			"  {\"adapter\": \"%s\", \"mode\": \"%s\", \"ok\": %s, \"error\": \"%s\", "
			"\"frames\": %u, \"sends\": %u, \"detections\": %u, "
			"\"mean_us\": %.1f, \"p50_us\": %.1f, \"p95_us\": %.1f, \"max_us\": %.1f, "
			"\"bridge_us\": %.1f, \"preprocess_us\": %.1f, \"detect_us\": %.1f, \"ocr_us\": %.1f, \"rows_us\": %.1f, "
			"\"frame_shared_gpu\": %s, \"detector_input_gpu\": %s, \"ocr_input_gpu\": %s, "
			"\"detector_provider\": \"%s\", \"recognizer_provider\": \"%s\", \"note\": \"%s\", "
			"\"zero_copy\": %s, \"ep_trace\": \"%s\"}%s\n",
			JsonEscape(run.adapter).c_str(), JsonEscape(run.mode).c_str(),
			run.ok ? "true" : "false", JsonEscape(run.error).c_str(),
			run.frames, run.sends, run.detections,
			run.total.mean, run.total.p50, run.total.p95, run.total.max,
			run.bridge.mean, run.preprocess.mean, run.detect.mean, run.ocr.mean, run.rows.mean,
			run.memory.frame_shared_gpu ? "true" : "false",
			run.memory.detector_input_gpu ? "true" : "false",
			run.memory.ocr_input_gpu ? "true" : "false",
			JsonEscape(run.memory.detector_provider).c_str(),
			JsonEscape(run.memory.recognizer_provider).c_str(),
			JsonEscape(run.memory.note).c_str(),
			run.memory.zero_copy ? "true" : "false",
			JsonEscape(run.memory.ep_trace).c_str(),
			i + 1 == results.size() ? "" : ",");
	}
	std::fprintf(file, "]\n");
	std::fclose(file);
	std::printf("\nwrote %s\n", path.string().c_str());
}

} // namespace

int main(int argc, char** argv) {
	// Unbuffered so a crash still shows how far the run got.
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	Options options;
	std::string error;
	if (!ParseOptions(argc, argv, options, error)) {
		if (error == "help") {
			std::printf("usage: inference_check [--image <png>] [--frames N] [--warmup N] "
				"[--adapter I] [--cpu] [--cpu-ocr] [--dump-text] [--model-dir <dir>] "
				"[--ep <name|auto>] [--ep-prepare|--no-ep-prepare] [--ep-download]\n"
				"[--ep-profile <shapes>] [--ocr-batch N] [--json <path>]\n"
				"  --adapter I  also restricts the provider search to adapter I\n");
			return 0;
		}
		std::fprintf(stderr, "inference_check: %s\n", error.c_str());
		return 2;
	}

	SetUnhandledExceptionFilter(ReportCrash);

	HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) {
		std::fprintf(stderr, "inference_check: CoInitializeEx failed\n");
		return 2;
	}

	Image image;
	if (!LoadPng(options.image, image, error)) {
		std::fprintf(stderr, "inference_check: %s\n", error.c_str());
		CoUninitialize();
		return 2;
	}
	std::printf("image: %s (%ux%u)\n", options.image.string().c_str(), image.width, image.height);

	std::vector<AdapterInfo> adapters = EnumerateAdapters();
	if (adapters.empty()) {
		std::fprintf(stderr, "inference_check: no DXGI adapter found\n");
		CoUninitialize();
		return 2;
	}
	if (options.adapter >= 0) {
		if (static_cast<size_t>(options.adapter) >= adapters.size()) {
			std::fprintf(stderr, "inference_check: --adapter %d out of range (0..%zu)\n",
				options.adapter, adapters.size() - 1);
			CoUninitialize();
			return 2;
		}
		adapters = { adapters[static_cast<size_t>(options.adapter)] };
	}

	std::vector<RunResult> results;
	for (const AdapterInfo& info : adapters) {
		std::printf("\n=== %s ===\n", Narrow(info.desc.Description).c_str());
		RunResult run = RunOne(info, image, options);
		if (!run.ok) {
			std::printf("  FAILED: %s\n", run.error.c_str());
		} else {
			PrintMemoryReport(run.memory);
			PrintTiming(run);
		}
		results.push_back(std::move(run));
	}

	std::printf("\n=== summary (target %.0f FPS = %.2f ms) ===\n", kTargetFps, kTargetUs / 1000.0);
	std::printf("%-40s %-18s %9s %9s %8s %s\n", "adapter", "mode", "mean ms", "p95 ms", "FPS",
		"zero-copy");
	bool all_ok = true;
	for (const RunResult& run : results) {
		if (!run.ok) {
			std::printf("%-40s %-18s %9s %9s %8s %s\n", run.adapter.c_str(), run.mode.c_str(),
				"-", "-", "-", "failed");
			all_ok = false;
			continue;
		}
		double fps = run.total.mean > 0 ? 1e6 / run.total.mean : 0.0;
		if (run.total.mean > kTargetUs) all_ok = false;
		std::printf("%-40s %-18s %9.2f %9.2f %8.1f %s\n", run.adapter.c_str(), run.mode.c_str(),
			run.total.mean / 1000.0, run.total.p95 / 1000.0, fps,
			run.memory.zero_copy ? "yes" : "no");
	}

	if (!options.json.empty()) WriteJson(options.json, results);

	CoUninitialize();
	return all_ok ? 0 : 1;
}