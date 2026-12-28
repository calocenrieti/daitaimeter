#include "frame_rate_limiter.h"
#include <cassert>
#include <cstdint>
#include <cstdio>

static unsigned CountFrames(uint32_t sourceFps, uint32_t targetFps, unsigned seconds) {
	FrameRateLimiter limiter;
	assert(limiter.SetRate(targetFps));
	unsigned count = 0;
	for (uint64_t frame = 0; frame < static_cast<uint64_t>(sourceFps) * seconds; ++frame) {
		if (limiter.ShouldProcess(static_cast<int64_t>(frame * 10000000 / sourceFps))) ++count;
	}
	return count;
}

int main() {
	assert(CountFrames(60, 0, 10) == 600);
	assert(CountFrames(60, 60, 10) >= 599);
	assert(CountFrames(144, 60, 10) == 600);
	assert(CountFrames(60, 20, 10) == 200);
	assert(CountFrames(60, 1, 10) == 10);
	assert(CountFrames(30, 60, 10) == 300);

	FrameRateLimiter limiter;
	assert(limiter.SetRate(5));
	assert(limiter.ShouldProcess(0));
	assert(!limiter.ShouldProcess(1000000));
	assert(!limiter.SetRate(241));
	assert(!limiter.ShouldProcess(1500000));
	assert(limiter.SetRate(10));
	assert(limiter.ShouldProcess(1500000));
	assert(!limiter.ShouldProcess(2000000));
	assert(limiter.ShouldProcess(2500000));
	assert(limiter.SetRate(0));
	assert(limiter.ShouldProcess(2500000));
	assert(limiter.ShouldProcess(2500000));
	assert(limiter.SetRate(1));
	assert(limiter.ShouldProcess(50000000));
	assert(limiter.ShouldProcess(0));
	limiter.Reset();
	assert(limiter.ShouldProcess(0));
	assert(limiter.SetRate(240));
	std::puts("frame rate tests passed");
}
