#include "line_tracker.h"
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace ocr {
namespace {
cv::Rect2f Bounds(const Detection& d) {
	float x0 = d.box[0].x, x1 = x0, y0 = d.box[0].y, y1 = y0;
	for (const auto& p : d.box) {
		x0 = std::min(x0, p.x); x1 = std::max(x1, p.x);
		y0 = std::min(y0, p.y); y1 = std::max(y1, p.y);
	}
	return {x0, y0, x1 - x0, y1 - y0};
}

Detection RectDetection(const cv::Rect2f& r, float confidence) {
	return {{{{r.x, r.y}, {r.x + r.width, r.y}, {r.x + r.width, r.y + r.height}, {r.x, r.y + r.height}}}, confidence};
}

cv::Mat Signature(const cv::Mat& image, const Detection& d) {
	auto b = Bounds(d);
	cv::Rect rect(static_cast<int>(std::floor(b.x)), static_cast<int>(std::floor(b.y)),
				  static_cast<int>(std::ceil(b.x + b.width) - std::floor(b.x)),
				  static_cast<int>(std::ceil(b.y + b.height) - std::floor(b.y)));
	rect &= cv::Rect(0, 0, image.cols, image.rows);
	if (rect.width < 2 || rect.height < 2) throw std::runtime_error("Invalid tracking region");
	cv::Mat gray, signature;
	cv::cvtColor(image(rect), gray, cv::COLOR_BGR2GRAY);
	cv::resize(gray, signature, cv::Size(128, 16), 0, 0, cv::INTER_AREA);
	return signature;
}

double Distance(const cv::Mat& a, const cv::Mat& b) {
	return cv::norm(a, b, cv::NORM_L1) / (a.total() * 255.0);
}
}

std::vector<Detection> GroupLineFragments(const std::vector<Detection>& detections) {
	auto sorted = detections;
	std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) {
		const auto x = Bounds(a), y = Bounds(b);
		return x.y + x.height / 2 < y.y + y.height / 2;
	});
	std::vector<Detection> result;
	for (const auto& d : sorted) {
		auto r = Bounds(d);
		size_t best = result.size();
		float closest = std::numeric_limits<float>::max();
		for (size_t i = 0; i < result.size(); ++i) {
			auto old = Bounds(result[i]);
			const float overlap = std::min(old.y + old.height, r.y + r.height) - std::max(old.y, r.y);
			const float gap = std::max({0.0f, r.x - (old.x + old.width), old.x - (r.x + r.width)});
			if (overlap >= 0.6f * std::min(old.height, r.height) && gap <= 1.5f * std::max(old.height, r.height) && gap < closest) {
				closest = gap; best = i;
			}
		}
		if (best == result.size()) result.push_back(d);
		else {
			auto merged = Bounds(result[best]) | r;
			result[best] = RectDetection(merged, std::min(result[best].confidence, d.confidence));
		}
	}
	std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
		auto x = Bounds(a), y = Bounds(b);
		return x.y + x.height / 2 < y.y + y.height / 2;
	});
	return result;
}

TrackingFrame LineTracker::Process(Engine& engine, const cv::Mat& image, double time_seconds) {
	if (!std::isfinite(time_seconds) || time_seconds < 0 || (previous_time_ >= 0 && time_seconds <= previous_time_))
		throw std::invalid_argument("Frame timestamps must be nonnegative and strictly increasing");
	auto detections = GroupLineFragments(engine.Detect(image));
	std::vector<cv::Mat> signatures;
	for (const auto& d : detections) signatures.push_back(Signature(image, d));
	std::vector<std::vector<double>> costs(tracks_.size(), std::vector<double>(detections.size(), 1e6));
	for (size_t i = 0; i < tracks_.size(); ++i) {
		auto a = Bounds(tracks_[i].detection);
		for (size_t j = 0; j < detections.size(); ++j) {
			auto b = Bounds(detections[j]);
			if (std::abs(a.width - b.width) > std::max(12.0f, a.width * 0.15f) ||
				std::abs(a.height - b.height) > std::max(5.0f, a.height * 0.35f)) continue;
			costs[i][j] = Distance(tracks_[i].signature, signatures[j]);
		}
	}
	std::vector<float> shifts;
	for (size_t i = 0; i < tracks_.size(); ++i) {
		for (size_t j = 0; j < detections.size(); ++j) {
			if (costs[i][j] <= 0.12) shifts.push_back(Bounds(detections[j]).y - Bounds(tracks_[i].detection).y);
		}
	}
	std::optional<float> scroll;
	size_t best_support = 1;
	std::sort(shifts.begin(), shifts.end());
	size_t first = 0;
	for (size_t last = 0; last < shifts.size(); ++last) {
		while (shifts[last] - shifts[first] > 6.0f) ++first;
		const size_t support = last - first + 1;
		if (support > best_support) {
			best_support = support;
			scroll = (shifts[first] + shifts[last]) * 0.5f;
		}
	}
	if (scroll) {
		for (size_t i = 0; i < tracks_.size(); ++i)
			for (size_t j = 0; j < detections.size(); ++j)
				if (std::abs(Bounds(detections[j]).y - Bounds(tracks_[i].detection).y - *scroll) > 5.0f)
					costs[i][j] = 1e6;
	}
	std::vector<int> match(detections.size(), -1);
	std::vector<bool> ambiguous(detections.size(), false), used(tracks_.size(), false);
	int last_index = -1;
	for (size_t j = 0; j < detections.size(); ++j) {
		double best = 1e6, second = 1e6;
		int best_index = -1;
		for (size_t i = static_cast<size_t>(last_index + 1); i < tracks_.size(); ++i) {
			if (used[i]) continue;
			if (costs[i][j] < best) { second = best; best = costs[i][j]; best_index = static_cast<int>(i); }
			else second = std::min(second, costs[i][j]);
		}
		if (best_index < 0 || best > 0.12) continue;
		double competitor = 1e6;
		for (size_t k = 0; k < detections.size(); ++k)
			if (k != j) competitor = std::min(competitor, costs[best_index][k]);
		if (second - best < 0.015 || competitor - best < 0.015) { ambiguous[j] = true; continue; }
		match[j] = best_index;
		used[best_index] = true;
		last_index = best_index;
	}
	TrackingFrame output;
	output.scroll_y = scroll;
	std::vector<Track> next;
	for (size_t j = 0; j < detections.size(); ++j) {
		const bool is_new = match[j] < 0;
		Track track = is_new ? Track{next_id_++, detections[j], signatures[j], {}, -1} : tracks_[match[j]];
		track.detection = detections[j];
		track.signature = signatures[j];
		const bool uncertain_gap = !is_new && time_seconds - previous_time_ > 0.25;
		const bool changed_pixels = !is_new && costs[match[j]][j] > 0.02;
		const bool recognize = is_new || uncertain_gap || changed_pixels || time_seconds - track.last_recognition >= (track.recognition.confidence < 0.85f ? 1.0 : 3.0);
		if (recognize) {
			auto decoded = engine.RecognizeRegion(image, detections[j]);
			if (!is_new && decoded.text != track.recognition.text) ambiguous[j] = true;
			track.recognition = std::move(decoded);
			track.last_recognition = time_seconds;
			++output.recognition_count;
			auto candidate = std::find_if(track.candidates.begin(), track.candidates.end(), [&](const auto& c) { return c.text == track.recognition.text; });
			if (candidate != track.candidates.end()) {
				++candidate->observations;
				candidate->best_confidence = std::max(candidate->best_confidence, track.recognition.confidence);
			} else if (track.candidates.size() < 16) {
				track.candidates.push_back({track.recognition.text, track.recognition.confidence, 1});
			} else track.candidates_truncated = true;
		}
		const bool uncertain = ambiguous[j] || (!is_new && previous_time_ >= 0 && time_seconds - previous_time_ > 0.25);
		output.lines.push_back({track.id, track.detection, track.recognition, is_new, uncertain, recognize, track.candidates, track.candidates_truncated});
		next.push_back(std::move(track));
	}
	for (size_t i = 0; i < tracks_.size(); ++i) if (!used[i]) output.lost_ids.push_back(tracks_[i].id);
	output.possible_missed_lines = previous_time_ >= 0 && (time_seconds - previous_time_ > 0.25 || !output.lost_ids.empty());
	tracks_ = std::move(next);
	previous_time_ = time_seconds;
	return output;
}
}
