// Battle-log pipeline tests (model ids -> tracking -> track_state -> offline_rows).
// Source is UTF-8: compile with MSVC /utf-8.
#include "../ocr/log_pipeline.h"
#include "../ocr/model_ids.h"

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

using namespace ocr;
using namespace ocr::log;

namespace {
int failures = 0;
#define CHECK(cond) do { if (!(cond)) { ++failures; std::cerr << "FAIL line " << __LINE__ << ": " #cond "\n"; } } while (0)

constexpr float kLineHeight = 20.0f;
constexpr float kBaseX = 10.0f;

Detection Text(float x1, float y1, float x2, float y2, float conf, const std::string& text,
	float text_conf) {
	Detection d;
	d.class_id = 0;
	d.x1 = x1;
	d.y1 = y1;
	d.x2 = x2;
	d.y2 = y2;
	d.confidence = conf;
	d.text = text;
	d.text_confidence = text_conf;
	return d;
}

Detection Icon(int cls, float x1, float y1, float x2, float y2, float conf = 0.95f) {
	Detection d;
	d.class_id = cls;
	d.x1 = x1;
	d.y1 = y1;
	d.x2 = x2;
	d.y2 = y2;
	d.confidence = conf;
	return d;
}

// One log row: text at x=10..200 plus a phys icon at x=205..220.
void AddRow(std::vector<Detection>& out, float y, const std::string& text,
	float text_conf = 0.99f) {
	out.push_back(Text(kBaseX, y, 200, y + kLineHeight, 0.95f, text, text_conf));
	out.push_back(Icon(1, 205, y + 2, 220, y + kLineHeight - 2));
}

// `count` rows starting at `first_index`, top edge at `top`.
std::vector<Detection> Rows(int count, int first_index = 0, float top = 0) {
	std::vector<Detection> out;
	for (int i = 0; i < count; ++i) {
		AddRow(out, top + i * kLineHeight, "line" + std::to_string(first_index + i));
	}
	return out;
}

// Explicit geometry: rows are produced from the first frame, which keeps the tests focused on
// the state machine rather than on the geometry warm-up.
Config MakeConfig() {
	Config c;
	c.rows.session_id = "test";
	c.rows.idle_send_ms = 1000000; // idle send off unless a test enables it
	c.rows.line_height = kLineHeight;
	c.rows.window_width = 400;
	c.rows.base_x = kBaseX;
	c.geometry_frames = 1;
	c.frame_width = 400;
	return c;
}

// Geometry derived from the detections themselves.
Config MakeDerivedConfig() {
	Config c = MakeConfig();
	c.rows.line_height = 0;
	c.rows.base_x = 0;
	return c;
}

FrameInput Frame(uint64_t id, uint64_t time_ms, std::vector<Detection> detections) {
	FrameInput f;
	f.frame_id = id;
	f.time_ms = time_ms;
	f.detections = std::move(detections);
	return f;
}

void TestConfigValidation() {
	LogPipeline ok(MakeConfig());
	CHECK(ok.config_valid());

	Config no_width = MakeConfig();
	no_width.rows.line_height = kLineHeight;
	no_width.rows.window_width = 0;
	LogPipeline bad_rows(no_width);
	CHECK(!bad_rows.config_valid());
	CHECK(!bad_rows.config_error().empty());

	Config bad_tracks = MakeConfig();
	bad_tracks.tracks.commit_confidence = 0;
	LogPipeline bad_track_state(bad_tracks);
	CHECK(!bad_track_state.config_valid());

	// An invalid pipeline rejects frames instead of guessing.
	FrameOutput out = bad_rows.ProcessFrame(Frame(1, 0, Rows(5)));
	CHECK(!out.report.accepted);
	CHECK(!out.report.error.empty());
}

void TestGeometryDerivation() {
	LogPipeline p(MakeDerivedConfig());
	CHECK(!p.geometry_ready());
	FrameOutput out = p.ProcessFrame(Frame(1, 0, Rows(5)));
	CHECK(p.geometry_ready());
	CHECK(out.report.accepted);
	CHECK(std::fabs(out.line_height - kLineHeight) < 0.01f);
	CHECK(std::fabs(out.base_x - kBaseX) < 0.01f);
	CHECK(p.pending_row_count() == 5);
}

void TestPunctuationOnlyOcrChangeKeepsTrackingId() {
	LogPipeline p(MakeConfig());
	const auto first = p.ProcessFrame(Frame(1, 0, {Text(10, 40, 200, 60, 0.95f,
		"6138ダメージ", 0.99f)}));
	const auto second = p.ProcessFrame(Frame(2, 100, {Text(10, 40, 200, 60, 0.95f,
		"6138ダメージ。", 0.99f)}));
	CHECK(first.tracked.size() == 1 && second.tracked.size() == 1);
	CHECK(first.tracked[0].id == second.tracked[0].id);

	LogPipeline q(MakeConfig());
	const auto critical1 = q.ProcessFrame(Frame(1, 0, {Text(10, 40, 400, 60, 0.95f,
		"クリティカル＆ダイレクトヒット！ ヒッポカムポス", 0.99f)}));
	const auto critical2 = q.ProcessFrame(Frame(2, 100, {Text(10, 40, 400, 60, 0.95f,
		"クリティカル&ダイレクトヒット!ヒッポカムポス", 0.99f)}));
	CHECK(critical1.tracked.size() == 1 && critical2.tracked.size() == 1);
	CHECK(critical1.tracked[0].id == critical2.tracked[0].id);
}

void TestExplicitGeometrySkipsWarmup() {
	LogPipeline p(MakeConfig());
	CHECK(p.geometry_ready());
	FrameOutput out = p.ProcessFrame(Frame(1, 0, Rows(3)));
	CHECK(p.pending_row_count() == 3);
	CHECK(out.items.size() == 6);
}

void TestStaticLogCommitsAndSendsAtEof() {
	LogPipeline p(MakeConfig());
	for (uint64_t i = 1; i <= 3; ++i) {
		FrameOutput out = p.ProcessFrame(Frame(i, (i - 1) * 100, Rows(5)));
		CHECK(out.report.accepted);
		CHECK(out.report.logs.empty());
	}
	CHECK(p.pending_row_count() == 5);

	FrameOutput fin = p.Finish();
	CHECK(fin.report.logs.size() == 5);
	for (size_t i = 0; i < fin.report.logs.size(); ++i) {
		const offline::RawLogRecord& rec = fin.report.logs[i];
		CHECK(rec.send_id == i + 1);
		CHECK(rec.reason == offline::CommitReason::Eof);
		CHECK(rec.status == offline::RowStatus::Committed);
		CHECK(rec.text == "line" + std::to_string(i) + "[PHYS]");
		CHECK(rec.session_id == "test");
		CHECK(rec.damage_type == 1);
		CHECK(!rec.has_timestamp);
		CHECK(rec.uncertain); // eof flush is never proof of completeness
		CHECK(rec.row_ids.size() == 1);
	}
}

void TestScrollOffSends() {
	LogPipeline p(MakeConfig());
	for (uint64_t i = 1; i <= 3; ++i) p.ProcessFrame(Frame(i, (i - 1) * 100, Rows(5)));

	FrameOutput f4 = p.ProcessFrame(Frame(4, 300, Rows(5, 1)));
	CHECK(f4.report.logs.empty()); // missing 1 of exit_grace_frames 2
	FrameOutput f5 = p.ProcessFrame(Frame(5, 400, Rows(5, 2)));
	CHECK(f5.report.logs.size() == 1);
	const offline::RawLogRecord& rec = f5.report.logs[0];
	CHECK(rec.reason == offline::CommitReason::ScrolledOff);
	CHECK(rec.text == "line0[PHYS]");
	CHECK(rec.status == offline::RowStatus::Committed);
	CHECK(rec.uncertain);
	CHECK(rec.damage_type == 1);
}

void TestIdleSend() {
	Config cfg = MakeConfig();
	cfg.rows.idle_send_ms = 1000;
	LogPipeline p(cfg);
	FrameOutput out;
	for (uint64_t i = 1; i <= 11; ++i) out = p.ProcessFrame(Frame(i, (i - 1) * 100, Rows(5)));
	CHECK(out.report.logs.size() == 5);
	for (const offline::RawLogRecord& rec : out.report.logs) {
		CHECK(rec.reason == offline::CommitReason::Idle);
		CHECK(rec.status == offline::RowStatus::Committed);
	}
}

void TestTimestampIsFlaggedButNotInText() {
	LogPipeline p(MakeConfig());
	std::vector<Detection> frame;
	frame.push_back(Icon(9, 10, 0, 50, kLineHeight)); // timestamp, leftmost -> row id
	frame.push_back(Text(60, 0, 200, kLineHeight, 0.95f, "line0", 0.99f));
	frame.push_back(Icon(1, 205, 2, 220, kLineHeight - 2));
	p.ProcessFrame(Frame(1, 0, frame));
	FrameOutput fin = p.Finish();
	CHECK(fin.report.logs.size() == 1);
	CHECK(fin.report.logs[0].has_timestamp);
	CHECK(fin.report.logs[0].text == "line0[PHYS]");
}

void TestIconTokens() {
	LogPipeline p(MakeConfig());
	std::vector<Detection> frame;
	frame.push_back(Text(kBaseX, 0, 100, kLineHeight, 0.95f, "x", 0.99f));
	const int classes[] = {1, 2, 3, 4, 5, 6, 7, 8, 10};
	float x = 105;
	for (const int cls : classes) {
		frame.push_back(Icon(cls, x, 2, x + 15, kLineHeight - 2));
		x += 20;
	}
	p.ProcessFrame(Frame(1, 0, frame));
	FrameOutput fin = p.Finish();
	CHECK(fin.report.logs.size() == 1);
	CHECK(fin.report.logs[0].text ==
		"x[PHYS][MAG][SPEC]@[BUFF][DEBUFF][POP]\xE2\x87\x92[HQ]");
	CHECK(fin.report.logs[0].damage_type == -1); // several attack icons: not a single type
}

void TestFiltering() {
	LogPipeline p(MakeConfig());
	std::vector<Detection> frame = Rows(5);
	frame.push_back(Text(kBaseX, 200, 200, 220, 0.10f, "weak", 0.99f));   // below threshold
	frame.push_back(Text(kBaseX, 240, 200, 260, 0.95f, "dup", 0.99f));    // duplicate pair
	frame.push_back(Text(kBaseX, 240, 200, 260, 0.90f, "dup", 0.99f));
	frame.push_back(Text(kBaseX, 280, 200, 300, 0.95f, "unknown", 0.99f));
	frame.back().class_id = 11;                                           // not a model class
	frame.push_back(Text(200, 320, kBaseX, 340, 0.95f, "inverted", 0.99f)); // x2 < x1
	FrameOutput out = p.ProcessFrame(Frame(1, 0, frame));
	CHECK(out.dropped_low_confidence == 1);
	CHECK(out.dropped_duplicate == 1);
	CHECK(out.dropped_unknown_class == 1);
	CHECK(out.dropped_invalid_box == 1);
	CHECK(out.tracked.size() == 11); // 5 rows (10 boxes) + one surviving duplicate
}

void TestOcrImprovesText() {
	LogPipeline p(MakeConfig());
	std::vector<Detection> first;
	AddRow(first, 0, "abc", 0.75f);
	p.ProcessFrame(Frame(1, 0, first));
	std::vector<Detection> second;
	AddRow(second, 0, "abcd", 0.95f);
	p.ProcessFrame(Frame(2, 100, second));
	FrameOutput fin = p.Finish();
	CHECK(fin.report.logs.size() == 1);
	CHECK(fin.report.logs[0].text == "abcd[PHYS]");
}

void TestDetectionUnavailable() {
	LogPipeline p(MakeConfig());
	p.ProcessFrame(Frame(1, 0, Rows(5)));
	FrameInput gap;
	gap.frame_id = 2;
	gap.time_ms = 100;
	gap.detection_available = false;
	FrameOutput gapped = p.ProcessFrame(gap);
	CHECK(gapped.report.accepted);
	CHECK(gapped.report.warnings.size() == 1);
	CHECK(gapped.report.warnings[0] == "detection_unavailable: rows not aged");
	CHECK(p.pending_row_count() == 5); // rows are not aged during a gap

	FrameOutput recovered = p.ProcessFrame(Frame(3, 200, Rows(5)));
	CHECK(recovered.report.accepted);
	bool saw_recovery = false;
	for (const std::string& w : recovered.report.warnings)
		if (w == "detection_gap_recovered") saw_recovery = true;
	CHECK(saw_recovery);
}

void TestFrameOrderRejected() {
	LogPipeline p(MakeConfig());
	p.ProcessFrame(Frame(2, 100, Rows(5)));
	FrameOutput same = p.ProcessFrame(Frame(2, 200, Rows(5)));
	CHECK(!same.report.accepted);
	CHECK(same.report.error == "frame_id not increasing");
	FrameOutput backwards = p.ProcessFrame(Frame(3, 50, Rows(5)));
	CHECK(!backwards.report.accepted);
	CHECK(backwards.report.error == "time_ms went backwards");
}

void TestFinishIsTerminal() {
	LogPipeline p(MakeConfig());
	p.ProcessFrame(Frame(1, 0, Rows(2)));
	CHECK(p.Finish().report.logs.size() == 2);
	FrameOutput again = p.Finish();
	CHECK(!again.report.accepted);
	CHECK(again.report.error == "pipeline already finished");
}

void TestWrapJoinsChildRows() {
	LogPipeline p(MakeConfig());
	std::vector<Detection> frame;
	AddRow(frame, 0, "parent");
	// A continuation row is indented past base_x + indent_margin, so it joins the row above.
	frame.push_back(Text(17, kLineHeight, 200, 2 * kLineHeight, 0.95f, "child", 0.99f));
	frame.push_back(Icon(1, 205, kLineHeight + 2, 220, 2 * kLineHeight - 2));
	p.ProcessFrame(Frame(1, 0, frame));
	CHECK(p.pending_row_count() == 2);
	FrameOutput fin = p.Finish();
	CHECK(fin.report.logs.size() == 1);
	CHECK(fin.report.logs[0].text == "parent[PHYS]child[PHYS]");
	CHECK(fin.report.logs[0].row_ids.size() == 2);
}

void TestModelIdsCoverEveryClass() {
	// The pipeline must accept every class the model can emit.
	for (int id = 0; id < model::kClassCount; ++id) {
		CHECK(model::Find(id) != nullptr);
		offline::ItemKind kind = offline::ItemKind::TextSegment;
		CHECK(model::ToItemKind(id, kind));
		CHECK(static_cast<int>(kind) == id);
	}
}
}

int main() {
	TestConfigValidation();
	TestGeometryDerivation();
	TestPunctuationOnlyOcrChangeKeepsTrackingId();
	TestExplicitGeometrySkipsWarmup();
	TestStaticLogCommitsAndSendsAtEof();
	TestScrollOffSends();
	TestIdleSend();
	TestTimestampIsFlaggedButNotInText();
	TestIconTokens();
	TestFiltering();
	TestOcrImprovesText();
	TestDetectionUnavailable();
	TestFrameOrderRejected();
	TestFinishIsTerminal();
	TestWrapJoinsChildRows();
	TestModelIdsCoverEveryClass();
	if (failures) { std::cerr << failures << " check(s) failed\n"; return 1; }
	std::cout << "Log pipeline tests passed\n";
	return 0;
}