// Tracking-id state tests. Source is UTF-8: compile with MSVC /utf-8 (g++/clang default).
#include "../ocr/track_state.h"

#include <iostream>
#include <limits>
#include <string>

using namespace ocr::track;

namespace {
int failures = 0;
#define CHECK(cond) do { if (!(cond)) { ++failures; std::cerr << "FAIL line " << __LINE__ << ": " #cond "\n"; } } while (0)

Observation Obs(uint64_t id, const char* text, float conf, uint64_t frame, bool icon = false) {
	Observation o; o.track_id = id; o.text = text; o.confidence = conf; o.frame_id = frame; o.is_icon = icon; return o;
}

void TestCreateAndCommit() {
	TrackStateStore s(Config{});
	auto r = s.Apply(Obs(1, "abc", 0.99f, 10));
	CHECK(r.created && r.updated && r.committed && !r.ignored);
	CHECK(s.size() == 1);
	const Track* t = s.Find(1);
	CHECK(t && t->text == "abc" && t->confidence > 0.98f);
	CHECK(t->status == TrackStatus::Committed);
	CHECK(t->first_seen_frame == 10 && t->last_update_frame == 10 && t->last_ocr_frame == 10);
	CHECK(t->observations == 1);
}

void TestHigherConfidenceOnly() {
	TrackStateStore s(Config{});
	s.Apply(Obs(1, "abc", 0.60f, 1));
	auto lower = s.Apply(Obs(1, "xyz", 0.50f, 2));
	CHECK(lower.ignored && !lower.updated);
	CHECK(s.Find(1)->text == "abc" && s.Find(1)->confidence < 0.61f);
	auto higher = s.Apply(Obs(1, "def", 0.70f, 3));
	CHECK(higher.updated && !higher.ignored);
	CHECK(s.Find(1)->text == "def" && s.Find(1)->confidence > 0.69f);
	CHECK(s.Find(1)->last_update_frame == 3);
	CHECK(s.Find(1)->observations == 3);
}

void TestCommitThreshold() {
	TrackStateStore s(Config{});
	auto below = s.Apply(Obs(1, "a", 0.94f, 1));
	CHECK(!below.committed && s.Find(1)->status == TrackStatus::Provisional);
	auto at = s.Apply(Obs(1, "a", 0.95f, 2));
	CHECK(at.committed && s.Find(1)->status == TrackStatus::Committed);
}

void TestCommittedStillImproves() {
	TrackStateStore s(Config{});
	s.Apply(Obs(1, "a", 0.96f, 1));
	CHECK(s.Find(1)->status == TrackStatus::Committed);
	auto r = s.Apply(Obs(1, "b", 0.99f, 2));
	CHECK(r.updated && !r.committed); // already committed
	CHECK(s.Find(1)->text == "b" && s.Find(1)->confidence > 0.98f);
	CHECK(s.Find(1)->status == TrackStatus::Committed);
}

void TestShouldReOcr() {
	Config c; c.reocr_interval_frames = 5;
	TrackStateStore s(c);
	CHECK(s.ShouldReOcr(1, 1)); // unknown
	s.Apply(Obs(1, "a", 0.60f, 1)); // provisional
	CHECK(s.ShouldReOcr(1, 2));
	CHECK(s.ShouldReOcr(1, 100));
	s.Apply(Obs(2, "b", 0.99f, 1)); // committed at frame 1
	CHECK(!s.ShouldReOcr(2, 2));
	CHECK(!s.ShouldReOcr(2, 5));
	CHECK(s.ShouldReOcr(2, 6)); // 1 + 5
	s.Apply(Obs(2, "b", 0.99f, 6)); // re-OCR at 6
	CHECK(!s.ShouldReOcr(2, 10));
	CHECK(s.ShouldReOcr(2, 11));
}

void TestTouchAndPrune() {
	TrackStateStore s(Config{});
	s.Apply(Obs(1, "a", 0.99f, 1));
	s.Apply(Obs(2, "b", 0.99f, 1));
	CHECK(s.Touch(1, 10));
	CHECK(!s.Touch(99, 10));
	s.Prune(10, 5); // track 2 last seen at 1: 10-1=9 > 5 -> removed
	CHECK(s.size() == 1 && s.Find(1) && !s.Find(2));
	s.Prune(15, 5); // track 1 last seen at 10: 15-10=5, not > 5 -> kept
	CHECK(s.size() == 1);
	s.Prune(16, 5); // 16-10=6 > 5 -> removed
	CHECK(s.size() == 0);
}

void TestIconObservation() {
	TrackStateStore s(Config{});
	auto r = s.Apply(Obs(7, "[PHYS]", 0.88f, 1, true));
	CHECK(r.created && s.Find(7)->is_icon);
	CHECK(s.Find(7)->text == "[PHYS]" && s.Find(7)->confidence > 0.87f);
	CHECK(s.Find(7)->status == TrackStatus::Provisional);
}

void TestInputValidation() {
	TrackStateStore s(Config{});
	CHECK(s.Apply(Obs(0, "a", 0.9f, 1)).ignored); // no id
	CHECK(s.Apply(Obs(1, "a", std::numeric_limits<float>::quiet_NaN(), 1)).ignored);
	CHECK(s.Apply(Obs(1, "a", -0.1f, 1)).ignored);
	CHECK(s.Apply(Obs(1, "a", 1.1f, 1)).ignored);
	CHECK(s.size() == 0);
	Config bad; bad.commit_confidence = 0;
	TrackStateStore b(bad);
	CHECK(!b.config_valid());
	CHECK(b.Apply(Obs(1, "a", 0.9f, 1)).ignored);
	Config bad2; bad2.reocr_interval_frames = 0;
	CHECK(!TrackStateStore(bad2).config_valid());
}

void TestToString() {
	CHECK(std::string(ToString(TrackStatus::Provisional)) == "provisional");
	CHECK(std::string(ToString(TrackStatus::Committed)) == "committed");
}
}

int main() {
	TestCreateAndCommit();
	TestHigherConfidenceOnly();
	TestCommitThreshold();
	TestCommittedStillImproves();
	TestShouldReOcr();
	TestTouchAndPrune();
	TestIconObservation();
	TestInputValidation();
	TestToString();
	if (failures) { std::cerr << failures << " check(s) failed\n"; return 1; }
	std::cout << "Track state tests passed\n";
	return 0;
}
