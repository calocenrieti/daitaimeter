#pragma once

// Model-independent tracking-id state (standard C++ only).
//
// Spec: dps_ocr_spec.md "トラッキング・行・送信の状態モデル（2026-12-22）" -> "トラッキング ID の状態".
//   - One entry per tracking id: best text + confidence + status.
//   - Icons and timestamps store their replacement token as text and the YOLO confidence.
//   - Only a strictly higher confidence overwrites text + confidence.
//   - At commit_confidence the entry becomes Committed. Committed entries are still re-OCR'd
//     every reocr_interval_frames (v1.1) and may still be improved by a higher confidence.
// This module does not detect or OCR; it only keeps the per-id best result.

#include <cstdint>
#include <string>
#include <vector>

namespace ocr::track {

enum class TrackStatus { Provisional = 0, Committed = 1 };

struct Config {
	float commit_confidence = 0.95f;    // at or above -> committed
	unsigned reocr_interval_frames = 5; // v1.1: re-OCR a committed track every N frames
};

// One OCR (or icon detection) result for a tracking id.
struct Observation {
	uint64_t track_id = 0;
	std::string text;      // OCR text, or the icon/timestamp replacement token
	float confidence = 0;  // OCR confidence, or the YOLO confidence for icons
	bool is_icon = false;
	uint64_t frame_id = 0;
};

struct Track {
	uint64_t track_id = 0;
	std::string text;
	float confidence = 0;
	TrackStatus status = TrackStatus::Provisional;
	bool is_icon = false;
	uint64_t first_seen_frame = 0;
	uint64_t last_update_frame = 0; // last time text/confidence changed
	uint64_t last_ocr_frame = 0;    // last time OCR ran for this id
	uint64_t last_seen_frame = 0;   // last time the id was observed at all
	unsigned observations = 0;
};

struct UpdateResult {
	bool created = false;
	bool updated = false;   // text/confidence changed
	bool committed = false; // became committed on this observation
	bool ignored = false;   // not higher than the stored confidence
};

class TrackStateStore {
public:
	explicit TrackStateStore(const Config& config);
	bool config_valid() const { return config_error_.empty(); }
	const std::string& config_error() const { return config_error_; }

	// Records an OCR/icon result. A higher confidence overwrites text + confidence.
	UpdateResult Apply(const Observation& obs);
	// Records that the id was seen without a new OCR result (keeps it alive for Prune).
	bool Touch(uint64_t track_id, uint64_t frame_id);

	const Track* Find(uint64_t track_id) const;
	// Provisional: every frame. Committed: every reocr_interval_frames. Unknown: true.
	bool ShouldReOcr(uint64_t track_id, uint64_t frame_id) const;
	// Drops tracks not seen for more than max_age_frames frames.
	void Prune(uint64_t frame_id, uint64_t max_age_frames);

	size_t size() const { return tracks_.size(); }
	const std::vector<Track>& tracks() const { return tracks_; }

private:
	Track* FindMutable(uint64_t track_id);

	Config cfg_;
	std::string config_error_;
	std::vector<Track> tracks_;
};

const char* ToString(TrackStatus status);

}
