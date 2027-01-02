#pragma once

// Model-independent offline row builder / battle-log sender (standard C++ only).
//
// INPUT BOUNDARY: this core consumes *provisional* detections + OCR text supplied by a
// caller (a test, a JSON replay, a heuristic tracker...). It is NOT a YOLO tracker.
// `Item::provisional_id` is an opaque caller-assigned identity (0 = none). It must NOT be
// presented as a real YOLO/TextTrack id. All de-duplication here is only as good as that
// id's stability; rows without any id are never sent (counted as untracked).
//
// Spec: dps_ocr_spec.md "トラッキング・行・送信の状態モデル（2026-12-22）".
//   - Row id = leftmost BBOX tracking id (fallback: keep the id on an id-ratio match).
//   - Row confidence = min text_segment confidence (icons and timestamp excluded).
//   - Row status: provisional -> committed -> sent (provisional -> sent is allowed).
//   - Update only when the new row confidence is higher; structural changes rebuild text.
//   - Commit at commit_confidence, or after commit_observations identical results.
//   - Send only parent rows: parent scrolled off the top, or no new tracking id for
//     idle_send_ms, or end of input. Mid-screen disappearance never sends.
//   - Sending concatenates the children and marks parent + children sent with a send id.
// The parser (C#) is out of scope; RawLogRecord only carries text and flags.

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace ocr::offline {

// Values match model/best_fp16.onnx class ids 1:1 (see ocr/model_ids.h). Keep them in sync:
// the pipeline converts model ids through model_ids.h, never by a raw static_cast.
enum class ItemKind {
	TextSegment = 0, IconPhys = 1, IconMag = 2, IconSpec = 3,
	IconServer = 4, IconBuff = 5, IconDebuff = 6, IconPop = 7,
	IconArrow = 8, Timestamp = 9, IconHq = 10
};

struct Rect { float x1 = 0, y1 = 0, x2 = 0, y2 = 0; };

// One provisional detection (+ OCR result for text segments). Icons and text_segments are
// always separate rectangles.
struct Item {
	ItemKind kind = ItemKind::TextSegment;
	Rect box;
	std::string text;          // UTF-8, TextSegment (and optionally Timestamp) only
	float confidence = 0;      // OCR confidence for text; ignored for icons
	float detection_confidence = 0; // YOLO confidence
	bool ocr_ok = true;        // false: OCR failed / not available -> uncertain
	unsigned observations = 0; // OCR observations retained by the track state
	uint64_t provisional_id = 0;
	// Overrides Config::segment_separator between the previous item and this one (e.g. " ").
	std::optional<std::string> separator_before;
};

struct FrameInput {
	uint64_t frame_id = 0;
	uint64_t time_ms = 0;
	bool detection_available = true; // false: capture/detection failed; no state is aged
	std::vector<Item> items;
};

struct Config {
	float line_height = 0;           // required > 0
	float window_width = 0;          // required > 0
	float base_x = 0;                // left edge of a fresh log
	float indent_margin = 4;
	// A wrapped row is indented, but only slightly. A row whose leftmost item sits further right
	// than this has lost its leading text segment, and joining it to the row above would merge
	// two separate log entries, so it is treated as a fresh log instead.
	float max_indent = 12;
	float viewport_top = 0;
	float exit_zone_lines = 1.5f;    // row whose top is within this many lines of the top counts as scrolled off
	float burst_exit_lines = 10.0f;  // upward-moving rows may jump over the strict exit zone
	float min_confidence = 0.5f;     // below -> uncertain
	float commit_confidence = 0.95f; // row/track confidence at or above -> committed
	unsigned commit_observations = 3; // identical results in a row -> committed (v1.1 rule)
	float id_match_ratio = 0.5f;     // |shared ids| / max(|cur|,|last|) needed to be the same row
	unsigned exit_grace_frames = 2;  // missing frames before a row is considered gone
	uint64_t idle_send_ms = 1000;    // no new tracking id for this long -> send visible parents
	unsigned new_id_persist_frames = 2; // a new bottom id must persist this many frames to count
	uint64_t committed_retention_ms = 60000; // memory of sent rows (reappearance guard)
	std::string wrap_joiner = "";    // between wrapped rows; "" suits Japanese
	// Inserted between items of a row. Default is none: OCR text is concatenated verbatim so Japanese
	// and split words are not corrupted; original spaces inside item text are kept.
	std::string segment_separator = "";
	std::string session_id;          // echoed in every send payload
};

enum class RowStatus { Provisional = 0, Committed = 1, Sent = 2 };

enum class CommitReason { ScrolledOff, Idle, Eof };

struct OcrDiagnostic {
	ItemKind kind = ItemKind::TextSegment;
	Rect box;
	std::string text;
	uint64_t tracking_id = 0;
	float detection_confidence = 0;
	float ocr_confidence = 0;
	bool ocr_ok = true;
	unsigned observations = 0;
};

struct RawLogRecord {
	uint64_t send_id = 0;
	uint64_t frame_id = 0;         // frame at which it was sent
	uint64_t capture_time_ms = 0;
	uint64_t first_seen_ms = 0;
	std::string text;
	bool has_timestamp = false;
	int damage_type = -1;          // icon class id (1..3) if exactly one attack icon kind, else -1 (unknown)
	CommitReason reason = CommitReason::ScrolledOff;
	bool uncertain = false;        // text or boundaries may be wrong; see notes
	std::vector<std::string> notes;
	std::vector<uint64_t> row_ids;
	uint64_t parent_row_id = 0;
	float confidence = 0;
	RowStatus status = RowStatus::Provisional;
	std::string session_id;
	std::string diagnostic_json;
	std::vector<OcrDiagnostic> diagnostics;
};

struct FrameReport {
	bool accepted = false;
	std::string error;                   // set when !accepted
	std::vector<RawLogRecord> logs;
	unsigned untracked_rows = 0;         // rows with no provisional id: ignored, never sent
	unsigned reappeared_sent = 0;        // sent rows seen again: suppressed
	std::vector<std::string> warnings; // includes "detection_gap_recovered" on the first frame after an unavailable one
};

class OfflineRowPipeline {
public:
	explicit OfflineRowPipeline(const Config& config);
	bool config_valid() const { return config_error_.empty(); }
	const std::string& config_error() const { return config_error_; }

	// frame_id must increase and time_ms must not decrease; otherwise the frame is rejected
	// and no state changes.
	FrameReport ProcessFrame(const FrameInput& frame);
	// Sends every pending row with reason Eof but keeps the pipeline usable.
	FrameReport Flush();
	// End of input: sends every pending row with reason Eof. Terminal.
	FrameReport Finish();

	size_t pending_row_count() const;

private:
	struct Row {
		uint64_t row_id = 0;
		std::vector<uint64_t> last_ids, all_ids;
		std::vector<uint64_t> last_match_ids, all_match_ids;
		std::string text;
		float confidence = 0;          // min text_segment confidence (icons/timestamp excluded)
		RowStatus status = RowStatus::Provisional;
		uint64_t parent_row_id = 0;    // 0 = standalone
		uint64_t send_id = 0;          // 0 = not sent
		float x1 = 0, x2 = 0, y_top = 0, y_center = 0;
		bool has_timestamp = false, has_text_segment = false;
		bool uncertain = false, ambiguous_match = false;
		unsigned attack_mask = 0; // bit0 phys, bit1 mag, bit2 spec
		std::vector<std::string> notes;
		uint64_t first_seen = 0, last_update = 0, last_seen = 0;
		bool visible = false;
		bool moved_up = false;
		unsigned missing = 0;
		unsigned identical_count = 0;
		std::string last_text;
		std::vector<OcrDiagnostic> diagnostics;
	};
	void Send(FrameReport& report, uint64_t frame_id, uint64_t time_ms, bool eof);
	Row* FindRow(uint64_t row_id);
	const Row* FindRow(uint64_t row_id) const;

	Config cfg_;
	std::string config_error_;
	std::vector<Row> rows_; // top-to-bottom, oldest first
	uint64_t next_send_id_ = 1;
	uint64_t next_fallback_row_id_ = 1ULL << 63; // used when a leftmost id is already taken
	bool has_frame_ = false, finished_ = false, gap_pending_ = false;
	uint64_t last_frame_id_ = 0, last_time_ms_ = 0, last_available_ms_ = 0;
	uint64_t last_new_id_time_ = 0;      // last time a new bottom tracking id was confirmed
	float previous_bottom_center_ = 0;   // bottom-most visible row center of the previous frame
	bool has_previous_bottom_ = false;
	// row_id -> frame_id when a new bottom row was first seen (2-frame persistence guard).
	std::vector<std::pair<uint64_t, uint64_t>> pending_bottom_ids_;
};

const char* ToString(CommitReason reason);
const char* ToString(RowStatus status);

}
