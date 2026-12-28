#include "track_state.h"

#include <algorithm>
#include <cmath>

namespace ocr::track {

const char* ToString(TrackStatus status) {
	switch (status) {
	case TrackStatus::Provisional: return "provisional";
	case TrackStatus::Committed: return "committed";
	}
	return "unknown";
}

TrackStateStore::TrackStateStore(const Config& config) : cfg_(config) {
	if (!(cfg_.commit_confidence > 0 && cfg_.commit_confidence <= 1))
		config_error_ = "commit_confidence must be in (0,1]";
	else if (cfg_.reocr_interval_frames == 0)
		config_error_ = "reocr_interval_frames must be >= 1";
}

Track* TrackStateStore::FindMutable(uint64_t track_id) {
	for (Track& t : tracks_) if (t.track_id == track_id) return &t;
	return nullptr;
}

const Track* TrackStateStore::Find(uint64_t track_id) const {
	for (const Track& t : tracks_) if (t.track_id == track_id) return &t;
	return nullptr;
}

UpdateResult TrackStateStore::Apply(const Observation& obs) {
	UpdateResult result;
	if (!config_valid() || obs.track_id == 0 || !std::isfinite(obs.confidence) ||
		obs.confidence < 0 || obs.confidence > 1) {
		result.ignored = true;
		return result;
	}

	Track* track = FindMutable(obs.track_id);
	if (!track) {
		Track t;
		t.track_id = obs.track_id;
		t.text = obs.text;
		t.confidence = obs.confidence;
		t.is_icon = obs.is_icon;
		t.status = obs.confidence >= cfg_.commit_confidence ? TrackStatus::Committed : TrackStatus::Provisional;
		t.first_seen_frame = t.last_update_frame = t.last_ocr_frame = t.last_seen_frame = obs.frame_id;
		t.observations = 1;
		tracks_.push_back(std::move(t));
		result.created = true;
		result.updated = true;
		result.committed = tracks_.back().status == TrackStatus::Committed;
		return result;
	}

	track->last_ocr_frame = obs.frame_id;
	track->last_seen_frame = obs.frame_id;
	++track->observations;
	if (!(obs.confidence > track->confidence)) {
		result.ignored = true;
		return result;
	}

	track->text = obs.text;
	track->confidence = obs.confidence;
	track->is_icon = obs.is_icon;
	track->last_update_frame = obs.frame_id;
	result.updated = true;
	if (track->status == TrackStatus::Provisional && track->confidence >= cfg_.commit_confidence) {
		track->status = TrackStatus::Committed;
		result.committed = true;
	}
	return result;
}

bool TrackStateStore::Touch(uint64_t track_id, uint64_t frame_id) {
	Track* track = FindMutable(track_id);
	if (!track) return false;
	track->last_seen_frame = frame_id;
	return true;
}

bool TrackStateStore::ShouldReOcr(uint64_t track_id, uint64_t frame_id) const {
	const Track* track = Find(track_id);
	if (!track) return true;
	if (track->status == TrackStatus::Provisional) return true;
	return frame_id >= track->last_ocr_frame + cfg_.reocr_interval_frames;
}

void TrackStateStore::Prune(uint64_t frame_id, uint64_t max_age_frames) {
	tracks_.erase(std::remove_if(tracks_.begin(), tracks_.end(), [&](const Track& t) {
		return frame_id > t.last_seen_frame && frame_id - t.last_seen_frame > max_age_frames;
	}), tracks_.end());
}

}
