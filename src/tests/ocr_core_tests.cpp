#include "ocr_core.h"
#include <opencv2/imgproc.hpp>
#include <winml/dml_provider_factory.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <cmath>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <vector>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")

namespace {
void Require(bool condition, const char* message) {
	if (!condition) throw std::runtime_error(message);
}
}

int wmain(int argc, wchar_t** argv) {
	try {
		const std::vector<std::string> dictionary = {"", "A", "B", " "};
		const float values[] = {
			.01f, .9f, .05f, .04f,
			.01f, .8f, .09f, .10f,
			.9f, .02f, .04f, .04f,
			.01f, .7f, .20f, .09f,
			.01f, .01f, .08f, .90f,
			.01f, .01f, .95f, .03f
		};
		auto decoded = ocr::DecodeCtc(values, 6, 4, dictionary);
		Require(decoded.text == "AA B", "CTC blank, duplicate, or space decoding failed");
		Require(std::abs(decoded.confidence - 0.8625f) < 0.00001f, "CTC confidence failed");
		const float blanks[] = {.9f, .1f, 0, 0, .8f, .1f, .1f, 0};
		decoded = ocr::DecodeCtc(blanks, 2, 4, dictionary);
		Require(decoded.text.empty() && decoded.confidence == 0.0f, "Blank output failed");
		const std::vector<std::string> unicode_dictionary = {"", "\xE3\x81\x82"};
		const float unicode_values[] = {.1f, .9f};
		decoded = ocr::DecodeCtc(unicode_values, 1, 2, unicode_dictionary);
		Require(decoded.text == "\xE3\x81\x82", "UTF-8 token decoding failed");
		bool rejected = false;
		try { ocr::DecodeCtc(values, 6, 3, dictionary); }
		catch (const std::invalid_argument&) { rejected = true; }
		Require(rejected, "Mismatched dictionary was accepted");
		if (argc > 3) throw std::invalid_argument("Usage: ocr_core_tests [recognizer_model_directory [--directml]]");
		if (argc >= 2) {
			ocr::Recognizer recognizer(argv[1]);
			cv::Mat image(48, 96, CV_8UC3, cv::Scalar(255, 255, 255));
			ocr::Detection box{{{{0, 0}, {95, 0}, {95, 47}, {0, 47}}}, 1.0f};
			const auto result = recognizer.RecognizeRegion(image, box);
			Require(std::isfinite(result.confidence), "Recognition returned non-finite confidence");
			auto prepared = ocr::PrepareRecognitionInput(image, box);
			Require(prepared.shape[0] == 1 && prepared.shape[1] == 3 && prepared.shape[2] == 48 && prepared.shape[3] >= 320, "Invalid prepared OCR shape");
			auto prepared_memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
			auto prepared_tensor = Ort::Value::CreateTensor<float>(prepared_memory, prepared.data.data(), prepared.data.size(), prepared.shape.data(), prepared.shape.size());
			const auto tensor_result = recognizer.RecognizeTensor(prepared_tensor);
			Require(result.text == tensor_result.text && result.confidence == tensor_result.confidence, "Prepared OCR input differs from region recognition");
			rejected = false;
			try { ocr::PrepareRecognitionInput(cv::Mat(), box); }
			catch (const std::invalid_argument&) { rejected = true; }
			Require(rejected, "OCR preparation accepted an empty image");
			rejected = false;
			try { recognizer.DecodeProbabilities({}); }
			catch (const std::invalid_argument&) { rejected = true; }
			Require(rejected, "OCR decoder accepted an empty output");
			rejected = false;
			try { recognizer.RecognizeRegion(cv::Mat(), box); }
			catch (const std::invalid_argument&) { rejected = true; }
			Require(rejected, "Recognizer accepted an empty image");
			std::vector<float> data(3 * 48 * 320, 1.0f);
			auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
			const std::array<int64_t, 4> shape{1, 3, 48, 320};
			auto tensor = Ort::Value::CreateTensor<float>(memory, data.data(), data.size(), shape.data(), shape.size());
			Require(std::isfinite(recognizer.RecognizeTensor(tensor).confidence), "Tensor recognition returned non-finite confidence");
			const std::array<int64_t, 4> invalid_shape{1, 3, 48, 319};
			auto invalid = Ort::Value::CreateTensor<float>(memory, data.data(), data.size(), invalid_shape.data(), invalid_shape.size());
			rejected = false;
			try { recognizer.RecognizeTensor(invalid); }
			catch (const std::invalid_argument&) { rejected = true; }
			Require(rejected, "Recognizer accepted an invalid tensor width");
		}
		if (argc == 3) {
			if (std::wstring(argv[2]) != L"--directml") throw std::invalid_argument("Expected --directml");
			const std::filesystem::path dir(argv[1]);
			Ort::SessionOptions cpu_options;
			cpu_options.SetIntraOpNumThreads(4);
			rejected = false;
			try { ocr::Recognizer invalid(dir / L"missing-ocr-model.onnx", dir / L"ppocrv6_dict.txt", cpu_options); }
			catch (const Ort::Exception&) { rejected = true; }
			Require(rejected, "Recognizer accepted a missing model");
			rejected = false;
			try { ocr::Recognizer invalid(dir / L"PP-OCRv6_small_rec_fp16.onnx", dir / L"missing-ocr-dictionary.txt", cpu_options); }
			catch (const std::runtime_error&) { rejected = true; }
			Require(rejected, "Recognizer accepted a missing dictionary");
			const OrtDmlApi* api = nullptr;
			Ort::ThrowOnError(Ort::GetApi().GetExecutionProviderApi("DML", ORT_API_VERSION, reinterpret_cast<const void**>(&api)));
			if (!api) throw std::runtime_error("DirectML API unavailable");
			using Microsoft::WRL::ComPtr;
			ComPtr<IDXGIFactory6> factory;
			Require(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))), "Cannot create DXGI factory");
			ComPtr<IDXGIAdapter1> adapter;
			Require(SUCCEEDED(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter))), "Cannot select GPU");
			DXGI_ADAPTER_DESC1 desc{};
			Require(SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE), "Selected adapter is not hardware");
			ComPtr<ID3D12Device> device;
			Require(SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))), "Cannot create D3D12 device");
			D3D12_COMMAND_QUEUE_DESC queue_desc{};
			queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
			ComPtr<ID3D12CommandQueue> queue;
			Require(SUCCEEDED(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue))), "Cannot create D3D12 queue");
			struct ModuleCloser { void operator()(HMODULE module) const { if (module) FreeLibrary(module); } };
			std::unique_ptr<std::remove_pointer_t<HMODULE>, ModuleCloser> library(LoadLibraryW(L"DirectML.dll"));
			Require(library != nullptr, "Cannot load DirectML.dll");
			auto create = reinterpret_cast<decltype(&DMLCreateDevice)>(GetProcAddress(library.get(), "DMLCreateDevice"));
			Require(create != nullptr, "DMLCreateDevice unavailable");
			ComPtr<IDMLDevice> dml;
			Require(SUCCEEDED(create(device.Get(), DML_CREATE_DEVICE_FLAG_NONE, IID_PPV_ARGS(&dml))), "Cannot create DirectML device");
			Ort::SessionOptions gpu_options;
			gpu_options.DisableMemPattern();
			gpu_options.SetExecutionMode(ORT_SEQUENTIAL);
			gpu_options.AddConfigEntry("session.record_ep_graph_assignment_info", "1");
			Ort::ThrowOnError(api->SessionOptionsAppendExecutionProvider_DML1(gpu_options, dml.Get(), queue.Get()));
			ocr::Recognizer cpu(dir / L"PP-OCRv6_small_rec_fp16.onnx", dir / L"ppocrv6_dict.txt", cpu_options);
			ocr::Recognizer gpu(dir / L"PP-OCRv6_small_rec_fp16.onnx", dir / L"ppocrv6_dict.txt", gpu_options);
			auto assignments = gpu.ProviderAssignments();
			Require(assignments["DmlExecutionProvider"] > 0, "OCR assigned no nodes to DirectML");
			for (const auto& [provider, count] : assignments) std::cout << provider << " nodes=" << count << '\n';
			cv::Mat image(60, 300, CV_8UC3, cv::Scalar(255, 255, 255));
			cv::putText(image, "DAMAGE 30567", cv::Point(4, 42), cv::FONT_HERSHEY_SIMPLEX, .9, cv::Scalar(0, 0, 0), 2);
			ocr::Detection box{{{{0, 0}, {299, 0}, {299, 59}, {0, 59}}}, 1.0f};
			const auto cpu_result = cpu.RecognizeRegion(image, box);
			const auto gpu_result = gpu.RecognizeRegion(image, box);
			Require(!cpu_result.text.empty(), "OCR test image produced no text");
			Require(cpu_result.text == gpu_result.text, "CPU and DirectML OCR text differ");
			Require(std::isfinite(gpu_result.confidence), "DirectML OCR confidence is non-finite");
			std::cout << "CPU and DirectML FP16 recognition match: " << gpu_result.text << '\n';
		}
		std::cout << "OCR core tests passed\n";
		return 0;
	} catch (const std::exception& e) {
		std::cerr << e.what() << '\n';
		return 1;
	}
}
