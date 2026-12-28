#pragma once

namespace {
struct TestImage {
	UINT width = 0, height = 0;
	std::vector<unsigned char> bgra;
};
TestImage image_to_display;

void LoadTestImage(const wchar_t* path) {
	ComPtr<IWICImagingFactory> factory;
	Check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)), "Create WIC factory");
	ComPtr<IWICBitmapDecoder> decoder;
	Check(factory->CreateDecoderFromFilename(path, nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder), "Open test image");
	ComPtr<IWICBitmapFrameDecode> frame;
	Check(decoder->GetFrame(0, &frame), "Read test frame");
	Check(frame->GetSize(&image_to_display.width, &image_to_display.height), "Get test image size");
	if (!image_to_display.width || !image_to_display.height || image_to_display.width > 4096 || image_to_display.height > 4096)
		throw std::runtime_error("Invalid test image dimensions");
	ComPtr<IWICFormatConverter> converter;
	Check(factory->CreateFormatConverter(&converter), "Create image converter");
	Check(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGR, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom), "Convert test image");
	image_to_display.bgra.resize(static_cast<size_t>(image_to_display.width) * image_to_display.height * 4);
	Check(converter->CopyPixels(nullptr, image_to_display.width * 4, static_cast<UINT>(image_to_display.bgra.size()), image_to_display.bgra.data()), "Read test image pixels");
}

struct OcrSessions {
	Ort::SessionOptions gpu_options;
	Ort::SessionOptions cpu_options;
	std::unique_ptr<ocr::Recognizer> gpu;
	std::unique_ptr<ocr::Recognizer> cpu;
	GpuOcrPreprocessor preprocessor;
	OcrSessions(ID3D12Device* device, IDMLDevice* dml, const OrtDmlApi* api, ID3D12CommandQueue* queue, const wchar_t* model_dir, bool verify) : preprocessor(device) {
		gpu_options.DisableMemPattern();
		gpu_options.SetExecutionMode(ORT_SEQUENTIAL);
		gpu_options.AddConfigEntry("session.record_ep_graph_assignment_info", "1");
		Ort::ThrowOnError(api->SessionOptionsAppendExecutionProvider_DML1(gpu_options, dml, queue));
		cpu_options.SetIntraOpNumThreads(4);
		const std::filesystem::path dir(model_dir);
		gpu = std::make_unique<ocr::Recognizer>(dir / L"PP-OCRv6_small_rec_fp16.onnx", dir / L"ppocrv6_dict.txt", gpu_options);
		if (verify) cpu = std::make_unique<ocr::Recognizer>(dir / L"PP-OCRv6_small_rec_fp16.onnx", dir / L"ppocrv6_dict.txt", cpu_options);
		const auto assignments = gpu->ProviderAssignments();
		const auto found = assignments.find("DmlExecutionProvider");
		if (found == assignments.end() || !found->second) throw std::runtime_error("OCR has no DirectML nodes");
		for (const auto& [name, count] : assignments) std::printf("OCR assignment=%s nodes=%zu\n", name.c_str(), count);
	}
};

struct RecognizedDetection {
	yolo_rows::Item item;
	float recognition_confidence = 0;
	bool cpu_mismatch = false;
	std::string cpu_reference;
};
struct FrameRecognitions {
	std::vector<RecognizedDetection> detections;
	yolo_rows::Output assembled;
	size_t recognized = 0;
	size_t different = 0;
	bool compared = false;
};

using OcrFunction = std::function<ocr::DecodedText(const cv::Mat&, const ocr::Detection&)>;

FrameRecognitions RecognizeYoloResults(const std::vector<float>& result, const OcrFunction& recognize,
	const OcrFunction& reference, const unsigned char* pixels, UINT pitch, UINT width, UINT height) {
	if (result.size() % 6 != 0) throw std::runtime_error("Unexpected YOLO output size");
	cv::Mat bgr;
	if (pixels) {
		cv::Mat rgba(static_cast<int>(height), static_cast<int>(width), CV_8UC4, const_cast<unsigned char*>(pixels), pitch);
		cv::cvtColor(rgba, bgr, cv::COLOR_RGBA2BGR);
	}
	const double scale = std::min(640.0 / width, 640.0 / height);
	const int left = (640 - static_cast<int>(std::nearbyint(width * scale))) / 2;
	const int top = (640 - static_cast<int>(std::nearbyint(height * scale))) / 2;
	FrameRecognitions output;
	output.compared = static_cast<bool>(reference);
	std::vector<yolo_rows::Item> detections;
	for (size_t i = 0; i < result.size(); i += 6) {
		const float* d = result.data() + i;
		if (d[4] < 0.25f) continue;
		if (d[5] != std::floor(d[5]) || d[5] < 0 || d[5] > 10) throw std::runtime_error("Invalid YOLO class");
		const int cls = static_cast<int>(d[5]);
		if (cls != 0 && d[4] < 0.8f) continue;
		const float x1 = std::clamp(static_cast<float>((d[0] - left) / scale), 0.0f, static_cast<float>(width - 1));
		const float y1 = std::clamp(static_cast<float>((d[1] - top) / scale), 0.0f, static_cast<float>(height - 1));
		const float x2 = std::clamp(static_cast<float>((d[2] - left) / scale), 0.0f, static_cast<float>(width - 1));
		const float y2 = std::clamp(static_cast<float>((d[3] - top) / scale), 0.0f, static_cast<float>(height - 1));
		if (x2 - x1 < 2 || y2 - y1 < 2) continue;
		detections.push_back({cls, x1, y1, x2, y2, d[4], {}});
	}
	detections = yolo_rows::Deduplicate(std::move(detections));
	static const char* tokens[] = {"", "[PHYS]", "[MAG]", "[SPEC]", "@", "[BUFF]", "[DEBUFF]", "[POP]", "⇒", "[TIMESTAMP?]", "[HQ]"};
	std::vector<yolo_rows::Item> accepted;
	for (auto& item : detections) {
		if (item.cls != 0) {
			item.text = tokens[item.cls];
			accepted.push_back(item);
			output.detections.push_back({std::move(item)});
			continue;
		}
		const float crop_x1 = std::max(0.0f, item.x1 - 1), crop_y1 = std::max(0.0f, item.y1 - 1);
		const float crop_x2 = std::min(static_cast<float>(width - 1), item.x2 + 1), crop_y2 = std::min(static_cast<float>(height - 1), item.y2 + 1);
		ocr::Detection box{{{{crop_x1, crop_y1}, {crop_x2, crop_y1}, {crop_x2, crop_y2}, {crop_x1, crop_y2}}}, item.confidence};
		const auto actual = recognize(bgr, box);
		++output.recognized;
		item.text = actual.text;
		RecognizedDetection detection{std::move(item), actual.confidence};
		if (reference) {
			const auto expected = reference(bgr, box);
			if (actual.text != expected.text) {
				++output.different;
				detection.cpu_mismatch = true;
				detection.cpu_reference = expected.text;
			}
		}
		if (actual.confidence >= 0.7f) accepted.push_back(detection.item);
		output.detections.push_back(std::move(detection));
	}
	output.assembled = yolo_rows::Assemble(std::move(accepted), width);
	return output;
}

void PrintRecognitions(const FrameRecognitions& output, bool cpu_input = false) {
	for (const auto& detection : output.detections) {
		const auto& item = detection.item;
		if (item.cls != 0) {
			std::printf("ICON class=%d box=(%.1f,%.1f,%.1f,%.1f) confidence=%.3f\n", item.cls, item.x1, item.y1, item.x2, item.y2, item.confidence);
		} else {
			if (detection.cpu_mismatch) std::printf("OCR CPU reference=%s\n", detection.cpu_reference.c_str());
			std::printf("OCR box=(%.1f,%.1f,%.1f,%.1f) confidence=%.3f text=%s\n", item.x1, item.y1, item.x2, item.y2, detection.recognition_confidence, item.text.c_str());
		}
	}
	for (size_t i = 0; i < output.assembled.rows.size(); ++i)
		std::printf("ROW %zu text=%s\n", i + 1, output.assembled.rows[i].text.c_str());
	for (const auto& line : output.assembled.merged) {
		std::printf("MERGED rows=");
		for (size_t i = 0; i < line.rows.size(); ++i) std::printf("%s%zu", i ? "," : "", line.rows[i]);
		std::printf(" reasons=");
		for (size_t i = 0; i < line.reasons.size(); ++i) std::printf("%s%s", i ? "," : "", line.reasons[i].c_str());
		std::printf(" text=%s\n", line.text.c_str());
	}
	std::printf("OCR recognized=%zu compared=%zu different=%zu (%s input; CPU outputs)\n", output.recognized, output.compared ? output.recognized : 0, output.different, cpu_input ? "CPU" : "GPU");
	if (output.compared && !output.recognized) throw std::runtime_error("YOLO produced no text boxes for OCR");
	if (output.different) throw std::runtime_error("CPU and DirectML OCR results differ");
}
}
