#pragma once
#include "ep_priority.h"
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <list>
#include <set>
#include <unordered_map>

#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3d12.lib")

namespace ep_auto {
using Microsoft::WRL::ComPtr;

inline std::vector<ep_priority::Adapter> EnumerateAdapters() {
	ComPtr<IDXGIFactory1> factory;
	HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
	if (FAILED(hr)) {
		std::cerr << "DXGI factory failed; trying NPU/CPU: 0x" << std::hex << static_cast<unsigned>(hr) << std::dec << '\n';
		return {};
	}
	std::vector<ep_priority::Adapter> adapters;
	for (UINT index = 0;; ++index) {
		ComPtr<IDXGIAdapter1> adapter;
		hr = factory->EnumAdapters1(index, &adapter);
		if (hr == DXGI_ERROR_NOT_FOUND) break;
		if (FAILED(hr)) {
			std::cerr << "DXGI enumeration failed; trying NPU/CPU: 0x" << std::hex << static_cast<unsigned>(hr) << std::dec << '\n';
			return {};
		}
		DXGI_ADAPTER_DESC1 desc{};
		hr = adapter->GetDesc1(&desc);
		if (FAILED(hr)) {
			std::cerr << "adapter=" << index << " description failed: 0x" << std::hex << static_cast<unsigned>(hr) << std::dec << '\n';
			continue;
		}
		if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
		ComPtr<ID3D12Device> device;
		hr = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device));
		D3D12_FEATURE_DATA_ARCHITECTURE architecture{};
		if (SUCCEEDED(hr)) hr = device->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE, &architecture, sizeof(architecture));
		if (FAILED(hr)) {
			std::cerr << "adapter=" << index << " cannot determine GPU architecture: 0x" << std::hex << static_cast<unsigned>(hr) << std::dec << '\n';
			continue;
		}
		const bool discrete = !architecture.UMA;
		adapters.push_back({index, desc.VendorId, desc.DeviceId, discrete});
		std::cout << "adapter index=" << index << " vendor=" << desc.VendorId << " device=" << desc.DeviceId
			<< " dedicated_bytes=" << desc.DedicatedVideoMemory << " uma=" << architecture.UMA << " category=" << (discrete ? "dgpu" : "igpu") << '\n';
	}
	return adapters;
}

class Catalog {
	WinMLEpCatalogHandle catalog_ = nullptr;
	Ort::Env& env_;
	bool install_;
	std::set<std::string> registered_, attempted_;
public:
	Catalog(Ort::Env& env, bool install) : env_(env), install_(install) {
		const HRESULT hr = WinMLEpCatalogCreate(&catalog_);
		if (FAILED(hr)) std::cerr << "EP catalog unavailable: 0x" << std::hex << static_cast<unsigned>(hr) << std::dec << '\n';
	}
	~Catalog() { if (catalog_) WinMLEpCatalogRelease(catalog_); }
	Catalog(const Catalog&) = delete;
	bool Register(const std::string& name) {
		if (registered_.count(name)) return true;
		if (!attempted_.insert(name).second || !catalog_) return false;
		WinMLEpHandle ep = nullptr;
		HRESULT hr = WinMLEpCatalogFindProvider(catalog_, name.c_str(), nullptr, &ep);
		if (FAILED(hr) || !ep) {
			std::cout << "provider=" << name << " unavailable in catalog hr=0x" << std::hex << static_cast<unsigned>(hr) << std::dec << '\n';
			return false;
		}
		WinMLEpReadyState state{};
		hr = WinMLEpGetReadyState(ep, &state);
		if (FAILED(hr)) {
			std::cerr << "provider=" << name << " readiness query failed hr=0x" << std::hex << static_cast<unsigned>(hr) << std::dec << '\n';
			return false;
		}
		std::cout << "provider=" << name << " state=" << static_cast<int>(state) << '\n';
		if (state != WinMLEpReadyState_Ready) {
			if (!install_) { std::cout << "provider=" << name << " skipped: use auto-install to prepare it\n"; return false; }
			std::cout << "provider=" << name << " preparing (may download/install)\n";
			hr = WinMLEpEnsureReady(ep);
			if (FAILED(hr)) { std::cerr << "provider=" << name << " prepare failed hr=0x" << std::hex << static_cast<unsigned>(hr) << std::dec << '\n'; return false; }
			hr = WinMLEpGetReadyState(ep, &state);
			if (FAILED(hr) || state != WinMLEpReadyState_Ready) { std::cerr << "provider=" << name << " not ready after preparation\n"; return false; }
		}
		size_t size = 0;
		hr = WinMLEpGetLibraryPathSize(ep, &size);
		if (FAILED(hr) || !size) { std::cerr << "provider=" << name << " has no library path\n"; return false; }
		std::string path(size, '\0');
		hr = WinMLEpGetLibraryPath(ep, path.size(), path.data(), nullptr);
		if (FAILED(hr)) { std::cerr << "provider=" << name << " library path failed\n"; return false; }
		path.resize(std::strlen(path.c_str()));
		const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.c_str(), -1, nullptr, 0);
		if (length <= 1) { std::cerr << "provider=" << name << " invalid UTF-8 library path\n"; return false; }
		std::wstring wide(static_cast<size_t>(length), L'\0');
		if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.c_str(), -1, wide.data(), length)) {
			std::cerr << "provider=" << name << " cannot convert library path\n"; return false;
		}
		wide.pop_back();
		try { env_.RegisterExecutionProviderLibrary(name.c_str(), wide); }
		catch (const Ort::Exception& e) { std::cerr << "provider=" << name << " registration failed: " << e.what() << '\n'; return false; }
		registered_.insert(name);
		return true;
	}
};

inline bool AppendCatalog(Ort::Env& env, Catalog& catalog, Ort::SessionOptions& options,
	const ep_priority::Candidate& candidate, const std::vector<ep_priority::Adapter>& adapters,
	const std::string& profile) {
	if (!catalog.Register(candidate.provider)) return false;
	if (candidate.adapter_index >= 0) {
		const auto count = std::count_if(adapters.begin(), adapters.end(), [&](const auto& a) { return a.vendor == candidate.vendor && a.device == candidate.device; });
		if (count != 1) { std::cout << "skip: GPU identity is ambiguous across adapters\n"; return false; }
		if (candidate.provider == "OpenVINOExecutionProvider" && std::count_if(adapters.begin(), adapters.end(), [](const auto& a) { return a.vendor == 0x8086; }) != 1) {
			std::cout << "skip: OpenVINO GPU selection is ambiguous across Intel adapters\n"; return false;
		}
	}
	for (const auto& ep : env.GetEpDevices()) {
		if (!ep.EpName() || candidate.provider != ep.EpName()) continue;
		const auto hw = ep.Device();
		if (candidate.stage == "npu") {
			if (hw.Type() != OrtHardwareDeviceType_NPU) continue;
		} else if (hw.Type() != OrtHardwareDeviceType_GPU || hw.VendorId() != candidate.vendor || hw.DeviceId() != candidate.device) continue;
		std::unordered_map<std::string, std::string> settings;
		if (!candidate.option.empty()) settings.emplace("device_type", candidate.option);
		if (candidate.provider == "NvTensorRTRTXExecutionProvider") {
			settings.emplace("nv_profile_min_shapes", profile);
			settings.emplace("nv_profile_opt_shapes", profile);
			settings.emplace("nv_profile_max_shapes", profile);
		}
		options.AppendExecutionProvider_V2(env, {ep}, settings);
		return true;
	}
	std::cout << "skip: no matching provider device\n";
	return false;
}

class Runner {
	Ort::Env& env_;
	std::vector<ep_priority::Adapter> adapters_;
	Catalog catalog_;
	struct CachedSession {
		std::wstring model;
		std::array<int64_t, 4> shape;
		bool shape_sensitive;
		Ort::Session session;
	};
	std::list<CachedSession> cache_;

	static std::vector<float> Infer(Ort::Session& session, std::vector<float>& data, const std::array<int64_t, 4>& shape) {
		Ort::AllocatorWithDefaultOptions allocator;
		auto input_name = session.GetInputNameAllocated(0, allocator);
		auto output_name = session.GetOutputNameAllocated(0, allocator);
		const char* inputs[]{input_name.get()};
		const char* outputs[]{output_name.get()};
		auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
		auto tensor = Ort::Value::CreateTensor<float>(memory, data.data(), data.size(), shape.data(), shape.size());
		auto result = session.Run(Ort::RunOptions{nullptr}, inputs, &tensor, 1, outputs, 1);
		auto info = result.at(0).GetTensorTypeAndShapeInfo();
		if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) throw std::runtime_error("Expected float output");
		const auto actual_shape = info.GetShape();
		const auto declared_shape = session.GetOutputTypeInfo(0).GetTensorTypeAndShapeInfo().GetShape();
		if (actual_shape.size() != declared_shape.size()) throw std::runtime_error("Unexpected output rank");
		for (size_t i = 0; i < actual_shape.size(); ++i)
			if (actual_shape[i] <= 0 || (declared_shape[i] >= 0 && actual_shape[i] != declared_shape[i]))
				throw std::runtime_error("Output shape does not match model metadata");
		const auto* values = result[0].GetTensorData<float>();
		const auto count = info.GetElementCount();
		if (!count || !std::all_of(values, values + count, [](float v) { return std::isfinite(v); })) throw std::runtime_error("Empty or non-finite output");
		return {values, values + count};
	}
public:
	Runner(Ort::Env& env, bool install) : env_(env), adapters_(EnumerateAdapters()), catalog_(env, install) {}
	std::vector<float> Run(const wchar_t* model, std::vector<float>& data, const std::array<int64_t, 4>& shape) {
		for (auto it = cache_.begin(); it != cache_.end(); ++it) {
			if (it->model != model || (it->shape_sensitive && it->shape != shape)) continue;
			try {
				auto output = Infer(it->session, data, shape);
				cache_.splice(cache_.begin(), cache_, it);
				return output;
			} catch (const Ort::Exception& e) {
				std::cerr << "cached session failed: " << e.what() << '\n';
			} catch (const std::runtime_error& e) {
				std::cerr << "cached session failed: " << e.what() << '\n';
			}
			cache_.erase(it);
			break;
		}
		Ort::SessionOptions metadata_options;
		metadata_options.SetIntraOpNumThreads(4);
		Ort::Session metadata(env_, model, metadata_options);
		if (metadata.GetInputCount() != 1) throw std::runtime_error("Expected a single model input");
		Ort::AllocatorWithDefaultOptions allocator;
		auto model_input = metadata.GetInputNameAllocated(0, allocator);
		std::string profile = model_input.get();
		profile += ":" + std::to_string(shape[0]);
		for (size_t i = 1; i < shape.size(); ++i) profile += "x" + std::to_string(shape[i]);
		std::cout << "TensorRT-RTX diagnostic profile=" << profile << '\n';
		std::vector<float> selected_output;
		bool earlier_shape_failure = false;
		const bool succeeded = ep_priority::FirstSuccessful(ep_priority::Build(adapters_), [&](const ep_priority::Candidate& candidate) {
			std::cout << "try stage=" << candidate.stage << " provider=" << candidate.provider;
			if (candidate.adapter_index >= 0) std::cout << " adapter=" << candidate.adapter_index;
			std::cout << '\n';
			try {
				Ort::SessionOptions options;
				options.SetIntraOpNumThreads(4);
				options.SetGraphOptimizationLevel(ORT_ENABLE_ALL);
				options.AddConfigEntry("session.record_ep_graph_assignment_info", "1");
				if (candidate.provider == "DmlExecutionProvider") {
					options.DisableMemPattern();
					options.SetExecutionMode(ORT_SEQUENTIAL);
					const OrtDmlApi* api = nullptr;
					Ort::ThrowOnError(Ort::GetApi().GetExecutionProviderApi("DML", ORT_API_VERSION, reinterpret_cast<const void**>(&api)));
					if (!api) throw std::runtime_error("DirectML provider API unavailable");
					Ort::ThrowOnError(api->SessionOptionsAppendExecutionProvider_DML(options, candidate.adapter_index));
				} else if (candidate.stage != "cpu" && !AppendCatalog(env_, catalog_, options, candidate, adapters_, profile)) return false;
				Ort::Session session(env_, model, options);
				std::map<std::string, size_t> assignments;
				for (const auto& subgraph : session.GetEpGraphAssignmentInfo()) assignments[subgraph.GetEpName()] += subgraph.GetNodes().size();
				for (const auto& [name, count] : assignments) std::cout << "assignment=" << name << " nodes=" << count << '\n';
				if (!assignments[candidate.provider]) throw std::runtime_error("Selected provider has no assigned nodes");
				selected_output = Infer(session, data, shape);
				std::cout << "selected stage=" << candidate.stage << " provider=" << candidate.provider;
				if (candidate.adapter_index >= 0) std::cout << " adapter=" << candidate.adapter_index;
				std::cout << " input_memory=CPU output_memory=CPU\n";
				cache_.push_front({model, shape, earlier_shape_failure || candidate.provider == "NvTensorRTRTXExecutionProvider", std::move(session)});
				if (cache_.size() > 8) cache_.pop_back();
				return true;
			} catch (const Ort::Exception& e) {
				earlier_shape_failure = true;
				std::cerr << "candidate failed: " << e.what() << '\n';
			} catch (const std::runtime_error& e) {
				earlier_shape_failure = true;
				std::cerr << "candidate failed: " << e.what() << '\n';
			}
			return false;
		});
		if (!succeeded) throw std::runtime_error("All execution provider candidates failed");
		return selected_output;
	}
};

inline std::vector<float> Run(Ort::Env& env, const wchar_t* model, std::vector<float>& data,
	const std::array<int64_t, 4>& shape, bool install) {
	Runner runner(env, install);
	return runner.Run(model, data, shape);
}
}
