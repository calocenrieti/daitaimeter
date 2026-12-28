#pragma once

// Internal (not exported) access to the capture session, for other translation units of the DLL.
// The public surface stays in capture_api.h; this header only exists so the OCR loop can reach
// the session's log queue and the newest frame without a second copy of the capture state.

#include <d3d11.h>

#include "capture_api.h"
#include "log_queue.h"

namespace ff14dps::internal {

// Returns the log queue owned by the session, or nullptr when session is null.
LogQueue* SessionLogQueue(void* session);

// Adds one reference to the newest captured frame. Returns false when no frame is available.
// Unlike CaptureAcquireFrame this does not take the frame away from the preview consumer.
bool AcquireLatestFrame(void* session, ID3D11Texture2D** texture, CaptureFrameInfo* info);

}
