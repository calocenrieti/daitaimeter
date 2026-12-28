#pragma once

namespace {
constexpr UINT TensorWidth = 640;
constexpr UINT TensorHeight = 640;
constexpr UINT TensorElements = 3 * TensorWidth * TensorHeight;

class GpuYoloPreprocessor {
	ComPtr<ID3D12RootSignature> root_;
	ComPtr<ID3D12PipelineState> pipeline_;
public:
	explicit GpuYoloPreprocessor(ID3D12Device* device) {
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
	ComPtr<ID3DBlob> code, errors;
	HRESULT hr = D3DCompile(shader, std::strlen(shader), "preprocess", nullptr, nullptr, "main", "cs_5_0",
		D3DCOMPILE_ENABLE_STRICTNESS, 0, &code, &errors);
	if (FAILED(hr) && errors) throw std::runtime_error(static_cast<const char*>(errors->GetBufferPointer()));
	Check(hr, "Compile preprocessing shader");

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
	Check(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &signature, &errors), "Serialize root signature");
	Check(device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(), IID_PPV_ARGS(&root_)), "Create root signature");
	D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline_desc{};
	pipeline_desc.pRootSignature = root_.Get();
	pipeline_desc.CS = {code->GetBufferPointer(), code->GetBufferSize()};
	Check(device->CreateComputePipelineState(&pipeline_desc, IID_PPV_ARGS(&pipeline_)), "Create preprocessing pipeline");
	}

	void Run(ID3D12Device* device, ID3D12CommandQueue* queue, ID3D12Resource* texture,
		const unsigned char* pixels, UINT pitch, UINT width, UINT height,
		const std::function<void(ID3D12Resource*, const std::vector<float>&)>& inference = {}) {
	if (!width || !height) throw std::invalid_argument("Image dimensions must be positive");
	const double scale = std::min(640.0 / width, 640.0 / height);
	const UINT resized_width = static_cast<UINT>(std::nearbyint(width * scale));
	const UINT resized_height = static_cast<UINT>(std::nearbyint(height * scale));
	if (!resized_width || !resized_height) throw std::invalid_argument("Image aspect ratio produces a zero-sized resize");
	const UINT left = (640 - resized_width) / 2, top = (640 - resized_height) / 2;
	const UINT constants[]{width, height, resized_width, resized_height, left, top};
	D3D12_DESCRIPTOR_HEAP_DESC descriptor_desc{};
	descriptor_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
	descriptor_desc.NumDescriptors = 1;
	descriptor_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
	ComPtr<ID3D12DescriptorHeap> descriptors;
	Check(device->CreateDescriptorHeap(&descriptor_desc, IID_PPV_ARGS(&descriptors)), "Create SRV heap");
	D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
	srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
	srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	srv.Texture2D.MipLevels = 1;
	device->CreateShaderResourceView(texture, &srv, descriptors->GetCPUDescriptorHandleForHeapStart());

	D3D12_RESOURCE_DESC buffer_desc{};
	buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	buffer_desc.Width = TensorElements * sizeof(float);
	buffer_desc.Height = 1;
	buffer_desc.DepthOrArraySize = 1;
	buffer_desc.MipLevels = 1;
	buffer_desc.SampleDesc.Count = 1;
	buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	buffer_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
	D3D12_HEAP_PROPERTIES heap{};
	heap.Type = D3D12_HEAP_TYPE_DEFAULT;
	ComPtr<ID3D12Resource> tensor;
	Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer_desc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
		nullptr, IID_PPV_ARGS(&tensor)), "Create GPU tensor");
	ComPtr<ID3D12Resource> readback;
	if (pixels) {
		heap.Type = D3D12_HEAP_TYPE_READBACK;
		buffer_desc.Flags = D3D12_RESOURCE_FLAG_NONE;
		Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer_desc, D3D12_RESOURCE_STATE_COPY_DEST,
			nullptr, IID_PPV_ARGS(&readback)), "Create tensor verification readback");
	}
	ComPtr<ID3D12CommandAllocator> allocator;
	ComPtr<ID3D12GraphicsCommandList> list;
	Check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "Create preprocessing allocator");
	Check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), pipeline_.Get(), IID_PPV_ARGS(&list)), "Create preprocessing command list");
	D3D12_RESOURCE_BARRIER barrier{};
	barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	barrier.Transition.pResource = texture;
	barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
	barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
	barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
	list->ResourceBarrier(1, &barrier);
	ID3D12DescriptorHeap* heaps[]{descriptors.Get()};
	list->SetDescriptorHeaps(1, heaps);
	list->SetComputeRootSignature(root_.Get());
	list->SetComputeRootDescriptorTable(0, descriptors->GetGPUDescriptorHandleForHeapStart());
	list->SetComputeRootUnorderedAccessView(1, tensor->GetGPUVirtualAddress());
	list->SetComputeRoot32BitConstants(2, 6, constants, 0);
	list->Dispatch(40, 40, 1);
	barrier.Transition.pResource = texture;
	barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
	barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
	list->ResourceBarrier(1, &barrier);
	if (readback) {
		barrier.Transition.pResource = tensor.Get();
		barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
		barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
		list->ResourceBarrier(1, &barrier);
		list->CopyResource(readback.Get(), tensor.Get());
		barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
		barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
		list->ResourceBarrier(1, &barrier);
	} else {
		D3D12_RESOURCE_BARRIER uav{};
		uav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
		uav.UAV.pResource = tensor.Get();
		list->ResourceBarrier(1, &uav);
	}
	Check(list->Close(), "Close preprocessing command list");
	SubmitAndWait(device, queue, list.Get());

	if (!readback) {
		if (inference) inference(tensor.Get(), {});
		return;
	}
	void* mapped = nullptr;
	D3D12_RANGE read_range{0, TensorElements * sizeof(float)};
	Check(readback->Map(0, &read_range, &mapped), "Map tensor verification readback");
	const auto values = static_cast<const float*>(mapped);
	double max_error = 0;
	size_t errors_count = 0;
	for (UINT y = 0; y < TensorHeight; ++y) {
		for (UINT x = 0; x < TensorWidth; ++x) {
			for (UINT c = 0; c < 3; ++c) {
				double expected = 114.0;
				if (x >= left && x < left + resized_width && y >= top && y < top + resized_height) {
					double px = (x - left + .5) * width / resized_width - .5;
					double py = (y - top + .5) * height / resized_height - .5;
					int ix = static_cast<int>(std::floor(px)), iy = static_cast<int>(std::floor(py));
					double fx = px - ix, fy = py - iy;
					auto sample = [&](int sx, int sy) { return pixels[std::clamp(sy, 0, static_cast<int>(height) - 1) * pitch + std::clamp(sx, 0, static_cast<int>(width) - 1) * 4 + c]; };
					double top = sample(ix, iy) * (1 - fx) + sample(ix + 1, iy) * fx;
					double bottom = sample(ix, iy + 1) * (1 - fx) + sample(ix + 1, iy + 1) * fx;
					expected = std::floor(top * (1 - fy) + bottom * fy + .5);
				}
				double error = std::abs(values[c * TensorWidth * TensorHeight + y * TensorWidth + x] - expected / 255.0);
				if (!std::isfinite(error) || error > 1.0 / 255.0 + 1e-6) ++errors_count;
				max_error = std::max(max_error, error);
			}
		}
	}
	std::vector<float> comparison_input;
	if (inference) comparison_input.assign(values, values + TensorElements);
	D3D12_RANGE written{0, 0};
	readback->Unmap(0, &written);
	std::printf("GPU preprocessing %ux%u: 1x3x640x640 RGB, max absolute error=%.8f; mismatches=%zu\n", width, height, max_error, errors_count);
	if (errors_count) throw std::runtime_error("GPU preprocessing differs from CPU reference");
	if (inference) inference(tensor.Get(), comparison_input);
	}
};

void VerifyGpuPreprocess(ID3D12Device* device, ID3D12CommandQueue* queue, ID3D12Resource* texture,
	const unsigned char* pixels, UINT pitch, UINT width, UINT height,
	const std::function<void(ID3D12Resource*, const std::vector<float>&)>& inference = {}) {
	GpuYoloPreprocessor preprocessor(device);
	preprocessor.Run(device, queue, texture, pixels, pitch, width, height, inference);
}
}
