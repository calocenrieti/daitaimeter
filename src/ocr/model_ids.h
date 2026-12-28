#pragma once

// Explicit model class id -> ItemKind conversion for model/best_fp16.onnx.
//
// The model has 11 classes and carries no class-name metadata, so the mapping lives here and
// nowhere else. Never static_cast a model class id into ItemKind: the two only agree by
// construction, and a retrain that reorders classes would silently shift every row.
//
// Spec: dps_ocr_spec.md "クラス定義" and "トラッキング・行・送信の状態モデル（2026-12-22）".

#include "offline_rows.h"

namespace ocr::model {

inline constexpr int kClassCount = 11;

struct ClassInfo {
	int id = 0;
	const char* name = "";            // model class name; used in JSON output and logs
	offline::ItemKind kind = offline::ItemKind::TextSegment;
	const char* token = nullptr;      // replacement text for icons; nullptr for text classes
	bool is_text = false;             // true: OCR target
};

// Index == class id. Keep in sync with the model's data.yaml order.
inline constexpr ClassInfo kClasses[kClassCount] = {
	{0, "text_segment", offline::ItemKind::TextSegment, nullptr, true},
	{1, "icon_phys", offline::ItemKind::IconPhys, "[PHYS]", false},
	{2, "icon_mag", offline::ItemKind::IconMag, "[MAG]", false},
	{3, "icon_spec", offline::ItemKind::IconSpec, "[SPEC]", false},
	{4, "icon_server", offline::ItemKind::IconServer, "@", false},
	{5, "icon_buff", offline::ItemKind::IconBuff, "[BUFF]", false},
	{6, "icon_debuff", offline::ItemKind::IconDebuff, "[DEBUFF]", false},
	{7, "icon_pop", offline::ItemKind::IconPop, "[POP]", false},
	{8, "icon_arrow", offline::ItemKind::IconArrow, "\xE2\x87\x92", false},
	{9, "timestamp", offline::ItemKind::Timestamp, nullptr, true},
	{10, "icon_hq", offline::ItemKind::IconHq, "[HQ]", false},
};

inline const ClassInfo* Find(int class_id) {
	if (class_id < 0 || class_id >= kClassCount) return nullptr;
	return &kClasses[class_id];
}

inline const char* ClassName(int class_id) {
	const ClassInfo* info = Find(class_id);
	return info ? info->name : "unknown";
}

inline bool ToItemKind(int class_id, offline::ItemKind& kind) {
	const ClassInfo* info = Find(class_id);
	if (!info) return false;
	kind = info->kind;
	return true;
}

// Replacement text for an icon class; nullptr for text classes and unknown ids.
inline const char* Token(int class_id) {
	const ClassInfo* info = Find(class_id);
	return info ? info->token : nullptr;
}

inline bool IsText(int class_id) {
	const ClassInfo* info = Find(class_id);
	return info && info->is_text;
}

}
