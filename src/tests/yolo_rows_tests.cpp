#include "yolo_rows.h"
#include <iostream>
#include <stdexcept>

namespace {
void Require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
yolo_rows::Item Item(int cls, float x1, float y1, float x2, float y2, const char* text, float confidence = .95f) {
	return {cls, x1, y1, x2, y2, confidence, text};
}
}
int main() {
	try {
		const auto run = [](std::vector<yolo_rows::Item> items) { return yolo_rows::Assemble(std::move(items), 100); };
		auto result = run({Item(0, 0, 0, 90, 10, "30567ダ"), Item(0, 7, 12, 30, 22, "メージ。")});
		Require(result.merged.size() == 1 && result.merged[0].text == "30567ダメージ。", "Right edge and indent should merge");
		Require(result.merged[0].reasons.at(0) == "indented", "Incorrect right-edge reason");
		result = run({Item(0, 0, 0, 89.9f, 10, "before"), Item(0, 5, 12, 30, 22, "next")});
		Require(result.merged.size() == 2, "Below 90 percent must not merge");
		result = run({Item(0, 0, 0, 90, 10, "before"), Item(0, 4, 12, 30, 22, "next")});
		Require(result.merged.size() == 2, "Indent must exceed four pixels");
		result = run({Item(0, 0, 0, 90, 10, "before"), Item(8, 7, 12, 15, 22, "⇒"), Item(0, 16, 12, 40, 22, "next")});
		Require(result.merged.size() == 2, "Arrow must prevent merging");
		result = run({Item(0, 0, 0, 30, 10, "before"), Item(5, 31, 0, 40, 10, "[BUFF]"), Item(0, 3, 12, 30, 22, "next")});
		Require(result.merged.size() == 1 && result.merged[0].text == "before[BUFF]next", "Trailing icon must merge");
		Require(result.merged[0].reasons.at(0) == "previous_trailing_icon", "Incorrect icon reason");
		for (int cls = 1; cls <= 8; ++cls) {
			result = run({Item(0, 0, 0, 30, 10, "before"), Item(cls, 31, 0, 40, 10, "icon"), Item(0, 3, 12, 30, 22, "next")});
			Require(result.merged.size() == 1, "Supported trailing icon must merge");
		}
		result = run({Item(0, 0, 0, 90, 10, "before"), Item(10, 90, 0, 99, 10, "[HQ]"), Item(0, 7, 12, 30, 22, "next")});
		Require(result.merged.size() == 2, "HQ must prevent merging");
		result = run({Item(0, 0, 0, 90, 10, "done。"), Item(0, 7, 12, 30, 22, "next")});
		Require(result.merged.size() == 2, "Terminal punctuation must prevent merging");
		result = run({Item(0, 0, 0, 90, 10, "before"), Item(9, 0, 12, 5, 22, "[TIMESTAMP?]"), Item(0, 7, 12, 30, 22, "next")});
		Require(result.merged.size() == 2, "Timestamp must prevent merging");
		result = run({Item(0, 0, 0, 20, 10, "before"), Item(1, 21, 0, 30, 10, "[PHYS]"), Item(0, 7, 30, 30, 40, "next")});
		Require(result.merged.size() == 2, "Distant icon line must not merge");
		auto dedup = yolo_rows::Deduplicate({Item(0, 0, 0, 20, 10, "low", .5f), Item(0, 0, 0, 20, 10, "high", .9f), Item(1, 0, 0, 20, 10, "icon", .8f)});
		Require(dedup.size() == 2 && dedup[0].text == "high" && dedup[1].text == "icon", "Class-aware deduplication failed");
		Require(run({Item(1, 0, 0, 10, 10, "icon")}).rows.empty(), "Rows require text height");
		std::cout << "YOLO row tests passed\n";
		return 0;
	} catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
