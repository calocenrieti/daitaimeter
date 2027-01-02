#include "offline_rows.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace ocr::offline {

namespace {

const char* IconToken(ItemKind kind) {
	switch (kind) {
	case ItemKind::IconServer: return "@";
	case ItemKind::IconPhys: return "[PHYS]";
	case ItemKind::IconMag: return "[MAG]";
	case ItemKind::IconSpec: return "[SPEC]";
	case ItemKind::IconBuff: return "[BUFF]";
	case ItemKind::IconDebuff: return "[DEBUFF]";
	case ItemKind::IconPop: return "[POP]";   // debug only; the parser drops it
	case ItemKind::IconArrow: return "\xE2\x87\x92"; // U+21D2 RIGHTWARDS DOUBLE ARROW
	case ItemKind::IconHq: return "[HQ]";
	default: return nullptr;
	}
}

bool EndsWith(const std::string& s, const char* suffix) {
	const std::string t(suffix);
	return s.size() >= t.size() && s.compare(s.size() - t.size(), t.size(), t) == 0;
}

bool EndsWithTerminal(const std::string& s) {
	return EndsWith(s, "\xE3\x80\x82") || EndsWith(s, "\xEF\xBC\x81") || EndsWith(s, ".") || EndsWith(s, ",");
}

std::string DamageValue(const std::string& text) {
	const std::string marker = "\xE3\x83\x80\xE3\x83\xA1\xE3\x83\xBC\xE3\x82\xB8";
	const size_t marker_pos = text.rfind(marker);
	if (marker_pos == std::string::npos) return {};
	size_t end = marker_pos;
	while (end > 0 && text[end - 1] != '(' && (text[end - 1] < '0' || text[end - 1] > '9')) --end;
	size_t start = end;
	while (start > 0 && text[start - 1] >= '0' && text[start - 1] <= '9') --start;
	return start < end ? text.substr(start, end - start) : std::string{};
}

bool LooksLikeDamageContinuation(const std::string& text) {
	return text.find("\xE3\x83\x80\xE3\x83\xA1\xE3\x83\xBC\xE3\x82\xB8") != std::string::npos &&
		(text.find("\xE2\x87\x92") == 0 || text.find("\xE3\x82\xA2\xE3\x81\xAB") == 0 ||
			text.find("\xE3\x81\xAB") == 0 || text.find("[") != std::string::npos);
}

bool IsSplitTargetDamage(const std::string& text) {
	return LooksLikeDamageContinuation(text) &&
		(text.find("\xE3\x82\xA2\xE3\x81\xAB") == 0 || text.find("\xE3\x81\xAB") == 0);
}

bool ValidBox(const Rect& r) {
	return std::isfinite(r.x1) && std::isfinite(r.y1) && std::isfinite(r.x2) && std::isfinite(r.y2) &&
		r.x2 >= r.x1 && r.y2 >= r.y1;
}

struct BuiltRow {
	std::vector<uint64_t> ids;       // all ids, sorted and unique
	std::vector<uint64_t> match_ids; // text/timestamp ids used for row identity
	std::string text;
	float x1, x2, y_top, y_bottom, y_center;
	bool has_timestamp = false, uncertain = false;
	unsigned attack_mask = 0;
	std::vector<std::string> notes;
	bool duplicate_id = false;
	uint64_t leftmost_id = 0;   // leftmost item's tracking id = row id
	float confidence = 0;       // min text_segment confidence (icons/timestamp excluded)
	bool has_text_segment = false;
	std::vector<OcrDiagnostic> diagnostics;
};

void AddNote(std::vector<std::string>& notes, const std::string& n) {
	if (std::find(notes.begin(), notes.end(), n) == notes.end()) notes.push_back(n);
}

// Notes that describe the row's history rather than the current frame's detections. They must
// survive the per-frame note rebuild in apply().
bool IsRowLevelNote(const std::string& n) {
	return n == "ambiguous_wrap" || n == "orphan_continuation" || n == "child_after_send" ||
		n == "orphaned_parent" || n == "standalone_after_terminal" || n == "distant_continuation" ||
		n == "row_id_changed" || n == "duplicate_provisional_id" || n == "detection_gap" ||
		n == "indent_unknown";
}

BuiltRow BuildRow(std::vector<const Item*> items, const Config& cfg) {
	std::stable_sort(items.begin(), items.end(), [](const Item* a, const Item* b) { return a->box.x1 < b->box.x1; });
	BuiltRow row{};
	row.x1 = items.front()->box.x1;
	row.x2 = items.front()->box.x2;
	row.y_top = items.front()->box.y1;
	row.y_bottom = items.front()->box.y2;
	for (const Item* it : items) {
		row.x1 = std::min(row.x1, it->box.x1);
		row.x2 = std::max(row.x2, it->box.x2);
		row.y_top = std::min(row.y_top, it->box.y1);
		row.y_bottom = std::max(row.y_bottom, it->box.y2);
		row.diagnostics.push_back(OcrDiagnostic{
			it->kind, it->box, it->text, it->provisional_id,
			it->detection_confidence, it->confidence, it->ocr_ok, it->observations});
		if (it->provisional_id) row.ids.push_back(it->provisional_id);
		if (it->provisional_id && (it->kind == ItemKind::TextSegment || it->kind == ItemKind::Timestamp))
			row.match_ids.push_back(it->provisional_id);
		if (!row.leftmost_id && it->provisional_id) row.leftmost_id = it->provisional_id;
		if (it->kind == ItemKind::TextSegment) {
			if (!row.has_text_segment || it->confidence < row.confidence) row.confidence = it->confidence;
			row.has_text_segment = true;
		}
		std::string token;
		if (it->kind == ItemKind::TextSegment || it->kind == ItemKind::Timestamp) {
			if (it->kind == ItemKind::Timestamp) row.has_timestamp = true;
			if (it->kind == ItemKind::Timestamp && it->text.empty()) continue; // timestamps are not OCR targets
			if (!it->ocr_ok || it->text.empty()) {
				token = "[?]";
				row.uncertain = true;
				AddNote(row.notes, "ocr_missing");
			} else {
				token = it->text;
				if (it->kind == ItemKind::TextSegment && it->confidence < cfg.min_confidence) {
					row.uncertain = true;
					AddNote(row.notes, "low_confidence");
				}
			}
		} else if (const char* icon = IconToken(it->kind)) {
			token = icon;
			if (it->kind == ItemKind::IconPhys) row.attack_mask |= 1;
			if (it->kind == ItemKind::IconMag) row.attack_mask |= 2;
			if (it->kind == ItemKind::IconSpec) row.attack_mask |= 4;
		} else {
			token = "[?]";
			row.uncertain = true;
			AddNote(row.notes, "unknown_item_kind");
		}
		if (!row.text.empty() && !token.empty()) {
			row.text += it->separator_before ? *it->separator_before : cfg.segment_separator;
		}
		row.text += token;
	}
	row.y_center = (row.y_top + row.y_bottom) * 0.5f;
	std::sort(row.ids.begin(), row.ids.end());
	row.ids.erase(std::unique(row.ids.begin(), row.ids.end()), row.ids.end());
	std::sort(row.match_ids.begin(), row.match_ids.end());
	row.match_ids.erase(std::unique(row.match_ids.begin(), row.match_ids.end()), row.match_ids.end());
	return row;
}

size_t Intersect(const std::vector<uint64_t>& a, const std::vector<uint64_t>& b) {
	size_t n = 0;
	for (size_t i = 0, j = 0; i < a.size() && j < b.size();) {
		if (a[i] == b[j]) { ++n; ++i; ++j; }
		else if (a[i] < b[j]) ++i;
		else ++j;
	}
	return n;
}

std::vector<uint64_t> Union(const std::vector<uint64_t>& a, const std::vector<uint64_t>& b) {
	std::vector<uint64_t> out;
	std::set_union(a.begin(), a.end(), b.begin(), b.end(), std::back_inserter(out));
	return out;
}

}

const char* ToString(CommitReason reason) {
	switch (reason) {
	case CommitReason::ScrolledOff: return "scrolled_off";
	case CommitReason::Idle: return "idle";
	case CommitReason::Eof: return "eof";
	}
	return "unknown";
}

const char* ToString(RowStatus status) {
	switch (status) {
	case RowStatus::Provisional: return "provisional";
	case RowStatus::Committed: return "committed";
	case RowStatus::Sent: return "sent";
	}
	return "unknown";
}

OfflineRowPipeline::OfflineRowPipeline(const Config& config) : cfg_(config) {
	if (!(cfg_.line_height > 0)) config_error_ = "line_height must be > 0";
	else if (!(cfg_.window_width > 0)) config_error_ = "window_width must be > 0";
	else if (!(cfg_.id_match_ratio > 0 && cfg_.id_match_ratio <= 1)) config_error_ = "id_match_ratio must be in (0,1]";
	else if (cfg_.exit_grace_frames == 0) config_error_ = "exit_grace_frames must be >= 1";
	else if (!(cfg_.commit_confidence > 0 && cfg_.commit_confidence <= 1)) config_error_ = "commit_confidence must be in (0,1]";
	else if (cfg_.commit_observations == 0) config_error_ = "commit_observations must be >= 1";
	else if (!(cfg_.burst_exit_lines > 0)) config_error_ = "burst_exit_lines must be > 0";
	else if (cfg_.new_id_persist_frames == 0) config_error_ = "new_id_persist_frames must be >= 1";
	else if (cfg_.idle_send_ms == 0) config_error_ = "idle_send_ms must be > 0";
}

size_t OfflineRowPipeline::pending_row_count() const {
	return static_cast<size_t>(std::count_if(rows_.begin(), rows_.end(), [](const Row& r) { return r.status != RowStatus::Sent; }));
}

FrameReport OfflineRowPipeline::ProcessFrame(const FrameInput& frame) {
	FrameReport report;
	if (!config_valid()) { report.error = "invalid config: " + config_error_; return report; }
	if (finished_) { report.error = "pipeline already finished"; return report; }
	if (has_frame_ && frame.frame_id <= last_frame_id_) { report.error = "frame_id not increasing"; return report; }
	if (has_frame_ && frame.time_ms < last_time_ms_) { report.error = "time_ms went backwards"; return report; }
	const bool first_frame = !has_frame_;
	has_frame_ = true;
	last_frame_id_ = frame.frame_id;
	last_time_ms_ = frame.time_ms;
	report.accepted = true;
	const uint64_t now = frame.time_ms;
	if (first_frame) last_new_id_time_ = now;

	if (!frame.detection_available) {
		gap_pending_ = true;
		report.warnings.push_back("detection_unavailable: rows not aged");
		return report;
	}
	if (gap_pending_) {
		// Unobserved time is neither stability nor absence: restart the idle timer and exclude the gap from lost timing.
		const uint64_t gap = now - last_available_ms_;
		for (Row& r : rows_) {
			if (r.status == RowStatus::Sent) continue;
			r.last_update = now;
			r.last_seen += gap;
			AddNote(r.notes, "detection_gap");
			r.uncertain = true;
		}
		last_new_id_time_ = now;
		gap_pending_ = false;
		report.warnings.push_back("detection_gap_recovered");
	}
	last_available_ms_ = now;

	// Row build: group by center Y against the group's first item (spec: |dy| < lineHeight * 0.5).
	std::vector<const Item*> items;
	for (const Item& it : frame.items) {
		if (ValidBox(it.box)) items.push_back(&it);
		else report.warnings.push_back("invalid_box_ignored");
	}
	auto cy = [](const Item* i) { return (i->box.y1 + i->box.y2) * 0.5f; };
	std::stable_sort(items.begin(), items.end(), [&](const Item* a, const Item* b) { return cy(a) < cy(b); });
	std::vector<BuiltRow> built;
	for (size_t i = 0; i < items.size();) {
		std::vector<const Item*> group{items[i]};
		size_t j = i + 1;
		for (; j < items.size() && std::fabs(cy(items[j]) - cy(items[i])) < cfg_.line_height * 0.5f; ++j) group.push_back(items[j]);
		built.push_back(BuildRow(group, cfg_));
		i = j;
	}

	// The same provisional id in two rows contradicts the input; flag instead of guessing.
	for (size_t a = 0; a < built.size(); ++a)
		for (size_t b = a + 1; b < built.size(); ++b)
			if (Intersect(built[a].ids, built[b].ids)) {
				built[a].duplicate_id = built[b].duplicate_id = true;
			}

	// Match built rows to tracked rows by shared provisional ids (greedy, best ratio first).
	struct Cand { size_t cur, row; float ratio, dy; };
	std::vector<Cand> cands;
	for (size_t c = 0; c < built.size(); ++c) {
		for (size_t r = 0; r < rows_.size(); ++r) {
			const std::string new_damage = DamageValue(built[c].text);
			const std::string old_damage = DamageValue(rows_[r].text);
			if (!new_damage.empty() && !old_damage.empty() && new_damage != old_damage) continue;
			const size_t inter = Intersect(built[c].match_ids, rows_[r].all_match_ids);
			if (!inter) continue;
			const size_t denom = std::max(built[c].match_ids.size(), rows_[r].last_match_ids.size());
			const float ratio = static_cast<float>(inter) / static_cast<float>(std::max<size_t>(denom, 1));
			if (ratio >= cfg_.id_match_ratio)
				cands.push_back({c, r, std::min(ratio, 1.0f), std::fabs(built[c].y_center - rows_[r].y_center)});
		}
	}
	std::stable_sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) {
		return a.ratio != b.ratio ? a.ratio > b.ratio : a.dy < b.dy;
	});
	std::vector<int> cur_to_row(built.size(), -1);
	std::vector<float> chosen_ratio(built.size(), 0);
	std::vector<bool> row_taken(rows_.size(), false);
	for (const Cand& cd : cands) {
		if (cur_to_row[cd.cur] >= 0 || row_taken[cd.row]) continue;
		cur_to_row[cd.cur] = static_cast<int>(cd.row);
		chosen_ratio[cd.cur] = cd.ratio;
		row_taken[cd.row] = true;
	}
	for (const Cand& cd : cands)
		if (cur_to_row[cd.cur] >= 0 && cur_to_row[cd.cur] != static_cast<int>(cd.row) && cd.ratio == chosen_ratio[cd.cur])
			rows_[cur_to_row[cd.cur]].ambiguous_match = true;
	// Update rule: rebuild on a structural change, otherwise only a higher confidence may overwrite.
	auto apply = [&](Row& row, const BuiltRow& b) {
		const bool structural = row.last_ids != b.ids;
		const bool higher = b.confidence > row.confidence;
		const bool text_changed = row.text != b.text;
		if (structural || higher) {
			row.text = b.text;
			row.confidence = b.confidence;
			row.diagnostics = b.diagnostics;
		}
		if (text_changed) row.last_update = now;
		if (!row.last_ids.empty() && b.y_top < row.y_top - 0.1f) row.moved_up = true;
		row.x1 = b.x1; row.x2 = b.x2; row.y_top = b.y_top; row.y_center = b.y_center;
		row.has_timestamp = b.has_timestamp;
		row.has_text_segment = b.has_text_segment;
		row.attack_mask = b.attack_mask;
		const bool gapped = std::find(row.notes.begin(), row.notes.end(), "detection_gap") != row.notes.end();
		std::vector<std::string> kept;
		for (const std::string& n : row.notes)
			if (IsRowLevelNote(n)) kept.push_back(n);
		row.uncertain = b.uncertain || b.duplicate_id || !kept.empty();
		row.notes = b.notes;
		for (const std::string& n : kept) AddNote(row.notes, n);
		if (gapped) AddNote(row.notes, "detection_gap");
		if (b.duplicate_id) AddNote(row.notes, "duplicate_provisional_id");
		// v1.1 rule: the same result commit_observations times in a row commits the row.
		if (b.text == row.last_text) ++row.identical_count;
		else { row.identical_count = 1; row.last_text = b.text; }
		if (row.status == RowStatus::Provisional &&
			(row.confidence >= cfg_.commit_confidence || row.identical_count >= cfg_.commit_observations))
			row.status = RowStatus::Committed;
		row.last_ids = b.ids;
		row.all_ids = Union(row.all_ids, b.ids);
		row.last_match_ids = b.match_ids;
		row.all_match_ids = Union(row.all_match_ids, b.match_ids);
		row.last_seen = now;
		row.missing = 0;
		row.visible = true;
	};

	std::vector<bool> seen(rows_.size(), false);
	for (size_t c = 0; c < built.size(); ++c) {
		if (cur_to_row[c] < 0) continue;
		Row& row = rows_[cur_to_row[c]];
		seen[cur_to_row[c]] = true;
		if (row.status == RowStatus::Sent) {
			++report.reappeared_sent;
			row.last_seen = now;
			row.missing = 0;
			row.visible = true;
			continue;
		}
		apply(row, built[c]);
		if (built[c].leftmost_id && built[c].leftmost_id != row.row_id) {
			AddNote(row.notes, "row_id_changed");
			row.uncertain = true;
		}
	}
	for (size_t r = 0; r < rows_.size(); ++r)
		if (!seen[r]) { ++rows_[r].missing; rows_[r].visible = false; }

	// New rows: row id = leftmost tracking id; a continuation row joins the visible row above.
	std::vector<uint64_t> new_row_ids;
	for (size_t c = 0; c < built.size(); ++c) {
		if (cur_to_row[c] >= 0) continue;
		if (built[c].ids.empty() || built[c].leftmost_id == 0) { ++report.untracked_rows; continue; }
		Row row;
		row.row_id = built[c].leftmost_id;
		bool duplicate = false;
		if (FindRow(row.row_id)) {
			// The leftmost id is already used by another row: keep the spec id but flag it.
			duplicate = true;
			row.row_id = next_fallback_row_id_++;
		}
		row.first_seen = now;
		row.last_update = now;
		apply(row, built[c]);
		row.last_update = now;
		if (duplicate) { AddNote(row.notes, "duplicate_provisional_id"); row.uncertain = true; }
		const bool starts = built[c].has_timestamp || built[c].x1 <= cfg_.base_x + cfg_.indent_margin;
		const bool indented = !starts && built[c].x1 <= cfg_.base_x + cfg_.max_indent;
		const bool damage_continuation = !starts && LooksLikeDamageContinuation(built[c].text);
		if (!starts && !indented && !damage_continuation) {
			// The leading text segment was missed, so the indent cannot be judged. Splitting one
			// entry is recoverable; merging two entries corrupts both, so keep it standalone.
			AddNote(row.notes, "indent_unknown");
			row.uncertain = true;
		}
		if (indented || damage_continuation) {
			const Row* above = nullptr;
			for (const Row& r : rows_) {
				if (!r.visible || r.last_seen != now || r.y_center >= built[c].y_center) continue;
				if (damage_continuation &&
					(r.text.find("\xE3\x83\x80\xE3\x83\xA1\xE3\x83\xBC\xE3\x82\xB8") != std::string::npos ||
					 EndsWithTerminal(r.text))) continue;
				if (!above || r.y_center > above->y_center) above = &r;
			}
			if (!above) {
				AddNote(row.notes, "orphan_continuation");
				row.uncertain = true;
			} else if (above->status == RowStatus::Sent) {
				AddNote(row.notes, "child_after_send");
				row.uncertain = true;
			} else if (EndsWithTerminal(above->text) && above->x2 <= cfg_.window_width * 0.85f) {
				// A terminal sentence is a completed log entry. Its following line may align like a
				// wrap, but merging it creates one raw record from several attacks during bursts.
				AddNote(row.notes, "standalone_after_terminal");
				row.uncertain = true;
			} else if (built[c].y_center - above->y_center > cfg_.line_height * 1.6f) {
				AddNote(row.notes, "distant_continuation");
				row.uncertain = true;
			} else {
				row.parent_row_id = above->parent_row_id ? above->parent_row_id : above->row_id;
			}
		}
		size_t pos = rows_.size();
		for (size_t r = 0; r < rows_.size(); ++r)
			if (rows_[r].visible && rows_[r].last_seen == now && rows_[r].y_center > row.y_center) { pos = r; break; }
		rows_.insert(rows_.begin() + pos, row);
		new_row_ids.push_back(row.row_id);
	}
	if (report.untracked_rows) report.warnings.push_back("untracked_rows_skipped");

	// A new tracking id at or below the previous frame's bottom row, persisting new_id_persist_frames,
	// resets the idle timer. "At" covers a one-line scroll where the new row lands on the old bottom.
	if (has_previous_bottom_) {
		for (uint64_t id : new_row_ids) {
			const Row* r = FindRow(id);
			if (r && r->y_center >= previous_bottom_center_)
				pending_bottom_ids_.emplace_back(id, frame.frame_id);
		}
	}
	for (auto it = pending_bottom_ids_.begin(); it != pending_bottom_ids_.end();) {
		const Row* r = FindRow(it->first);
		if (!r || !r->visible) { it = pending_bottom_ids_.erase(it); continue; }
		if (frame.frame_id - it->second + 1 >= cfg_.new_id_persist_frames) {
			last_new_id_time_ = now;
			it = pending_bottom_ids_.erase(it);
		} else ++it;
	}
	previous_bottom_center_ = 0;
	has_previous_bottom_ = false;
	for (const Row& r : rows_)
		if (r.visible) { previous_bottom_center_ = std::max(previous_bottom_center_, r.y_center); has_previous_bottom_ = true; }

	Send(report, frame.frame_id, now, false);

	rows_.erase(std::remove_if(rows_.begin(), rows_.end(), [&](const Row& r) {
		return r.status == RowStatus::Sent && r.missing >= cfg_.exit_grace_frames && now - r.last_seen > cfg_.committed_retention_ms;
	}), rows_.end());
	return report;
}

OfflineRowPipeline::Row* OfflineRowPipeline::FindRow(uint64_t row_id) {
	for (Row& r : rows_) if (r.row_id == row_id) return &r;
	return nullptr;
}

const OfflineRowPipeline::Row* OfflineRowPipeline::FindRow(uint64_t row_id) const {
	for (const Row& r : rows_) if (r.row_id == row_id) return &r;
	return nullptr;
}

void OfflineRowPipeline::Send(FrameReport& report, uint64_t frame_id, uint64_t now, bool eof) {
	const bool idle = !eof;
	for (Row& row : rows_) {
		if (row.parent_row_id == 0 || row.status == RowStatus::Sent) continue;
		const Row* parent = FindRow(row.parent_row_id);
		if (parent && parent->status != RowStatus::Sent) continue;
		row.parent_row_id = 0;
		AddNote(row.notes, "orphaned_parent");
		row.uncertain = true;
	}
	for (size_t i = 0; i < rows_.size(); ++i) {
		Row& parent = rows_[i];
		if (parent.parent_row_id != 0) continue; // only parent rows are send candidates
		if (parent.status == RowStatus::Sent) continue;
		CommitReason why = CommitReason::ScrolledOff;
		bool send = false;
		if (eof) { why = CommitReason::Eof; send = true; }
		else if (parent.missing > 0) {
			const float exit_y = cfg_.viewport_top + cfg_.exit_zone_lines * cfg_.line_height;
			const float burst_exit_y = cfg_.viewport_top + cfg_.burst_exit_lines * cfg_.line_height;
			bool child_at_exit = false;
			bool child_at_burst_exit = false;
			for (const Row& child : rows_) {
				if (child.parent_row_id != parent.row_id || child.status == RowStatus::Sent) continue;
				if (child.y_top <= exit_y &&
					(child.visible || child.missing <= cfg_.exit_grace_frames)) child_at_exit = true;
				if (child.moved_up && child.y_top > exit_y && child.y_top <= burst_exit_y &&
					child.missing <= cfg_.exit_grace_frames) child_at_burst_exit = true;
			}
			const bool parent_at_burst_exit = parent.moved_up && parent.y_top > exit_y &&
				parent.y_top <= burst_exit_y && parent.missing <= cfg_.exit_grace_frames;
			if ((parent.missing >= cfg_.exit_grace_frames && parent.y_top <= exit_y) ||
				child_at_exit || parent_at_burst_exit || child_at_burst_exit) {
				why = CommitReason::ScrolledOff;
				send = true;
			}
		} else if (idle && parent.visible && parent.has_text_segment && !parent.text.empty() &&
			now - parent.last_update >= cfg_.idle_send_ms &&
			parent.text.find("[?]") == std::string::npos &&
			std::find(parent.notes.begin(), parent.notes.end(), "ocr_missing") == parent.notes.end()) {
			// 他の行が常に流れていても、内容更新の止まったこの行を idle 送信する。
			// OCR 欠損はスクロールまたは終了まで保持する。
			why = CommitReason::Idle; send = true;
		}
		if (!send) continue;

		// Gather the parent and its children in screen order. Creation order is the reliable key:
		// a row that has scrolled off keeps its last y, which can sort it above its own parent.
		std::vector<size_t> group{ i };
		bool parent_has_completed_event_child = false;
		for (const Row& candidate : rows_) {
			if (candidate.parent_row_id == parent.row_id && !IsSplitTargetDamage(candidate.text) &&
				(EndsWithTerminal(candidate.text) ||
				 candidate.text.find("\xE3\x83\x80\xE3\x83\xA1\xE3\x83\xBC\xE3\x82\xB8") != std::string::npos)) {
				parent_has_completed_event_child = true;
				break;
			}
		}
		for (size_t j = 0; j < rows_.size(); ++j) {
			if (j == i || rows_[j].status == RowStatus::Sent) continue;
			Row& child = rows_[j];
			const bool direct_child = child.parent_row_id == parent.row_id;
			if (direct_child && IsSplitTargetDamage(child.text) && parent_has_completed_event_child) {
				child.parent_row_id = 0;
				continue;
			}
			const bool close_in_time = child.first_seen >= parent.first_seen &&
				child.first_seen <= parent.last_seen + 1000;
			const float vertical_distance = std::fabs(child.y_top - parent.y_top);
			const bool recovered_orphan = child.parent_row_id == 0 &&
				LooksLikeDamageContinuation(child.text) && !parent_has_completed_event_child &&
				!EndsWithTerminal(parent.text) && close_in_time &&
				vertical_distance <= cfg_.burst_exit_lines * cfg_.line_height &&
				(child.visible || child.missing <= cfg_.exit_grace_frames);
			if (direct_child || recovered_orphan) group.push_back(j);
		}
		std::sort(group.begin(), group.end(), [&](size_t a, size_t b) {
			if (a == i || b == i) return a == i;
			if (rows_[a].first_seen != rows_[b].first_seen) return rows_[a].first_seen < rows_[b].first_seen;
			return rows_[a].y_center < rows_[b].y_center;
		});

		RawLogRecord rec;
		rec.send_id = next_send_id_++;
		rec.frame_id = frame_id;
		rec.capture_time_ms = now;
		rec.first_seen_ms = parent.first_seen;
		rec.has_timestamp = parent.has_timestamp;
		rec.reason = why;
		rec.parent_row_id = parent.row_id;
		rec.session_id = cfg_.session_id;
		rec.status = parent.status;
		rec.confidence = parent.confidence;
		bool uncertain = false;
		std::vector<std::string> notes;
		unsigned mask = 0;
		for (size_t idx : group) {
			Row& r = rows_[idx];
			if (!rec.text.empty()) rec.text += cfg_.wrap_joiner;
			rec.text += r.text;
			rec.diagnostics.insert(rec.diagnostics.end(), r.diagnostics.begin(), r.diagnostics.end());
			mask |= r.attack_mask;
			uncertain |= r.uncertain || r.ambiguous_match;
			for (const std::string& n : r.notes) AddNote(notes, n);
			if (r.ambiguous_match) AddNote(notes, "ambiguous_id_match");
			rec.row_ids.push_back(r.row_id);
			r.status = RowStatus::Sent;
			r.send_id = rec.send_id;
		}
		rec.damage_type = mask == 1 ? 1 : mask == 2 ? 2 : mask == 4 ? 3 : -1;
		// Top exit alone does not prove real scrolling (scroll amount is not estimated).
		if (why == CommitReason::ScrolledOff) { uncertain = true; AddNote(notes, "scroll_off_inferred_from_top_exit"); }
		if (why == CommitReason::Eof) { uncertain = true; AddNote(notes, "eof_flush_possibly_incomplete"); }
		if (rec.text.find("[?]") != std::string::npos) uncertain = true;
		rec.uncertain = uncertain;
		rec.notes = notes;
		report.logs.push_back(std::move(rec));
	}
}

FrameReport OfflineRowPipeline::Flush() {
	FrameReport report;
	if (!config_valid()) { report.error = "invalid config: " + config_error_; return report; }
	if (finished_) { report.error = "pipeline already finished"; return report; }
	report.accepted = true;
	Send(report, last_frame_id_, last_time_ms_, true);
	return report;
}

FrameReport OfflineRowPipeline::Finish() {
	FrameReport report = Flush();
	if (report.accepted) finished_ = true;
	return report;
}

}
