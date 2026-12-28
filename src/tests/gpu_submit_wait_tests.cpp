#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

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

void TestWait(ID3D12Device* device, DWORD timeout, bool expect_timeout) {
	D3D12_COMMAND_QUEUE_DESC desc{};
	desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
	ComPtr<ID3D12CommandQueue> queue;
	Check(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue)), "Create queue");
	ComPtr<ID3D12Fence> gate;
	Check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)), "Create gate");
	ComPtr<ID3D12CommandAllocator> allocator;
	Check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "Create allocator");
	ComPtr<ID3D12GraphicsCommandList> list;
	Check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)), "Create list");
	Check(list->Close(), "Close list");
	Check(queue->Wait(gate.Get(), 1), "Queue gate wait");
	HRESULT signal = E_FAIL;
	std::thread unblock([&] { Sleep(200); signal = gate->Signal(1); });
	std::string error;
	try { SubmitAndWait(device, queue.Get(), list.Get(), timeout); }
	catch (const std::exception& e) { error = e.what(); }
	const bool gate_was_signaled = gate->GetCompletedValue() == 1;
	unblock.join();
	Check(signal, "Signal gate");
	if (expect_timeout && error != "GPU completion timed out") throw std::runtime_error("Expected a completion timeout");
	if (!expect_timeout && !error.empty()) throw std::runtime_error(error);
	if (!gate_was_signaled) throw std::runtime_error("Returned before gate was signaled");
}
}
int main() {
	try {
		ComPtr<ID3D12Device> device;
		Check(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)), "Create D3D12 device");
		TestWait(device.Get(), 2000, false);
		TestWait(device.Get(), 20, true);
		std::puts("GPU completion wait tests passed");
		return 0;
	} catch (const std::exception& e) {
		std::fprintf(stderr, "gpu_submit_wait_tests: %s\n", e.what());
		return 1;
	}
}
