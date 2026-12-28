// Model class id -> ItemKind conversion tests. Source is UTF-8: compile with MSVC /utf-8.
#include "../ocr/model_ids.h"

#include <iostream>
#include <set>
#include <string>

using namespace ocr;
using namespace ocr::model;

namespace {
int failures = 0;
#define CHECK(cond) do { if (!(cond)) { ++failures; std::cerr << "FAIL line " << __LINE__ << ": " #cond "\n"; } } while (0)

void TestClassCount() {
	CHECK(kClassCount == 11);
	CHECK(static_cast<int>(offline::ItemKind::IconHq) == kClassCount - 1);
}

void TestOneToOneWithItemKind() {
	// The whole point of this table: model id == ItemKind value, with no gaps or aliases.
	std::set<int> kinds;
	for (int id = 0; id < kClassCount; ++id) {
		const ClassInfo* info = Find(id);
		CHECK(info != nullptr);
		if (!info) continue;
		CHECK(info->id == id);
		CHECK(static_cast<int>(info->kind) == id);
		kinds.insert(static_cast<int>(info->kind));
	}
	CHECK(kinds.size() == static_cast<size_t>(kClassCount));
}

void TestNames() {
	CHECK(std::string(ClassName(0)) == "text_segment");
	CHECK(std::string(ClassName(1)) == "icon_phys");
	CHECK(std::string(ClassName(2)) == "icon_mag");
	CHECK(std::string(ClassName(3)) == "icon_spec");
	CHECK(std::string(ClassName(4)) == "icon_server");
	CHECK(std::string(ClassName(5)) == "icon_buff");
	CHECK(std::string(ClassName(6)) == "icon_debuff");
	CHECK(std::string(ClassName(7)) == "icon_pop");
	CHECK(std::string(ClassName(8)) == "icon_arrow");
	CHECK(std::string(ClassName(9)) == "timestamp");
	CHECK(std::string(ClassName(10)) == "icon_hq");
}

void TestTokens() {
	CHECK(Token(0) == nullptr);  // text_segment is OCR'd, not replaced
	CHECK(Token(9) == nullptr);  // timestamp is OCR'd, not replaced
	CHECK(std::string(Token(1)) == "[PHYS]");
	CHECK(std::string(Token(2)) == "[MAG]");
	CHECK(std::string(Token(3)) == "[SPEC]");
	CHECK(std::string(Token(4)) == "@");
	CHECK(std::string(Token(5)) == "[BUFF]");
	CHECK(std::string(Token(6)) == "[DEBUFF]");
	CHECK(std::string(Token(7)) == "[POP]");
	CHECK(std::string(Token(8)) == "\xE2\x87\x92"); // U+21D2
	CHECK(std::string(Token(10)) == "[HQ]");
}

void TestIsText() {
	CHECK(IsText(0));
	CHECK(IsText(9));
	for (int id = 1; id < kClassCount; ++id) {
		if (id == 9) continue;
		CHECK(!IsText(id));
	}
}

void TestUnknownIds() {
	for (int id : {-1, -100, kClassCount, 100}) {
		CHECK(Find(id) == nullptr);
		CHECK(std::string(ClassName(id)) == "unknown");
		CHECK(Token(id) == nullptr);
		CHECK(!IsText(id));
		offline::ItemKind kind = offline::ItemKind::TextSegment;
		CHECK(!ToItemKind(id, kind));
	}
}

void TestToItemKind() {
	offline::ItemKind kind = offline::ItemKind::TextSegment;
	CHECK(ToItemKind(7, kind));
	CHECK(kind == offline::ItemKind::IconPop);
	CHECK(ToItemKind(9, kind));
	CHECK(kind == offline::ItemKind::Timestamp);
	CHECK(ToItemKind(10, kind));
	CHECK(kind == offline::ItemKind::IconHq);
}
}

int main() {
	TestClassCount();
	TestOneToOneWithItemKind();
	TestNames();
	TestTokens();
	TestIsText();
	TestUnknownIds();
	TestToItemKind();
	if (failures) { std::cerr << failures << " check(s) failed\n"; return 1; }
	std::cout << "Model id tests passed\n";
	return 0;
}
