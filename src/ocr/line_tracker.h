#pragma once

#include "ocr_core.h"
#include <cstdint>
#include <optional>
#include <vector>

namespace ocr {

struct RecognitionCandidate {
	std::string text;
	float best_confidence;
	unsigned observations;
};

struct TrackedLine {
	uint64_t id;
	Detection detection;
	DecodedText recognition;
	bool is_new;
	bool ambiguous;
	bool recognized;
	std::vector<RecognitionCandidate> candidates;
	bool candidates_truncated;
};

struct TrackingFrame {
	std::vector<TrackedLine> lines;
	std::vector<uint64_t> lost_ids;
	unsigned recognition_count = 0;
	bool possible_missed_lines = false;
	std::optional<float> scroll_y;
};

std::vector<Detection> GroupLineFragments(const std::vector<Detection>& detections);

class LineTracker {
public:
	TrackingFrame Process(Engine& engine, const cv::Mat& image, double time_seconds);

private:
	struct Track {
		uint64_t id;
		Detection detection;
		cv::Mat signature;
		DecodedText recognition;
		double last_recognition;
		std::vector<RecognitionCandidate> candidates;
		bool candidates_truncated = false;
	};
	uint64_t next_id_ = 1;
	double previous_time_ = -1;
	std::vector<Track> tracks_;
};

}
