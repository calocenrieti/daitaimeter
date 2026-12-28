// Per-BBOX detection tracker tests. Source is UTF-8: compile with MSVC /utf-8.
#include "../ocr/detection_tracker.h"

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

using namespace ocr::tracking;

namespace {
int failures = 0;
#define CHECK(cond) do { if (!(cond)) { ++failures; std::cerr << "FAIL line " << __LINE__ << ": " #cond "\n"; } } while (0)

constexpr float kLineHeight = 20.0f;

uint64_t Hash(const std::string& text) {
	uint64_t hash = 1469598103934665603ULL;
	for (const char c : text) {
		hash ^= static_cast<unsigned char>(c);
		hash *= 1099511628211ULL;
	}
	return hash != 0 ? hash : 1;
}

Detection D(int cls, float x1, float y1, float x2, float y2, float conf = 0.9f) {
	Detection d;
	d.class_id = cls;
	d.x1 = x1;
	d.y1 = y1;
	d.x2 = x2;
	d.y2 = y2;
	d.confidence = conf;
	return d;
}

// One log row: a text segment plus a phys icon to its right. The text doubles as the
// identity signature, exactly as log_pipeline does for confident OCR results.
void AddRow(std::vector<Detection>& out, float y, const std::string& text) {
	Detection t = D(0, 10, y, 200, y + kLineHeight);
	t.signature = Hash(text);
	out.push_back(t);
	out.push_back(D(1, 205, y + 2, 220, y + kLineHeight - 2));
}

// `count` rows starting at `first_index`, top edge at `top`.
std::vector<Detection> Rows(int count, int first_index = 0, float top = 0) {
	std::vector<Detection> out;
	for (int i = 0; i < count; ++i) {
		AddRow(out, top + i * kLineHeight, "line" + std::to_string(first_index + i));
	}
	return out;
}

std::vector<uint64_t> Ids(const std::vector<TrackedDetection>& tracked) {
	std::vector<uint64_t> ids;
	ids.reserve(tracked.size());
	for (const TrackedDetection& t : tracked) ids.push_back(t.id);
	return ids;
}

bool AllNew(const std::vector<TrackedDetection>& tracked) {
	for (const TrackedDetection& t : tracked) if (!t.is_new) return false;
	return true;
}

void TestFirstFrameAllNew() {
	DetectionTracker tracker;
	auto tracked = tracker.Update(Rows(3), kLineHeight);
	CHECK(tracked.size() == 6);
	CHECK(AllNew(tracked));
	CHECK(tracker.track_count() == 6);
	CHECK(tracker.last_scroll() == 0);
	for (size_t i = 0; i < tracked.size(); ++i) CHECK(tracked[i].id == i + 1);
}

void TestStaticKeepsIds() {
	DetectionTracker tracker;
	auto first = Ids(tracker.Update(Rows(3), kLineHeight));
	auto second = tracker.Update(Rows(3), kLineHeight);
	CHECK(Ids(second) == first);
	CHECK(!AllNew(second));
	CHECK(tracker.last_scroll() == 0);
	CHECK(tracker.track_count() == 6);
}

void TestScrollKeepsIds() {
	DetectionTracker tracker;
	auto first = Ids(tracker.Update(Rows(5), kLineHeight));
	// The log scrolls up one line: the same five rows move up, a sixth appears at the bottom.
	auto second = tracker.Update(Rows(6, 0, -kLineHeight), kLineHeight);
	CHECK(second.size() == 12);
	CHECK(std::fabs(tracker.last_scroll() + kLineHeight) < 0.01f);
	for (size_t i = 0; i < 10; ++i) CHECK(second[i].id == first[i]);
	CHECK(second[10].is_new && second[11].is_new);
}

void TestOneLineScrollDropsTopRow() {
	// Without signatures a one-line scroll is ambiguous: the top row's track fits the row
	// below it just as well. The signature gate must report the top row as gone instead.
	DetectionTracker tracker;
	auto first = Ids(tracker.Update(Rows(5), kLineHeight));
	auto second = tracker.Update(Rows(5, 1, 0), kLineHeight);
	CHECK(second.size() == 10);
	CHECK(std::fabs(tracker.last_scroll() + kLineHeight) < 0.01f);
	// line1..line4 keep their ids; line0's ids are not reused.
	for (size_t i = 0; i < 8; ++i) CHECK(second[i].id == first[i + 2]);
	CHECK(second[8].is_new && second[9].is_new);
	for (const TrackedDetection& t : second) {
		CHECK(t.id != first[0] && t.id != first[1]);
	}
}

void TestSignatureConflictGetsNewId() {
	// A high-confidence OCR identity change is a different log fragment, even if it has the
	// exact same geometry. Reusing the id would splice adjacent rows during fast scrolling.
	DetectionTracker tracker;
	Detection a = D(0, 10, 0, 200, 20);
	a.signature = Hash("Atomosの「ファウンテン」");
	tracker.Update({a}, kLineHeight);
	Detection b = D(0, 10, 0, 200, 20);
	b.signature = Hash("Asuraの「極炎法」");
	auto second = tracker.Update({b}, kLineHeight);
	CHECK(second.size() == 1);
	CHECK(second[0].is_new);
	CHECK(second[0].id == 2);
}

void TestSignatureConflictLosesToAgreeingCandidate() {
	// The agreeing candidate is 3 px off, the conflicting one is a perfect fit. Identity wins.
	DetectionTracker tracker;
	Detection a = D(0, 10, 0, 200, 20);
	a.signature = Hash("alpha");
	tracker.Update({a}, kLineHeight);
	Detection conflict = D(0, 10, 0, 200, 20);
	conflict.signature = Hash("bravo");
	Detection agree = D(0, 10, 3, 200, 23);
	agree.signature = Hash("alpha");
	auto second = tracker.Update({conflict, agree}, kLineHeight);
	CHECK(second.size() == 2);
	CHECK(second[0].is_new);
	CHECK(!second[1].is_new);
	CHECK(second[1].id == 1);
}

void TestUnknownSignatureFallsBackToPosition() {
	DetectionTracker tracker;
	Detection a = D(0, 10, 0, 200, 20);
	a.signature = Hash("alpha");
	tracker.Update({a}, kLineHeight);
	// A detection with no identity still matches by position.
	auto second = tracker.Update({D(0, 10, 0, 200, 20)}, kLineHeight);
	CHECK(second.size() == 1);
	CHECK(!second[0].is_new);
	CHECK(second[0].id == 1);
}

void TestNewRowGetsNewId() {
	DetectionTracker tracker;
	auto first = Ids(tracker.Update(Rows(3), kLineHeight));
	auto second = tracker.Update(Rows(4), kLineHeight);
	CHECK(second.size() == 8);
	for (size_t i = 0; i < 6; ++i) CHECK(second[i].id == first[i]);
	CHECK(second[6].is_new && second[7].is_new);
}

void TestClassChangeGetsNewId() {
	DetectionTracker tracker;
	tracker.Update({D(0, 10, 0, 200, 20)}, kLineHeight);
	auto second = tracker.Update({D(1, 10, 0, 200, 20)}, kLineHeight);
	CHECK(second.size() == 1);
	CHECK(second[0].is_new);
	CHECK(second[0].id == 2);
}

void TestXShiftGetsNewId() {
	DetectionTracker tracker;
	tracker.Update({D(0, 10, 0, 200, 20)}, kLineHeight);
	auto second = tracker.Update({D(0, 60, 0, 250, 20)}, kLineHeight);
	CHECK(second.size() == 1);
	CHECK(second[0].is_new);
}

void TestTrackDroppedAfterMissing() {
	Config cfg;
	cfg.max_missing_frames = 2;
	DetectionTracker tracker(cfg);
	tracker.Update(Rows(3), kLineHeight);
	CHECK(tracker.track_count() == 6);
	// The top row disappears without a scroll: the other rows stay put and keep their ids.
	std::vector<Detection> withoutTop;
	AddRow(withoutTop, kLineHeight, "line1");
	AddRow(withoutTop, 2 * kLineHeight, "line2");
	tracker.Update(withoutTop, kLineHeight);
	CHECK(tracker.track_count() == 6); // missing 1
	tracker.Update(withoutTop, kLineHeight);
	CHECK(tracker.track_count() == 6); // missing 2
	tracker.Update(withoutTop, kLineHeight);
	CHECK(tracker.track_count() == 4); // missing 3 > 2 -> dropped
}

void TestEmptyFrame() {
	DetectionTracker tracker;
	tracker.Update(Rows(2), kLineHeight);
	auto empty = tracker.Update({}, kLineHeight);
	CHECK(empty.empty());
	CHECK(tracker.last_scroll() == 0);
	CHECK(tracker.track_count() == 4);
}

void TestReset() {
	DetectionTracker tracker;
	tracker.Update(Rows(2), kLineHeight);
	tracker.Reset();
	CHECK(tracker.track_count() == 0);
	auto tracked = tracker.Update(Rows(1), kLineHeight);
	CHECK(tracked.size() == 2);
	CHECK(tracked[0].id == 1 && tracked[1].id == 2);
}

void TestTwoSegmentsSameRow() {
	DetectionTracker tracker;
	std::vector<Detection> frame{D(0, 10, 0, 100, 20), D(0, 110, 0, 200, 20)};
	auto first = Ids(tracker.Update(frame, kLineHeight));
	CHECK(first.size() == 2 && first[0] != first[1]);
	auto second = tracker.Update(frame, kLineHeight);
	CHECK(Ids(second) == first);
}

void TestScrollToleranceRejectsLargeJump() {
	Config cfg;
	cfg.scroll_tolerance = 3.0f;
	DetectionTracker tracker(cfg);
	tracker.Update({D(0, 10, 0, 200, 20)}, kLineHeight);
	// A 10 px jump is not a scroll (no other evidence) and exceeds the tolerance.
	auto second = tracker.Update({D(0, 10, 10, 200, 30)}, kLineHeight);
	CHECK(second.size() == 1);
	CHECK(second[0].is_new);
}

void TestBurstScrollKeepsIdsAcrossManyLines() {
	for (const float lines : {6.0f, 10.0f}) {
		DetectionTracker tracker;
		auto first = Ids(tracker.Update(Rows(8), kLineHeight));
		auto second = tracker.Update(Rows(8, 0, -lines * kLineHeight), kLineHeight);
		CHECK(second.size() == first.size());
		CHECK(Ids(second) == first);
		CHECK(std::fabs(tracker.last_scroll() + lines * kLineHeight) < 0.01f);
	}
}
}

int main() {
	TestFirstFrameAllNew();
	TestStaticKeepsIds();
	TestScrollKeepsIds();
	TestOneLineScrollDropsTopRow();
	TestSignatureConflictGetsNewId();
	TestSignatureConflictLosesToAgreeingCandidate();
	TestUnknownSignatureFallsBackToPosition();
	TestNewRowGetsNewId();
	TestClassChangeGetsNewId();
	TestXShiftGetsNewId();
	TestTrackDroppedAfterMissing();
	TestEmptyFrame();
	TestReset();
	TestTwoSegmentsSameRow();
	TestScrollToleranceRejectsLargeJump();
	TestBurstScrollKeepsIdsAcrossManyLines();
	if (failures) { std::cerr << failures << " check(s) failed\n"; return 1; }
	std::cout << "Detection tracker tests passed\n";
	return 0;
}