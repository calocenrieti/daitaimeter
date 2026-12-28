#include "ocr_core.h"

#include <opencv2/imgproc.hpp>
#include <Windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace {
std::string JsonString(const std::string& value) {
	std::ostringstream out;
	out << '"';
	for (unsigned char c : value) {
		switch (c) {
		case '"': out << "\\\""; break;
		case '\\': out << "\\\\"; break;
		case '\n': out << "\\n"; break;
		case '\r': out << "\\r"; break;
		case '\t': out << "\\t"; break;
		default:
			if (c < 0x20) out << "\\u00" << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(c) << std::dec;
			else out << static_cast<char>(c);
		}
	}
	out << '"';
	return out.str();
}

void Check(HRESULT hr, const char* operation) {
	if (FAILED(hr)) {
		std::ostringstream message;
		message << operation << " (HRESULT 0x" << std::hex << static_cast<unsigned long>(hr) << ')';
		throw std::runtime_error(message.str());
	}
}

cv::Mat ReadImage(IWICImagingFactory* factory, const std::filesystem::path& path) {
	Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
	Check(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder), "Cannot open image");
	Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
	Check(decoder->GetFrame(0, &frame), "Cannot decode image frame");
	Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
	Check(factory->CreateFormatConverter(&converter), "Cannot create image converter");
	Check(converter->Initialize(frame.Get(), GUID_WICPixelFormat24bppBGR, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom), "Cannot convert image to BGR");
	UINT width = 0, height = 0;
	Check(converter->GetSize(&width, &height), "Cannot get image size");
	if (!width || !height || width > INT_MAX || height > INT_MAX || static_cast<uint64_t>(width) * height * 3 > UINT_MAX)
		throw std::runtime_error("Unsupported image dimensions");
	cv::Mat image(static_cast<int>(height), static_cast<int>(width), CV_8UC3);
	Check(converter->CopyPixels(nullptr, width * 3, width * height * 3, image.data), "Cannot read image pixels");
	return image;
}

void WriteImage(IWICImagingFactory* factory, const std::filesystem::path& path, const cv::Mat& image) {
	Microsoft::WRL::ComPtr<IWICStream> stream;
	Check(factory->CreateStream(&stream), "Cannot create output stream");
	Check(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE), "Cannot open output image");
	Microsoft::WRL::ComPtr<IWICBitmapEncoder> encoder;
	Check(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder), "Cannot create PNG encoder");
	Check(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache), "Cannot initialize PNG encoder");
	Microsoft::WRL::ComPtr<IWICBitmapFrameEncode> frame;
	Check(encoder->CreateNewFrame(&frame, nullptr), "Cannot create PNG frame");
	Check(frame->Initialize(nullptr), "Cannot initialize PNG frame");
	Check(frame->SetSize(image.cols, image.rows), "Cannot set PNG dimensions");
	WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
	Check(frame->SetPixelFormat(&format), "Cannot set PNG format");
	if (format != GUID_WICPixelFormat24bppBGR) throw std::runtime_error("PNG encoder does not support BGR pixels");
	const UINT stride = static_cast<UINT>(image.cols * 3);
	Check(frame->WritePixels(image.rows, stride, stride * image.rows, image.data), "Cannot write PNG pixels");
	Check(frame->Commit(), "Cannot commit PNG frame");
	Check(encoder->Commit(), "Cannot commit PNG image");
}
}

int wmain(int argc, wchar_t** argv) {
	if (argc != 5) {
		std::wcerr << L"Usage: ocr_sample.exe <image.png> <model-directory> <result.json> <boxes.png>\n";
		return 2;
	}
	try {
		const std::filesystem::path image_path = argv[1], models = argv[2], json_path = argv[3], boxes_path = argv[4];
		const auto input_absolute = std::filesystem::weakly_canonical(image_path);
		if (input_absolute == std::filesystem::weakly_canonical(json_path) ||
			input_absolute == std::filesystem::weakly_canonical(boxes_path) ||
			std::filesystem::weakly_canonical(json_path) == std::filesystem::weakly_canonical(boxes_path))
			throw std::invalid_argument("Input and output paths must be different");
		Check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "Cannot initialize COM");
		struct ComCleanup { ~ComCleanup() { CoUninitialize(); } } cleanup;
		Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
		Check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)), "Cannot create WIC factory");
		auto image = ReadImage(factory.Get(), image_path);
		ocr::Engine engine(models);
		const auto start = std::chrono::steady_clock::now();
		auto results = engine.Recognize(image);
		const double elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
		cv::Mat visual = image.clone();
		std::ofstream json(json_path, std::ios::binary);
		if (!json) throw std::runtime_error("Cannot open JSON output");
		json << std::setprecision(7) << "{\n  \"image_width\": " << image.cols << ",\n  \"image_height\": " << image.rows
			 << ",\n  \"elapsed_ms\": " << elapsed_ms << ",\n  \"results\": [\n";
		for (size_t i = 0; i < results.size(); ++i) {
			const auto& r = results[i];
			json << "    {\"id\": " << i << ", \"box\": [";
			for (size_t j = 0; j < r.box.size(); ++j) {
				if (j) json << ", ";
				json << '[' << r.box[j].x << ", " << r.box[j].y << ']';
				cv::line(visual, r.box[j], r.box[(j + 1) % r.box.size()], cv::Scalar(0, 255, 0), 1);
			}
			cv::putText(visual, std::to_string(i), r.box[0], cv::FONT_HERSHEY_SIMPLEX, 0.35, cv::Scalar(0, 255, 255), 1);
			json << "], \"detection_confidence\": " << r.detection_confidence << ", \"text\": " << JsonString(r.text)
				 << ", \"recognition_confidence\": " << r.recognition_confidence << '}' << (i + 1 == results.size() ? "\n" : ",\n");
		}
		json << "  ]\n}\n";
		json.close();
		if (!json) throw std::runtime_error("Cannot write JSON output");
		WriteImage(factory.Get(), boxes_path, visual);
		std::cout << "CPU: " << results.size() << " detections, " << elapsed_ms << " ms\n";
		return 0;
	} catch (const std::exception& e) {
		std::cerr << "OCR failed: " << e.what() << '\n';
		return 1;
	}
}
