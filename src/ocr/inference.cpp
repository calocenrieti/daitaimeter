#define NOMINMAX
#include "inference.h"

#include <windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <winml/dml_provider_factory.h>
#include <winml/onnxruntime_cxx_api.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "ep_select.h"
#include "model_ids.h"

using Microsoft::WRL::ComPtr;

namespace ocr::inference {

namespace {

void Check(HRESULT hr, const char* operation) {
	if (SUCCEEDED(hr)) return;
	char message[256];
	std::snprintf(message, sizeof(message), "%s failed: 0x%08lx", operation,
		static_cast<unsigned long>(hr));
	throw std::runtime_error(message);
}

double NowUs() {
	return std::chrono::duration<double, std::micro>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
}

constexpr UINT64 kDetectorInputBytes =
	static_cast<UINT64>(3) * kDetectorInputWidth * kDetectorInputHeight * sizeof(float);

// NvTensorRT-RTX builds an engine for one exact shape, so the recognizer batch has to be a
// constant. TensorRT picks its kernels per shape, and the cost per crop is not monotonic in the
// batch: measured on a 62-crop frame, batch 17 needs 4.4 ms while 16 needs 6.2 ms and 32 needs
// 8.1 ms. 17 is the measured optimum; Config::ocr_batch overrides it for other scenes.
constexpr unsigned kTensorRtOcrBatch = 17;

struct HandleCloser {
	void operator()(void* handle) const {
		if (handle != nullptr && handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
	}
};
using Handle = std::unique_ptr<void, HandleCloser>;

struct ModuleCloser {
	void operator()(HMODULE module) const {
		if (module != nullptr) FreeLibrary(module);
	}
};
using Module = std::unique_ptr<std::remove_pointer_t<HMODULE>, ModuleCloser>;

std::string Narrow(const wchar_t* text) {
	if (text == nullptr) return {};
	const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
	if (size <= 1) return {};
	std::string out(static_cast<size_t>(size - 1), '\0');
	WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), size, nullptr, nullptr);
	return out;
}

// D3D12 device, queue and DirectML device shared by every session in the pipeline.
class GpuContext {
public:
	~GpuContext() {
		// `library` is declared last, so it is released first. The DirectML device must be
		// released while DirectML.dll is still loaded, otherwise its vtable is gone.
		dml.Reset();
		if (event_ != nullptr) CloseHandle(event_);
	}

	bool Initialize(LUID luid, int adapter_index, std::string& error) {
		try {
			ComPtr<IDXGIFactory4> factory;
			Check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");
			ComPtr<IDXGIAdapter1> adapter;
			if (adapter_index >= 0) {
				Check(factory->EnumAdapters1(static_cast<UINT>(adapter_index), &adapter),
					"EnumAdapters1");
				resolved_index = static_cast<unsigned>(adapter_index);
			} else {
				Check(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter)),
					"EnumAdapterByLuid");
				for (UINT index = 0;; ++index) {
					ComPtr<IDXGIAdapter1> candidate;
					if (factory->EnumAdapters1(index, &candidate) == DXGI_ERROR_NOT_FOUND) break;
					DXGI_ADAPTER_DESC1 candidate_desc{};
					if (FAILED(candidate->GetDesc1(&candidate_desc))) continue;
					if (candidate_desc.AdapterLuid.LowPart == luid.LowPart &&
						candidate_desc.AdapterLuid.HighPart == luid.HighPart) {
						resolved_index = index;
						break;
					}
				}
			}
			DXGI_ADAPTER_DESC1 desc{};
			Check(adapter->GetDesc1(&desc), "GetDesc1");
			adapter_name = Narrow(desc.Description);
			adapter_vendor = desc.VendorId;
			adapter_device = desc.DeviceId;

			Check(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)),
				"D3D12CreateDevice");
			D3D12_FEATURE_DATA_ARCHITECTURE architecture{};
			Check(device->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE, &architecture,
				sizeof(architecture)), "CheckFeatureSupport (architecture)");
			adapter_discrete = !architecture.UMA;

			D3D12_COMMAND_QUEUE_DESC queue_desc{};
			queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
			Check(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)),
				"CreateCommandQueue");

			Check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)),
				"CreateFence");
			event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
			if (event_ == nullptr) throw std::runtime_error("CreateEventW failed");
			return true;
		} catch (const std::exception& e) {
			error = e.what();
			return false;
		}
	}

	// Loads DirectML.dll and creates the DirectML device on the D3D12 device. Only needed when a
	// DirectML candidate is selected, because the chosen provider may be a Windows ML catalog one.
	bool InitializeDirectML(std::string& error) {
		if (dml) return true;
		try {
			library.reset(LoadLibraryW(L"DirectML.dll"));
			if (!library) throw std::runtime_error("Cannot load DirectML.dll");
			const auto create = reinterpret_cast<decltype(&DMLCreateDevice)>(
				GetProcAddress(library.get(), "DMLCreateDevice"));
			if (create == nullptr) throw std::runtime_error("DMLCreateDevice is unavailable");
			Check(create(device.Get(), DML_CREATE_DEVICE_FLAG_NONE, IID_PPV_ARGS(&dml)),
				"DMLCreateDevice");
			Ort::ThrowOnError(Ort::GetApi().GetExecutionProviderApi("DML", ORT_API_VERSION,
				reinterpret_cast<const void**>(&api)));
			if (api == nullptr) throw std::runtime_error("DirectML provider API is unavailable");
			return true;
		} catch (const std::exception& e) {
			error = e.what();
			return false;
		}
	}

	// Submits `list` and blocks until the GPU finished it.
	void SubmitAndWait(ID3D12GraphicsCommandList* list, unsigned timeout_ms = 10000) {
		Check(list->Close(), "Close command list");
		ID3D12CommandList* lists[]{list};
		queue->ExecuteCommandLists(1, lists);
		const UINT64 value = ++fence_value_;
		Check(queue->Signal(fence.Get(), value), "Signal fence");
		if (fence->GetCompletedValue() < value) {
			Check(fence->SetEventOnCompletion(value, event_), "SetEventOnCompletion");
			if (WaitForSingleObject(event_, timeout_ms) != WAIT_OBJECT_0) {
				throw std::runtime_error("GPU work timed out");
			}
		}
	}

	ComPtr<ID3D12Device> device;
	ComPtr<ID3D12CommandQueue> queue;
	ComPtr<IDMLDevice> dml;
	const OrtDmlApi* api = nullptr;
	ComPtr<ID3D12Fence> fence;
	std::string adapter_name;
	uint32_t adapter_vendor = 0;
	uint32_t adapter_device = 0;
	bool adapter_discrete = false;
	unsigned resolved_index = 0;

private:
	Module library;
	HANDLE event_ = nullptr;
	UINT64 fence_value_ = 0;
};

// Publishes the capture texture to D3D12 through a shared NT handle, so the frame is never
// copied to the CPU. The D3D12 resource stays in COMMON between stages, which is the state a
// cross-API writer expects; D3D12 promotes COMMON to COPY_SOURCE implicitly.
class FrameBridge {
public:
	bool Initialize(ID3D11Texture2D* source, ID3D12Device* device, std::string& error) {
		try {
			D3D11_TEXTURE2D_DESC desc{};
			source->GetDesc(&desc);
			if (desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM) {
				throw std::runtime_error("Capture texture must be R8G8B8A8_UNORM");
			}
			source->GetDevice(&d11_);
			d11_->GetImmediateContext(&context_);
			Check(context_.As(&context4_), "ID3D11DeviceContext4");
			Check(d11_.As(&device5_), "ID3D11Device5");
			Check(context_.As(&lock_), "ID3D11Multithread");
			lock_->SetMultithreadProtected(TRUE);

			D3D11_TEXTURE2D_DESC shared_desc = desc;
			shared_desc.MipLevels = 1;
			shared_desc.ArraySize = 1;
			shared_desc.SampleDesc.Count = 1;
			shared_desc.SampleDesc.Quality = 0;
			shared_desc.Usage = D3D11_USAGE_DEFAULT;
			shared_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
			shared_desc.CPUAccessFlags = 0;
			shared_desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
			Check(d11_->CreateTexture2D(&shared_desc, nullptr, &shared11_),
				"CreateTexture2D (shared)");

			ComPtr<IDXGIResource1> resource;
			Check(shared11_.As(&resource), "IDXGIResource1");
			HANDLE raw_texture = nullptr;
			Check(resource->CreateSharedHandle(nullptr,
				DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &raw_texture),
				"CreateSharedHandle (texture)");
			Handle texture_handle(raw_texture);
			Check(device->OpenSharedHandle(texture_handle.get(), IID_PPV_ARGS(&shared12_)),
				"OpenSharedHandle (texture)");

			Check(device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fence12_)),
				"CreateFence (shared)");
			HANDLE raw_fence = nullptr;
			Check(device->CreateSharedHandle(fence12_.Get(), nullptr, GENERIC_ALL, nullptr, &raw_fence),
				"CreateSharedHandle (fence)");
			Handle fence_handle(raw_fence);
			Check(device5_->OpenSharedFence(fence_handle.get(), IID_PPV_ARGS(&fence11_)),
				"OpenSharedFence");

			width_ = desc.Width;
			height_ = desc.Height;
			return true;
		} catch (const std::exception& e) {
			error = e.what();
			return false;
		}
	}

	// Copies `source` into the shared texture on the GPU and makes the D3D12 queue wait for it.
	ID3D12Resource* Transfer(ID3D11Texture2D* source, ID3D12CommandQueue* queue,
		std::string& error) {
		lock_->Enter();
		try {
			context_->CopyResource(shared11_.Get(), source);
			const UINT64 value = ++value_;
			Check(context4_->Signal(fence11_.Get(), value), "ID3D11DeviceContext4::Signal");
			context_->Flush();
			lock_->Leave();
			Check(queue->Wait(fence12_.Get(), value), "ID3D12CommandQueue::Wait");
			return shared12_.Get();
		} catch (const std::exception& e) {
			lock_->Leave();
			error = e.what();
			return nullptr;
		}
	}

	unsigned width() const { return width_; }
	unsigned height() const { return height_; }


private:
	ComPtr<ID3D11Device> d11_;
	ComPtr<ID3D11DeviceContext> context_;
	ComPtr<ID3D11DeviceContext4> context4_;
	ComPtr<ID3D11Device5> device5_;
	ComPtr<ID3D11Multithread> lock_;
	ComPtr<ID3D11Texture2D> shared11_;
	ComPtr<ID3D12Resource> shared12_;
	ComPtr<ID3D12Fence> fence12_;
	ComPtr<ID3D11Fence> fence11_;
	UINT64 value_ = 0;
	unsigned width_ = 0;
	unsigned height_ = 0;
};
// Letterbox + normalize into a 1x3x640x640 CHW float tensor. The shader is the same one the
// GPU verification test compares against its CPU reference (tests/gpu_preprocess_check.h).
class YoloPreprocessor {
public:
	bool Initialize(ID3D12Device* device, std::string& error) {
		static const char shader[] = R"(
Texture2D<float4> image : register(t0);
RWByteAddressBuffer tensor : register(u0);
cbuffer Params : register(b0) { uint width, height, resized_width, resized_height, left, top; };
[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID) {
	if (id.x >= 640 || id.y >= 640) return;
	float3 rgb = float3(114, 114, 114);
	if (id.x >= left && id.x < left + resized_width && id.y >= top && id.y < top + resized_height) {
		float2 p = (float2(id.x - left, id.y - top) + 0.5) * float2(width, height) / float2(resized_width, resized_height) - 0.5;
		int2 lo = int2(floor(p));
		float2 f = p - floor(p);
		int2 a = clamp(lo, int2(0, 0), int2(width - 1, height - 1));
		int2 b = clamp(lo + 1, int2(0, 0), int2(width - 1, height - 1));
		float3 c00 = image.Load(int3(a.x, a.y, 0)).rgb * 255.0;
		float3 c10 = image.Load(int3(b.x, a.y, 0)).rgb * 255.0;
		float3 c01 = image.Load(int3(a.x, b.y, 0)).rgb * 255.0;
		float3 c11 = image.Load(int3(b.x, b.y, 0)).rgb * 255.0;
		rgb = floor(lerp(lerp(c00, c10, f.x), lerp(c01, c11, f.x), f.y) + 0.5);
	}
	uint offset = id.y * 640 + id.x;
	tensor.Store(4 * offset, asuint(rgb.r / 255.0));
	tensor.Store(4 * (offset + 640 * 640), asuint(rgb.g / 255.0));
	tensor.Store(4 * (offset + 2 * 640 * 640), asuint(rgb.b / 255.0));
})";
		try {
			ComPtr<ID3DBlob> code, errors;
			const HRESULT hr = D3DCompile(shader, std::strlen(shader), "yolo-preprocess", nullptr,
				nullptr, "main", "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS, 0, &code, &errors);
			if (FAILED(hr) && errors) {
				throw std::runtime_error(static_cast<const char*>(errors->GetBufferPointer()));
			}
			Check(hr, "Compile YOLO preprocessing shader");

			D3D12_DESCRIPTOR_RANGE range{};
			range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
			range.NumDescriptors = 1;
			D3D12_ROOT_PARAMETER params[3]{};
			params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
			params[0].DescriptorTable = {1, &range};
			params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
			params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
			params[1].Descriptor.ShaderRegister = 0;
			params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
			params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
			params[2].Constants.Num32BitValues = 6;
			params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
			D3D12_ROOT_SIGNATURE_DESC root_desc{};
			root_desc.NumParameters = 3;
			root_desc.pParameters = params;
			ComPtr<ID3DBlob> signature;
			Check(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &signature,
				&errors), "Serialize YOLO root signature");
			Check(device->CreateRootSignature(0, signature->GetBufferPointer(),
				signature->GetBufferSize(), IID_PPV_ARGS(&root_)), "Create YOLO root signature");
			D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline_desc{};
			pipeline_desc.pRootSignature = root_.Get();
			pipeline_desc.CS = {code->GetBufferPointer(), code->GetBufferSize()};
			Check(device->CreateComputePipelineState(&pipeline_desc, IID_PPV_ARGS(&pipeline_)),
				"Create YOLO pipeline");

			D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
			heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
			heap_desc.NumDescriptors = 1;
			heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
			Check(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&descriptors_)),
				"Create YOLO descriptor heap");

			D3D12_RESOURCE_DESC buffer{};
			buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
			buffer.Width = static_cast<UINT64>(3) * kDetectorInputWidth * kDetectorInputHeight
				* sizeof(float);
			buffer.Height = 1;
			buffer.DepthOrArraySize = 1;
			buffer.MipLevels = 1;
			buffer.SampleDesc.Count = 1;
			buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
			buffer.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
			D3D12_HEAP_PROPERTIES heap{};
			heap.Type = D3D12_HEAP_TYPE_DEFAULT;
			Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
				D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&tensor_)),
				"Create YOLO tensor");
			return true;
		} catch (const std::exception& e) {
			error = e.what();
			return false;
		}
	}

	void Record(ID3D12Device* device, ID3D12GraphicsCommandList* list, ID3D12Resource* texture,
		const Letterbox& box, unsigned width, unsigned height) {
		D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
		srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
		srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		srv.Texture2D.MipLevels = 1;
		device->CreateShaderResourceView(texture, &srv,
			descriptors_->GetCPUDescriptorHandleForHeapStart());

		const UINT constants[]{width, height, static_cast<UINT>(box.resized_width),
			static_cast<UINT>(box.resized_height), static_cast<UINT>(box.left),
			static_cast<UINT>(box.top)};
		ID3D12DescriptorHeap* heaps[]{descriptors_.Get()};
		list->SetDescriptorHeaps(1, heaps);
		list->SetPipelineState(pipeline_.Get());
		list->SetComputeRootSignature(root_.Get());
		list->SetComputeRootDescriptorTable(0, descriptors_->GetGPUDescriptorHandleForHeapStart());
		list->SetComputeRootUnorderedAccessView(1, tensor_->GetGPUVirtualAddress());
		list->SetComputeRoot32BitConstants(2, 6, constants, 0);
		list->Dispatch(kDetectorInputWidth / 16, kDetectorInputHeight / 16, 1);

		D3D12_RESOURCE_BARRIER uav{};
		uav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
		uav.UAV.pResource = tensor_.Get();
		list->ResourceBarrier(1, &uav);
	}

	ID3D12Resource* tensor() const { return tensor_.Get(); }

private:
	ComPtr<ID3D12RootSignature> root_;
	ComPtr<ID3D12PipelineState> pipeline_;
	ComPtr<ID3D12DescriptorHeap> descriptors_;
	ComPtr<ID3D12Resource> tensor_;
};

// One planned OCR crop. The tensor slice is owned by the preprocessor's batch buffer.
struct OcrCrop {
	float x1 = 0, y1 = 0, x2 = 0, y2 = 0;
	unsigned crop_width = 0;
	unsigned crop_height = 0;
	unsigned resized_width = 0;
	unsigned input_width = 0;
	bool rotate = false;
};

// Crop + rotate-if-tall + resize to height 48, normalize to [-1,1], BGR channel order. The
// shader is the same one the GPU verification test compares against its CPU reference
// (tests/gpu_ocr_preprocess.h).
class OcrPreprocessor {
public:
	struct Constants {
		UINT width, height, crop_width, crop_height, resized_width, input_width, rotate;
		float x1, y1, x2, y2;
	};

	// The recognizer's native input width. Every crop is padded or squashed to it so the
	// DirectML graph is planned once instead of once per distinct width.
	static constexpr unsigned kInputWidth = 320;
	static constexpr unsigned kCropFloats = 3 * 48 * kInputWidth;
	// The recognizer downsamples width by 8, so a 320-wide input yields 40 timesteps.
	static constexpr unsigned kSteps = kInputWidth / 8;

	~OcrPreprocessor() {
		if (allocation_ != nullptr && api_ != nullptr) api_->FreeGPUAllocation(allocation_);
	}

	bool Initialize(ID3D12Device* device, const OrtDmlApi* api, std::string& error) {
		api_ = api;
		static const char shader[] = R"(
Texture2D<float4> image : register(t0);
RWByteAddressBuffer tensor : register(u0);
cbuffer Params : register(b0) { uint width, height, cw, ch, resized_width, input_width, rotate; float x1, y1, x2, y2; };
float3 crop_pixel(int2 p) {
	int2 size = rotate ? int2(ch, cw) : int2(cw, ch);
	p = clamp(p, int2(0, 0), size - 1);
	int2 q = rotate ? int2(cw - 1 - p.y, p.x) : p;
	float2 src = float2(x1, y1) + float2(q) * float2(x2 - x1, y2 - y1) / float2(cw - 1, ch - 1);
	src = floor(src * 32.0 + 0.5) / 32.0;
	int2 lo = int2(floor(src)); float2 f = src - floor(src);
	int2 a = clamp(lo, int2(0, 0), int2(width - 1, height - 1));
	int2 b = clamp(lo + 1, int2(0, 0), int2(width - 1, height - 1));
	float3 c00 = image.Load(int3(a.x, a.y, 0)).bgr * 255.0;
	float3 c10 = image.Load(int3(b.x, a.y, 0)).bgr * 255.0;
	float3 c01 = image.Load(int3(a.x, b.y, 0)).bgr * 255.0;
	float3 c11 = image.Load(int3(b.x, b.y, 0)).bgr * 255.0;
	return floor(lerp(lerp(c00, c10, f.x), lerp(c01, c11, f.x), f.y) + 0.5);
}
[numthreads(16, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
	if (id.x >= input_width || id.y >= 48) return;
	float3 bgr = 0;
	if (id.x < resized_width) {
		float2 size = rotate ? float2(ch, cw) : float2(cw, ch);
		float2 p = (float2(id.xy) + 0.5) * size / float2(resized_width, 48) - 0.5;
		int2 lo = int2(floor(p)); float2 f = p - floor(p);
		float3 v = lerp(lerp(crop_pixel(lo), crop_pixel(lo + int2(1, 0)), f.x),
						lerp(crop_pixel(lo + int2(0, 1)), crop_pixel(lo + int2(1, 1)), f.x), f.y);
		bgr = floor(v + 0.5) * (2.0 / 255.0) - 1.0;
	}
	uint offset = id.y * input_width + id.x, plane = 48 * input_width;
	tensor.Store(4 * offset, asuint(bgr.x));
	tensor.Store(4 * (offset + plane), asuint(bgr.y));
	tensor.Store(4 * (offset + 2 * plane), asuint(bgr.z));
})";
		try {
			ComPtr<ID3DBlob> code, errors;
			const HRESULT hr = D3DCompile(shader, std::strlen(shader), "ocr-preprocess", nullptr,
				nullptr, "main", "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS, 0, &code, &errors);
			if (FAILED(hr) && errors) {
				throw std::runtime_error(static_cast<const char*>(errors->GetBufferPointer()));
			}
			Check(hr, "Compile OCR preprocessing shader");

			D3D12_DESCRIPTOR_RANGE range{};
			range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
			range.NumDescriptors = 1;
			D3D12_ROOT_PARAMETER params[3]{};
			params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
			params[0].DescriptorTable = {1, &range};
			params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
			params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
			params[1].Descriptor.ShaderRegister = 0;
			params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
			params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
			params[2].Constants.Num32BitValues = sizeof(Constants) / 4;
			params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
			D3D12_ROOT_SIGNATURE_DESC root_desc{};
			root_desc.NumParameters = 3;
			root_desc.pParameters = params;
			ComPtr<ID3DBlob> signature;
			Check(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &signature,
				&errors), "Serialize OCR root signature");
			Check(device->CreateRootSignature(0, signature->GetBufferPointer(),
				signature->GetBufferSize(), IID_PPV_ARGS(&root_)), "Create OCR root signature");
			D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline_desc{};
			pipeline_desc.pRootSignature = root_.Get();
			pipeline_desc.CS = {code->GetBufferPointer(), code->GetBufferSize()};
			Check(device->CreateComputePipelineState(&pipeline_desc, IID_PPV_ARGS(&pipeline_)),
				"Create OCR pipeline");

			D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
			heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
			heap_desc.NumDescriptors = 1;
			heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
			Check(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&descriptors_)),
				"Create OCR descriptor heap");
			return true;
		} catch (const std::exception& e) {
			error = e.what();
			return false;
		}
	}

	// Returns false when the box is too small to be a text line.
	static bool Plan(float x1, float y1, float x2, float y2, OcrCrop& crop) {
		const int cw = static_cast<int>(x2 - x1);
		const int ch = static_cast<int>(y2 - y1);
		if (cw < 2 || ch < 2) return false;
		crop.x1 = x1;
		crop.y1 = y1;
		crop.x2 = x2;
		crop.y2 = y2;
		crop.crop_width = static_cast<unsigned>(cw);
		crop.crop_height = static_cast<unsigned>(ch);
		crop.rotate = crop.crop_height >= crop.crop_width * 1.5f;
		const unsigned rw = crop.rotate ? crop.crop_height : crop.crop_width;
		const unsigned rh = crop.rotate ? crop.crop_width : crop.crop_height;
		crop.resized_width = std::min(kInputWidth,
			static_cast<unsigned>(std::ceil(48.0 * rw / rh)));
		crop.input_width = kInputWidth;
		return true;
	}

	// A crop that writes zeros. Used to pad a fixed batch: the shader skips every column when
	// resized_width is 0, so the slot is deterministic and its result is simply discarded.
	static OcrCrop Blank() {
		OcrCrop crop;
		crop.input_width = kInputWidth;
		return crop;
	}

	// Grows the batch buffer so it can hold `count` crops. All crops share one tensor so the
	// recognizer runs once per frame instead of once per crop.
	bool EnsureCapacity(ID3D12Device* device, size_t count, std::string& error) {
		if (count <= capacity_) return true;
		try {
			const size_t crops = std::max<size_t>(count, 64);
			D3D12_RESOURCE_DESC buffer{};
			buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
			buffer.Width = static_cast<UINT64>(crops) * kCropFloats * sizeof(float);
			buffer.Height = 1;
			buffer.DepthOrArraySize = 1;
			buffer.MipLevels = 1;
			buffer.SampleDesc.Count = 1;
			buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
			buffer.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
			D3D12_HEAP_PROPERTIES heap{};
			heap.Type = D3D12_HEAP_TYPE_DEFAULT;
			ComPtr<ID3D12Resource> tensor;
			Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
				D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&tensor)),
				"Create OCR tensor");
			void* allocation = nullptr;
			Ort::ThrowOnError(api_->CreateGPUAllocationFromD3DResource(tensor.Get(), &allocation));
			if (allocation_ != nullptr) api_->FreeGPUAllocation(allocation_);
			tensor_ = std::move(tensor);
			allocation_ = allocation;
			capacity_ = crops;
			return true;
		} catch (const std::exception& e) {
			error = e.what();
			return false;
		}
	}

	ID3D12Resource* tensor() const { return tensor_.Get(); }
	void* allocation() const { return allocation_; }

	void Record(ID3D12Device* device, ID3D12GraphicsCommandList* list, ID3D12Resource* texture,
		const OcrCrop& crop, size_t index, unsigned width, unsigned height) {
		D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
		srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
		srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		srv.Texture2D.MipLevels = 1;
		device->CreateShaderResourceView(texture, &srv,
			descriptors_->GetCPUDescriptorHandleForHeapStart());

		const Constants constants{width, height, crop.crop_width, crop.crop_height,
			crop.resized_width, crop.input_width, crop.rotate ? 1u : 0u, crop.x1, crop.y1,
			crop.x2, crop.y2};
		ID3D12DescriptorHeap* heaps[]{descriptors_.Get()};
		list->SetDescriptorHeaps(1, heaps);
		list->SetPipelineState(pipeline_.Get());
		list->SetComputeRootSignature(root_.Get());
		list->SetComputeRootDescriptorTable(0, descriptors_->GetGPUDescriptorHandleForHeapStart());
		list->SetComputeRootUnorderedAccessView(1,
			tensor_->GetGPUVirtualAddress() + static_cast<UINT64>(index) * kCropFloats * sizeof(float));
		list->SetComputeRoot32BitConstants(2, static_cast<UINT>(sizeof(Constants) / 4), &constants, 0);
		list->Dispatch((crop.input_width + 15) / 16, 6, 1);

		D3D12_RESOURCE_BARRIER uav{};
		uav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
		uav.UAV.pResource = tensor_.Get();
		list->ResourceBarrier(1, &uav);
	}

private:
	ComPtr<ID3D12RootSignature> root_;
	ComPtr<ID3D12PipelineState> pipeline_;
	ComPtr<ID3D12DescriptorHeap> descriptors_;
	ComPtr<ID3D12Resource> tensor_;
	void* allocation_ = nullptr;
	size_t capacity_ = 0;
	const OrtDmlApi* api_ = nullptr;
};

// Copies a GPU buffer into a mappable staging buffer. Used when the selected execution provider
// cannot consume a DirectML allocation, so the preprocessed tensor has to reach the CPU first.
class BufferReadback {
public:
	bool EnsureCapacity(ID3D12Device* device, UINT64 bytes, std::string& error) {
		if (staging_ && capacity_ >= bytes) return true;
		try {
			staging_.Reset();
			const D3D12_HEAP_PROPERTIES heap = ReadbackHeap();
			const D3D12_RESOURCE_DESC desc = BufferDesc(bytes, D3D12_RESOURCE_FLAG_NONE);
			Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
				D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&staging_)),
				"Create readback staging buffer");
			capacity_ = bytes;
			return true;
		} catch (const std::exception& e) {
			error = e.what();
			return false;
		}
	}

	void Record(ID3D12GraphicsCommandList* list, ID3D12Resource* source, UINT64 bytes) {
		D3D12_RESOURCE_BARRIER barrier{};
		barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		barrier.Transition.pResource = source;
		barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
		barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
		barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
		list->ResourceBarrier(1, &barrier);
		list->CopyBufferRegion(staging_.Get(), 0, source, 0, bytes);
		std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
		list->ResourceBarrier(1, &barrier);
	}

	bool Read(std::vector<float>& out, UINT64 bytes, std::string& error) {
		try {
			void* mapped = nullptr;
			const D3D12_RANGE read{0, static_cast<SIZE_T>(bytes)};
			Check(staging_->Map(0, &read, &mapped), "Map readback staging buffer");
			const float* values = static_cast<const float*>(mapped);
			out.assign(values, values + bytes / sizeof(float));
			const D3D12_RANGE written{0, 0};
			staging_->Unmap(0, &written);
			return true;
		} catch (const std::exception& e) {
			error = e.what();
			return false;
		}
	}

private:
	static D3D12_HEAP_PROPERTIES ReadbackHeap() {
		D3D12_HEAP_PROPERTIES heap{};
		heap.Type = D3D12_HEAP_TYPE_READBACK;
		return heap;
	}

	static D3D12_RESOURCE_DESC BufferDesc(UINT64 bytes, D3D12_RESOURCE_FLAGS flags) {
		D3D12_RESOURCE_DESC desc{};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		desc.Width = bytes;
		desc.Height = 1;
		desc.DepthOrArraySize = 1;
		desc.MipLevels = 1;
		desc.SampleDesc.Count = 1;
		desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		desc.Flags = flags;
		return desc;
	}

	ComPtr<ID3D12Resource> staging_;
	UINT64 capacity_ = 0;
};

// One ONNX Runtime session. Inputs may come from the CPU or from a DirectML GPU allocation;
// outputs always land on the CPU because the post-processing is scalar and tiny.
class Session {
public:
	bool Initialize(Ort::Env& env, const std::filesystem::path& model,
		const Ort::SessionOptions& options, std::string& error) {
		try {
			session_ = std::make_unique<Ort::Session>(env, model.c_str(), options);
			Ort::AllocatorWithDefaultOptions allocator;
			for (size_t i = 0; i < session_->GetInputCount(); ++i) {
				input_names_.emplace_back(session_->GetInputNameAllocated(i, allocator).get());
			}
			for (size_t i = 0; i < session_->GetOutputCount(); ++i) {
				output_names_.emplace_back(session_->GetOutputNameAllocated(i, allocator).get());
			}
			if (input_names_.empty() || output_names_.empty()) {
				throw std::runtime_error("Model has no inputs or no outputs");
			}
			for (const auto& subgraph : session_->GetEpGraphAssignmentInfo()) {
				assignments_[subgraph.GetEpName()] += subgraph.GetNodes().size();
			}
			cpu_memory_ = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
			return true;
		} catch (const std::exception& e) {
			error = e.what();
			return false;
		}
	}

	const std::map<std::string, size_t>& assignments() const { return assignments_; }

	// True when the model ends in ArgMax/ReduceMax and emits (index, value) per step.
	bool argmax_output() const { return output_names_.size() == 2; }

	std::vector<float> RunCpu(const std::vector<float>& input, const std::vector<int64_t>& shape) {
		auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
		Ort::Value tensor = Ort::Value::CreateTensor<float>(memory,
			const_cast<float*>(input.data()), input.size(), shape.data(), shape.size());
		const char* in[]{input_names_[0].c_str()};
		const char* out[]{output_names_[0].c_str()};
		auto outputs = session_->Run(Ort::RunOptions{nullptr}, in, &tensor, 1, out, 1);
		return CopyOutput(outputs[0]);
	}

	// Runs the argmax recognizer and returns the (index, probability-bits) pairs the CTC decoder
	// expects. The model already reduced the 18710-class logits, so only a few kilobytes move.
	bool RunCpuArgmax(const std::vector<float>& input, const std::vector<int64_t>& shape,
		std::vector<uint32_t>& best, std::string& error) {
		try {
			auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
			Ort::Value tensor = Ort::Value::CreateTensor<float>(memory,
				const_cast<float*>(input.data()), input.size(), shape.data(), shape.size());
			const char* in[]{input_names_[0].c_str()};
			const char* out[]{output_names_[0].c_str(), output_names_[1].c_str()};
			auto outputs = session_->Run(Ort::RunOptions{nullptr}, in, &tensor, 1, out, 2);
			return PackArgmax(outputs, best, error);
		} catch (const std::exception& e) {
			error = e.what();
			return false;
		}
	}

	// The input stays on the GPU and the (small) output lands on the CPU.
	std::vector<float> RunGpuInput(void* input_allocation, const std::vector<int64_t>& input_shape) {
		size_t input_elements = 1;
		for (const int64_t dimension : input_shape) {
			input_elements *= static_cast<size_t>(dimension);
		}
		Ort::MemoryInfo gpu("DML", OrtDeviceAllocator, 0, OrtMemTypeDefault);
		Ort::Value input = Ort::Value::CreateTensor(gpu, input_allocation,
			input_elements * sizeof(float), input_shape.data(), input_shape.size(),
			ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT);
		if (!binding_) binding_ = std::make_unique<Ort::IoBinding>(*session_);
		binding_->BindInput(input_names_[0].c_str(), input);
		binding_->BindOutput(output_names_[0].c_str(), cpu_memory_);
		session_->Run(Ort::RunOptions{nullptr}, *binding_);
		binding_->SynchronizeOutputs();
		auto outputs = binding_->GetOutputValues();
		return CopyOutput(outputs[0]);
	}

	// Same as RunGpuInput, but for the argmax recognizer: the crop tensor stays on the GPU as a
	// DirectML allocation while the two small argmax outputs land on the CPU.
	bool RunGpuInputArgmax(void* input_allocation, const std::vector<int64_t>& input_shape,
		std::vector<uint32_t>& best, std::string& error) {
		try {
			size_t input_elements = 1;
			for (const int64_t dimension : input_shape) {
				input_elements *= static_cast<size_t>(dimension);
			}
			Ort::MemoryInfo gpu("DML", OrtDeviceAllocator, 0, OrtMemTypeDefault);
			Ort::Value input = Ort::Value::CreateTensor(gpu, input_allocation,
				input_elements * sizeof(float), input_shape.data(), input_shape.size(),
				ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT);
			if (!binding_) binding_ = std::make_unique<Ort::IoBinding>(*session_);
			binding_->BindInput(input_names_[0].c_str(), input);
			binding_->BindOutput(output_names_[0].c_str(), cpu_memory_);
			binding_->BindOutput(output_names_[1].c_str(), cpu_memory_);
			session_->Run(Ort::RunOptions{nullptr}, *binding_);
			binding_->SynchronizeOutputs();
			auto outputs = binding_->GetOutputValues();
			return PackArgmax(outputs, best, error);
		} catch (const std::exception& e) {
			error = e.what();
			return false;
		}
	}

private:
	// Flattens the (index, value) output pair into the (class index, probability bits) layout the
	// CTC decoder reads.
	static bool PackArgmax(const std::vector<Ort::Value>& outputs, std::vector<uint32_t>& best,
		std::string& error) {
		if (outputs.size() != 2) {
			error = "argmax model must emit an index and a value tensor";
			return false;
		}
		const size_t count = outputs[0].GetTensorTypeAndShapeInfo().GetElementCount();
		if (outputs[1].GetTensorTypeAndShapeInfo().GetElementCount() != count) {
			error = "argmax outputs disagree on size";
			return false;
		}
		const int64_t* index = outputs[0].GetTensorData<int64_t>();
		const float* value = outputs[1].GetTensorData<float>();
		best.resize(count * 2);
		for (size_t i = 0; i < count; ++i) {
			best[i * 2] = static_cast<uint32_t>(index[i]);
			std::memcpy(&best[i * 2 + 1], &value[i], sizeof(uint32_t));
		}
		return true;
	}

	static std::vector<float> CopyOutput(const Ort::Value& value) {
		const auto info = value.GetTensorTypeAndShapeInfo();
		const size_t count = info.GetElementCount();
		const float* data = value.GetTensorData<float>();
		return std::vector<float>(data, data + count);
	}

	std::unique_ptr<Ort::Session> session_;
	std::unique_ptr<Ort::IoBinding> binding_;
	Ort::MemoryInfo cpu_memory_{nullptr};
	std::vector<std::string> input_names_;
	std::vector<std::string> output_names_;
	std::map<std::string, size_t> assignments_;
};

struct FramePixels {
	const uint8_t* data = nullptr;
	unsigned width = 0;
	unsigned height = 0;
	unsigned pitch = 0;
};

uint64_t HashFloats(const std::vector<float>& values) {
	uint64_t hash = 1469598103934665603ULL;
	const auto* bytes = reinterpret_cast<const uint8_t*>(values.data());
	const size_t size = values.size() * sizeof(float);
	for (size_t i = 0; i < size; ++i) {
		hash ^= bytes[i];
		hash *= 1099511628211ULL;
	}
	return hash;
}

// CPU mirror of the YOLO preprocessing shader, used when the frame is not on the GPU.
void CpuLetterbox(const FramePixels& frame, const Letterbox& box, std::vector<float>& out) {
	const size_t plane = static_cast<size_t>(kDetectorInputWidth) * kDetectorInputHeight;
	out.assign(plane * 3, 114.0f / 255.0f);
	const int right = box.left + box.resized_width;
	const int bottom = box.top + box.resized_height;
	for (int y = box.top; y < bottom && y < static_cast<int>(kDetectorInputHeight); ++y) {
		for (int x = box.left; x < right && x < static_cast<int>(kDetectorInputWidth); ++x) {
			if (x < 0 || y < 0) continue;
			const double px = (x - box.left + 0.5) * frame.width / box.resized_width - 0.5;
			const double py = (y - box.top + 0.5) * frame.height / box.resized_height - 0.5;
			const int ix = static_cast<int>(std::floor(px));
			const int iy = static_cast<int>(std::floor(py));
			const double fx = px - ix;
			const double fy = py - iy;
			const auto sample = [&](int sx, int sy, int channel) {
				sx = std::clamp(sx, 0, static_cast<int>(frame.width) - 1);
				sy = std::clamp(sy, 0, static_cast<int>(frame.height) - 1);
				return static_cast<double>(frame.data[sy * frame.pitch + sx * 4 + channel]);
			};
			const size_t offset = static_cast<size_t>(y) * kDetectorInputWidth + x;
			for (int channel = 0; channel < 3; ++channel) {
				const double top = sample(ix, iy, channel) * (1 - fx) + sample(ix + 1, iy, channel) * fx;
				const double bottom_value =
					sample(ix, iy + 1, channel) * (1 - fx) + sample(ix + 1, iy + 1, channel) * fx;
				const double value = std::floor(top * (1 - fy) + bottom_value * fy + 0.5);
				out[offset + plane * channel] = static_cast<float>(value / 255.0);
			}
		}
	}
}

// CPU mirror of the OCR preprocessing shader, used when the frame is not on the GPU.
void CpuCrop(const FramePixels& frame, const OcrCrop& crop, std::vector<float>& out) {
	const size_t plane = static_cast<size_t>(48) * crop.input_width;
	out.assign(plane * 3, -1.0f);
	const int cw = static_cast<int>(crop.crop_width);
	const int ch = static_cast<int>(crop.crop_height);
	const int size_x = crop.rotate ? ch : cw;
	const int size_y = crop.rotate ? cw : ch;
	const auto crop_pixel = [&](int px, int py, int channel) {
		px = std::clamp(px, 0, size_x - 1);
		py = std::clamp(py, 0, size_y - 1);
		const int qx = crop.rotate ? cw - 1 - py : px;
		const int qy = crop.rotate ? px : py;
		double sx = crop.x1 + qx * (crop.x2 - crop.x1) / (cw - 1);
		double sy = crop.y1 + qy * (crop.y2 - crop.y1) / (ch - 1);
		sx = std::floor(sx * 32.0 + 0.5) / 32.0;
		sy = std::floor(sy * 32.0 + 0.5) / 32.0;
		const int ix = static_cast<int>(std::floor(sx));
		const int iy = static_cast<int>(std::floor(sy));
		const double fx = sx - ix;
		const double fy = sy - iy;
		const auto sample = [&](int x, int y) {
			x = std::clamp(x, 0, static_cast<int>(frame.width) - 1);
			y = std::clamp(y, 0, static_cast<int>(frame.height) - 1);
			return static_cast<double>(frame.data[y * frame.pitch + x * 4 + channel]);
		};
		const double top = sample(ix, iy) * (1 - fx) + sample(ix + 1, iy) * fx;
		const double bottom_value = sample(ix, iy + 1) * (1 - fx) + sample(ix + 1, iy + 1) * fx;
		return std::floor(top * (1 - fy) + bottom_value * fy + 0.5);
	};
	for (unsigned y = 0; y < 48; ++y) {
		for (unsigned x = 0; x < crop.resized_width; ++x) {
			const double px = (x + 0.5) * size_x / crop.resized_width - 0.5;
			const double py = (y + 0.5) * size_y / 48.0 - 0.5;
			const int ix = static_cast<int>(std::floor(px));
			const int iy = static_cast<int>(std::floor(py));
			const double fx = px - ix;
			const double fy = py - iy;
			const size_t offset = static_cast<size_t>(y) * crop.input_width + x;
			for (int channel = 0; channel < 3; ++channel) {
				const double top = crop_pixel(ix, iy, channel) * (1 - fx) +
					crop_pixel(ix + 1, iy, channel) * fx;
				const double bottom_value = crop_pixel(ix, iy + 1, channel) * (1 - fx) +
					crop_pixel(ix + 1, iy + 1, channel) * fx;
				const double value = std::floor(top * (1 - fy) + bottom_value * fy + 0.5);
				out[offset + plane * channel] = static_cast<float>(value * (2.0 / 255.0) - 1.0);
			}
		}
	}
}

// Greedy CTC collapse over the (class index, probability) pairs the argmax model produced.
log::Detection DecodeCtcBest(const uint32_t* best, size_t steps, size_t classes,
	const std::vector<std::string>& dictionary, std::string& text) {
	if (best == nullptr || classes == 0 || classes != dictionary.size()) {
		throw std::runtime_error("Invalid CTC input or dictionary");
	}
	text.clear();
	double confidence = 0.0;
	size_t count = 0;
	size_t previous = static_cast<size_t>(-1);
	for (size_t t = 0; t < steps; ++t) {
		const size_t index = best[t * 2];
		float probability = 0.0f;
		std::memcpy(&probability, &best[t * 2 + 1], sizeof(float));
		if (index >= classes) throw std::runtime_error("CTC index out of range");
		if (!std::isfinite(probability)) throw std::runtime_error("Non-finite CTC confidence");
		if (index != 0 && index != previous) {
			text += dictionary[index];
			confidence += probability;
			++count;
		}
		previous = index;
	}
	log::Detection result;
	result.text = text;
	result.text_confidence = count ? static_cast<float>(confidence / count) : 0.0f;
	return result;
}
std::vector<std::string> LoadDictionary(const std::filesystem::path& path) {
	std::ifstream file(path, std::ios::binary);
	if (!file) throw std::runtime_error("Cannot open OCR dictionary");
	std::vector<std::string> dictionary;
	dictionary.emplace_back();
	std::string line;
	while (std::getline(file, line)) {
		if (!line.empty() && line.back() == '\r') line.pop_back();
		if (line.empty()) throw std::runtime_error("OCR dictionary contains an empty entry");
		dictionary.push_back(line);
	}
	if (file.bad()) throw std::runtime_error("Failed to read OCR dictionary");
	dictionary.emplace_back(" ");
	if (dictionary.size() != 18710) throw std::runtime_error("Unexpected OCR dictionary size");
	return dictionary;
}
} // namespace

Letterbox ComputeLetterbox(unsigned width, unsigned height, unsigned input_width,
	unsigned input_height) {
	Letterbox box;
	if (width == 0 || height == 0 || input_width == 0 || input_height == 0) return box;
	box.scale = std::min(static_cast<double>(input_width) / width,
		static_cast<double>(input_height) / height);
	box.resized_width = static_cast<int>(std::nearbyint(width * box.scale));
	box.resized_height = static_cast<int>(std::nearbyint(height * box.scale));
	box.left = static_cast<int>((input_width - box.resized_width) / 2);
	box.top = static_cast<int>((input_height - box.resized_height) / 2);
	return box;
}

std::vector<log::Detection> ConvertDetections(const float* data, size_t count, const Letterbox& box,
	unsigned width, unsigned height, const log::Config& config, ConvertStats* stats,
	std::vector<log::Detection>* all_candidates) {
	ConvertStats local;
	ConvertStats& counters = stats ? *stats : local;
	std::vector<log::Detection> out;
	if (data == nullptr || box.scale <= 0.0 || width == 0 || height == 0) return out;

	const auto iou = [](const log::Detection& a, const log::Detection& b) {
		const float x1 = std::max(a.x1, b.x1);
		const float y1 = std::max(a.y1, b.y1);
		const float x2 = std::min(a.x2, b.x2);
		const float y2 = std::min(a.y2, b.y2);
		const float intersection = std::max(0.0f, x2 - x1) * std::max(0.0f, y2 - y1);
		const float area_a = (a.x2 - a.x1) * (a.y2 - a.y1);
		const float area_b = (b.x2 - b.x1) * (b.y2 - b.y1);
		const float total = area_a + area_b - intersection;
		return total > 0.0f ? intersection / total : 0.0f;
	};

	const size_t rows = count / kDetectorOutputFields;
	for (size_t i = 0; i < rows; ++i) {
		const float* row = data + i * kDetectorOutputFields;
		const float confidence = row[4];
		const float raw_class = row[5];
		const int class_id = static_cast<int>(std::lround(raw_class));
		if (std::fabs(raw_class - class_id) > 0.01f) {
			++counters.dropped_invalid_class;
			continue;
		}
		const model::ClassInfo* info = model::Find(class_id);
		if (info == nullptr) {
			++counters.dropped_invalid_class;
			continue;
		}
		log::Detection detection;
		detection.class_id = class_id;
		detection.confidence = confidence;
		detection.x1 = static_cast<float>((row[0] - box.left) / box.scale);
		detection.y1 = static_cast<float>((row[1] - box.top) / box.scale);
		detection.x2 = static_cast<float>((row[2] - box.left) / box.scale);
		detection.y2 = static_cast<float>((row[3] - box.top) / box.scale);
		detection.x1 = std::clamp(detection.x1, 0.0f, static_cast<float>(width - 1));
		detection.y1 = std::clamp(detection.y1, 0.0f, static_cast<float>(height - 1));
		detection.x2 = std::clamp(detection.x2, 0.0f, static_cast<float>(width - 1));
		detection.y2 = std::clamp(detection.y2, 0.0f, static_cast<float>(height - 1));
		if (detection.x2 - detection.x1 < 2.0f || detection.y2 - detection.y1 < 2.0f) {
			++counters.dropped_invalid_box;
			continue;
		}
		if (all_candidates) all_candidates->push_back(detection);

		const float threshold = info->is_text ? config.detection_threshold : config.icon_threshold;
		if (confidence < threshold) {
			if (info->is_text) {
				++counters.dropped_low_confidence;
			} else {
				++counters.dropped_icon_confidence;
			}
			continue;
		}

		bool duplicate = false;
		for (auto& accepted : out) {
			if (accepted.class_id != detection.class_id) continue;
			if (iou(accepted, detection) < config.dedup_iou) continue;
			duplicate = true;
			if (detection.confidence > accepted.confidence) accepted = detection;
			break;
		}
		if (duplicate) {
			++counters.dropped_duplicate;
			continue;
		}
		out.push_back(std::move(detection));
	}
	return out;
}

struct Pipeline::Impl {
	Config config;
	LUID luid{};
	Ort::Env env{ORT_LOGGING_LEVEL_WARNING, "ff14-dps-ocr"};
	GpuContext gpu;
	FrameBridge bridge;
	YoloPreprocessor yolo;
	OcrPreprocessor ocr;
	Session detector;
	Session recognizer;
	std::vector<std::string> dictionary;
	ComPtr<ID3D12CommandAllocator> allocator;
	ComPtr<ID3D12GraphicsCommandList> list;
	ComPtr<ID3D11Texture2D> staging;
	ComPtr<ID3D11Device> upload_device;
	ComPtr<ID3D11DeviceContext> upload_context;
	ComPtr<ID3D11Texture2D> upload_texture;
	Letterbox box;
	bool gpu_detect = false;
	bool gpu_ocr = false;
	unsigned width = 0;
	unsigned height = 0;
	std::string error;
	void* yolo_allocation_ = nullptr;
	std::vector<ep_select::Adapter> adapters;
	std::unique_ptr<ep_select::Catalog> catalog;
	ep_select::Candidate selected;
	// The recognizer may fall back to the CPU while the detector stays on the GPU.
	ep_select::Candidate selected_recognizer;
	std::string detector_cache_status;
	std::string recognizer_cache_status;
	std::string selection_trace;
	BufferReadback yolo_readback;
	BufferReadback ocr_readback;

	~Impl() {
		if (yolo_allocation_ != nullptr && gpu.api != nullptr) {
			gpu.api->FreeGPUAllocation(yolo_allocation_);
		}
	}

	bool Initialize(std::string& message) {
		try {
			if (config.model_directory.empty()) {
				throw std::runtime_error("model_directory is required");
			}
			if (config.detector_model.empty()) {
				config.detector_model = config.model_directory / "best_fp16.onnx";
			}
			if (config.recognizer_model.empty()) {
				config.recognizer_model =
					config.model_directory / "PP-OCRv6_small_rec_argmax_fp16.onnx";
			}
			if (config.dictionary.empty()) {
				config.dictionary = config.model_directory / "ppocrv6_dict.txt";
			}
			dictionary = LoadDictionary(config.dictionary);
			box = ComputeLetterbox(width, height);

			std::string gpu_error;
			if (config.gpu) {
				if (gpu.Initialize(luid, config.adapter_index, gpu_error)) {
					gpu_detect = true;
					gpu_ocr = config.gpu_ocr;
				} else {
					message = "GPU unavailable (" + gpu_error + "); using the CPU execution provider";
				}
			}

			if (gpu_detect) {
				if (!yolo.Initialize(gpu.device.Get(), gpu_error)) {
					throw std::runtime_error("YOLO preprocessing: " + gpu_error);
				}
				Check(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
					IID_PPV_ARGS(&allocator)), "CreateCommandAllocator");
				Check(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
					allocator.Get(), nullptr, IID_PPV_ARGS(&list)), "CreateCommandList");
				Check(list->Close(), "Close command list");
			}

			if (!SelectProviders(gpu_error)) {
				throw std::runtime_error("Execution provider: " + gpu_error);
			}

			if (detector_zero_copy()) {
				Ort::ThrowOnError(gpu.api->CreateGPUAllocationFromD3DResource(yolo.tensor(),
					&yolo_allocation_));
			}
			// The GPU crop preprocessor is used whenever both stages run on the GPU, even when the
			// selected provider is not DirectML: the crops are then read back for a CPU recognizer.
			if (gpu_ocr && gpu_detect) {
				if (!gpu.InitializeDirectML(gpu_error)) {
					throw std::runtime_error("DirectML API: " + gpu_error);
				}
				if (!ocr.Initialize(gpu.device.Get(), gpu.api, gpu_error)) {
					throw std::runtime_error("OCR preprocessing: " + gpu_error);
				}
			}
			return true;
		} catch (const std::exception& e) {
			error = e.what();
			return false;
		}
	}

	// True when the detector runs on DirectML on the capture adapter, so the letterboxed tensor
	// can be handed to the session as a DirectML allocation.
	bool detector_zero_copy() const {
		return selected.provider == "DmlExecutionProvider" &&
			selected.adapter_index == static_cast<int>(gpu.resolved_index);
	}

	// True when the recognizer also runs on DirectML on the capture adapter, so the crop tensor
	// never leaves the GPU. The argmax outputs are small enough to read back either way.
	bool ocr_input_zero_copy() const {
		return gpu_ocr && detector_zero_copy();
	}

	static ep_select::Candidate CpuCandidate() {
		return {ep_select::DeviceClass::Cpu, "CPUExecutionProvider", -1, 0, 0, ""};
	}

	// Walks the candidate list and keeps the first one that produces two sessions with nodes
	// actually assigned to the requested provider.
	bool SelectProviders(std::string& message) {
		adapters = ep_select::EnumerateAdapters();
		const int capture = gpu_detect ? static_cast<int>(gpu.resolved_index) : -1;
		std::vector<ep_select::Candidate> candidates;
		if (config.ep_policy.empty() || config.ep_policy == "auto") {
			candidates = ep_select::BuildCandidates(adapters, capture);
		} else {
			candidates = ForcedCandidates(config.ep_policy, capture);
		}
		if (!gpu_detect) {
			candidates.erase(std::remove_if(candidates.begin(), candidates.end(),
				[](const ep_select::Candidate& candidate) {
					return candidate.provider != "CPUExecutionProvider";
				}), candidates.end());
		}
		if (config.ep_adapter_only && capture >= 0) {
			candidates.erase(std::remove_if(candidates.begin(), candidates.end(),
				[&](const ep_select::Candidate& candidate) {
					return candidate.adapter_index >= 0 && candidate.adapter_index != capture;
				}), candidates.end());
		}
		catalog = std::make_unique<ep_select::Catalog>(
			config.ep_prepare, config.ep_download, config.ep_download_started);
		std::string trace;
		for (const auto& candidate : candidates) {
			std::string reason;
			if (TryCandidate(candidate, reason)) {
				selection_trace = trace;
				return true;
			}
			trace += ep_select::Describe(candidate) + ": " + reason + "\n";
		}
		message = trace;
		return false;
	}

	std::vector<ep_select::Candidate> ForcedCandidates(const std::string& provider,
		int capture) const {
		std::vector<ep_select::Candidate> result;
		for (const auto& candidate : ep_select::BuildCandidates(adapters, capture)) {
			if (candidate.provider == provider) result.push_back(candidate);
		}
		if (result.empty()) {
			for (const auto& adapter : adapters) {
				result.push_back({adapter.discrete ? ep_select::DeviceClass::DiscreteGpu
					: ep_select::DeviceClass::IntegratedGpu, provider,
					static_cast<int>(adapter.index), adapter.vendor, adapter.device, ""});
			}
			result.push_back({ep_select::DeviceClass::Npu, provider, -1, 0, 0, ""});
		}
		// A forced provider still prefers the capture adapter, so DirectML can stay zero-copy.
		std::stable_partition(result.begin(), result.end(), [&](const ep_select::Candidate& candidate) {
			return candidate.adapter_index == capture;
		});
		return result;
	}

	bool TryCandidate(const ep_select::Candidate& candidate, std::string& reason) {
		const bool use_gpu = candidate.provider != "CPUExecutionProvider";
		if (use_gpu && !gpu_detect) {
			reason = "no D3D12 device";
			return false;
		}
		if (candidate.provider == "DmlExecutionProvider" && !gpu.InitializeDirectML(reason)) {
			return false;
		}
		Session detector_session;
		Session recognizer_session;
		std::string detector_cache;
		std::string recognizer_cache;
		std::string session_error;
		const ep_select::Candidate recognizer_candidate =
			(gpu_ocr && use_gpu) ? candidate : CpuCandidate();
		// TensorRT RTX only accepts a fully static shape, so the candidate is tested with the
		// batch the pipeline will actually feed it.
		const unsigned recognizer_batch = config.ocr_batch != 0 ? config.ocr_batch
			: (recognizer_candidate.provider == "NvTensorRTRTXExecutionProvider"
				? kTensorRtOcrBatch : 0);
		try {
			if (!InitializeCachedSession(detector_session, config.detector_model, candidate,
				DetectorProfile(), session_error, detector_cache)) {
				reason = "detector session: " + session_error;
				return false;
			}
			if (detector_session.assignments().count(candidate.provider) == 0) {
				reason = "detector placed no nodes on " + candidate.provider;
				return false;
			}
			// Only DirectML on the capture adapter can keep the crop tensor on the GPU. Every other
			// provider reads the crops back, but the recognizer model is the same either way: it
			// already reduced the logits to one index and one probability per step.
			if (!InitializeCachedSession(recognizer_session, config.recognizer_model,
				recognizer_candidate, RecognizerProfile(recognizer_batch), session_error,
				recognizer_cache)) {
				reason = "recognizer session: " + session_error;
				return false;
			}
			if (!recognizer_session.argmax_output()) {
				reason = "recognizer model does not end in ArgMax/ReduceMax";
				return false;
			}
			if (recognizer_session.assignments().count(recognizer_candidate.provider) == 0) {
				reason = "recognizer placed no nodes on " + recognizer_candidate.provider;
				return false;
			}
		} catch (const std::exception& e) {
			// MakeSessionOptions throws when the catalog provider cannot be appended.
			reason = e.what();
			return false;
		}
		detector = std::move(detector_session);
		recognizer = std::move(recognizer_session);
		selected = candidate;
		selected_recognizer = recognizer_candidate;
		detector_cache_status = detector_cache;
		recognizer_cache_status = recognizer_cache;
		// The recognizer session was built for this batch, so the pipeline must feed exactly it.
		if (config.ocr_batch == 0 &&
			recognizer_candidate.provider == "NvTensorRTRTXExecutionProvider") {
			config.ocr_batch = kTensorRtOcrBatch;
		}
		std::vector<std::filesystem::path> current_models;
		if (candidate.provider != "CPUExecutionProvider") {
			current_models.push_back(CompiledModelPath(config.detector_model, candidate,
				DetectorProfile()));
		}
		if (recognizer_candidate.provider != "CPUExecutionProvider") {
			current_models.push_back(CompiledModelPath(config.recognizer_model,
				recognizer_candidate, RecognizerProfile(recognizer_batch)));
		}
		PruneCompiledModels(current_models);
		return true;
	}

	// TensorRT RTX refuses models whose dynamic dimensions are unbounded, so each session
	// declares the exact shapes it will feed. A non-zero batch is a single static shape, which is
	// the only form TensorRT RTX accepts; 0 keeps the batch dynamic for DirectML.
	static ep_select::Profile DetectorProfile() {
		const std::string shape = "images:1x3x" + std::to_string(kDetectorInputHeight) + "x" +
			std::to_string(kDetectorInputWidth);
		return {shape, shape, shape};
	}

	static ep_select::Profile RecognizerProfile(unsigned batch) {
		const std::string tail = "x3x48x" + std::to_string(OcrPreprocessor::kInputWidth);
		if (batch != 0) {
			const std::string shape = "x:" + std::to_string(batch) + tail;
			return {shape, shape, shape};
		}
		return {"x:1" + tail, "x:8" + tail, "x:64" + tail};
	}

	static uint64_t Fingerprint(const std::string& text) {
		uint64_t hash = 1469598103934665603ULL;
		for (const unsigned char value : text) {
			hash ^= value;
			hash *= 1099511628211ULL;
		}
		return hash;
	}

	static uint64_t FileFingerprint(const std::filesystem::path& path) {
		std::ifstream file(path, std::ios::binary);
		if (!file) return 0;
		uint64_t hash = 1469598103934665603ULL;
		std::array<char, 64 * 1024> buffer{};
		while (file) {
			file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
			for (std::streamsize index = 0; index < file.gcount(); ++index) {
				hash ^= static_cast<unsigned char>(buffer[static_cast<size_t>(index)]);
				hash *= 1099511628211ULL;
			}
		}
		return hash;
	}

	static std::filesystem::path CompiledModelRoot() {
		wchar_t local_app_data[MAX_PATH]{};
		const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app_data,
			static_cast<DWORD>(std::size(local_app_data)));
		std::filesystem::path root = length > 0 && length < std::size(local_app_data)
			? std::filesystem::path(local_app_data)
			: std::filesystem::temp_directory_path();
		root /= "DaitaiMeter";
		root /= "compiled-models";
		std::error_code error;
		std::filesystem::create_directories(root, error);
		return root;
	}

	std::filesystem::path CompiledModelPath(const std::filesystem::path& model,
		const ep_select::Candidate& candidate, const ep_select::Profile& profile) {
		std::error_code error;
		std::ostringstream key;
		key << model.filename().generic_string() << '|'
			<< candidate.provider << '|'
			<< candidate.adapter_index << '|'
			<< candidate.vendor << '|'
			<< candidate.device << '|'
			<< profile.min << '|'
			<< profile.opt << '|'
			<< profile.max << '|'
			<< std::filesystem::file_size(model, error) << '|'
			<< FileFingerprint(model) << '|'
			<< Ort::GetVersionString();
		std::ostringstream name;
		name << model.stem().string() << '-'
			<< std::hex << Fingerprint(key.str()) << ".onnx";
		return CompiledModelRoot() / name.str();
	}

	static bool IsEngineNameCharacter(unsigned char value) {
		return (value >= 'A' && value <= 'Z') || (value >= 'a' && value <= 'z') ||
			(value >= '0' && value <= '9') || value == '_' || value == '-' || value == '.';
	}

	static std::set<std::string> EngineReferences(
		const std::filesystem::path& compiled_model) {
		std::set<std::string> references;
		std::ifstream file(compiled_model, std::ios::binary);
		if (!file) return references;
		const std::string contents((std::istreambuf_iterator<char>(file)),
			std::istreambuf_iterator<char>());
		constexpr char suffix[] = ".engine";
		for (size_t suffix_at = contents.find(suffix); suffix_at != std::string::npos;
			suffix_at = contents.find(suffix, suffix_at + std::size(suffix) - 1)) {
			size_t begin = suffix_at;
			while (begin != 0 && IsEngineNameCharacter(
				static_cast<unsigned char>(contents[begin - 1]))) {
				--begin;
			}
			const size_t end = suffix_at + std::size(suffix) - 1;
			if (end > begin) references.insert(contents.substr(begin, end - begin));
		}
		return references;
	}

	static void PruneCompiledModels(const std::vector<std::filesystem::path>& current_models) {
		const std::filesystem::path root = CompiledModelRoot();
		std::set<std::filesystem::path> keep;
		std::set<std::string> referenced_engines;
		for (const auto& model : current_models) {
			if (!std::filesystem::exists(model)) continue;
			keep.insert(model.filename());
			const auto references = EngineReferences(model);
			referenced_engines.insert(references.begin(), references.end());
		}
		if (keep.empty()) return;

		std::error_code error;
		for (std::filesystem::directory_iterator entry(root, error), end; !error && entry != end;
			entry.increment(error)) {
			const std::filesystem::path path = entry->path();
			if (entry->is_regular_file(error) && path.extension() == L".onnx" &&
				keep.count(path.filename()) == 0) {
				std::error_code ignored;
				std::filesystem::remove(path, ignored);
			}
		}
		error.clear();
		for (std::filesystem::directory_iterator entry(root, error), end; !error && entry != end;
			entry.increment(error)) {
			const std::filesystem::path path = entry->path();
			if (entry->is_regular_file(error) && path.extension() == L".engine" &&
				referenced_engines.count(path.filename().string()) == 0) {
				std::error_code ignored;
				std::filesystem::remove(path, ignored);
			}
		}
	}

	bool InitializeCachedSession(Session& session, const std::filesystem::path& model,
		const ep_select::Candidate& candidate, const ep_select::Profile& profile,
		std::string& error, std::string& cache_status) {
		Ort::SessionOptions options = MakeSessionOptions(candidate, profile);
		if (candidate.provider == "CPUExecutionProvider") {
			cache_status = "runtime";
			return session.Initialize(env, model, options, error);
		}

		const auto compiled_model = CompiledModelPath(model, candidate, profile);
		if (std::filesystem::exists(compiled_model)) {
			std::string cache_error;
			if (session.Initialize(env, compiled_model, options, cache_error)) {
				cache_status = "hit";
				std::cout << "compiled_model_cache=hit provider=" << candidate.provider
					<< " path=" << compiled_model.string() << '\n';
				return true;
			}
			std::cout << "compiled_model_cache=stale provider=" << candidate.provider
				<< " reason=" << cache_error << '\n';
			std::error_code ignored;
			std::filesystem::remove(compiled_model, ignored);
		}

		auto temporary_model = compiled_model;
		temporary_model += L".tmp";
		std::error_code ignored;
		std::filesystem::remove(temporary_model, ignored);
		try {
			Ort::ModelCompilationOptions compilation(env, options);
			compilation.SetInputModelPath(model.c_str())
				.SetOutputModelPath(temporary_model.c_str())
				.SetFlags(OrtCompileApiFlags_ERROR_IF_NO_NODES_COMPILED)
				.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
			const Ort::Status status = Ort::CompileModel(env, compilation);
			if (status.IsOK()) {
				std::filesystem::rename(temporary_model, compiled_model, ignored);
				if (!ignored && session.Initialize(env, compiled_model, options, error)) {
					cache_status = "compiled";
					std::cout << "compiled_model_cache=saved provider=" << candidate.provider
						<< " path=" << compiled_model.string() << '\n';
					return true;
				}
			} else {
				std::cout << "compiled_model_cache=unavailable provider=" << candidate.provider
					<< " reason=" << status.GetErrorMessage() << '\n';
			}
		} catch (const std::exception& exception) {
			std::cout << "compiled_model_cache=unavailable provider=" << candidate.provider
				<< " reason=" << exception.what() << '\n';
		}
		std::filesystem::remove(temporary_model, ignored);
		std::filesystem::remove(compiled_model, ignored);
		cache_status = "runtime";
		return session.Initialize(env, model, options, error);
	}

	Ort::SessionOptions MakeSessionOptions(const ep_select::Candidate& candidate,
		const ep_select::Profile& profile) {
		Ort::SessionOptions options;
		options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
		options.AddConfigEntry("session.record_ep_graph_assignment_info", "1");
		if (candidate.provider == "CPUExecutionProvider") {
			options.SetIntraOpNumThreads(4);
			return options;
		}
		options.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
		options.DisableMemPattern();
		if (candidate.provider == "DmlExecutionProvider") {
			if (candidate.adapter_index == static_cast<int>(gpu.resolved_index)) {
				Ort::ThrowOnError(gpu.api->SessionOptionsAppendExecutionProvider_DML1(options,
					gpu.dml.Get(), gpu.queue.Get()));
			} else {
				Ort::ThrowOnError(gpu.api->SessionOptionsAppendExecutionProvider_DML(options,
					candidate.adapter_index));
			}
			return options;
		}
		ep_select::Profile effective = profile;
		if (!config.ep_profile.empty()) {
			effective = {config.ep_profile, config.ep_profile, config.ep_profile};
		}
		std::string reason;
		if (!ep_select::Append(env, *catalog, options, candidate, adapters, effective, reason)) {
			throw std::runtime_error(reason);
		}
		return options;
	}

	bool Readback(ID3D11Texture2D* texture, FramePixels& pixels, bool recreate_staging = false) {
		D3D11_TEXTURE2D_DESC desc{};
		texture->GetDesc(&desc);
		if (recreate_staging) {
			staging.Reset();
			staging_width_ = staging_height_ = 0;
		}
		if (!staging || staging_width_ != desc.Width || staging_height_ != desc.Height) {
			D3D11_TEXTURE2D_DESC staging_desc = desc;
			staging_desc.Usage = D3D11_USAGE_STAGING;
			staging_desc.BindFlags = 0;
			staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			staging_desc.MiscFlags = 0;
			ComPtr<ID3D11Device> device;
			texture->GetDevice(&device);
			Check(device->CreateTexture2D(&staging_desc, nullptr, &staging),
				"CreateTexture2D (staging)");
			staging_width_ = desc.Width;
			staging_height_ = desc.Height;
			ComPtr<ID3D11DeviceContext> context;
			device->GetImmediateContext(&context);
			context_ = context;
		}
		context_->CopyResource(staging.Get(), texture);
		D3D11_MAPPED_SUBRESOURCE mapped{};
		Check(context_->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Map staging texture");
		pixels.data = static_cast<const uint8_t*>(mapped.pData);
		pixels.width = desc.Width;
		pixels.height = desc.Height;
		pixels.pitch = mapped.RowPitch;
		return true;
	}

	void Unmap() {
		if (staging && context_) context_->Unmap(staging.Get(), 0);
	}

	log::FrameOutput Process(ID3D11Texture2D* texture, uint64_t frame_id, uint64_t time_ms,
		log::LogPipeline& pipeline, Timing& timing) {
		const double start = NowUs();
		timing = Timing{};
		log::FrameInput input;
		input.frame_id = frame_id;
		input.time_ms = time_ms;
		input.detection_available = false;

		std::vector<float> output;
		std::vector<float> buffer;
		FramePixels pixels;
		ID3D12Resource* shared = nullptr;
		bool mapped = false;
		try {
			const bool cpu_detector_input = config.cpu_detector_input ||
				(config.cpu_detector_input_interval > 0 &&
					frame_id % config.cpu_detector_input_interval == 0);
			if (gpu_detect) {
				D3D11_TEXTURE2D_DESC desc{};
				texture->GetDesc(&desc);
				if (bridge.width() != desc.Width || bridge.height() != desc.Height) {
					std::string bridge_error;
					if (!bridge.Initialize(texture, gpu.device.Get(), bridge_error)) {
						throw std::runtime_error("Frame bridge: " + bridge_error);
					}
				}
				const double bridge_start = NowUs();
				shared = bridge.Transfer(texture, gpu.queue.Get(), error);
				timing.bridge_us = NowUs() - bridge_start;
				if (shared == nullptr) throw std::runtime_error(error);

				const double preprocess_start = NowUs();
				if (cpu_detector_input) {
					if (!Readback(texture, pixels, true)) throw std::runtime_error(error);
					mapped = true;
					CpuLetterbox(pixels, box, buffer);
					if (config.debug_input_hash) timing.detector_input_hash = HashFloats(buffer);
				} else {
					Check(allocator->Reset(), "Reset command allocator");
					Check(list->Reset(allocator.Get(), nullptr), "Reset command list");
					yolo.Record(gpu.device.Get(), list.Get(), shared, box, width, height);
					if (!detector_zero_copy()) {
						if (!yolo_readback.EnsureCapacity(gpu.device.Get(), kDetectorInputBytes, error)) {
							throw std::runtime_error("Detector readback: " + error);
						}
						yolo_readback.Record(list.Get(), yolo.tensor(), kDetectorInputBytes);
					}
					gpu.SubmitAndWait(list.Get());
					if (!detector_zero_copy()) {
						if (!yolo_readback.Read(buffer, kDetectorInputBytes, error)) {
							throw std::runtime_error("Detector readback: " + error);
						}
						if (config.debug_input_hash) timing.detector_input_hash = HashFloats(buffer);
					}
				}
				timing.preprocess_us = NowUs() - preprocess_start;

				const double detect_start = NowUs();
				if (!cpu_detector_input && detector_zero_copy()) {
					output = detector.RunGpuInput(yolo_allocation_,
						{1, 3, kDetectorInputHeight, kDetectorInputWidth});
				} else {
					output = detector.RunCpu(buffer,
						{1, 3, kDetectorInputHeight, kDetectorInputWidth});
				}
				timing.detect_us = NowUs() - detect_start;
			} else {
				if (!Readback(texture, pixels)) throw std::runtime_error(error);
				mapped = true;
				const double preprocess_start = NowUs();
				CpuLetterbox(pixels, box, buffer);
				if (config.debug_input_hash) timing.detector_input_hash = HashFloats(buffer);
				timing.preprocess_us = NowUs() - preprocess_start;
				const double detect_start = NowUs();
				output = detector.RunCpu(buffer, {1, 3, kDetectorInputHeight, kDetectorInputWidth});
				timing.detect_us = NowUs() - detect_start;
			}

			const double ocr_start = NowUs();
			std::vector<log::Detection> raw_candidates;
			std::vector<log::Detection> detections =
				ConvertDetections(output.data(), output.size(), box, width, height, config.log,
					nullptr, &raw_candidates);
			std::vector<OcrCrop> crops;
			std::vector<size_t> indices;
			for (size_t i = 0; i < detections.size(); ++i) {
				const log::Detection& detection = detections[i];
				if (!model::IsText(detection.class_id)) continue;
				if (detection.class_id == 9 && !config.log.ocr_timestamp) continue;
				const float margin = static_cast<float>(config.ocr_crop_margin);
				const float crop_x1 = std::clamp(detection.x1 - margin, 0.0f, static_cast<float>(width - 1));
				const float crop_y1 = std::clamp(detection.y1 - margin, 0.0f, static_cast<float>(height - 1));
				const float crop_x2 = std::clamp(detection.x2 + margin, 0.0f, static_cast<float>(width - 1));
				const float crop_y2 = std::clamp(detection.y2 + margin, 0.0f, static_cast<float>(height - 1));
				OcrCrop crop;
				if (!OcrPreprocessor::Plan(crop_x1, crop_y1, crop_x2, crop_y2, crop)) {
					continue;
				}
				crops.push_back(crop);
				indices.push_back(i);
			}

			if (!crops.empty()) {
				const size_t classes = dictionary.size();
				if (gpu_ocr && gpu_detect) {
					std::string crop_error;
					// A fixed batch (TensorRT-RTX) pads the last chunk with blank crops and drops
					// their results. A dynamic batch (DirectML) runs every crop in one call.
					const size_t batch = config.ocr_batch != 0 ? config.ocr_batch : crops.size();
					if (!ocr.EnsureCapacity(gpu.device.Get(), batch, crop_error)) {
						throw std::runtime_error("OCR tensor: " + crop_error);
					}
					const UINT64 crop_bytes =
						static_cast<UINT64>(batch) * OcrPreprocessor::kCropFloats * sizeof(float);
					if (!ocr_input_zero_copy() &&
						!ocr_readback.EnsureCapacity(gpu.device.Get(), crop_bytes, crop_error)) {
						throw std::runtime_error("OCR readback: " + crop_error);
					}
					const std::vector<int64_t> input_shape{static_cast<int64_t>(batch), 3, 48,
						static_cast<int64_t>(OcrPreprocessor::kInputWidth)};
					for (size_t start = 0; start < crops.size(); start += batch) {
						const size_t count = std::min(batch, crops.size() - start);
						Check(allocator->Reset(), "Reset command allocator");
						Check(list->Reset(allocator.Get(), nullptr), "Reset command list");
						if (shared == nullptr) {
							throw std::runtime_error("Frame bridge produced no resource");
						}
						for (size_t k = 0; k < count; ++k) {
							ocr.Record(gpu.device.Get(), list.Get(), shared, crops[start + k], k,
								width, height);
						}
						for (size_t k = count; k < batch; ++k) {
							ocr.Record(gpu.device.Get(), list.Get(), shared, OcrPreprocessor::Blank(),
								k, width, height);
						}
						if (!ocr_input_zero_copy()) {
							ocr_readback.Record(list.Get(), ocr.tensor(), crop_bytes);
						}
						gpu.SubmitAndWait(list.Get());

						std::vector<uint32_t> best;
						if (ocr_input_zero_copy()) {
							if (!recognizer.RunGpuInputArgmax(ocr.allocation(), input_shape, best,
								crop_error)) {
								throw std::runtime_error("OCR argmax: " + crop_error);
							}
						} else {
							if (!ocr_readback.Read(buffer, crop_bytes, crop_error)) {
								throw std::runtime_error("OCR readback: " + crop_error);
							}
							if (!recognizer.RunCpuArgmax(buffer, input_shape, best, crop_error)) {
								throw std::runtime_error("OCR argmax: " + crop_error);
							}
						}
						const size_t per_crop = best.size() / 2 / batch;
						if (per_crop == 0) throw std::runtime_error("Unexpected OCR output size");
						for (size_t k = 0; k < count; ++k) {
							std::string text;
							const log::Detection decoded = DecodeCtcBest(
								best.data() + k * per_crop * 2, per_crop, classes, dictionary, text);
							detections[indices[start + k]].text = decoded.text;
							detections[indices[start + k]].text_confidence =
								decoded.text_confidence;
						}
					}
				} else {
					if (!mapped) {
						if (!Readback(texture, pixels)) throw std::runtime_error(error);
						mapped = true;
					}
					for (size_t k = 0; k < crops.size(); ++k) {
						CpuCrop(pixels, crops[k], buffer);
						const std::vector<int64_t> shape{
							1, 3, 48, static_cast<int64_t>(crops[k].input_width)};
						std::vector<uint32_t> best;
						if (!recognizer.RunCpuArgmax(buffer, shape, best, error)) {
							throw std::runtime_error("OCR argmax: " + error);
						}
						if (best.size() < 2) continue;
						std::string text;
						const log::Detection decoded = DecodeCtcBest(best.data(), best.size() / 2,
							classes, dictionary, text);
						detections[indices[k]].text = decoded.text;
						detections[indices[k]].text_confidence = decoded.text_confidence;
					}
				}
			}
			timing.ocr_us = NowUs() - ocr_start;

			input.detection_available = true;
			input.detections = std::move(detections);
			const double rows_start = NowUs();
			log::FrameOutput result = pipeline.ProcessFrame(input);
			result.yolo_candidates = std::move(raw_candidates);
			timing.rows_us = NowUs() - rows_start;
			timing.total_us = NowUs() - start;
			if (mapped) Unmap();
			return result;
		} catch (const std::exception& e) {
			if (mapped) Unmap();
			error = e.what();
			timing.total_us = NowUs() - start;
			return pipeline.ProcessFrame(input);
		}
	}

private:
	ComPtr<ID3D11DeviceContext> context_;
	unsigned staging_width_ = 0;
	unsigned staging_height_ = 0;
};

Pipeline::Pipeline(const Config& config, LUID adapter_luid, unsigned frame_width,
	unsigned frame_height)
	: impl_(std::make_unique<Impl>()), frame_width_(frame_width), frame_height_(frame_height) {
	impl_->config = config;
	impl_->luid = adapter_luid;
	impl_->width = frame_width;
	impl_->height = frame_height;
	impl_->config.log.frame_width = static_cast<float>(frame_width);
	impl_->config.log.frame_height = static_cast<float>(frame_height);

	std::string message;
	if (!impl_->Initialize(message)) {
		error_ = impl_->error;
		impl_.reset();
		return;
	}
	log_ = std::make_unique<log::LogPipeline>(impl_->config.log);
	if (!log_->config_valid()) {
		error_ = "log pipeline: " + log_->config_error();
		impl_.reset();
		log_.reset();
		return;
	}

	memory_.frame_shared_gpu = impl_->gpu_detect;
	memory_.detector_input_gpu = impl_->gpu_detect;
	memory_.detector_output_cpu = true;
	memory_.ocr_input_gpu = impl_->gpu_ocr && impl_->gpu_detect;
	memory_.ocr_output_cpu = true;
	memory_.zero_copy = impl_->ocr_input_zero_copy();
	memory_.detector_provider = impl_->selected.provider;
	memory_.recognizer_provider = (impl_->gpu_ocr && impl_->gpu_detect)
		? impl_->selected.provider
		: "CPUExecutionProvider";
	memory_.detector_cache_status = impl_->detector_cache_status;
	memory_.recognizer_cache_status = impl_->recognizer_cache_status;
	memory_.detector_assignments = impl_->detector.assignments();
	memory_.recognizer_assignments = impl_->recognizer.assignments();
	memory_.adapter_name = impl_->gpu.adapter_name;
	memory_.adapter_vendor = impl_->gpu.adapter_vendor;
	memory_.adapter_device = impl_->gpu.adapter_device;
	memory_.adapter_discrete = impl_->gpu.adapter_discrete;
	memory_.ep_trace = impl_->selection_trace;
	memory_.note = message;
	if (memory_.note.empty()) {
		if (memory_.zero_copy) {
			memory_.note =
				"zero-copy: capture texture shared to D3D12, detector and OCR on DirectML";
		} else if (impl_->gpu_detect) {			memory_.note = "GPU provider " + memory_.detector_provider +
				": preprocessed tensors are read back to the CPU";
		} else {
			memory_.note = "CPU fallback: frame read back once, detector and OCR on the CPU "
				"execution provider";
		}
	}
}

Pipeline::~Pipeline() = default;

log::FrameOutput Pipeline::ProcessFrame(ID3D11Texture2D* texture, uint64_t frame_id,
	uint64_t time_ms) {
	if (!impl_ || !log_ || texture == nullptr) {
		log::FrameInput input;
		input.frame_id = frame_id;
		input.time_ms = time_ms;
		input.detection_available = false;
		return log_ ? log_->ProcessFrame(input) : log::FrameOutput{};
	}
	log::FrameOutput output = impl_->Process(texture, frame_id, time_ms, *log_, timing_);
	output.detector_input_hash = timing_.detector_input_hash;
	if (!impl_->error.empty()) error_ = impl_->error;
	return output;
}

log::FrameOutput Pipeline::ProcessFrame(const uint8_t* rgba, uint32_t row_stride,
	uint64_t frame_id, uint64_t time_ms) {
	if (!impl_ || !log_ || !rgba || row_stride < frame_width_ * 4u) {
		log::FrameInput input;
		input.frame_id = frame_id;
		input.time_ms = time_ms;
		input.detection_available = false;
		return log_ ? log_->ProcessFrame(input) : log::FrameOutput{};
	}
	try {
		if (!impl_->upload_texture) {
			ComPtr<IDXGIFactory1> factory;
			Check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1 (replay)");
			ComPtr<IDXGIAdapter1> adapter;
			if (impl_->gpu_detect) {
				Check(factory->EnumAdapters1(static_cast<UINT>(impl_->gpu.resolved_index), &adapter),
					"EnumAdapters1 (replay)");
			}
			const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
			Check(D3D11CreateDevice(adapter.Get(), adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
				nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 1, D3D11_SDK_VERSION,
				&impl_->upload_device, nullptr, &impl_->upload_context), "D3D11CreateDevice (replay)");
			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = frame_width_;
			desc.Height = frame_height_;
			desc.MipLevels = 1;
			desc.ArraySize = 1;
			desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
			desc.SampleDesc.Count = 1;
			desc.Usage = D3D11_USAGE_DEFAULT;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
			Check(impl_->upload_device->CreateTexture2D(&desc, nullptr, &impl_->upload_texture),
				"CreateTexture2D (replay)");
		}
		impl_->upload_context->UpdateSubresource(impl_->upload_texture.Get(), 0, nullptr,
			rgba, row_stride, 0);
		return ProcessFrame(impl_->upload_texture.Get(), frame_id, time_ms);
	} catch (const std::exception& e) {
		impl_->error = e.what();
		error_ = e.what();
		log::FrameInput input;
		input.frame_id = frame_id;
		input.time_ms = time_ms;
		input.detection_available = false;
		return log_->ProcessFrame(input);
	}
}

log::FrameOutput Pipeline::Flush() {
	return log_ ? log_->Flush() : log::FrameOutput{};
}

log::FrameOutput Pipeline::Finish() {
	return log_ ? log_->Finish() : log::FrameOutput{};
}

}