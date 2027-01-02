// Offline row-builder tests. Source is UTF-8: compile with MSVC /utf-8 (g++/clang default).
// Provisional ids below are invented by the tests; they are not YOLO tracking results.
#include "../ocr/offline_rows.h"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace ocr::offline;

namespace {
int failures = 0;
#define CHECK(cond) do { if (!(cond)) { ++failures; std::cerr << "FAIL line " << __LINE__ << ": " #cond "\n"; } } while (0)

Item Text(uint64_t id, float x1, float x2, float y, const char* text, float conf = 0.99f) {
	Item i; i.kind = ItemKind::TextSegment; i.box = {x1, y, x2, y + 16}; i.text = text; i.confidence = conf; i.provisional_id = id; return i;
}
Item Icon(ItemKind kind, uint64_t id, float x1, float y) {
	Item i; i.kind = kind; i.box = {x1, y, x1 + 16, y + 16}; i.provisional_id = id; return i;
}
Item Stamp(uint64_t id, float y) {
	Item i; i.kind = ItemKind::Timestamp; i.box = {10, y, 50, y + 16}; i.provisional_id = id; return i;
}
bool HasNote(const RawLogRecord& r, const char* n) {
	for (auto& x : r.notes) if (x == n) return true;
	return false;
}
Config Cfg() {
	Config c; c.line_height = 20; c.window_width = 400; c.base_x = 10; c.indent_margin = 4;
	c.exit_grace_frames = 2; c.idle_send_ms = 1000; c.commit_confidence = 0.95f;
	c.commit_observations = 3; c.new_id_persist_frames = 2; c.session_id = "s1";
	return c;
}
struct Feeder {
	OfflineRowPipeline p; uint64_t frame = 0, t = 0; std::vector<RawLogRecord> logs;
	explicit Feeder(const Config& c = Cfg()) : p(c) {}
	FrameReport Step(std::vector<Item> items, uint64_t dt = 33) {
		FrameInput f; f.frame_id = ++frame; t += dt; f.time_ms = t; f.items = std::move(items);
		FrameReport r = p.ProcessFrame(f);
		for (auto& l : r.logs) logs.push_back(l);
		return r;
	}
	FrameReport StepUnavailable(uint64_t dt) {
		FrameInput f; f.frame_id = ++frame; t += dt; f.time_ms = t; f.detection_available = false;
		return p.ProcessFrame(f);
	}
	void Finish() { auto r = p.Finish(); for (auto& l : r.logs) logs.push_back(l); }
};

void TestRowBuildAndIcons() {
	Feeder f;
	// Icons are separate rectangles, given out of x-order on purpose.
	f.Step({Text(2, 200, 240, 100, "Bahamutの"), Icon(ItemKind::IconServer, 0, 180, 100), Text(1, 10, 80, 100, "山田 太郎"),
			Icon(ItemKind::IconPhys, 0, 250, 100), Text(3, 270, 380, 100, "24500ダメージ。")});
	f.Finish();
	CHECK(f.logs.size() == 1);
	// Default: verbatim concatenation, inner spaces and icon positions preserved, nothing inserted.
	CHECK(f.logs[0].text == "山田 太郎@Bahamutの[PHYS]24500ダメージ。");
	CHECK(f.logs[0].damage_type == 1);
	CHECK(f.logs[0].reason == CommitReason::Eof && f.logs[0].uncertain);
	// Row id = leftmost tracking id; confidence = min text segment (icons excluded).
	CHECK(f.logs[0].parent_row_id == 1);
	CHECK(f.logs[0].row_ids.size() == 1 && f.logs[0].row_ids[0] == 1);
	CHECK(f.logs[0].confidence > 0.98f);
	CHECK(f.logs[0].status == RowStatus::Committed);
	CHECK(f.logs[0].send_id == 1);
	CHECK(f.logs[0].session_id == "s1");
}

void TestRowConfidenceExcludesIcons() {
	Feeder f;
	Item icon = Icon(ItemKind::IconMag, 9, 100, 40);
	icon.confidence = 0.1f; // YOLO confidence is not part of the row minimum
	f.Step({Text(1, 10, 90, 40, "abc", 0.9f), icon});
	f.Finish();
	CHECK(f.logs.size() == 1);
	CHECK(f.logs[0].confidence > 0.89f && f.logs[0].confidence < 0.91f);
	CHECK(f.logs[0].status == RowStatus::Provisional); // 0.9 < 0.95 and only one observation
}

void TestRowIdIsLeftmost() {
	Feeder f;
	// The leftmost item has id 50; a later item has a smaller id 3. The row id must be 50.
	f.Step({Text(50, 10, 90, 40, "left"), Text(3, 100, 150, 40, "right")});
	f.Finish();
	CHECK(f.logs.size() == 1 && f.logs[0].parent_row_id == 50);
}

void TestConfidenceUpdateOnlyWhenHigher() {
	Feeder f;
	f.Step({Text(1, 10, 90, 40, "abc", 0.60f)});
	f.Step({Text(1, 10, 90, 40, "xyz", 0.50f)}); // lower confidence: ignored
	f.Step({Text(1, 10, 90, 40, "def", 0.70f)}); // higher confidence: accepted
	f.Finish();
	CHECK(f.logs.size() == 1 && f.logs[0].text == "def");
	CHECK(f.logs[0].confidence > 0.69f && f.logs[0].confidence < 0.71f);
}

void TestThreeIdenticalCommits() {
	Feeder f;
	f.Step({Text(1, 10, 90, 40, "same", 0.60f)});
	f.Step({Text(1, 10, 90, 40, "same", 0.60f)});
	f.Step({Text(1, 10, 90, 40, "same", 0.60f)});
	f.Finish();
	CHECK(f.logs.size() == 1 && f.logs[0].status == RowStatus::Committed);
}

void TestScrollOffCommitsOnceAndDedups() {
	Feeder f;
	// A scrolls from y=60 to 20 while B follows; A leaves the top.
	f.Step({Stamp(101, 60), Text(1, 60, 200, 60, "A。"), Stamp(102, 80), Text(2, 60, 200, 80, "B。")});
	f.Step({Stamp(101, 40), Text(1, 60, 200, 40, "A。"), Stamp(102, 60), Text(2, 60, 200, 60, "B。")});
	CHECK(f.logs.empty());
	f.Step({Stamp(101, 20), Text(1, 60, 200, 20, "A。"), Stamp(102, 40), Text(2, 60, 200, 40, "B。")});
	CHECK(f.logs.empty());
	f.Step({Stamp(102, 20), Text(2, 60, 200, 20, "B。")}); // A missing 1 frame (grace=2)
	CHECK(f.logs.empty());
	auto r = f.Step({Stamp(102, 0), Text(2, 60, 200, 0, "B。")});
	CHECK(f.logs.size() == 1 && f.logs[0].text == "A。" && f.logs[0].reason == CommitReason::ScrolledOff);
	CHECK(f.logs[0].uncertain && f.logs[0].has_timestamp);
	CHECK(HasNote(f.logs[0], "scroll_off_inferred_from_top_exit"));
	// Re-detection of the committed row must not re-emit.
	r = f.Step({Stamp(101, 0), Text(1, 60, 200, 0, "A。"), Stamp(102, 20), Text(2, 60, 200, 20, "B。")});
	CHECK(r.reappeared_sent == 1);
	CHECK(f.logs.size() == 1);
	f.Finish();
	CHECK(f.logs.size() == 2 && f.logs[1].text == "B。");
}

void TestBurstExitSendsUpwardMovingStandaloneRow() {
	Feeder f;
	f.Step({Text(1, 10, 200, 200, "上方向へ移動")});
	f.Step({Text(1, 10, 200, 60, "上方向へ移動")});
	f.Step({});
	CHECK(f.logs.size() == 1);
	CHECK(f.logs[0].reason == CommitReason::ScrolledOff);
}

void TestChildAtTopSendsMissingParent() {
	Feeder f;
	f.Step({Text(1, 10, 390, 40, "Calocen Rietiの「メイム」"),
		Text(2, 17, 120, 60, "ゼレニアに21827ダメージ。")});
	f.Step({Text(2, 17, 120, 0, "ゼレニアに21827ダメージ。")});
	f.Step({});
	CHECK(f.logs.size() == 1);
	CHECK(f.logs[0].reason == CommitReason::ScrolledOff);
	CHECK(f.logs[0].text == "Calocen Rietiの「メイム」ゼレニアに21827ダメージ。");
}

void TestIdleSend() {
	Feeder f;
	f.Step({Stamp(1, 300), Text(1, 60, 200, 300, "static")}, 0);
	f.Step({Stamp(1, 300), Text(1, 60, 200, 300, "static")}, 999);
	CHECK(f.logs.empty());
	f.Step({Stamp(1, 300), Text(1, 60, 200, 300, "static")}, 1);
	CHECK(f.logs.size() == 1 && f.logs[0].reason == CommitReason::Idle);
	f.Step({Stamp(1, 300), Text(1, 60, 200, 300, "static")}, 5000);
	CHECK(f.logs.size() == 1);
}

void TestIdleIgnoresConfidenceOnlyUpdates() {
	Feeder f;
	f.Step({Text(1, 60, 200, 300, "stable", 0.6f)}, 0);
	f.Step({Text(1, 60, 200, 300, "stable", 0.7f)}, 400);
	f.Step({Text(1, 60, 200, 300, "stable", 0.8f)}, 400);
	f.Step({Text(1, 60, 200, 300, "stable", 0.9f)}, 300);
	CHECK(f.logs.size() == 1 && f.logs[0].text == "stable");
}

void TestIdleKeepsMissingOcrForRetry() {
	Feeder f;
	Item missing = Text(1, 60, 200, 300, "", 0);
	missing.ocr_ok = false;
	f.Step({Stamp(2, 300), missing}, 0);
	f.Step({Stamp(2, 300), missing}, 1500);
	CHECK(f.logs.empty());
	f.Step({Stamp(2, 300), Text(1, 60, 200, 300, "修復済み", 0.6f)}, 100);
	CHECK(f.logs.empty());
	f.Step({Stamp(2, 300), Text(1, 60, 200, 300, "修復済み", 0.6f)}, 1000);
	CHECK(f.logs.size() == 1 && f.logs[0].text == "修復済み");
}

void TestScrollingLogSendsStableRows() {
	Feeder f;
	// New rows keep arriving, but an older row whose text has not changed is already usable.
	for (int i = 0; i < 10; ++i) {
		std::vector<Item> items;
		for (int k = 0; k <= i; ++k) {
			const float yy = 620.0f - 20.0f * static_cast<float>(i - k);
			items.push_back(Text(static_cast<uint64_t>(k + 1), 10, 200, yy, "row"));
		}
		f.Step(items, 400);
	}
	CHECK(!f.logs.empty());
	CHECK(std::all_of(f.logs.begin(), f.logs.end(), [](const RawLogRecord& r) {
		return r.reason == CommitReason::Idle && r.text == "row";
	}));
}

void TestWrapMerge() {
	Feeder f;
	// With timestamps: second row has no timestamp and is indented.
	std::vector<Item> frame = {Stamp(1, 40), Text(1, 60, 390, 40, "山田 太郎の攻撃！"), Text(2, 17, 200, 60, "ミナに100ダメージ。"),
							   Stamp(3, 80), Text(3, 60, 200, 80, "次のログ。")};
	f.Step(frame); f.Finish();
	CHECK(f.logs.size() == 2);
	CHECK(f.logs[0].text == "山田 太郎の攻撃！ミナに100ダメージ。");
	CHECK(f.logs[1].text == "次のログ。");
	// The child row is linked to the parent and sent with it.
	CHECK(f.logs[0].row_ids.size() == 2 && f.logs[0].parent_row_id == 1);
	// Without timestamps: indentation decides.
	Feeder g;
	g.Step({Text(1, 10, 390, 40, "長いログ、"), Text(2, 17, 120, 60, "続き。"), Text(3, 10, 120, 80, "別ログ。")});
	g.Finish();
	CHECK(g.logs.size() == 2 && g.logs[0].text == "長いログ、続き。" && !g.logs[0].has_timestamp);
	bool amb = false; for (auto& n : g.logs[0].notes) amb |= n == "ambiguous_wrap";
	CHECK(!amb);
	// Indented after a complete short sentence: merged but flagged as ambiguous.
	Feeder h;
	h.Step({Text(1, 10, 100, 40, "完結。"), Text(2, 17, 100, 60, "字下げ")});
	h.Step({Text(1, 10, 100, 40, "完結。"), Text(2, 17, 100, 60, "字下げ")}, 1000);
	CHECK(h.logs.size() == 2 && h.logs[0].text == "完結。" && h.logs[1].text == "字下げ");
	CHECK(h.logs[1].uncertain && HasNote(h.logs[1], "standalone_after_terminal"));
	Feeder i;
	i.Step({Text(1, 10, 390, 40, "前の行"), Text(2, 17, 100, 100, "遠い続き")});
	i.Finish();
	CHECK(i.logs.size() == 2 && HasNote(i.logs[1], "distant_continuation"));
	Feeder j;
	j.Step({Text(1, 10, 390, 40, "Phyllo Lo@Atomosの攻撃⇒クリティカル！ゼレニ"),
		Text(2, 25, 60, 60, "アに"), Icon(ItemKind::IconPhys, 3, 60, 60),
		Text(4, 80, 190, 60, "16348ダメージ。")});
	j.Finish();
	CHECK(j.logs.size() == 1);
	CHECK(j.logs[0].text.find("ゼレニアに[PHYS]16348ダメージ。") != std::string::npos);
	Feeder k;
	k.Step({Text(1, 10, 390, 40, "Phyllo Lo@Atomosの攻撃⇒クリティカル！ゼレニ"),
		Text(2, 25, 60, 100, "アに"), Icon(ItemKind::IconPhys, 3, 60, 100),
		Text(4, 80, 190, 100, "16348ダメージ。")});
	k.Finish();
	CHECK(k.logs.size() == 1);
	CHECK(k.logs[0].text.find("16348") != std::string::npos);
	Feeder l;
	l.Step({Text(1, 10, 390, 40, "Yuu@Asuraの攻撃⇒ゼレニアに[PHYS]61547ダメージ。"),
		Text(2, 10, 390, 60, "Phyllo Lo@Atomosの攻撃⇒クリティカル！ゼレニ"),
		Text(3, 25, 60, 100, "アに"), Icon(ItemKind::IconPhys, 4, 60, 100),
		Text(5, 80, 190, 100, "16348ダメージ。")});
	l.Finish();
	CHECK(l.logs.size() == 2);
	CHECK(l.logs[0].text.find("61547") != std::string::npos && l.logs[0].text.find("16348") == std::string::npos);
	CHECK(l.logs[1].text.find("Phyllo Lo") != std::string::npos && l.logs[1].text.find("16348") != std::string::npos);
}

void TestParentIsAlwaysSentBeforeChild() {
	Feeder f;
	f.Step({Text(1, 10, 390, 40, "Calocen Rietiの「メイム」"), Text(2, 17, 120, 60, "ゼレニアに21827ダメージ。")});
	f.Step({Text(2, 17, 120, 20, "ゼレニアに21827ダメージ。")});
	f.Finish();
	CHECK(f.logs.size() == 1);
	CHECK(f.logs[0].text.find("Calocen Rieti") == 0);
	CHECK(f.logs[0].text.find("21827") > 0);
}

void TestSeparators() {
	Config c = Cfg(); c.segment_separator = " ";
	Feeder f(c);
	Item second = Text(2, 100, 150, 40, "B"); second.separator_before = std::string();
	f.Step({Text(1, 10, 90, 40, "A a"), second, Icon(ItemKind::IconMag, 0, 160, 40), Text(3, 180, 220, 40, "C")});
	f.Finish();
	CHECK(f.logs.size() == 1 && f.logs[0].text == "A aB [MAG] C");
	Feeder g; // OCR-split word stays intact by default
	g.Step({Text(1, 10, 50, 40, "ダメ"), Text(2, 52, 90, 40, "ージ"), Text(3, 92, 140, 40, "Ilb"), Text(4, 142, 180, 40, "erd")});
	g.Finish();
	CHECK(g.logs.size() == 1 && g.logs[0].text == "ダメージIlberd");
}

void TestGapDoesNotCountAsStability() {
	Feeder f;
	f.Step({Stamp(1, 300), Text(1, 60, 200, 300, "x。")}, 0);
	f.Step({Stamp(1, 300), Text(1, 60, 200, 300, "x。")}, 100);
	auto u = f.StepUnavailable(60000);
	CHECK(u.accepted && f.logs.empty());
	auto r = f.Step({Stamp(1, 300), Text(1, 60, 200, 300, "x。")}, 33);
	CHECK(f.logs.empty()); // gap must not fire dwell
	CHECK(!r.warnings.empty());
	f.Step({Stamp(1, 300), Text(1, 60, 200, 300, "x。")}, 900);
	CHECK(f.logs.empty());
	f.Step({Stamp(1, 300), Text(1, 60, 200, 300, "x。")}, 200);
	CHECK(f.logs.size() == 1 && f.logs[0].reason == CommitReason::Idle);
	CHECK(f.logs[0].uncertain && HasNote(f.logs[0], "detection_gap"));
	// Lost timing also excludes the gap.
	Feeder g;
	g.Step({Stamp(1, 300), Text(1, 60, 200, 300, "y")});
	g.Step({}); g.StepUnavailable(60000); g.Step({}, 10);
	CHECK(g.logs.empty());
}

void TestOrphanContinuation() {
	Feeder f;
	f.Step({Text(1, 17, 100, 40, "head unseen")});
	f.Finish();
	CHECK(f.logs.size() == 1 && f.logs[0].uncertain);
}

void TestUncertainty() {
	Feeder f;
	Item bad = Text(2, 100, 150, 40, "", 0.0f); bad.ocr_ok = false;
	f.Step({Text(1, 10, 90, 40, "abc", 0.2f), bad, Text(3, 10, 90, 80, "fine")});
	f.Finish();
	CHECK(f.logs.size() == 2);
	CHECK(f.logs[0].uncertain && f.logs[0].text == "abc[?]");
	CHECK(!f.logs[1].uncertain || f.logs[1].reason == CommitReason::Eof); // only EOF-related
	bool eofNote = false; for (auto& n : f.logs[1].notes) eofNote |= n == "eof_flush_possibly_incomplete";
	CHECK(eofNote);
}

void TestUntrackedRowsAreNeverCommitted() {
	Feeder f;
	auto r = f.Step({Text(0, 10, 90, 40, "no id")});
	CHECK(r.untracked_rows == 1);
	f.Finish();
	CHECK(f.logs.empty());
}

void TestMidScreenDisappearanceDoesNotSend() {
	Feeder f;
	f.Step({Stamp(1, 300), Text(1, 60, 200, 300, "vanishes")});
	f.Step({}); f.Step({});
	CHECK(f.logs.empty());
	f.Step({}, 600);
	CHECK(f.logs.empty()); // mid-screen: never sent by disappearance
	f.Finish();
	CHECK(f.logs.size() == 1 && f.logs[0].reason == CommitReason::Eof && f.logs[0].uncertain);
}

void TestProvisionalSend() {
	Feeder f;
	f.Step({Text(1, 10, 90, 40, "low", 0.60f)});
	f.Step({Text(1, 10, 90, 40, "low", 0.60f)}, 1000);
	CHECK(f.logs.size() == 1);
	CHECK(f.logs[0].status == RowStatus::Provisional);
	CHECK(f.logs[0].confidence > 0.59f && f.logs[0].confidence < 0.61f);
}

void TestChildAfterSend() {
	Feeder f;
	f.Step({Text(1, 10, 390, 40, "parent")});
	f.Step({Text(1, 10, 390, 40, "parent")}, 1000); // idle send
	CHECK(f.logs.size() == 1);
	// A continuation row appears below the already-sent parent: standalone + warning.
	f.Step({Text(1, 10, 390, 40, "parent"), Text(2, 17, 120, 60, "child")});
	f.Finish();
	CHECK(f.logs.size() == 2);
	CHECK(HasNote(f.logs[1], "child_after_send"));
	CHECK(f.logs[1].uncertain);
}

void TestNewIdPersistence() {
	Feeder f;
	f.Step({Text(1, 10, 200, 600, "a")}, 400);                             // frame 1: bottom = 600
	f.Step({Text(1, 10, 200, 580, "a"), Text(2, 10, 200, 600, "b")}, 400); // frame 2: id 2 pending
	f.Step({Text(1, 10, 200, 560, "a"), Text(2, 10, 200, 580, "b")}, 400); // frame 3: id 2 confirmed
	f.Step({Text(1, 10, 200, 540, "a"), Text(2, 10, 200, 560, "b")}, 400); // frame 4: still scrolling
	CHECK(f.logs.size() == 1 && f.logs[0].text == "a");
	// A one-frame false positive must not prevent a stable older row from being sent.
	Feeder g;
	g.Step({Text(1, 10, 200, 600, "a")}, 400);
	g.Step({Text(1, 10, 200, 580, "a"), Text(2, 10, 200, 600, "b")}, 400);
	g.Step({Text(1, 10, 200, 560, "a")}, 400);                             // id 2 gone: not confirmed
	CHECK(g.logs.empty());
	g.Step({Text(1, 10, 200, 540, "a")}, 400);
	CHECK(g.logs.size() == 1 && g.logs[0].reason == CommitReason::Idle);
}

void TestRowIdChangedFlagged() {
	Feeder f;
	f.Step({Text(1, 10, 90, 40, "a"), Text(2, 100, 150, 40, "b")});
	f.Step({Text(2, 10, 90, 40, "b"), Text(3, 100, 150, 40, "c")}); // leftmost id moved 1 -> 2
	f.Finish();
	CHECK(f.logs.size() == 1);
	CHECK(HasNote(f.logs[0], "row_id_changed"));
	CHECK(f.logs[0].uncertain);
}

void TestIconReuseDoesNotSpliceRows() {
	Feeder f;
	f.Step({Text(1, 60, 180, 40, "old action"), Icon(ItemKind::IconPhys, 99, 190, 40)});
	f.Step({Text(2, 60, 180, 40, "new action"), Icon(ItemKind::IconPhys, 99, 190, 40)});
	f.Finish();
	CHECK(f.logs.size() == 2);
	CHECK(f.logs[0].text != f.logs[1].text);
}

void TestDifferentDamageDoesNotOverwriteRow() {
	Feeder f;
	f.Step({Text(1, 60, 180, 40, "ゼレニアに31171ダメージ。")});
	f.Step({Text(1, 60, 180, 40, "ゼレニアに21827ダメージ。")});
	f.Finish();
	CHECK(f.logs.size() == 2);
	CHECK(f.logs[0].text.find("31171") != std::string::npos);
	CHECK(f.logs[1].text.find("21827") != std::string::npos);
}

void TestSendPayloadFields() {
	Config c = Cfg(); c.session_id = "sess-42";
	Feeder f(c);
	f.Step({Text(1, 10, 90, 40, "abc", 0.99f)}, 0);
	f.Step({Text(1, 10, 90, 40, "abc", 0.99f)}, 1000);
	CHECK(f.logs.size() == 1);
	const RawLogRecord& r = f.logs[0];
	CHECK(r.send_id == 1);
	CHECK(r.parent_row_id == 1);
	CHECK(r.session_id == "sess-42");
	CHECK(r.confidence > 0.98f);
	CHECK(r.status == RowStatus::Committed);
	CHECK(r.first_seen_ms == 0);
	CHECK(r.capture_time_ms == 1000);
	CHECK(r.frame_id == 2);
	CHECK(r.reason == CommitReason::Idle);
}

void TestPendingRowCount() {
	Feeder f;
	CHECK(f.p.pending_row_count() == 0);
	f.Step({Text(1, 10, 90, 40, "a")});
	CHECK(f.p.pending_row_count() == 1);
	f.Step({Text(1, 10, 90, 40, "a")}, 1000);
	CHECK(f.p.pending_row_count() == 0);
}

void TestFlushSendsPendingRowsAndKeepsPipelineUsable() {
	Feeder f;
	f.Step({Text(1, 10, 90, 40, "before")});
	FrameReport flushed = f.p.Flush();
	CHECK(flushed.accepted && flushed.logs.size() == 1);
	for (auto& log : flushed.logs) f.logs.push_back(log);
	CHECK(f.logs[0].reason == CommitReason::Eof);
	CHECK(f.p.pending_row_count() == 0);

	f.Step({Text(2, 10, 90, 40, "after")});
	f.Finish();
	CHECK(f.logs.size() == 2 && f.logs[1].text == "after");
}

void TestInputValidation() {
	Feeder f;
	f.Step({Text(1, 10, 90, 40, "x")});
	FrameInput bad; bad.frame_id = 1; bad.time_ms = 1000;
	CHECK(!f.p.ProcessFrame(bad).accepted);          // frame id not increasing
	bad.frame_id = 5; bad.time_ms = 0;
	CHECK(!f.p.ProcessFrame(bad).accepted);          // time backwards
	FrameInput gap; gap.frame_id = 6; gap.time_ms = 10000; gap.detection_available = false;
	auto r = f.p.ProcessFrame(gap);
	CHECK(r.accepted && r.logs.empty());             // failed detection does not age rows or fire dwell
	f.Finish();
	CHECK(f.logs.size() == 1);
	CHECK(!f.p.Finish().accepted);
	CHECK(!f.p.ProcessFrame(gap).accepted);
	Config c = Cfg(); c.line_height = 0;
	OfflineRowPipeline badCfg(c);
	CHECK(!badCfg.config_valid() && !badCfg.ProcessFrame(FrameInput{}).accepted);
}

void TestDuplicateIdFlagged() {
	Feeder f;
	f.Step({Text(7, 10, 90, 40, "one"), Text(7, 10, 90, 80, "two")});
	f.Finish();
	CHECK(!f.logs.empty());
	for (auto& l : f.logs) CHECK(l.uncertain);
}
}

int main() {
	TestRowBuildAndIcons();
	TestRowConfidenceExcludesIcons();
	TestRowIdIsLeftmost();
	TestConfidenceUpdateOnlyWhenHigher();
	TestThreeIdenticalCommits();
	TestScrollOffCommitsOnceAndDedups();
	TestBurstExitSendsUpwardMovingStandaloneRow();
	TestChildAtTopSendsMissingParent();
	TestIdleSend();
	TestIdleIgnoresConfidenceOnlyUpdates();
	TestIdleKeepsMissingOcrForRetry();
	TestScrollingLogSendsStableRows();
	TestMidScreenDisappearanceDoesNotSend();
	TestWrapMerge();
	TestParentIsAlwaysSentBeforeChild();
	TestSeparators();
	TestGapDoesNotCountAsStability();
	TestOrphanContinuation();
	TestUncertainty();
	TestUntrackedRowsAreNeverCommitted();
	TestProvisionalSend();
	TestChildAfterSend();
	TestNewIdPersistence();
	TestRowIdChangedFlagged();
	TestIconReuseDoesNotSpliceRows();
	TestDifferentDamageDoesNotOverwriteRow();
	TestSendPayloadFields();
	TestPendingRowCount();
	TestFlushSendsPendingRowsAndKeepsPipelineUsable();
	TestInputValidation();
	TestDuplicateIdFlagged();
	if (failures) { std::cerr << failures << " check(s) failed\n"; return 1; }
	std::cout << "Offline row tests passed\n";
	return 0;
}
