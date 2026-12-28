#include "../ocr/ep_priority.h"
#include <iostream>
#include <stdexcept>

int main() {
	try {
		const std::vector<ep_priority::Adapter> adapters{
			{0, 0x8086, 1, false}, {1, 0x8086, 2, true},
			{2, 0x1002, 3, true}, {3, 0x10de, 4, true}};
		const auto candidates = ep_priority::Build(adapters);
		const std::vector<std::pair<std::string, int>> expected{
			{"NvTensorRTRTXExecutionProvider", 3}, {"MIGraphXExecutionProvider", 2},
			{"OpenVINOExecutionProvider", 1}, {"DmlExecutionProvider", 1},
			{"DmlExecutionProvider", 2}, {"DmlExecutionProvider", 3},
			{"OpenVINOExecutionProvider", 0}, {"DmlExecutionProvider", 0},
			{"QNNExecutionProvider", -1}, {"VitisAIExecutionProvider", -1},
			{"OpenVINOExecutionProvider", -1}, {"CPUExecutionProvider", -1}};
		if (candidates.size() != expected.size()) throw std::runtime_error("Unexpected candidate count");
		for (size_t i = 0; i < expected.size(); ++i)
			if (candidates[i].provider != expected[i].first || candidates[i].adapter_index != expected[i].second)
				throw std::runtime_error("Incorrect EP priority");
		if (candidates[2].option != "GPU" || candidates[6].stage != "igpu" || candidates[10].option != "NPU")
			throw std::runtime_error("Incorrect device selection");
		const auto no_gpu = ep_priority::Build({});
		if (no_gpu.size() != 4 || no_gpu.front().stage != "npu" || no_gpu.back().stage != "cpu")
			throw std::runtime_error("Incorrect no-GPU fallback");
		std::vector<std::string> visited;
		const bool cpu_selected = ep_priority::FirstSuccessful(candidates, [&](const ep_priority::Candidate& candidate) {
			visited.push_back(candidate.provider);
			return candidate.stage == "cpu";
		});
		if (!cpu_selected || visited.size() != candidates.size() || visited.back() != "CPUExecutionProvider")
			throw std::runtime_error("CPU fallback was not reached");
		visited.clear();
		const bool npu_selected = ep_priority::FirstSuccessful(candidates, [&](const ep_priority::Candidate& candidate) {
			visited.push_back(candidate.stage);
			return candidate.stage == "npu";
		});
		if (!npu_selected || visited.size() != 9 || visited.back() != "npu")
			throw std::runtime_error("Selection did not stop at first successful NPU");
		size_t tried = 0;
		if (ep_priority::FirstSuccessful(no_gpu, [&](const ep_priority::Candidate&) { ++tried; return false; }) || tried != no_gpu.size())
			throw std::runtime_error("All-failed candidates were not reported");
		std::cout << "EP priority tests passed\n";
		return 0;
	} catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
