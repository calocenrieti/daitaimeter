#pragma once

namespace {
class GpuYoloSession {
	struct ModuleCloser { void operator()(HMODULE module) const { if (module) FreeLibrary(module); } };
	std::unique_ptr<std::remove_pointer_t<HMODULE>, ModuleCloser> library_{LoadLibraryW(L"DirectML.dll")};
	ComPtr<IDMLDevice> dml_;
	const OrtDmlApi* api_ = nullptr;
	Ort::Env env_{ORT_LOGGING_LEVEL_WARNING, "gpu-yolo-probe"};
	Ort::SessionOptions options_;
	Ort::Session session_{nullptr};
public:
	GpuYoloSession(ID3D12Device* device, ID3D12CommandQueue* queue, const wchar_t* model) {
		if (!library_) throw std::runtime_error("Cannot load DirectML.dll");
		auto create = reinterpret_cast<decltype(&DMLCreateDevice)>(GetProcAddress(library_.get(), "DMLCreateDevice"));
		if (!create) throw std::runtime_error("DMLCreateDevice is unavailable");
		Check(create(device, DML_CREATE_DEVICE_FLAG_NONE, IID_PPV_ARGS(&dml_)), "DMLCreateDevice");
		Ort::ThrowOnError(Ort::GetApi().GetExecutionProviderApi("DML", ORT_API_VERSION, reinterpret_cast<const void**>(&api_)));
		if (!api_) throw std::runtime_error("DirectML provider API unavailable");
		options_.DisableMemPattern();
		options_.SetExecutionMode(ORT_SEQUENTIAL);
		options_.SetGraphOptimizationLevel(ORT_ENABLE_ALL);
		options_.AddConfigEntry("session.record_ep_graph_assignment_info", "1");
		Ort::ThrowOnError(api_->SessionOptionsAppendExecutionProvider_DML1(options_, dml_.Get(), queue));
		session_ = Ort::Session(env_, model, options_);
		std::map<std::string, size_t> assignments;
		for (const auto& subgraph : session_.GetEpGraphAssignmentInfo()) assignments[subgraph.GetEpName()] += subgraph.GetNodes().size();
		for (const auto& [ep, count] : assignments) std::printf("assignment=%s nodes=%zu\n", ep.c_str(), count);
		if (!assignments["DmlExecutionProvider"]) throw std::runtime_error("No nodes assigned to DirectML");
	}
	IDMLDevice* Device() const { return dml_.Get(); }
	const OrtDmlApi* Api() const { return api_; }
	std::vector<float> Infer(ID3D12Resource* tensor) {
	const auto* api = api_;
	auto& session = session_;
	void* allocation = nullptr;
	Ort::ThrowOnError(api->CreateGPUAllocationFromD3DResource(tensor, &allocation));
	struct Allocation {
		const OrtDmlApi* api;
		void* value;
		~Allocation() { if (value) { OrtStatus* status = api->FreeGPUAllocation(value); if (status) { std::fprintf(stderr, "FreeGPUAllocation: %s\n", Ort::GetApi().GetErrorMessage(status)); Ort::GetApi().ReleaseStatus(status); } } }
	} allocation_owner{api, allocation};
	Ort::AllocatorWithDefaultOptions allocator;
	auto input_name = session.GetInputNameAllocated(0, allocator);
	auto output_name = session.GetOutputNameAllocated(0, allocator);
	const std::array<int64_t, 4> shape{1, 3, 640, 640};
	Ort::MemoryInfo gpu_memory("DML", OrtDeviceAllocator, 0, OrtMemTypeDefault);
	auto value = Ort::Value::CreateTensor(gpu_memory, allocation, TensorElements * sizeof(float), shape.data(), shape.size(), ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT);
	Ort::IoBinding binding(session);
	binding.BindInput(input_name.get(), value);
	auto cpu_memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
	binding.BindOutput(output_name.get(), cpu_memory);
	session.Run(Ort::RunOptions{nullptr}, binding);
	binding.SynchronizeOutputs();
	auto outputs = binding.GetOutputValues();
	if (outputs.size() != 1) throw std::runtime_error("Unexpected output count");
	auto info = outputs[0].GetTensorTypeAndShapeInfo();
	if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT || info.GetShape() != std::vector<int64_t>{1, 300, 6})
		throw std::runtime_error("Unexpected YOLO output shape or type");
	const float* result = outputs[0].GetTensorData<float>();
	return std::vector<float>(result, result + 1800);
	}
};

std::vector<float> InferGpuYolo(ID3D12Device* device, ID3D12CommandQueue* queue, ID3D12Resource* tensor, const wchar_t* model,
	const std::function<void(const std::vector<float>&, IDMLDevice*, const OrtDmlApi*)>& downstream = {}) {
	GpuYoloSession session(device, queue, model);
	auto result = session.Infer(tensor);
	if (downstream) downstream(result, session.Device(), session.Api());
	return result;
}
}
