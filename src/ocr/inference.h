#pragma once

// Production inference layer: captured D3D11 texture -> YOLO detections -> OCR -> log pipeline.
//
// GPU data path (the frame is never copied to the CPU):
//   ID3D11Texture2D (capture output, RGBA)
//     -> shared NT-handle texture + shared fence        D3D11 -> D3D12, GPU only
//     -> letterbox + normalize compute shader           GPU
//     -> YOLO session, GPU input / CPU output           detector
//     -> per text box: crop + resize + normalize        GPU
//     -> OCR session, GPU input / CPU argmax output     recognizer
//     -> log::LogPipeline                               CPU state machine
//
// Execution provider policy (Config::ep_policy = "auto"):
//   Windows ML is the primary discovery mechanism. Every DXGI adapter is classified as dGPU, iGPU
//   or NPU and the first candidate that produces a session with assigned nodes wins:
//     dGPU : NvTensorRT-RTX -> AMDGPU -> OpenVINO -> DirectML
//     iGPU : OpenVINO -> DirectML
//     NPU  : OpenVINO -> VitisAI -> DirectML
//     CPU  : CPU
//   See ocr/ep_select.h. Only DirectML on the capture adapter keeps the preprocessed tensors on
//   the GPU; every other provider reads them back to the CPU first, which is correct but slower.
//
// The CPU fallback (Config::gpu = false) reads the frame back once and runs the same models on
// the CPU execution provider, so the DLL still works on machines without any GPU provider.
//
// Spec: dps_ocr_spec.md "トラッキング・行・送信の状態モデル（2026-12-22）".
// Phase definition: PROJECT_STATUS.md section 5 "Phase 2".

#include <d3d11.h>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "log_pipeline.h"

namespace ocr::inference {

// model/best_fp16.onnx has a fixed input and output shape.
constexpr unsigned kDetectorInputWidth = 640;
constexpr unsigned kDetectorInputHeight = 640;
constexpr unsigned kDetectorOutputRows = 300;
constexpr unsigned kDetectorOutputFields = 6;

// Letterbox geometry: the frame is scaled by `scale` and centred with `left`/`top` padding.
struct Letterbox {
	double scale = 1.0;
	int resized_width = 0;
	int resized_height = 0;
	int left = 0;
	int top = 0;
};
Letterbox ComputeLetterbox(unsigned width, unsigned height,
	unsigned input_width = kDetectorInputWidth, unsigned input_height = kDetectorInputHeight);

// Detector output -> log::Detection. OCR text is left empty; the caller runs OCR.
struct ConvertStats {
	unsigned dropped_low_confidence = 0;
	unsigned dropped_icon_confidence = 0;
	unsigned dropped_invalid_class = 0;
	unsigned dropped_invalid_box = 0;
	unsigned dropped_duplicate = 0;
};
std::vector<log::Detection> ConvertDetections(const float* data, size_t count, const Letterbox& box,
	unsigned width, unsigned height, const log::Config& config, ConvertStats* stats = nullptr,
	std::vector<log::Detection>* all_candidates = nullptr);

// Where each stage's data lives. Recorded once at construction for the zero-copy report.
struct MemoryReport {
	bool frame_shared_gpu = false; // the capture texture reached D3D12 without a CPU copy
	bool detector_input_gpu = false;
	bool detector_output_cpu = true;
	bool ocr_input_gpu = false;
	bool ocr_output_cpu = true;
	bool zero_copy = false; // DirectML on the capture adapter: the frame and both inputs stay on the GPU
	std::string detector_provider;
	std::string recognizer_provider;
	std::string detector_cache_status;
	std::string recognizer_cache_status;
	std::map<std::string, size_t> detector_assignments;
	std::map<std::string, size_t> recognizer_assignments;
	std::string adapter_name;
	uint32_t adapter_vendor = 0;
	uint32_t adapter_device = 0;
	bool adapter_discrete = false;
	std::string ep_trace; // every candidate that was tried, in order, with the reason it lost
	std::string note;     // one-line human-readable summary
};

struct Config {
	log::Config log;
	std::filesystem::path model_directory;
	std::filesystem::path detector_model;   // default: model_directory / "best_fp16.onnx"
	// The recognizer ends in ArgMax/ReduceMax, so it emits one class index and one probability per
	// step instead of the full 18710-class logits. That keeps the output at a few kilobytes for
	// every execution provider, including DirectML on the capture adapter.
	// Default: model_directory / "PP-OCRv6_small_rec_argmax_fp16.onnx".
	std::filesystem::path recognizer_model;
	std::filesystem::path dictionary;       // default: model_directory / "ppocrv6_dict.txt"
	bool gpu = true;                        // false: CPU execution provider only
	bool gpu_ocr = true;                    // false: OCR on CPU even when detection is on GPU
	int adapter_index = -1;                 // -1: use the capture adapter LUID
	// Restrict the provider search to `adapter_index`. The default search is ordered by device
	// class, so a machine with a discrete GPU always tries the discrete chain first even when the
	// capture adapter is the integrated one. Set this to measure a specific adapter in isolation.
	bool ep_adapter_only = false;
	// "auto": Windows ML catalog search in the order documented above.
	// Any other value forces that provider name (for example "DmlExecutionProvider").
	std::string ep_policy = "auto";
	// Register a Windows ML catalog provider that is present but not ready in this process.
	// This is cheap and is what makes the catalog providers usable at all.
	bool ep_prepare = true;
	// Download a catalog provider that is not present on this machine before trying the next one.
	bool ep_download = true;
	std::function<void(const std::string&)> ep_download_started;
	// Optional static shape profile for NvTensorRT-RTX, for example
	// "images:1x3x640x640,x:64x3x48x320". Empty uses the shapes the pipeline actually feeds.
	std::string ep_profile;
	// Fixed recognizer batch size. 0 keeps the batch dynamic, which is what DirectML wants: every
	// crop of a frame runs in one session call. NvTensorRT-RTX builds a static engine and rejects
	// a dynamic batch, so it needs a fixed size; the last chunk is padded with blank crops and the
	// padded results are discarded. Selected automatically when NvTensorRT-RTX wins (17, the
	// measured optimum for a 62-crop frame).
	unsigned ocr_batch = 0;
	unsigned ocr_crop_margin = 3;
	// Optional diagnostic fallback. Kept off for real-time capture because D3D11 readback is costly.
	bool cpu_detector_input = false;
	unsigned cpu_detector_input_interval = 0; // 0 keeps the verified GPU preprocessing path
	bool debug_input_hash = false;
};

// Per-frame stage timings in microseconds.
struct Timing {
	double bridge_us = 0;
	double preprocess_us = 0;
	double detect_us = 0;
	double ocr_us = 0;
	double rows_us = 0;
	double total_us = 0;
	uint64_t detector_input_hash = 0;
};

class Pipeline {
public:
	// adapter_luid selects the D3D12/DirectML adapter; pass the capture adapter's LUID.
	// frame_width/frame_height are the captured region size and must match the textures passed
	// to ProcessFrame.
	Pipeline(const Config& config, LUID adapter_luid, unsigned frame_width, unsigned frame_height);
	~Pipeline();
	Pipeline(const Pipeline&) = delete;
	Pipeline& operator=(const Pipeline&) = delete;

	bool valid() const { return error_.empty(); }
	const std::string& error() const { return error_; }
	const MemoryReport& memory_report() const { return memory_; }
	const Timing& last_timing() const { return timing_; }
	const log::LogPipeline* log() const { return log_.get(); }
	unsigned frame_width() const { return frame_width_; }
	unsigned frame_height() const { return frame_height_; }

	// Runs detection + OCR for one captured frame and feeds the log pipeline.
	// `texture` must be the RGBA texture returned by CaptureAcquireFrame.
	log::FrameOutput ProcessFrame(ID3D11Texture2D* texture, uint64_t frame_id, uint64_t time_ms);
	// Uploads one caller-owned RGBA frame to a D3D11 texture, then uses the same path.
	log::FrameOutput ProcessFrame(const uint8_t* rgba, uint32_t row_stride,
		uint64_t frame_id, uint64_t time_ms);
	// Sends every pending row with reason Eof but keeps the pipeline usable.
	log::FrameOutput Flush();
	// End of input: sends every pending row with reason Eof. Terminal.
	log::FrameOutput Finish();

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
	std::unique_ptr<log::LogPipeline> log_;
	MemoryReport memory_;
	Timing timing_;
	std::string error_;
	unsigned frame_width_ = 0;
	unsigned frame_height_ = 0;
};

}
