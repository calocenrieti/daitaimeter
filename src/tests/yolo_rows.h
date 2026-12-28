#pragma once

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace yolo_rows {
struct Item {
	int cls;
	float x1, y1, x2, y2, confidence;
	std::string text;
};
struct Row {
	double center;
	std::vector<Item> items;
	std::string text;
	float x1, x2;
};
struct Merged {
	std::vector<size_t> rows;
	std::string text;
	std::vector<std::string> reasons;
};
struct Output { std::vector<Row> rows; std::vector<Merged> merged; };

inline double Overlap(const Item& a, const Item& b) {
	const double intersection = std::max(0.0f, std::min(a.x2, b.x2) - std::max(a.x1, b.x1)) *
		std::max(0.0f, std::min(a.y2, b.y2) - std::max(a.y1, b.y1));
	const double total = (a.x2 - a.x1) * (a.y2 - a.y1) + (b.x2 - b.x1) * (b.y2 - b.y1) - intersection;
	return total > 0 ? intersection / total : 0;
}
inline std::vector<Item> Deduplicate(std::vector<Item> items) {
	std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.confidence > b.confidence; });
	std::vector<Item> kept;
	for (auto& item : items) {
		if (std::none_of(kept.begin(), kept.end(), [&](const Item& other) { return item.cls == other.cls && Overlap(item, other) >= 0.8; }))
			kept.push_back(std::move(item));
	}
	return kept;
}
inline bool Terminal(const std::string& text) {
	for (const char* ending : {"。", "！", "!", ".", "?", "？"}) {
		const std::string suffix(ending);
		if (text.size() >= suffix.size() && text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0) return true;
	}
	return false;
}
inline Output Assemble(std::vector<Item> items, double width) {
	Output output;
	std::vector<float> heights;
	for (const auto& item : items) if (item.cls == 0) heights.push_back(item.y2 - item.y1);
	if (heights.empty()) return output;
	std::sort(heights.begin(), heights.end());
	const size_t mid = heights.size() / 2;
	const double height = heights.size() % 2 ? heights[mid] : (heights[mid - 1] + heights[mid]) / 2.0;
	std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.y1 + a.y2 < b.y1 + b.y2; });
	for (auto& item : items) {
		const double center = (item.y1 + item.y2) / 2.0;
		auto selected = output.rows.end();
		double closest = height * 0.5;
		for (auto it = output.rows.begin(); it != output.rows.end(); ++it) {
			const double distance = std::abs(center - it->center);
			if (distance < closest) { closest = distance; selected = it; }
		}
		if (selected == output.rows.end()) {
			output.rows.push_back({center, {}, {}, item.x1, item.x2});
			selected = output.rows.end() - 1;
		}
		selected->items.push_back(std::move(item));
	}
	float base_x = std::numeric_limits<float>::max();
	for (auto& row : output.rows) {
		std::stable_sort(row.items.begin(), row.items.end(), [](const Item& a, const Item& b) { return a.x1 < b.x1; });
		row.x1 = row.items.front().x1; row.x2 = row.items.front().x2;
		for (const auto& item : row.items) { row.text += item.text; row.x1 = std::min(row.x1, item.x1); row.x2 = std::max(row.x2, item.x2); }
		base_x = std::min(base_x, row.x1);
	}
	std::stable_sort(output.rows.begin(), output.rows.end(), [](const Row& a, const Row& b) { return a.center < b.center; });
	for (size_t i = 0; i < output.rows.size(); ++i) {
		const auto& row = output.rows[i];
		std::vector<std::string> reasons;
		if (i) {
			const auto& prev = output.rows[i - 1];
			const int first = row.items.front().cls, last = prev.items.back().cls;
			if (first != 8 && first != 9 && last != 10 && !Terminal(prev.text)) {
				if (last >= 1 && last <= 8 && row.center > prev.center && row.center - prev.center <= 2 * height)
					reasons = {"previous_trailing_icon", "adjacent_line", "previous_nonterminal", "timestamp_detection_may_be_missing"};
				else if (row.x1 > base_x + 4 && prev.x2 >= width * 0.9)
					reasons = {"indented", "previous_near_right", "previous_nonterminal", "timestamp_detection_may_be_missing"};
			}
		}
		if (reasons.empty()) output.merged.push_back({{i + 1}, row.text, {}});
		else {
			auto& current = output.merged.back();
			current.rows.push_back(i + 1);
			current.text += row.text;
			current.reasons.insert(current.reasons.end(), reasons.begin(), reasons.end());
		}
	}
	return output;
}
}
