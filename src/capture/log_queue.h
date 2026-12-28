#pragma once

// Bounded, thread-safe FIFO of committed battle-log records (standard C++ only).
//
// The producer (the OCR loop, or a test) pushes; the C# side drains through CapturePollLogs.
// A captured frame may be overwritten when the consumer is slow, but a log record feeds the
// numeric totals, so a full queue must never lose data silently: Push reports the drop and the
// running count is exposed through CaptureStatus::logs_dropped.
//
// Spec: PROJECT_STATUS.md section 5 "Phase 3".

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <utility>

#include "offline_rows.h"

namespace ff14dps {

class LogQueue {
public:
	explicit LogQueue(size_t capacity = 4096) : capacity_(capacity ? capacity : 1) {}

	// Returns false when the queue is full; the record is dropped and dropped() increases.
	bool Push(const ocr::offline::RawLogRecord& record) {
		std::lock_guard lock(mutex_);
		if (items_.size() >= capacity_) {
			++dropped_;
			return false;
		}
		items_.push_back(record);
		return true;
	}

	// Pushes as many records as fit and returns how many were accepted. The rest are counted
	// as dropped, so a caller can report "N of M lost" without inspecting the queue.
	size_t Push(const ocr::offline::RawLogRecord* records, size_t count) {
		if (!records || !count) return 0;
		std::lock_guard lock(mutex_);
		size_t accepted = 0;
		while (accepted < count && items_.size() < capacity_) {
			items_.push_back(records[accepted]);
			++accepted;
		}
		dropped_ += count - accepted;
		return accepted;
	}

	// Moves up to `capacity` records out of the queue, oldest first.
	size_t Pop(ocr::offline::RawLogRecord* out, size_t capacity) {
		if (!out || !capacity) return 0;
		std::lock_guard lock(mutex_);
		size_t count = 0;
		while (count < capacity && !items_.empty()) {
			out[count++] = std::move(items_.front());
			items_.pop_front();
		}
		return count;
	}

	size_t size() const {
		std::lock_guard lock(mutex_);
		return items_.size();
	}

	uint64_t dropped() const {
		std::lock_guard lock(mutex_);
		return dropped_;
	}

	size_t capacity() const { return capacity_; }

	void Clear() {
		std::lock_guard lock(mutex_);
		items_.clear();
	}

private:
	mutable std::mutex mutex_;
	std::deque<ocr::offline::RawLogRecord> items_;
	size_t capacity_;
	uint64_t dropped_ = 0;
};

}
