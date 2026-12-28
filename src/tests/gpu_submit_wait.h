#pragma once

namespace {
void SubmitAndWait(ID3D12Device* device, ID3D12CommandQueue* queue, ID3D12CommandList* list,
	DWORD timeout_ms = 10000) {
	ComPtr<ID3D12Fence> fence;
	Check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "Create GPU completion fence");
	Handle event(CreateEventW(nullptr, FALSE, FALSE, nullptr));
	if (!event) throw std::runtime_error("Create GPU completion event failed");
	Check(fence->SetEventOnCompletion(1, event.get()), "Register GPU completion event");
	ID3D12CommandList* lists[]{list};
	queue->ExecuteCommandLists(1, lists);
	HRESULT signal_error = S_OK;
	for (;;) {
		const HRESULT hr = queue->Signal(fence.Get(), 1);
		if (SUCCEEDED(hr)) break;
		if (SUCCEEDED(signal_error)) {
			signal_error = hr;
			std::fprintf(stderr, "GPU fence signal failed; retaining resources while retrying: 0x%08lx\n", static_cast<unsigned long>(hr));
		}
		Check(device->GetDeviceRemovedReason(), "GPU device removed");
		Sleep(100);
	}
	const ULONGLONG start = GetTickCount64();
	bool timed_out = false;
	DWORD wait_error = ERROR_SUCCESS;
	for (;;) {
		const UINT64 completed = fence->GetCompletedValue();
		if (completed == UINT64_MAX) {
			const HRESULT reason = device->GetDeviceRemovedReason();
			Check(FAILED(reason) ? reason : E_FAIL, "GPU device removed");
		}
		if (completed >= 1) break;
		if (!timed_out && GetTickCount64() - start >= timeout_ms) {
			timed_out = true;
			std::fprintf(stderr, "GPU wait timed out; retaining resources until completion or device removal\n");
		}
		if (wait_error) {
			Sleep(10);
		} else {
			const DWORD result = WaitForSingleObject(event.get(), 10);
			if (result == WAIT_FAILED) {
				wait_error = GetLastError();
				if (!wait_error) wait_error = ERROR_GEN_FAILURE;
				std::fprintf(stderr, "GPU wait failed; polling fence until completion or device removal: %lu\n", wait_error);
			} else if (result != WAIT_OBJECT_0 && result != WAIT_TIMEOUT) {
				wait_error = ERROR_GEN_FAILURE;
				std::fprintf(stderr, "Unexpected GPU wait result; polling fence until completion or device removal\n");
			}
		}
	}
	Check(signal_error, "Signal GPU completion fence");
	if (wait_error) Check(HRESULT_FROM_WIN32(wait_error), "Wait for GPU completion");
	if (timed_out) throw std::runtime_error("GPU completion timed out");
}
}
