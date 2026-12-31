#pragma once

// Windows ML execution provider selection for the production inference pipeline.
//
// The search order is fixed and driven by the device class of each DXGI adapter:
//   dGPU : NvTensorRT-RTX -> AMDGPU -> OpenVINO -> DirectML
//   iGPU : OpenVINO -> DirectML
//   NPU  : OpenVINO -> VitisAI -> DirectML
//   CPU  : CPU
//
// DirectML is the only provider that can keep the preprocessed tensors on the GPU (see
// ocr/inference.cpp), so a DirectML candidate on the capture adapter is the zero-copy path and
// every other candidate falls back to a CPU round trip of the preprocessed tensors.
//
// Catalog providers are registered lazily through WinMLEpCatalog, so a machine without the
// provider package simply skips that candidate instead of failing. A provider that is present but
// not ready in this process is registered automatically; a provider that is not present at all is
// only downloaded when Config::ep_download is set.

#include <windows.h>
#include <WinMLEpCatalog.h>
#include <winml/onnxruntime_cxx_api.h>

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3d12.lib")

namespace ocr::ep_select {

using Microsoft::WRL::ComPtr;

enum class DeviceClass { DiscreteGpu, IntegratedGpu, Npu, Cpu };

inline const char* DeviceClassName(DeviceClass value) {
	switch (value) {
	case DeviceClass::DiscreteGpu: return "dgpu";
	case DeviceClass::IntegratedGpu: return "igpu";
	case DeviceClass::Npu: return "npu";
	default: return "cpu";
	}
}

inline std::string Narrow(const wchar_t* text) {
	if (text == nullptr) return {};
	const int length = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
	if (length <= 1) return {};
	std::string result(static_cast<size_t>(length), '\0');
	if (WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), length, nullptr, nullptr) == 0) return {};
	result.pop_back();
	return result;
}

struct Adapter {
	unsigned index = 0;
	uint32_t vendor = 0;
	uint32_t device = 0;
	bool discrete = false;
	std::string name;
};

// Hardware adapters that can host a D3D12 device, in DXGI order.
inline std::vector<Adapter> EnumerateAdapters() {
	std::vector<Adapter> adapters;
	ComPtr<IDXGIFactory1> factory;
	if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return adapters;
	for (UINT index = 0;; ++index) {
		ComPtr<IDXGIAdapter1> adapter;
		if (factory->EnumAdapters1(index, &adapter) == DXGI_ERROR_NOT_FOUND) break;
		if (!adapter) break;
		DXGI_ADAPTER_DESC1 desc{};
		if (FAILED(adapter->GetDesc1(&desc))) continue;
		if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) continue;
		ComPtr<ID3D12Device> device;
		if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) continue;
		D3D12_FEATURE_DATA_ARCHITECTURE architecture{};
		if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE, &architecture, sizeof(architecture)))) continue;
		Adapter entry;
		entry.index = index;
		entry.vendor = desc.VendorId;
		entry.device = desc.DeviceId;
		entry.discrete = !architecture.UMA;
		entry.name = Narrow(desc.Description);
		adapters.push_back(std::move(entry));
	}
	return adapters;
}

struct Candidate {
	DeviceClass device_class = DeviceClass::Cpu;
	std::string provider;
	int adapter_index = -1;
	uint32_t vendor = 0;
	uint32_t device = 0;
	std::string option; // device class hint, used only in the trace text
};

// `capture_adapter` is the DXGI index of the adapter the frame is captured on. It is tried first
// inside each provider group so that DirectML can keep the preprocessed tensors on the GPU.
inline std::vector<Candidate> BuildCandidates(const std::vector<Adapter>& adapters,
	int capture_adapter = -1) {
	std::vector<Candidate> result;
	const auto add_gpu = [&](bool discrete, const char* provider, const char* option) {
		std::vector<const Adapter*> group;
		for (const auto& adapter : adapters) {
			if (adapter.discrete == discrete) group.push_back(&adapter);
		}
		std::stable_partition(group.begin(), group.end(), [&](const Adapter* adapter) {
			return static_cast<int>(adapter->index) == capture_adapter;
		});
		for (const Adapter* adapter : group) {
			result.push_back({discrete ? DeviceClass::DiscreteGpu : DeviceClass::IntegratedGpu,
				provider, static_cast<int>(adapter->index), adapter->vendor, adapter->device, option});
		}
	};
	add_gpu(true, "NvTensorRTRTXExecutionProvider", "");
	add_gpu(true, "AMDGPUExecutionProvider", "");
	add_gpu(true, "OpenVINOExecutionProvider", "GPU");
	add_gpu(true, "DmlExecutionProvider", "");
	add_gpu(false, "OpenVINOExecutionProvider", "GPU");
	add_gpu(false, "DmlExecutionProvider", "");
	result.push_back({DeviceClass::Npu, "OpenVINOExecutionProvider", -1, 0, 0, "NPU"});
	result.push_back({DeviceClass::Npu, "VitisAIExecutionProvider", -1, 0, 0, ""});
	// DirectML exposes no NPU device, so this candidate is skipped unless a DML device reports NPU.
	result.push_back({DeviceClass::Npu, "DmlExecutionProvider", -1, 0, 0, ""});
	result.push_back({DeviceClass::Cpu, "CPUExecutionProvider", -1, 0, 0, ""});
	return result;
}

inline std::string Describe(const Candidate& candidate) {
	std::string text = DeviceClassName(candidate.device_class);
	text += ' ';
	text += candidate.provider;
	if (candidate.adapter_index >= 0) {
		text += " adapter=";
		text += std::to_string(candidate.adapter_index);
	}
	if (!candidate.option.empty()) {
		text += " device_type=";
		text += candidate.option;
	}
	return text;
}

// Registers Windows ML catalog execution providers on demand. A provider that is present but not
// ready in this process is registered when `prepare` is true; a provider that is not present at
// all is only downloaded when `download` is true, because that fetches a package.
class Catalog {
public:
	Catalog(bool prepare, bool download, std::function<void(const std::string&)> download_started = {})
		: prepare_(prepare), download_(download), download_started_(std::move(download_started)) {
		if (FAILED(WinMLEpCatalogCreate(&catalog_))) catalog_ = nullptr;
	}
	~Catalog() {
		if (catalog_ != nullptr) WinMLEpCatalogRelease(catalog_);
	}
	Catalog(const Catalog&) = delete;
	Catalog& operator=(const Catalog&) = delete;

	bool Register(Ort::Env& env, const std::string& name, std::string& reason) {
		if (registered_.count(name) != 0) return true;
		if (!attempted_.insert(name).second) {
			reason = "already attempted";
			return false;
		}
		if (catalog_ == nullptr) {
			reason = "Windows ML EP catalog unavailable";
			return false;
		}
		WinMLEpHandle ep = nullptr;
		if (FAILED(WinMLEpCatalogFindProvider(catalog_, name.c_str(), nullptr, &ep)) || ep == nullptr) {
			reason = "not in the Windows ML catalog";
			return false;
		}
		WinMLEpReadyState state{};
		if (FAILED(WinMLEpGetReadyState(ep, &state))) {
			reason = "readiness query failed";
			return false;
		}
		if (state != WinMLEpReadyState_Ready) {
			const bool present = state == WinMLEpReadyState_NotReady;
			if (present ? !prepare_ : !download_) {
				reason = present ? "not ready in this process (set ep_prepare to register it)"
					: "not present (set ep_download to fetch it)";
				return false;
			}
			if (!present && download_started_) download_started_(name);
			if (FAILED(WinMLEpEnsureReady(ep))) {
				reason = "preparation failed";
				return false;
			}
			if (FAILED(WinMLEpGetReadyState(ep, &state)) || state != WinMLEpReadyState_Ready) {
				reason = "still not ready after preparation";
				return false;
			}
		}
		size_t size = 0;
		if (FAILED(WinMLEpGetLibraryPathSize(ep, &size)) || size == 0) {
			reason = "no library path";
			return false;
		}
		std::string path(size, '\0');
		if (FAILED(WinMLEpGetLibraryPath(ep, path.size(), path.data(), nullptr))) {
			reason = "library path query failed";
			return false;
		}
		path.resize(std::strlen(path.c_str()));
		const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.c_str(), -1, nullptr, 0);
		if (length <= 1) {
			reason = "invalid library path";
			return false;
		}
		std::wstring wide(static_cast<size_t>(length), L'\0');
		if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.c_str(), -1, wide.data(), length) == 0) {
			reason = "invalid library path";
			return false;
		}
		wide.pop_back();
		try {
			env.RegisterExecutionProviderLibrary(name.c_str(), wide);
		} catch (const Ort::Exception& e) {
			reason = e.what();
			return false;
		}
		registered_.insert(name);
		return true;
	}

private:
	WinMLEpCatalogHandle catalog_ = nullptr;
	bool prepare_ = true;
	bool download_ = false;
	std::function<void(const std::string&)> download_started_;
	std::set<std::string> registered_;
	std::set<std::string> attempted_;
};

// TensorRT RTX optimization profile. The EP rejects models whose dynamic dimensions are left
// unbounded, so every session passes the exact shapes it will feed.
struct Profile {
	std::string min;
	std::string opt;
	std::string max;

	bool empty() const { return min.empty() && opt.empty() && max.empty(); }
};

// Appends the catalog execution provider device that matches `candidate` to `options`.
// DirectML and CPU are handled by the caller because they need the D3D12 device or no device at all.
inline bool Append(Ort::Env& env, Catalog& catalog, Ort::SessionOptions& options,
	const Candidate& candidate, const std::vector<Adapter>& adapters,
	const Profile& profile, std::string& reason) {
	if (!catalog.Register(env, candidate.provider, reason)) return false;
	if (candidate.adapter_index >= 0) {
		const auto same = std::count_if(adapters.begin(), adapters.end(), [&](const Adapter& adapter) {
			return adapter.vendor == candidate.vendor && adapter.device == candidate.device;
		});
		if (same != 1) {
			reason = "GPU identity is ambiguous across adapters";
			return false;
		}
	}
	for (const auto& device : env.GetEpDevices()) {
		if (device.EpName() == nullptr || candidate.provider != device.EpName()) continue;
		const auto hardware = device.Device();
		if (candidate.device_class == DeviceClass::Npu) {
			if (hardware.Type() != OrtHardwareDeviceType_NPU) continue;
		} else if (hardware.Type() != OrtHardwareDeviceType_GPU ||
			hardware.VendorId() != candidate.vendor || hardware.DeviceId() != candidate.device) {
			continue;
		}
		std::unordered_map<std::string, std::string> settings;
		// `device_type` is not passed: AppendExecutionProvider_V2 selects the device from the
		// enumerated OrtEpDevice, and OpenVINO warns that the option is ignored.
		if (candidate.provider == "NvTensorRTRTXExecutionProvider" && !profile.empty()) {
			settings.emplace("nv_profile_min_shapes", profile.min);
			settings.emplace("nv_profile_opt_shapes", profile.opt);
			settings.emplace("nv_profile_max_shapes", profile.max);
		}
		try {
			options.AppendExecutionProvider_V2(env, {device}, settings);
		} catch (const Ort::Exception& e) {
			reason = e.what();
			return false;
		}
		return true;
	}
	reason = "no matching device";
	return false;
}

} // namespace ocr::ep_select
