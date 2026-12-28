#include "detection_tracker.h"

#include <algorithm>
#include <cmath>

namespace ocr::tracking {

namespace {

float CenterX(const Detection& d) { return (d.x1 + d.x2) * 0.5f; }
float CenterY(const Detection& d) { return (d.y1 + d.y2) * 0.5f; }

float XOverlapRatio(const Detection& a, const Detection& b) {
	const float left = std::max(a.x1, b.x1);
	const float right = std::min(a.x2, b.x2);
	const float inter = right - left;
	if (inter <= 0) return 0;
	const float min_width = std::min(a.x2 - a.x1, b.x2 - b.x1);
	if (min_width <= 0) return 0;
	return inter / min_width;
}

// Relative width difference, 0 for identical widths and 1 for a degenerate pair.
float WidthRatio(const Detection& a, const Detection& b) {
	const float wa = a.x2 - a.x1;
	const float wb = b.x2 - b.x1;
	const float widest = std::max(wa, wb);
	if (widest <= 0) return 1;
	return std::fabs(wa - wb) / widest;
}

}

// Dominant vertical shift between the previous frame and this one. A static log yields 0,
// which is the correct answer for a paused log.
//
// A one-line scroll is geometrically indistinguishable from a static log: every row fits the
// row below it just as well as itself, and the static interpretation wins on count. The OCR
// signature breaks that tie, so it is tried first. It is noisy though, so when it yields no
// consensus the estimate falls back to pure geometry.
float DetectionTracker::EstimateScroll(const std::vector<Detection>& detections,
	float line_height) const {
	const float window = line_height > 0 ? line_height * cfg_.max_scroll_lines : 40.0f;
	const bool passes[2] = {true, false};
	for (const bool use_signature : passes) {
		std::vector<float> shifts;
		shifts.reserve(tracks_.size());
		for (const Track& t : tracks_) {
			for (const Detection& d : detections) {
				if (d.class_id != t.detection.class_id) continue;
				if (XOverlapRatio(t.detection, d) < cfg_.min_x_overlap) continue;
				if (WidthRatio(t.detection, d) > cfg_.max_width_ratio) continue;
				if (use_signature && t.detection.signature != 0 && d.signature != 0 &&
					t.detection.signature != d.signature) continue;
				const float dy = CenterY(d) - CenterY(t.detection);
				if (std::fabs(dy) <= window) shifts.push_back(dy);
			}
		}
		if (shifts.empty()) continue;
		std::sort(shifts.begin(), shifts.end());
		// Densest 6 px cluster; a single pair is not enough evidence of a scroll.
		size_t best_start = 0, best_count = 0;
		for (size_t i = 0; i < shifts.size(); ++i) {
			size_t j = i;
			while (j < shifts.size() && shifts[j] - shifts[i] <= 6.0f) ++j;
			if (j - i > best_count) {
				best_count = j - i;
				best_start = i;
			}
		}
		if (best_count >= 2) return shifts[best_start + best_count / 2];
	}
	return 0;
}

DetectionTracker::DetectionTracker(const Config& config) : cfg_(config) {}

void DetectionTracker::Reset() {
	tracks_.clear();
	next_id_ = 1;
	last_scroll_ = 0;
	has_previous_ = false;
}

void DetectionTracker::AgeAndDrop() {
	for (Track& t : tracks_) ++t.missing;
	tracks_.erase(std::remove_if(tracks_.begin(), tracks_.end(),
		[this](const Track& t) { return t.missing > cfg_.max_missing_frames; }), tracks_.end());
}

std::vector<TrackedDetection> DetectionTracker::Update(const std::vector<Detection>& detections,
	float line_height) {
	std::vector<TrackedDetection> result(detections.size());
	for (size_t i = 0; i < detections.size(); ++i) result[i].detection = detections[i];

	if (detections.empty()) {
		AgeAndDrop();
		last_scroll_ = 0;
		has_previous_ = true;
		return result;
	}

	const float scroll = has_previous_ ? EstimateScroll(detections, line_height) : 0;
	last_scroll_ = scroll;

	struct Candidate {
		float cost;
		size_t track;
		size_t detection;
	};
	std::vector<Candidate> candidates;
	for (size_t ti = 0; ti < tracks_.size(); ++ti) {
		const Detection& a = tracks_[ti].detection;
		for (size_t di = 0; di < detections.size(); ++di) {
			const Detection& b = detections[di];
			if (a.class_id != b.class_id) continue;
			if (XOverlapRatio(a, b) < cfg_.min_x_overlap) continue;
			if (WidthRatio(a, b) > cfg_.max_width_ratio) continue;
			const float dy = CenterY(b) - CenterY(a) - scroll;
			if (std::fabs(dy) > cfg_.scroll_tolerance) continue;
			const float dx = std::fabs(CenterX(b) - CenterX(a));
			if (dx > cfg_.max_x_shift) continue;
			// Signatures are assigned only for accepted OCR results. Reusing a track after a
			// reliable identity change can splice unrelated log lines during fast scrolling.
			if (a.signature != 0 && b.signature != 0 && a.signature != b.signature) continue;
			candidates.push_back({std::fabs(dy) + dx * 0.5f, ti, di});
		}
	}
	std::sort(candidates.begin(), candidates.end(),
		[](const Candidate& l, const Candidate& r) { return l.cost < r.cost; });

	const size_t original_track_count = tracks_.size();
	std::vector<bool> track_used(original_track_count, false);
	std::vector<bool> detection_used(detections.size(), false);
	for (const Candidate& c : candidates) {
		if (track_used[c.track] || detection_used[c.detection]) continue;
		track_used[c.track] = true;
		detection_used[c.detection] = true;
		Track& t = tracks_[c.track];
		t.detection = detections[c.detection];
		t.missing = 0;
		result[c.detection].id = t.id;
		result[c.detection].is_new = false;
	}

	for (size_t di = 0; di < detections.size(); ++di) {
		if (detection_used[di]) continue;
		Track t;
		t.id = next_id_++;
		t.detection = detections[di];
		tracks_.push_back(t);
		result[di].id = t.id;
		result[di].is_new = true;
	}

	for (size_t ti = 0; ti < original_track_count; ++ti) {
		if (!track_used[ti]) ++tracks_[ti].missing;
	}
	tracks_.erase(std::remove_if(tracks_.begin(), tracks_.end(),
		[this](const Track& t) { return t.missing > cfg_.max_missing_frames; }), tracks_.end());

	has_previous_ = true;
	return result;
}

}
