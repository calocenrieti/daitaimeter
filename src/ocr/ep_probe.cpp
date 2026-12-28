#include <windows.h>
#include <objbase.h>
#include <WinMLEpCatalog.h>
#include <winml/onnxruntime_cxx_api.h>
#include <winml/dml_provider_factory.h>

#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include "ep_auto.h"

namespace {

BOOL CALLBACK PrintProvider(WinMLEpHandle, const WinMLEpInfo* info, void*) {
	if (!info) return TRUE;
	std::cout << "catalog name=" << (info->name ? info->name : "(unknown)")
		<< " state=" << static_cast<int>(info->readyState)
		<< " certification=" << static_cast<int>(info->certification) << '\n';
	return TRUE;
}

void PrintCatalog() {
	WinMLEpCatalogHandle catalog = nullptr;
	HRESULT hr = WinMLEpCatalogCreate(&catalog);
	if (FAILED(hr)) {
		std::cerr << "EP catalog unavailable: HRESULT 0x" << std::hex << static_cast<unsigned>(hr) << std::dec << '\n';
		return;
	}
	hr = WinMLEpCatalogEnumProviders(catalog, PrintProvider, nullptr);
	WinMLEpCatalogRelease(catalog);
	if (FAILED(hr)) throw std::runtime_error("Failed to enumerate Windows ML EP catalog");
}

std::vector<float> ReadTensor(const std::filesystem::path& path, size_t count) {
	std::ifstream input(path, std::ios::binary | std::ios::ate);
	if (!input || input.tellg() != static_cast<std::streamoff>(count * sizeof(float)))
		throw std::runtime_error("Input tensor file missing or has incorrect size");
	input.seekg(0);
	std::vector<float> data(count);
	if (!input.read(reinterpret_cast<char*>(data.data()), count * sizeof(float)))
		throw std::runtime_error("Failed reading input tensor");
	return data;
}

void WriteTensor(const std::filesystem::path& path, const float* values, size_t count) {
	std::ofstream output(path, std::ios::binary | std::ios::trunc);
	if (!output || !output.write(reinterpret_cast<const char*>(values), count * sizeof(float)))
		throw std::runtime_error("Failed writing output tensor");
}

// Prints the Windows ML EP catalog and the EP devices ONNX Runtime can see, so the production
// selection order in ocr/inference.cpp can be checked against what a machine actually offers.
void PrintDevices() {
	Ort::Env env(ORT_LOGGING_LEVEL_WARNING, "ep-probe-list");
	for (const auto& ep : env.GetEpDevices()) {
		const auto hardware = ep.Device();
		std::cout << "device ep=" << (ep.EpName() ? ep.EpName() : "(unknown)")
			<< " ep_vendor=" << (ep.EpVendor() ? ep.EpVendor() : "(unknown)")
			<< " type=" << static_cast<int>(hardware.Type())
			<< " vendor=0x" << std::hex << hardware.VendorId() << std::dec
			<< " device=0x" << std::hex << hardware.DeviceId() << std::dec << '\n';
	}
}

int Run(int argc, wchar_t** argv) {
	std::cout << std::unitbuf;
	if (argc == 2 && std::wstring(argv[1]) == L"list") {
		std::cout << "onnxruntime=" << Ort::GetVersionString() << "\n";
		PrintCatalog();
		for (const auto& ep : Ort::GetAvailableProviders()) std::cout << "available=" << ep << '\n';
		PrintDevices();
		return 0;
	}
	if (argc != 8) throw std::invalid_argument("Usage: ep_probe list | ep_probe <cpu|dml|auto|auto-install> <model.onnx> <input.f32> <output.f32> <channels> <height> <width>");
	const std::wstring mode(argv[1]);
	if (mode != L"cpu" && mode != L"dml" && mode != L"auto" && mode != L"auto-install")
		throw std::invalid_argument("Expected cpu, dml, auto or auto-install");
	std::array<int64_t, 4> shape{1, std::stoll(argv[5]), std::stoll(argv[6]), std::stoll(argv[7])};
	size_t count = 1;
	for (auto dimension : shape) {
		if (dimension <= 0 || dimension > 10000 || count > 100000000 / static_cast<size_t>(dimension))
			throw std::invalid_argument("Invalid input dimensions");
		count *= static_cast<size_t>(dimension);
	}
	if (std::filesystem::equivalent(argv[2], argv[3])) throw std::invalid_argument("Input must differ from model");
	if (std::filesystem::exists(argv[4])) throw std::invalid_argument("Output must be a new file");
	auto data = ReadTensor(argv[3], count);
	std::cout << "onnxruntime=" << Ort::GetVersionString() << "\n";
	PrintCatalog();
	for (const auto& ep : Ort::GetAvailableProviders()) std::cout << "available=" << ep << '\n';
	Ort::Env env(ORT_LOGGING_LEVEL_WARNING, "ep-probe");
	if (mode == L"auto" || mode == L"auto-install") {
		const auto result = ep_auto::Run(env, argv[2], data, shape, mode == L"auto-install");
		WriteTensor(argv[4], result.data(), result.size());
		return 0;
	}
	Ort::SessionOptions options;
	options.SetIntraOpNumThreads(4);
	options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
	options.AddConfigEntry("session.record_ep_graph_assignment_info", "1");
	if (mode == L"dml") {
		options.DisableMemPattern();
		options.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
		const OrtDmlApi* api = nullptr;
		Ort::ThrowOnError(Ort::GetApi().GetExecutionProviderApi("DML", ORT_API_VERSION, reinterpret_cast<const void**>(&api)));
		if (!api) throw std::runtime_error("DirectML execution provider API unavailable");
		OrtDmlDeviceOptions config{OrtDmlPerformancePreference::HighPerformance, OrtDmlDeviceFilter::Gpu};
		std::cout << "dml_append_start\n";
		Ort::ThrowOnError(api->SessionOptionsAppendExecutionProvider_DML2(options, &config));
		std::cout << "dml_adapter=high_performance_gpu (LUID not verified)\n";
	}
	std::cout << "session_create_start\n";
	Ort::Session session(env, argv[2], options);
	std::map<std::string, size_t> assignments;
	for (const auto& subgraph : session.GetEpGraphAssignmentInfo()) {
		const auto ep = subgraph.GetEpName();
		const auto nodes = subgraph.GetNodes();
		assignments[ep] += nodes.size();
		if (mode == L"dml" && ep == "CPUExecutionProvider") {
			for (const auto& node : nodes) std::cout << "cpu_node=" << node.GetOperatorType() << " name=" << node.GetName() << '\n';
		}
	}
	for (const auto& [ep, nodes] : assignments) std::cout << "assignment=" << ep << " nodes=" << nodes << '\n';
	if (mode == L"dml" && assignments["DmlExecutionProvider"] == 0)
		throw std::runtime_error("No nodes assigned to DirectML; GPU inference was not verified");
	Ort::AllocatorWithDefaultOptions allocator;
	auto input_name = session.GetInputNameAllocated(0, allocator);
	auto output_name = session.GetOutputNameAllocated(0, allocator);
	const char* inputs[]{input_name.get()};
	const char* outputs[]{output_name.get()};
	auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
	auto tensor = Ort::Value::CreateTensor<float>(memory, data.data(), data.size(), shape.data(), shape.size());
	auto result = session.Run(Ort::RunOptions{nullptr}, inputs, &tensor, 1, outputs, 1);
	const auto type = result.at(0).GetTensorTypeAndShapeInfo();
	if (type.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) throw std::runtime_error("Expected float output");
	std::cout << "output_shape=";
	for (auto dim : type.GetShape()) std::cout << dim << ',';
	std::cout << "\ninput_memory=CPU output_memory=CPU; GPU transfers are not measured\n";
	WriteTensor(argv[4], result[0].GetTensorData<float>(), type.GetElementCount());
	return 0;
}
}

int wmain(int argc, wchar_t** argv) {
	const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	if (FAILED(hr)) { std::cerr << "COM initialization failed: 0x" << std::hex << static_cast<unsigned>(hr) << '\n'; return 1; }
	int result = 1;
	try { result = Run(argc, argv); }
	catch (const std::exception& e) { std::cerr << "ep_probe: " << e.what() << '\n'; }
	CoUninitialize();
	return result;
}
