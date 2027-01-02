#pragma once

// Battle-log pipeline: YOLO detections + OCR text -> RawLogRecord (standard C++ only).
//
// Stage order (each stage is independently tested):
//   1. model_ids.h       model class id -> ItemKind + replacement token
//   2. DetectionTracker  per-BBOX tracking ids; the row id is the leftmost one
//   3. track_state       best OCR text/confidence per tracking id, re-OCR policy
//   4. offline_rows      row grouping, provisional/committed/sent, send payload
//
// The pipeline never runs inference. A caller (video replay, the production capture loop)
// supplies detections and OCR text per frame, so the same code path serves offline evaluation
// and the live DLL.
//
// Spec: dps_ocr_spec.md "トラッキング・行・送信の状態モデル（2026-12-22）".

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "detection_tracker.h"
#include "offline_rows.h"
#include "track_state.h"

namespace ocr::log {

struct Config {
	offline::Config rows;
	track::Config tracks;
	tracking::Config tracker;

	float detection_threshold = 0.15f; // retain weak battle-log text boxes; parser rejects unrelated OCR
	float icon_threshold = 0.8f;       // icons need a higher YOLO confidence
	float dedup_iou = 0.8f;            // same-class boxes above this IoU are duplicates
	float ocr_accept_threshold = 0.5f; // parser filters weak OCR; retain it for re-OCR and row repair
	bool ocr_timestamp = false;        // timestamps are detected but not OCR'd by default
	// OCR text at or above this confidence is used as a tracking identity, which is what
	// separates a one-line scroll from a static log (see detection_tracker.h).
	float signature_confidence = 0.9f;

	// Capture geometry. 0 means "derive from the first usable frames".
	float frame_width = 0;
	float frame_height = 0;
	// Frames used to derive line_height/base_x before the geometry is frozen.
	unsigned geometry_frames = 5;
	// Tracks not seen for more than this many frames are dropped from track_state.
	unsigned track_max_age_frames = 30;
};

// One detection for one frame. `text`/`text_confidence` are filled for OCR targets only.
struct Detection {
	int class_id = 0;
	float x1 = 0, y1 = 0, x2 = 0, y2 = 0;
	float confidence = 0;
	std::string text;
	float text_confidence = 0;
};

struct FrameInput {
	uint64_t frame_id = 0;
	uint64_t time_ms = 0;
	bool detection_available = true;
	std::vector<Detection> detections;
};

struct FrameOutput {
	offline::FrameReport report;
	std::vector<Detection> yolo_candidates;          // valid detector candidates, including below-threshold ones
	std::vector<tracking::TrackedDetection> tracked; // after filtering, dedup and tracking
	std::vector<offline::Item> items;                // OCR and tracking results supplied to rows
	float line_height = 0;
	float base_x = 0;
	float scroll = 0;
	unsigned dropped_low_confidence = 0;
	unsigned dropped_duplicate = 0;
	unsigned dropped_unknown_class = 0;
	unsigned dropped_invalid_box = 0;
	// Detections held back because the geometry was still being derived. They are replayed as
	// soon as it is ready, so this is a delay, not a loss.
	unsigned buffered_warmup = 0;
	uint64_t detector_input_hash = 0;
};

class LogPipeline {
public:
	explicit LogPipeline(const Config& config);
	bool config_valid() const { return config_error_.empty(); }
	const std::string& config_error() const { return config_error_; }

	// frame_id must increase and time_ms must not decrease; otherwise the frame is rejected
	// and no state changes (see offline::FrameReport::accepted).
	FrameOutput ProcessFrame(const FrameInput& frame);
	// Sends every pending row with reason Eof but keeps the pipeline usable.
	FrameOutput Flush();
	// End of input: sends every pending row with reason Eof. Terminal.
	FrameOutput Finish();

	const track::TrackStateStore& tracks() const { return tracks_; }
	size_t pending_row_count() const { return rows_ ? rows_->pending_row_count() : 0; }
	bool geometry_ready() const { return geometry_ready_; }

private:
	// One frame's filtered detections, held until the geometry is known.
	struct PendingFrame {
		uint64_t frame_id = 0;
		uint64_t time_ms = 0;
		std::vector<Detection> detections;
	};

	void UpdateGeometry(const std::vector<Detection>& detections);
	void RunFrame(uint64_t frame_id, uint64_t time_ms, const std::vector<Detection>& detections,
		FrameOutput& out, bool report_details);
	offline::Item BuildItem(const tracking::TrackedDetection& tracked, const Detection& source,
		uint64_t frame_id);

	Config cfg_;
	std::string config_error_;
	tracking::DetectionTracker tracker_;
	track::TrackStateStore tracks_;
	std::optional<offline::OfflineRowPipeline> rows_;
	std::vector<PendingFrame> warmup_;

	std::vector<float> geometry_heights_;
	std::vector<float> geometry_lefts_;
	unsigned geometry_frame_count_ = 0;
	float line_height_ = 0;
	float base_x_ = 0;
	float window_width_ = 0;
	bool geometry_ready_ = false;
};

}