#pragma once

#include <cstdint>

class FrameRateLimiter {
public:
	static constexpr uint32_t MaxFramesPerSecond = 240;

	bool SetRate(uint32_t framesPerSecond) noexcept {
		if (framesPerSecond > MaxFramesPerSecond) return false;
		if (rate_ != framesPerSecond) {
			rate_ = framesPerSecond;
			Reset();
		}
		return true;
	}

	void Reset() noexcept { initialized_ = false; }

	bool ShouldProcess(int64_t timestamp) noexcept {
		if (rate_ == 0) return true;
		const int64_t interval = (10000000LL + rate_ - 1) / rate_;
		if (!initialized_ || timestamp < lastTimestamp_) {
			initialized_ = true;
			lastTimestamp_ = timestamp;
			nextTimestamp_ = timestamp + interval;
			return true;
		}
		lastTimestamp_ = timestamp;
		if (timestamp < nextTimestamp_) return false;
		// Keep the cadence aligned after an early or late source frame.
		nextTimestamp_ += ((timestamp - nextTimestamp_) / interval + 1) * interval;
		return true;
	}

private:
	uint32_t rate_ = 0;
	bool initialized_ = false;
	int64_t lastTimestamp_ = 0;
	int64_t nextTimestamp_ = 0;
};
