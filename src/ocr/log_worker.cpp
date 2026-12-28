// Offline replay worker: compact text protocol on stdin -> RawLogRecord JSON on stdout.
//
// The worker never runs inference. It exists so a Python driver (ocr/log_replay.py) can feed
// pre-computed YOLO + OCR results through the exact production pipeline (ocr/log_pipeline.h)
// and compare the resulting sends against a reviewed reference.
//
// Input (UTF-8, one record per line, fields separated by a single space):
//   F <frame_id> <time_ms> <detection_available 0|1> <detection_count>
//   D <class_id> <x1> <y1> <x2> <y2> <confidence> <text_confidence> <text...>
//   Q
// `D` lines follow their `F` line; `text` is the rest of the line and may contain spaces.
// Backslash, tab, CR and LF inside `text` are escaped as \\ \t \r \n.
//
// Output (one JSON object per line):
//   {"type":"frame", ...}   one per F record
//   {"type":"finish", ...}  one per Q record
//
// Usage: log_worker [key=value ...]
//   line_height window_width base_x viewport_top idle_send_ms session_id
//   detection_threshold icon_threshold dedup_iou ocr_accept_threshold signature_confidence
//   geometry_frames frame_width frame_height track_max_age_frames
//   commit_confidence commit_observations exit_grace_frames new_id_persist_frames
//   reocr_interval_frames ocr_timestamp(0|1)
//
// Spec: dps_ocr_spec.md "トラッキング・行・送信の状態モデル（2026-12-22）".

#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#include "log_pipeline.h"

namespace {

std::string JsonEscape(const std::string& s) {
	std::string out;
	out.reserve(s.size() + 8);
	for (const char c : s) {
		switch (c) {
		case '"': out += "\\\""; break;
		case '\\': out += "\\\\"; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default:
			if (static_cast<unsigned char>(c) < 0x20) {
				char buf[8];
				std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned char>(c));
				out += buf;
			} else {
				out += c;
			}
		}
	}
	return out;
}

void AppendNumber(std::string& out, double value) {
	char buf[32];
	std::snprintf(buf, sizeof buf, "%.6g", value);
	out += buf;
}

void AppendBool(std::string& out, bool value) { out += value ? "true" : "false"; }

std::string Unescape(const std::string& s) {
	std::string out;
	out.reserve(s.size());
	for (size_t i = 0; i < s.size(); ++i) {
		if (s[i] != '\\' || i + 1 >= s.size()) {
			out += s[i];
			continue;
		}
		switch (s[++i]) {
		case 't': out += '\t'; break;
		case 'r': out += '\r'; break;
		case 'n': out += '\n'; break;
		case '\\': out += '\\'; break;
		default: out += s[i]; break;
		}
	}
	return out;
}

// Splits on single spaces into at most `max_fields` fields; the last field keeps the
// remainder so OCR text may contain spaces.
std::vector<std::string> Split(const std::string& line, size_t max_fields) {
	std::vector<std::string> out;
	size_t pos = 0;
	while (out.size() + 1 < max_fields) {
		const size_t sp = line.find(' ', pos);
		if (sp == std::string::npos) break;
		out.push_back(line.substr(pos, sp - pos));
		pos = sp + 1;
	}
	out.push_back(line.substr(pos));
	return out;
}

bool ParseFloat(const std::string& s, float& out) {
	if (s.empty()) return false;
	char* end = nullptr;
	const double v = std::strtod(s.c_str(), &end);
	if (end == s.c_str() || *end != '\0') return false;
	out = static_cast<float>(v);
	return true;
}

bool ParseU64(const std::string& s, uint64_t& out) {
	if (s.empty()) return false;
	char* end = nullptr;
	const unsigned long long v = std::strtoull(s.c_str(), &end, 10);
	if (end == s.c_str() || *end != '\0') return false;
	out = static_cast<uint64_t>(v);
	return true;
}

bool ParseUInt(const std::string& s, unsigned& out) {
	uint64_t v = 0;
	if (!ParseU64(s, v)) return false;
	out = static_cast<unsigned>(v);
	return true;
}

std::string RecordJson(const ocr::offline::RawLogRecord& r) {
	std::string out = "{\"send_id\":";
	out += std::to_string(r.send_id);
	out += ",\"frame_id\":";
	out += std::to_string(r.frame_id);
	out += ",\"capture_time_ms\":";
	out += std::to_string(r.capture_time_ms);
	out += ",\"first_seen_ms\":";
	out += std::to_string(r.first_seen_ms);
	out += ",\"text\":\"";
	out += JsonEscape(r.text);
	out += "\",\"has_timestamp\":";
	AppendBool(out, r.has_timestamp);
	out += ",\"damage_type\":";
	out += std::to_string(r.damage_type);
	out += ",\"reason\":\"";
	out += ocr::offline::ToString(r.reason);
	out += "\",\"uncertain\":";
	AppendBool(out, r.uncertain);
	out += ",\"notes\":[";
	for (size_t i = 0; i < r.notes.size(); ++i) {
		if (i) out += ',';
		out += '"';
		out += JsonEscape(r.notes[i]);
		out += '"';
	}
	out += "],\"row_ids\":[";
	for (size_t i = 0; i < r.row_ids.size(); ++i) {
		if (i) out += ',';
		out += std::to_string(r.row_ids[i]);
	}
	out += "],\"parent_row_id\":";
	out += std::to_string(r.parent_row_id);
	out += ",\"confidence\":";
	AppendNumber(out, r.confidence);
	out += ",\"status\":\"";
	out += ocr::offline::ToString(r.status);
	out += "\",\"session_id\":\"";
	out += JsonEscape(r.session_id);
	out += "\"}";
	return out;
}

void AppendLogs(std::string& out, const std::vector<ocr::offline::RawLogRecord>& logs) {
	out += "\"logs\":[";
	for (size_t i = 0; i < logs.size(); ++i) {
		if (i) out += ',';
		out += RecordJson(logs[i]);
	}
	out += ']';
}

void AppendWarnings(std::string& out, const std::vector<std::string>& warnings) {
	out += "\"warnings\":[";
	for (size_t i = 0; i < warnings.size(); ++i) {
		if (i) out += ',';
		out += '"';
		out += JsonEscape(warnings[i]);
		out += '"';
	}
	out += ']';
}

std::string FrameJson(const ocr::log::FrameOutput& out, uint64_t frame_id, uint64_t time_ms,
	bool geometry_ready, size_t pending_rows) {
	std::string json = "{\"type\":\"frame\",\"frame\":";
	json += std::to_string(frame_id);
	json += ",\"time_ms\":";
	json += std::to_string(time_ms);
	json += ",\"accepted\":";
	AppendBool(json, out.report.accepted);
	json += ",\"error\":\"";
	json += JsonEscape(out.report.error);
	json += "\",\"geometry_ready\":";
	AppendBool(json, geometry_ready);
	json += ",\"line_height\":";
	AppendNumber(json, out.line_height);
	json += ",\"base_x\":";
	AppendNumber(json, out.base_x);
	json += ",\"scroll\":";
	AppendNumber(json, out.scroll);
	json += ",\"pending_rows\":";
	json += std::to_string(pending_rows);
	json += ",\"untracked_rows\":";
	json += std::to_string(out.report.untracked_rows);
	json += ",\"reappeared_sent\":";
	json += std::to_string(out.report.reappeared_sent);
	json += ",\"dropped\":{\"low_confidence\":";
	json += std::to_string(out.dropped_low_confidence);
	json += ",\"duplicate\":";
	json += std::to_string(out.dropped_duplicate);
	json += ",\"unknown_class\":";
	json += std::to_string(out.dropped_unknown_class);
	json += ",\"invalid_box\":";
	json += std::to_string(out.dropped_invalid_box);
	json += ",\"buffered_warmup\":";
	json += std::to_string(out.buffered_warmup);
	json += "},\"tracks\":[";
	for (size_t i = 0; i < out.tracked.size(); ++i) {
		if (i) json += ',';
		const ocr::tracking::TrackedDetection& t = out.tracked[i];
		json += "{\"id\":";
		json += std::to_string(t.id);
		json += ",\"class_id\":";
		json += std::to_string(t.detection.class_id);
		json += ",\"is_new\":";
		AppendBool(json, t.is_new);
		json += ",\"confidence\":";
		AppendNumber(json, t.detection.confidence);
		json += ",\"box\":[";
		AppendNumber(json, t.detection.x1);
		json += ',';
		AppendNumber(json, t.detection.y1);
		json += ',';
		AppendNumber(json, t.detection.x2);
		json += ',';
		AppendNumber(json, t.detection.y2);
		json += "]}";
	}
	json += "],";
	AppendLogs(json, out.report.logs);
	json += ',';
	AppendWarnings(json, out.report.warnings);
	json += '}';
	return json;
}

std::string FinishJson(const ocr::log::FrameOutput& out) {
	std::string json = "{\"type\":\"finish\",";
	AppendLogs(json, out.report.logs);
	json += ',';
	AppendWarnings(json, out.report.warnings);
	json += '}';
	return json;
}

bool SetFloat(const std::string& key, const std::string& value, ocr::log::Config& cfg) {
	float v = 0;
	if (!ParseFloat(value, v)) return false;
	if (key == "line_height") cfg.rows.line_height = v;
	else if (key == "window_width") cfg.rows.window_width = v;
	else if (key == "base_x") cfg.rows.base_x = v;
	else if (key == "indent_margin") cfg.rows.indent_margin = v;
	else if (key == "max_indent") cfg.rows.max_indent = v;
	else if (key == "viewport_top") cfg.rows.viewport_top = v;
	else if (key == "detection_threshold") cfg.detection_threshold = v;
	else if (key == "icon_threshold") cfg.icon_threshold = v;
	else if (key == "dedup_iou") cfg.dedup_iou = v;
	else if (key == "ocr_accept_threshold") cfg.ocr_accept_threshold = v;
	else if (key == "signature_confidence") cfg.signature_confidence = v;
	else if (key == "frame_width") cfg.frame_width = v;
	else if (key == "frame_height") cfg.frame_height = v;
	else if (key == "commit_confidence") cfg.rows.commit_confidence = v;
	else if (key == "id_match_ratio") cfg.rows.id_match_ratio = v;
	else if (key == "exit_zone_lines") cfg.rows.exit_zone_lines = v;
	else if (key == "min_confidence") cfg.rows.min_confidence = v;
	else return false;
	return true;
}

bool SetUnsigned(const std::string& key, const std::string& value, ocr::log::Config& cfg) {
	unsigned v = 0;
	if (!ParseUInt(value, v)) return false;
	if (key == "geometry_frames") cfg.geometry_frames = v;
	else if (key == "track_max_age_frames") cfg.track_max_age_frames = v;
	else if (key == "commit_observations") cfg.rows.commit_observations = v;
	else if (key == "exit_grace_frames") cfg.rows.exit_grace_frames = v;
	else if (key == "new_id_persist_frames") cfg.rows.new_id_persist_frames = v;
	else if (key == "reocr_interval_frames") cfg.tracks.reocr_interval_frames = v;
	else return false;
	return true;
}

bool ApplyOption(const std::string& arg, ocr::log::Config& cfg) {
	const size_t eq = arg.find('=');
	if (eq == std::string::npos) return false;
	const std::string key = arg.substr(0, eq);
	const std::string value = arg.substr(eq + 1);
	if (key == "session_id") {
		cfg.rows.session_id = value;
		return true;
	}
	if (key == "idle_send_ms") {
		uint64_t v = 0;
		if (!ParseU64(value, v)) return false;
		cfg.rows.idle_send_ms = v;
		return true;
	}
	if (key == "ocr_timestamp") {
		cfg.ocr_timestamp = value == "1" || value == "true";
		return true;
	}
	return SetFloat(key, value, cfg) || SetUnsigned(key, value, cfg);
}

} // namespace

int main(int argc, char** argv) {
	ocr::log::Config cfg;
	cfg.rows.session_id = "replay";
	for (int i = 1; i < argc; ++i) {
		if (!ApplyOption(argv[i], cfg)) {
			std::fprintf(stderr, "log_worker: unknown or malformed option '%s'\n", argv[i]);
			return 2;
		}
	}

	ocr::log::LogPipeline pipeline(cfg);
	if (!pipeline.config_valid()) {
		std::fprintf(stderr, "log_worker: invalid config: %s\n", pipeline.config_error().c_str());
		return 2;
	}

	std::ios::sync_with_stdio(false);
	std::string line;
	ocr::log::FrameInput frame;
	bool have_frame = false;
	unsigned expected = 0;
	unsigned seen = 0;
	int status = 0;

	while (std::getline(std::cin, line)) {
		if (!line.empty() && line.back() == '\r') line.pop_back();
		if (line.empty()) continue;

		if (line[0] == 'F') {
			if (have_frame) {
				std::fprintf(stderr, "log_worker: F without the declared D count\n");
				status = 3;
				break;
			}
			const std::vector<std::string> f = Split(line, 5);
			if (f.size() != 5) {
				std::fprintf(stderr, "log_worker: malformed F line\n");
				status = 3;
				break;
			}
			uint64_t frame_id = 0, time_ms = 0;
			unsigned available = 1;
			if (!ParseU64(f[1], frame_id) || !ParseU64(f[2], time_ms) ||
				!ParseUInt(f[3], available) || !ParseUInt(f[4], expected)) {
				std::fprintf(stderr, "log_worker: malformed F line\n");
				status = 3;
				break;
			}
			frame = ocr::log::FrameInput();
			frame.frame_id = frame_id;
			frame.time_ms = time_ms;
			frame.detection_available = available != 0;
			frame.detections.reserve(expected);
			have_frame = true;
			seen = 0;
			continue;
		}

		if (line[0] == 'D') {
			if (!have_frame) {
				std::fprintf(stderr, "log_worker: D without a preceding F\n");
				status = 3;
				break;
			}
			// The trailing text field is optional: an absent field means "no OCR text".
			const std::vector<std::string> d = Split(line, 9);
			if (d.size() != 8 && d.size() != 9) {
				std::fprintf(stderr, "log_worker: malformed D line\n");
				status = 3;
				break;
			}
			ocr::log::Detection det;
			unsigned class_id = 0;
			if (!ParseUInt(d[1], class_id) || !ParseFloat(d[2], det.x1) ||
				!ParseFloat(d[3], det.y1) || !ParseFloat(d[4], det.x2) ||
				!ParseFloat(d[5], det.y2) || !ParseFloat(d[6], det.confidence) ||
				!ParseFloat(d[7], det.text_confidence)) {
				std::fprintf(stderr, "log_worker: malformed D line\n");
				status = 3;
				break;
			}
			det.class_id = static_cast<int>(class_id);
			if (d.size() == 9) det.text = Unescape(d[8]);
			frame.detections.push_back(std::move(det));
			++seen;
			if (seen == expected) {
				const ocr::log::FrameOutput out = pipeline.ProcessFrame(frame);
				std::cout << FrameJson(out, frame.frame_id, frame.time_ms,
					pipeline.geometry_ready(), pipeline.pending_row_count())
					<< '\n';
				have_frame = false;
			}
			continue;
		}

		if (line[0] == 'Q') {
			if (have_frame) {
				std::fprintf(stderr, "log_worker: Q before the declared D count\n");
				status = 3;
				break;
			}
			std::cout << FinishJson(pipeline.Finish()) << '\n';
			continue;
		}

		std::fprintf(stderr, "log_worker: unknown record '%c'\n", line[0]);
		status = 3;
		break;
	}

	if (status == 0 && have_frame) {
		std::fprintf(stderr, "log_worker: input ended inside a frame\n");
		status = 3;
	}
	std::cout.flush();
	return status;
}
