// Log queue tests: the bounded FIFO that carries committed records from the OCR loop to
// CapturePollLogs. Source is UTF-8: compile with MSVC /utf-8 (g++/clang default).
#include "../capture/log_queue.h"

#include <iostream>
#include <string>
#include <vector>

using ff14dps::LogQueue;
using ocr::offline::RawLogRecord;

namespace {
int failures = 0;
#define CHECK(cond) do { if (!(cond)) { ++failures; std::cerr << "FAIL line " << __LINE__ << ": " #cond "\n"; } } while (0)

RawLogRecord Record(uint64_t id, const char* text) {
	RawLogRecord r;
	r.send_id = id;
	r.text = text;
	r.session_id = "s1";
	return r;
}

void EmptyQueue() {
	LogQueue q(4);
	CHECK(q.size() == 0);
	CHECK(q.dropped() == 0);
	CHECK(q.capacity() == 4);
	RawLogRecord out[4];
	CHECK(q.Pop(out, 4) == 0);
}

void FifoOrder() {
	LogQueue q(8);
	CHECK(q.Push(Record(1, "a")));
	CHECK(q.Push(Record(2, "b")));
	CHECK(q.Push(Record(3, "c")));
	CHECK(q.size() == 3);
	RawLogRecord out[8];
	CHECK(q.Pop(out, 8) == 3);
	CHECK(out[0].send_id == 1 && out[0].text == "a");
	CHECK(out[1].send_id == 2 && out[1].text == "b");
	CHECK(out[2].send_id == 3 && out[2].text == "c");
	CHECK(q.size() == 0);
}

void PartialPop() {
	LogQueue q(8);
	for (uint64_t i = 1; i <= 5; ++i) q.Push(Record(i, "x"));
	RawLogRecord out[2];
	CHECK(q.Pop(out, 2) == 2);
	CHECK(out[0].send_id == 1 && out[1].send_id == 2);
	CHECK(q.size() == 3);
	CHECK(q.Pop(out, 2) == 2);
	CHECK(out[0].send_id == 3 && out[1].send_id == 4);
	CHECK(q.Pop(out, 2) == 1);
	CHECK(out[0].send_id == 5);
	CHECK(q.Pop(out, 2) == 0);
}

// A full queue must not lose data silently: the record is refused and counted.
void OverflowIsCounted() {
	LogQueue q(2);
	CHECK(q.Push(Record(1, "a")));
	CHECK(q.Push(Record(2, "b")));
	CHECK(!q.Push(Record(3, "c")));
	CHECK(q.size() == 2);
	CHECK(q.dropped() == 1);
	RawLogRecord out[2];
	CHECK(q.Pop(out, 2) == 2);
	CHECK(out[0].send_id == 1 && out[1].send_id == 2);
	// Draining makes room again, and the drop count is cumulative.
	CHECK(q.Push(Record(4, "d")));
	CHECK(q.dropped() == 1);
}

void BatchPushStopsAtCapacity() {
	LogQueue q(3);
	std::vector<RawLogRecord> batch{ Record(1, "a"), Record(2, "b"), Record(3, "c"), Record(4, "d"), Record(5, "e") };
	CHECK(q.Push(batch.data(), batch.size()) == 3);
	CHECK(q.size() == 3);
	CHECK(q.dropped() == 2);
	RawLogRecord out[3];
	CHECK(q.Pop(out, 3) == 3);
	CHECK(out[2].send_id == 3);
}

void BatchPushRejectsEmptyInput() {
	LogQueue q(3);
	CHECK(q.Push(nullptr, 5) == 0);
	CHECK(q.Push(nullptr, 0) == 0);
	CHECK(q.dropped() == 0);
	RawLogRecord out[3];
	CHECK(q.Pop(nullptr, 3) == 0);
	CHECK(q.Pop(out, 0) == 0);
	CHECK(q.size() == 0);
}

void ClearDropsPendingButKeepsCounter() {
	LogQueue q(4);
	q.Push(Record(1, "a"));
	q.Push(Record(2, "b"));
	q.Clear();
	CHECK(q.size() == 0);
	CHECK(q.dropped() == 0);
	RawLogRecord out[4];
	CHECK(q.Pop(out, 4) == 0);
}

// A zero capacity would make the queue useless, so it is clamped to one slot.
void ZeroCapacityIsClamped() {
	LogQueue q(0);
	CHECK(q.capacity() == 1);
	CHECK(q.Push(Record(1, "a")));
	CHECK(!q.Push(Record(2, "b")));
	CHECK(q.dropped() == 1);
}

// The record payload must survive the queue unchanged; the ABI copy is a separate step.
void PayloadIsPreserved() {
	LogQueue q(4);
	RawLogRecord r;
	r.send_id = 42;
	r.frame_id = 7;
	r.capture_time_ms = 1000;
	r.first_seen_ms = 900;
	r.text = "Ody Baker@Ifritの攻撃";
	r.has_timestamp = true;
	r.damage_type = 1;
	r.reason = ocr::offline::CommitReason::Idle;
	r.uncertain = true;
	r.notes = { "low_confidence" };
	r.row_ids = { 11, 12 };
	r.parent_row_id = 11;
	r.confidence = 0.75f;
	r.status = ocr::offline::RowStatus::Committed;
	r.session_id = "s9";
	q.Push(r);
	RawLogRecord out[1];
	CHECK(q.Pop(out, 1) == 1);
	CHECK(out[0].send_id == 42 && out[0].frame_id == 7);
	CHECK(out[0].capture_time_ms == 1000 && out[0].first_seen_ms == 900);
	CHECK(out[0].text == r.text);
	CHECK(out[0].has_timestamp && out[0].damage_type == 1);
	CHECK(out[0].reason == ocr::offline::CommitReason::Idle);
	CHECK(out[0].uncertain);
	CHECK(out[0].notes.size() == 1 && out[0].notes[0] == "low_confidence");
	CHECK(out[0].row_ids.size() == 2 && out[0].row_ids[1] == 12);
	CHECK(out[0].parent_row_id == 11);
	CHECK(out[0].confidence == 0.75f);
	CHECK(out[0].status == ocr::offline::RowStatus::Committed);
	CHECK(out[0].session_id == "s9");
}

}

int main() {
	EmptyQueue();
	FifoOrder();
	PartialPop();
	OverflowIsCounted();
	BatchPushStopsAtCapacity();
	BatchPushRejectsEmptyInput();
	ClearDropsPendingButKeepsCounter();
	ZeroCapacityIsClamped();
	PayloadIsPreserved();
	if (failures) { std::cerr << failures << " check(s) failed\n"; return 1; }
	std::cout << "log_queue_tests: all checks passed\n";
	return 0;
}
