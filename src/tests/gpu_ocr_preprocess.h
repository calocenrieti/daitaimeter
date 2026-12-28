#pragma once

namespace {
class GpuOcrPreprocessor {
	struct Constants { UINT width, height, crop_width, crop_height, resized_width, input_width, rotate; float x1, y1, x2, y2; };
	ComPtr<ID3D12RootSignature> root_;
	ComPtr<ID3D12PipelineState> pipeline_;
public:
	explicit GpuOcrPreprocessor(ID3D12Device* device) {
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
	ComPtr<ID3DBlob> code, errors;
	HRESULT hr = D3DCompile(shader, std::strlen(shader), "ocr-preprocess", nullptr, nullptr, "main", "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS, 0, &code, &errors);
	if (FAILED(hr) && errors) throw std::runtime_error(static_cast<const char*>(errors->GetBufferPointer()));
	Check(hr, "Compile OCR preprocessing shader");
	D3D12_DESCRIPTOR_RANGE range{}; range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; range.NumDescriptors = 1;
	D3D12_ROOT_PARAMETER params[3]{};
	params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[0].DescriptorTable = {1, &range};
	params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
	params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; params[2].Constants.Num32BitValues = sizeof(Constants) / 4;
	D3D12_ROOT_SIGNATURE_DESC root_desc{}; root_desc.NumParameters = 3; root_desc.pParameters = params;
	ComPtr<ID3DBlob> signature;
	Check(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &signature, &errors), "Serialize OCR root signature");
	Check(device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(), IID_PPV_ARGS(&root_)), "Create OCR root signature");
	D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline_desc{}; pipeline_desc.pRootSignature = root_.Get(); pipeline_desc.CS = {code->GetBufferPointer(), code->GetBufferSize()};
	Check(device->CreateComputePipelineState(&pipeline_desc, IID_PPV_ARGS(&pipeline_)), "Create OCR pipeline");
	}

	ocr::DecodedText Recognize(ID3D12Device* device, ID3D12CommandQueue* queue, ID3D12Resource* texture,
		const OrtDmlApi* api, ocr::Recognizer& recognizer, float x1, float y1, float x2, float y2, UINT width, UINT height) {
	const UINT crop_width = static_cast<UINT>(x2 - x1), crop_height = static_cast<UINT>(y2 - y1);
	if (crop_width < 2 || crop_height < 2) throw std::invalid_argument("OCR crop is too small");
	const bool rotate = crop_height >= crop_width * 1.5;
	const UINT rw = rotate ? crop_height : crop_width, rh = rotate ? crop_width : crop_height;
	const UINT resized_width = static_cast<UINT>(std::ceil(48.0 * rw / rh));
	const UINT input_width = std::max(320u, resized_width);
	if (input_width > 3200) throw std::runtime_error("OCR crop exceeds supported width");
	const Constants constants{width, height, crop_width, crop_height, resized_width, input_width, rotate ? 1u : 0u, x1, y1, x2, y2};
	D3D12_DESCRIPTOR_HEAP_DESC descriptor_desc{}; descriptor_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV; descriptor_desc.NumDescriptors = 1; descriptor_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
	ComPtr<ID3D12DescriptorHeap> descriptors;
	Check(device->CreateDescriptorHeap(&descriptor_desc, IID_PPV_ARGS(&descriptors)), "Create OCR descriptor heap");
	D3D12_SHADER_RESOURCE_VIEW_DESC srv{}; srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM; srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D; srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; srv.Texture2D.MipLevels = 1;
	device->CreateShaderResourceView(texture, &srv, descriptors->GetCPUDescriptorHandleForHeapStart());
	const UINT64 bytes = static_cast<UINT64>(3) * 48 * input_width * sizeof(float);
	D3D12_RESOURCE_DESC buffer{}; buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; buffer.Width = bytes; buffer.Height = 1; buffer.DepthOrArraySize = 1; buffer.MipLevels = 1; buffer.SampleDesc.Count = 1; buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR; buffer.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
	D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_DEFAULT;
	ComPtr<ID3D12Resource> tensor;
	Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&tensor)), "Create OCR GPU tensor");
	ComPtr<ID3D12CommandAllocator> allocator; ComPtr<ID3D12GraphicsCommandList> list;
	Check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "Create OCR allocator");
	Check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), pipeline_.Get(), IID_PPV_ARGS(&list)), "Create OCR command list");
	D3D12_RESOURCE_BARRIER barrier{}; barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; barrier.Transition.pResource = texture; barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES; barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE; barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
	list->ResourceBarrier(1, &barrier);
	ID3D12DescriptorHeap* heaps[]{descriptors.Get()}; list->SetDescriptorHeaps(1, heaps); list->SetComputeRootSignature(root_.Get()); list->SetComputeRootDescriptorTable(0, descriptors->GetGPUDescriptorHandleForHeapStart()); list->SetComputeRootUnorderedAccessView(1, tensor->GetGPUVirtualAddress()); list->SetComputeRoot32BitConstants(2, sizeof(constants) / 4, &constants, 0);
	list->Dispatch((input_width + 15) / 16, 6, 1);
	barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE; barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE; list->ResourceBarrier(1, &barrier);
	D3D12_RESOURCE_BARRIER uav{}; uav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; uav.UAV.pResource = tensor.Get(); list->ResourceBarrier(1, &uav);
	Check(list->Close(), "Close OCR command list");
	SubmitAndWait(device, queue, list.Get());
	void* allocation = nullptr; Ort::ThrowOnError(api->CreateGPUAllocationFromD3DResource(tensor.Get(), &allocation));
	struct Allocation { const OrtDmlApi* api; void* value; ~Allocation() { if (value) { OrtStatus* status = api->FreeGPUAllocation(value); if (status) { std::fprintf(stderr, "FreeGPUAllocation: %s\n", Ort::GetApi().GetErrorMessage(status)); Ort::GetApi().ReleaseStatus(status); } } } } owner{api, allocation};
	const std::array<int64_t, 4> shape{1, 3, 48, input_width};
	Ort::MemoryInfo memory("DML", OrtDeviceAllocator, 0, OrtMemTypeDefault);
	auto input = Ort::Value::CreateTensor(memory, allocation, static_cast<size_t>(bytes), shape.data(), shape.size(), ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT);
	return recognizer.RecognizeTensor(input);
	}
};
}
