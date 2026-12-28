#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace ep_priority {
struct Adapter {
	unsigned index;
	uint32_t vendor;
	uint32_t device;
	bool discrete;
};
struct Candidate {
	std::string stage;
	std::string provider;
	int adapter_index;
	uint32_t vendor;
	uint32_t device;
	std::string option;
};
inline std::vector<Candidate> Build(const std::vector<Adapter>& adapters) {
	std::vector<Candidate> result;
	auto gpu = [&](bool discrete, uint32_t vendor, const char* provider, const char* option) {
		for (const auto& a : adapters) {
			if (a.discrete == discrete && (!vendor || a.vendor == vendor))
				result.push_back({discrete ? "dgpu" : "igpu", provider, static_cast<int>(a.index), a.vendor, a.device, option});
		}
	};
	gpu(true, 0x10de, "NvTensorRTRTXExecutionProvider", "");
	gpu(true, 0x1002, "MIGraphXExecutionProvider", "");
	gpu(true, 0x8086, "OpenVINOExecutionProvider", "GPU");
	gpu(true, 0, "DmlExecutionProvider", "");
	gpu(false, 0x8086, "OpenVINOExecutionProvider", "GPU");
	gpu(false, 0, "DmlExecutionProvider", "");
	for (const char* provider : {"QNNExecutionProvider", "VitisAIExecutionProvider", "OpenVINOExecutionProvider"})
		result.push_back({"npu", provider, -1, 0, 0, std::string(provider) == "OpenVINOExecutionProvider" ? "NPU" : ""});
	result.push_back({"cpu", "CPUExecutionProvider", -1, 0, 0, ""});
	return result;
}

template <typename TryCandidate>
bool FirstSuccessful(const std::vector<Candidate>& candidates, TryCandidate&& try_candidate) {
	for (const auto& candidate : candidates)
		if (try_candidate(candidate)) return true;
	return false;
}
}
