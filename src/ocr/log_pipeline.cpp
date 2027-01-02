#include "log_pipeline.h"

#include <algorithm>
#include <cmath>

#include "model_ids.h"

namespace ocr::log {

namespace {

float IoU(const Detection& a, const Detection& b) {
	const float left = std::max(a.x1, b.x1);
	const float top = std::max(a.y1, b.y1);
	const float right = std::min(a.x2, b.x2);
	const float bottom = std::min(a.y2, b.y2);
	const float inter = std::max(0.0f, right - left) * std::max(0.0f, bottom - top);
	const float area_a = std::max(0.0f, a.x2 - a.x1) * std::max(0.0f, a.y2 - a.y1);
	const float area_b = std::max(0.0f, b.x2 - b.x1) * std::max(0.0f, b.y2 - b.y1);
	const float uni = area_a + area_b - inter;
	return uni > 0 ? inter / uni : 0;
}

bool ValidBox(const Detection& d) {
	return std::isfinite(d.x1) && std::isfinite(d.y1) && std::isfinite(d.x2) && std::isfinite(d.y2) &&
		d.x2 > d.x1 && d.y2 > d.y1;
}

float Median(std::vector<float> values) {
	if (values.empty()) return 0;
	const size_t mid = values.size() / 2;
	std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(mid), values.end());
	return values[mid];
}

// FNV-1a. Only used to tell two rows apart, so collisions are harmless.
uint64_t Signature(const std::string& text) {
	const std::vector<std::pair<std::string, std::string>> replacements{
		{"\xEF\xBC\x86", "&"},
		{"\xE3\x80\x82", ""}, {"\xEF\xBC\x8E", ""}, {"\xEF\xBC\x81", ""},
		{"\xEF\xBC\x8C", ""}, {"\xE3\x80\x80", ""}, {" ", ""}, {"\t", ""},
		{".", ""}, {"!", ""}, {",", ""}};
	std::string normalized = text;
	for (const auto& replacement : replacements) {
		for (size_t pos = normalized.find(replacement.first);
			pos != std::string::npos;
			pos = normalized.find(replacement.first, pos + replacement.second.size())) {
			normalized.replace(pos, replacement.first.size(), replacement.second);
		}
	}
	uint64_t hash = 1469598103934665603ULL;
	for (const char c : normalized) {
		hash ^= static_cast<unsigned char>(c);
		hash *= 1099511628211ULL;
	}
	return hash != 0 ? hash : 1;
}

}

LogPipeline::LogPipeline(const Config& config)
	: cfg_(config), tracker_(config.tracker), tracks_(config.tracks) {
	if (!tracks_.config_valid()) {
		config_error_ = tracks_.config_error();
		return;
	}
	if (cfg_.rows.line_height > 0) {
		// The caller supplied the geometry, so the row pipeline can start immediately.
		if (cfg_.rows.window_width <= 0) {
			config_error_ = "rows.window_width must be > 0 when rows.line_height is set";
			return;
		}
		line_height_ = cfg_.rows.line_height;
		base_x_ = cfg_.rows.base_x;
		window_width_ = cfg_.rows.window_width;
		geometry_ready_ = true;
		rows_.emplace(cfg_.rows);
		if (!rows_->config_valid()) config_error_ = rows_->config_error();
	}
}

void LogPipeline::UpdateGeometry(const std::vector<Detection>& detections) {
	if (geometry_ready_) return;
	std::vector<float> heights, lefts;
	for (const Detection& d : detections) {
		if (d.class_id != 0) continue; // text_segment only: icons are narrower and shorter
		heights.push_back(d.y2 - d.y1);
		lefts.push_back(d.x1);
	}
	if (heights.empty()) return;
	geometry_heights_.insert(geometry_heights_.end(), heights.begin(), heights.end());
	geometry_lefts_.insert(geometry_lefts_.end(), lefts.begin(), lefts.end());
	++geometry_frame_count_;
	if (geometry_frame_count_ < cfg_.geometry_frames || geometry_heights_.size() < 5) return;

	line_height_ = Median(geometry_heights_);
	base_x_ = *std::min_element(geometry_lefts_.begin(), geometry_lefts_.end());
	if (line_height_ <= 0) return;

	window_width_ = cfg_.frame_width;
	if (window_width_ <= 0) {
		for (const Detection& d : detections) window_width_ = std::max(window_width_, d.x2);
	}
	if (window_width_ <= 0) return;

	offline::Config rows = cfg_.rows;
	rows.line_height = line_height_;
	rows.base_x = base_x_;
	rows.window_width = window_width_;
	rows_.emplace(rows);
	if (!rows_->config_valid()) {
		config_error_ = rows_->config_error();
		rows_.reset();
		return;
	}
	geometry_ready_ = true;
}

offline::Item LogPipeline::BuildItem(const tracking::TrackedDetection& tracked,
	const Detection& source, uint64_t frame_id) {
	offline::Item item;
	item.box = {tracked.detection.x1, tracked.detection.y1, tracked.detection.x2, tracked.detection.y2};
	item.provisional_id = tracked.id;

	offline::ItemKind kind = offline::ItemKind::TextSegment;
	if (!model::ToItemKind(tracked.detection.class_id, kind)) {
		item.ocr_ok = false;
		return item;
	}
	item.kind = kind;
	item.detection_confidence = tracked.detection.confidence;

	if (model::IsText(tracked.detection.class_id)) {
		const bool is_timestamp = kind == offline::ItemKind::Timestamp;
		const bool want_ocr = !is_timestamp || cfg_.ocr_timestamp;
		if (want_ocr && !source.text.empty() && source.text_confidence >= cfg_.ocr_accept_threshold) {
			track::Observation obs;
			obs.track_id = tracked.id;
			obs.text = source.text;
			obs.confidence = source.text_confidence;
			obs.is_icon = false;
			obs.frame_id = frame_id;
			tracks_.Apply(obs);
		} else {
			tracks_.Touch(tracked.id, frame_id);
		}
		const track::Track* t = tracks_.Find(tracked.id);
		if (t != nullptr && !t->text.empty()) {
			item.text = t->text;
			item.confidence = t->confidence;
			item.observations = t->observations;
			item.ocr_ok = true;
		} else {
			item.ocr_ok = false;
		}
		if (is_timestamp) {
			// The sent text never carries the log timestamp; has_timestamp is enough.
			item.text.clear();
			item.ocr_ok = true;
		}
	} else {
		const char* token = model::Token(tracked.detection.class_id);
		track::Observation obs;
		obs.track_id = tracked.id;
		obs.text = token != nullptr ? token : "";
		obs.confidence = tracked.detection.confidence;
		obs.is_icon = true;
		obs.frame_id = frame_id;
		tracks_.Apply(obs);
		item.text = obs.text;
		item.confidence = tracked.detection.confidence;
		const track::Track* t = tracks_.Find(tracked.id);
		item.observations = t != nullptr ? t->observations : 1;
		item.ocr_ok = true;
	}
	return item;
}

FrameOutput LogPipeline::ProcessFrame(const FrameInput& frame) {
	FrameOutput out;
	if (!config_error_.empty()) {
		out.report.accepted = false;
		out.report.error = config_error_;
		return out;
	}

	if (!frame.detection_available) {
		offline::FrameInput input;
		input.frame_id = frame.frame_id;
		input.time_ms = frame.time_ms;
		input.detection_available = false;
		if (rows_) {
			out.report = rows_->ProcessFrame(input);
		} else {
			out.report.accepted = true;
		}
		return out;
	}

	std::vector<Detection> kept;
	kept.reserve(frame.detections.size());
	for (const Detection& d : frame.detections) {
		if (model::Find(d.class_id) == nullptr) {
			++out.dropped_unknown_class;
			continue;
		}
		if (!ValidBox(d)) {
			++out.dropped_invalid_box;
			continue;
		}
		const float threshold = model::IsText(d.class_id) ? cfg_.detection_threshold : cfg_.icon_threshold;
		if (d.confidence < threshold) {
			++out.dropped_low_confidence;
			continue;
		}
		kept.push_back(d);
	}

	// Same-class boxes above dedup_iou are the same object; keep the most confident one.
	std::vector<Detection> unique;
	unique.reserve(kept.size());
	for (const Detection& d : kept) {
		bool duplicate = false;
		for (Detection& u : unique) {
			if (u.class_id != d.class_id || IoU(u, d) < cfg_.dedup_iou) continue;
			duplicate = true;
			if (d.confidence > u.confidence) u = d;
			break;
		}
		if (duplicate) {
			++out.dropped_duplicate;
		} else {
			unique.push_back(d);
		}
	}

	UpdateGeometry(unique);
	out.line_height = line_height_;
	out.base_x = base_x_;
	if (!geometry_ready_) {
		// Not enough evidence yet. Hold the frame instead of dropping it: the first second of a
		// capture carries real log lines, and they must still be sent once the geometry is known.
		PendingFrame pending;
		pending.frame_id = frame.frame_id;
		pending.time_ms = frame.time_ms;
		pending.detections = std::move(unique);
		out.buffered_warmup = static_cast<unsigned>(pending.detections.size());
		warmup_.push_back(std::move(pending));
		out.report.accepted = true;
		return out;
	}

	out.report.accepted = true;
	for (const PendingFrame& pending : warmup_) {
		RunFrame(pending.frame_id, pending.time_ms, pending.detections, out, false);
	}
	warmup_.clear();
	RunFrame(frame.frame_id, frame.time_ms, unique, out, true);
	return out;
}

void LogPipeline::RunFrame(uint64_t frame_id, uint64_t time_ms,
	const std::vector<Detection>& unique, FrameOutput& out, bool report_details) {
	std::vector<tracking::Detection> boxes;
	boxes.reserve(unique.size());
	for (const Detection& d : unique) {
		tracking::Detection t;
		t.class_id = d.class_id;
		t.x1 = d.x1;
		t.y1 = d.y1;
		t.x2 = d.x2;
		t.y2 = d.y2;
		t.confidence = d.confidence;
		// Only a confident OCR result is a trustworthy identity; a shaky one would churn ids.
		if (model::IsText(d.class_id) && !d.text.empty() &&
			d.text_confidence >= cfg_.signature_confidence) {
			t.signature = Signature(d.text);
		}
		boxes.push_back(t);
	}
	out.tracked = tracker_.Update(boxes, line_height_);
	out.scroll = tracker_.last_scroll();

	offline::FrameInput input;
	input.frame_id = frame_id;
	input.time_ms = time_ms;
	input.detection_available = true;
	input.items.reserve(out.tracked.size());
	for (size_t i = 0; i < out.tracked.size(); ++i) {
		input.items.push_back(BuildItem(out.tracked[i], unique[i], frame_id));
	}
	out.items = input.items;

	tracks_.Prune(frame_id, cfg_.track_max_age_frames);
	offline::FrameReport report = rows_->ProcessFrame(input);
	if (report_details) {
		out.report = std::move(report);
		return;
	}
	// A replayed warm-up frame cannot own the current frame's diagnostics, but any send it
	// produced is real and must not be lost.
	for (offline::RawLogRecord& log : report.logs) out.report.logs.push_back(std::move(log));
	for (std::string& warning : report.warnings) out.report.warnings.push_back(std::move(warning));
	out.report.untracked_rows += report.untracked_rows;
	out.report.reappeared_sent += report.reappeared_sent;
}

FrameOutput LogPipeline::Flush() {
	FrameOutput out;
	if (!config_error_.empty()) {
		out.report.accepted = false;
		out.report.error = config_error_;
		return out;
	}
	out.report = rows_ ? rows_->Flush() : offline::FrameReport{true};
	return out;
}

FrameOutput LogPipeline::Finish() {
	FrameOutput out;
	if (!config_error_.empty()) {
		out.report.accepted = false;
		out.report.error = config_error_;
		return out;
	}
	out.report = rows_ ? rows_->Finish() : offline::FrameReport{true};
	if (!warmup_.empty()) {
		// The geometry never settled, so the buffered frames could not be replayed.
		out.report.warnings.push_back("geometry_never_ready: " +
			std::to_string(warmup_.size()) + " frames discarded");
		warmup_.clear();
	}
	return out;
}

}
