#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <winml/onnxruntime_cxx_api.h>
#include <winml/dml_provider_factory.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

using Microsoft::WRL::ComPtr;
namespace {
void Check(HRESULT hr, const char* operation) {
	if (FAILED(hr)) {
		char message[256];
		std::snprintf(message, sizeof(message), "%s failed: 0x%08lx", operation, static_cast<unsigned long>(hr));
		throw std::runtime_error(message);
	}
}
struct HandleCloser { void operator()(void* h) const { if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); } };
using Handle = std::unique_ptr<void, HandleCloser>;
#include "gpu_submit_wait.h"
#include "gpu_preprocess_check.h"
#include "gpu_yolo_inference.h"

void Run(int argc, wchar_t** argv) {
	if (argc != 8) throw std::runtime_error("Usage: gpu_yolo_probe image.rgba width height model.onnx output.f32 adapter_index tensor.f32");
	UINT width = std::stoul(argv[2]), height = std::stoul(argv[3]);
	if (!width || !height || width > 8192 || height > 8192) throw std::runtime_error("Invalid image dimensions");
	std::vector<unsigned char> pixels(static_cast<size_t>(width) * height * 4);
	std::ifstream input(std::filesystem::path(argv[1]), std::ios::binary | std::ios::ate);
	if (!input || input.tellg() != static_cast<std::streamoff>(pixels.size())) throw std::runtime_error("Invalid RGBA file length");
	input.seekg(0);
	if (!input.read(reinterpret_cast<char*>(pixels.data()), pixels.size())) throw std::runtime_error("Cannot read RGBA input");
	ComPtr<IDXGIFactory4> factory;
	Check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");
	ComPtr<IDXGIAdapter1> adapter;
	Check(factory->EnumAdapters1(std::stoul(argv[6]), &adapter), "EnumAdapters1");
	DXGI_ADAPTER_DESC1 desc{};
	Check(adapter->GetDesc1(&desc), "Get adapter description");
	if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) throw std::runtime_error("Software adapter is not supported");
	ComPtr<ID3D12Device> device;
	Check(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)), "D3D12CreateDevice");
	auto luid = device->GetAdapterLuid();
	std::printf("D3D12/DirectML LUID=%08lx:%08lx\n", static_cast<unsigned long>(luid.HighPart), static_cast<unsigned long>(luid.LowPart));
	D3D12_COMMAND_QUEUE_DESC queue_desc{};
	queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
	ComPtr<ID3D12CommandQueue> queue;
	Check(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)), "Create command queue");
	D3D12_RESOURCE_DESC tex{};
	tex.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; tex.Width = width; tex.Height = height;
	tex.DepthOrArraySize = 1; tex.MipLevels = 1; tex.Format = DXGI_FORMAT_R8G8B8A8_UNORM; tex.SampleDesc.Count = 1;
	D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_DEFAULT;
	ComPtr<ID3D12Resource> texture;
	Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &tex, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&texture)), "Create texture");
	D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
	UINT rows; UINT64 row_bytes, total;
	device->GetCopyableFootprints(&tex, 0, 1, 0, &footprint, &rows, &row_bytes, &total);
	D3D12_RESOURCE_DESC buf{}; buf.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; buf.Width = total; buf.Height = 1;
	buf.DepthOrArraySize = 1; buf.MipLevels = 1; buf.SampleDesc.Count = 1; buf.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	heap.Type = D3D12_HEAP_TYPE_UPLOAD;
	ComPtr<ID3D12Resource> upload;
	Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buf, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload)), "Create upload buffer");
	void* mapped = nullptr; D3D12_RANGE no_read{0, 0};
	Check(upload->Map(0, &no_read, &mapped), "Map upload buffer");
	for (UINT y = 0; y < height; ++y) std::memcpy(static_cast<unsigned char*>(mapped) + footprint.Offset + y * footprint.Footprint.RowPitch, pixels.data() + static_cast<size_t>(y) * width * 4, width * 4);
	upload->Unmap(0, nullptr);
	ComPtr<ID3D12CommandAllocator> allocator; ComPtr<ID3D12GraphicsCommandList> list;
	Check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "Create allocator");
	Check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)), "Create command list");
	D3D12_TEXTURE_COPY_LOCATION src{}; src.pResource = upload.Get(); src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; src.PlacedFootprint = footprint;
	D3D12_TEXTURE_COPY_LOCATION dst{}; dst.pResource = texture.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
	D3D12_RESOURCE_BARRIER barrier{}; barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	barrier.Transition.pResource = texture.Get(); barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
	barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST; barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
	list->ResourceBarrier(1, &barrier);
	Check(list->Close(), "Close upload command list");
	SubmitAndWait(device.Get(), queue.Get(), list.Get());
	VerifyGpuPreprocess(device.Get(), queue.Get(), texture.Get(), pixels.data(), width * 4, width, height,
		[&](ID3D12Resource* tensor, const std::vector<float>& input_data) {
			if (std::filesystem::exists(argv[7])) throw std::runtime_error("Tensor output file already exists");
			std::ofstream file(std::filesystem::path(argv[7]), std::ios::binary);
			if (!file.write(reinterpret_cast<const char*>(input_data.data()), input_data.size() * sizeof(float))) throw std::runtime_error("Cannot write verification tensor");
			const auto result = InferGpuYolo(device.Get(), queue.Get(), tensor, argv[4]);
			if (std::filesystem::exists(argv[5])) throw std::runtime_error("Output file already exists");
			std::ofstream output(std::filesystem::path(argv[5]), std::ios::binary);
			if (!output.write(reinterpret_cast<const char*>(result.data()), result.size() * sizeof(float))) throw std::runtime_error("Cannot write output");
			std::puts("DirectML input: GPU D3D12 buffer; output: CPU memory");
		});
}
}
int wmain(int argc, wchar_t** argv) {
	setvbuf(stdout, nullptr, _IONBF, 0);
	HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	if (FAILED(hr)) { std::fprintf(stderr, "COM initialization failed\n"); return 1; }
	int result = 0;
	try { Run(argc, argv); } catch (const std::exception& e) { std::fprintf(stderr, "gpu_yolo_probe: %s\n", e.what()); result = 1; }
	CoUninitialize();
	return result;
}
