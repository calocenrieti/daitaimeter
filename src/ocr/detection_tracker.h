#pragma once

// Per-BBOX tracking ids for the battle-log pipeline (standard C++ only).
//
// The 2026-12-22 model needs a stable id per detected rectangle: the row id is the leftmost
// BBOX's tracking id, and rows are de-duplicated by id overlap. line_tracker tracks whole
// lines, so it cannot supply this. This tracker works on raw detections and is deliberately
// model-independent: it only sees class ids and boxes.
//
// Matching is position based, not appearance based. The log scrolls vertically, so a
// detection is matched to a previous track with the same class, the same horizontal extent,
// and a y shift equal to the frame's dominant scroll. Icons repeat identically across rows,
// so appearance signatures would be ambiguous; position is the reliable signal here.
//
// The horizontal extent has to be matched tightly. Rows are only one line apart, so a loose
// overlap test lets the row below pass as the row above, which is exactly the ambiguity that
// makes a one-line scroll look like a static log.
//
// Position alone still cannot resolve a scroll of exactly one line: the top row's track and
// the row below it are both consistent with the same shift. `Detection::signature` breaks
// that tie. The caller sets it to a hash of a *reliable* identity (for text segments, the OCR
// text when its confidence is high) and leaves it 0 when no reliable identity exists. Two
// non-zero, different signatures cannot match because doing so splices unrelated log rows
// during fast scrolling.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace ocr::tracking {

struct Detection {
	int class_id = 0;
	float x1 = 0, y1 = 0, x2 = 0, y2 = 0;
	float confidence = 0;
	// Optional identity hash (0 = unknown). Two non-zero, different signatures never match.
	uint64_t signature = 0;
};

struct TrackedDetection {
	uint64_t id = 0;
	Detection detection;
	bool is_new = false;
};

struct Config {
	// A pair is a candidate only when its y shift is within this many pixels of the frame's
	// dominant scroll.
	float scroll_tolerance = 5.0f;
	// How far the scroll search looks, in line heights. Raid-wide burst output can move six or
	// more rows between 15fps captures; OCR signatures keep this wider window from reusing IDs
	// for unrelated text.
	float max_scroll_lines = 12.0f;
	// Horizontal centre shift allowed for the same track (pixels).
	float max_x_shift = 10.0f;
	// Minimum horizontal overlap ratio (intersection / min width) for the same track.
	float min_x_overlap = 0.8f;
	// Maximum relative width difference for the same track. A text segment keeps its width
	// between frames; a different segment on the adjacent row usually does not.
	float max_width_ratio = 0.35f;
	// A track unseen for more than this many frames is dropped.
	unsigned max_missing_frames = 2;
};

class DetectionTracker {
public:
	explicit DetectionTracker(const Config& config = {});

	// Returns one entry per input detection, in input order. `line_height` bounds the scroll
	// search window; pass 0 to use a fixed window.
	std::vector<TrackedDetection> Update(const std::vector<Detection>& detections, float line_height);
	void Reset();

	size_t track_count() const { return tracks_.size(); }
	// Dominant vertical shift estimated for the last Update (negative = content moved up).
	float last_scroll() const { return last_scroll_; }

private:
	struct Track {
		uint64_t id = 0;
		Detection detection;
		unsigned missing = 0;
	};

	void AgeAndDrop();
	float EstimateScroll(const std::vector<Detection>& detections, float line_height) const;

	Config cfg_;
	std::vector<Track> tracks_;
	uint64_t next_id_ = 1;
	float last_scroll_ = 0;
	bool has_previous_ = false;
};

}
