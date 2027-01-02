#pragma once

#include <stdint.h>
#include <windows.h>

#ifdef FF14DPSDLL_EXPORTS
#define CAPTURE_API extern "C" __declspec(dllexport)
#else
#define CAPTURE_API extern "C" __declspec(dllimport)
#endif

// All functions return HRESULT values. The session must not be used concurrently
// with CaptureDestroy. CaptureAcquireFrame transfers one COM reference to the caller.
struct CaptureRect { int32_t x, y, width, height; };
struct CaptureWindow { HWND hwnd; uint32_t process_id; };
struct CaptureStatus {
	uint32_t running;
	int32_t error;
	uint64_t frames_received;
	uint64_t frames_replaced;
	int32_t content_width;
	int32_t content_height;
	// Committed battle-log records still waiting in the queue, and how many were dropped
	// because the queue was full. A non-zero logs_dropped means the totals are incomplete.
	uint64_t logs_pending;
	uint64_t logs_dropped;
	// Adapter the capture device runs on. Valid once a frame has arrived.
	LUID adapter_luid;
};
struct CaptureFrameInfo {
	uint64_t sequence;
	int64_t system_relative_time_100ns;
	uint32_t width;
	uint32_t height;
	uint32_t dxgi_format;
	LUID adapter_luid;
};

// ---------------------------------------------------------------------------
// Battle-log transfer (Phase 3)
//
// Strings are UTF-8 and NUL terminated inside fixed-size buffers. The DLL owns the memory:
// CapturePollLogs copies records into the caller's array, so nothing has to be freed.
// A string longer than its buffer is truncated and the untruncated byte length is reported in
// text_length, so the caller can detect the loss instead of parsing a half line.
// ---------------------------------------------------------------------------
#define CAPTURE_LOG_TEXT_CAPACITY 1024
#define CAPTURE_LOG_SESSION_CAPACITY 64
#define CAPTURE_LOG_NOTE_CAPACITY 64
#define CAPTURE_LOG_NOTE_COUNT 4
#define CAPTURE_LOG_ROW_ID_COUNT 8
#define CAPTURE_LOG_DIAGNOSTIC_CAPACITY 8192

// Mirrors ocr::offline::RawLogRecord (src/ocr/offline_rows.h). Keep the two in sync.
struct CaptureLogRecord {
	uint64_t send_id;
	uint64_t frame_id;
	uint64_t capture_time_ms;
	uint64_t first_seen_ms;
	char text[CAPTURE_LOG_TEXT_CAPACITY];
	uint32_t text_length;      // UTF-8 byte length before truncation
	uint32_t has_timestamp;
	int32_t damage_type;       // -1 unknown, 0 no icon, 1 PHYS, 2 MAG, 3 SPEC
	int32_t reason;            // 0 scrolled_off, 1 idle, 2 eof
	uint32_t uncertain;
	uint32_t note_count;
	char notes[CAPTURE_LOG_NOTE_COUNT][CAPTURE_LOG_NOTE_CAPACITY];
	uint32_t row_id_count;
	uint64_t row_ids[CAPTURE_LOG_ROW_ID_COUNT];
	uint64_t parent_row_id;
	float confidence;
	int32_t status;            // 0 provisional, 1 committed, 2 sent
	char session_id[CAPTURE_LOG_SESSION_CAPACITY];
	uint32_t diagnostic_length;
	char diagnostics[CAPTURE_LOG_DIAGNOSTIC_CAPACITY];
};

// With windows == nullptr, capacity must be zero; count receives the required size.
CAPTURE_API HRESULT __cdecl CaptureEnumerateWindows(CaptureWindow* windows, uint32_t capacity, uint32_t* count);
CAPTURE_API HRESULT __cdecl CaptureCreate(void** session);
CAPTURE_API HRESULT __cdecl CaptureStart(void* session, HWND window, CaptureRect rect);
CAPTURE_API HRESULT __cdecl CaptureStop(void* session);
// 0 disables throttling (the default); 1-240 sets the target maximum average FPS.
CAPTURE_API HRESULT __cdecl CaptureSetFrameRate(void* session, uint32_t frames_per_second);
CAPTURE_API HRESULT __cdecl CaptureGetStatus(void* session, CaptureStatus* status);
// S_FALSE means that no new frame is available. texture is ID3D11Texture2D*.
CAPTURE_API HRESULT __cdecl CaptureAcquireFrame(void* session, void** texture, CaptureFrameInfo* info);
CAPTURE_API HRESULT __cdecl CaptureDestroy(void* session);

// Two-pass, like CaptureEnumerateWindows: with records == nullptr, capacity must be zero and
// count receives the number of queued records without removing any. Otherwise up to capacity
// records are removed from the queue, oldest first, and count receives how many were written.
// A short read is normal; call again until count is zero.
CAPTURE_API HRESULT __cdecl CapturePollLogs(void* session, CaptureLogRecord* records, uint32_t capacity, uint32_t* count);
// Queues records produced outside the DLL (tests, a replay, a future C# producer). Records that
// do not fit are dropped and counted in CaptureStatus::logs_dropped. pushed may be null.
CAPTURE_API HRESULT __cdecl CapturePushLogs(void* session, const CaptureLogRecord* records, uint32_t count, uint32_t* pushed);

// ---------------------------------------------------------------------------
// OCR loop (x64 only; returns E_NOTIMPL on Win32, where the inference pipeline is not built)
//
// CaptureCreateOcr must be called after CaptureStart, because the pipeline needs the captured
// region size and the adapter the capture device runs on. While an OCR session exists, call
// CaptureProcessFrame from one thread; it takes the newest captured frame, runs detection and
// OCR, and queues the committed log records for CapturePollLogs. CaptureAcquireFrame may still
// be used for a preview: the OCR loop copies the frame instead of taking it.
// ---------------------------------------------------------------------------
struct CaptureOcrConfig {
	const wchar_t* model_directory; // directory holding best_fp16.onnx and the OCR models
	uint32_t gpu;                   // 0: CPU execution provider only
	uint32_t gpu_ocr;               // 0: OCR on CPU even when detection runs on the GPU
	uint32_t ocr_batch;             // 0: dynamic batch
	uint32_t ocr_crop_margin;       // pixels added around each YOLO text detection
	const char* ep_policy;          // null or "auto": Windows ML catalog search order
	const wchar_t* debug_frame_log_path; // null outside debug recording; one JSON object per frame
};

CAPTURE_API HRESULT __cdecl CaptureCreateOcr(void* session, const CaptureOcrConfig* config, void** ocr);
// Creates the same OCR pipeline without a live WGC capture. RGBA frames must match these dimensions.
CAPTURE_API HRESULT __cdecl CaptureCreateReplayOcr(void* session, const CaptureOcrConfig* config,
	uint32_t width, uint32_t height, void** ocr);
// S_FALSE means that no new frame was available. logs_pushed may be null.
CAPTURE_API HRESULT __cdecl CaptureProcessFrame(void* ocr, uint32_t* logs_pushed);
// Processes one tightly or padded-row RGBA video frame and queues committed logs.
CAPTURE_API HRESULT __cdecl CaptureProcessRgbaFrame(void* ocr, const uint8_t* rgba, uint32_t width,
	uint32_t height, uint32_t row_stride, uint64_t time_ms, uint32_t* logs_pushed);
// Sends every pending row with reason eof without ending the OCR session.
CAPTURE_API HRESULT __cdecl CaptureFlushOcr(void* ocr, uint32_t* logs_pushed);
// Sends every pending row with reason eof and queues it. Call once before CaptureDestroyOcr.
CAPTURE_API HRESULT __cdecl CaptureFinishOcr(void* ocr, uint32_t* logs_pushed);
CAPTURE_API HRESULT __cdecl CaptureDestroyOcr(void* ocr);

// ---------------------------------------------------------------------------
// Windows ML discovery (x64 only; returns E_NOTIMPL on Win32)
//
// CaptureProbeOcr reports the DXGI adapters, the Windows ML execution provider catalog and the
// order the pipeline will try them in. It touches no model and no capture session, so it is cheap
// enough to run at startup.
//
// CaptureWarmUpOcr builds the pipeline once for the given frame size and releases it again. An
// existing compiled model for the same model contents, hardware and shape is reused; a missing or
// stale model is compiled before the first measurement instead of during it. The frame size must
// be the captured region size, because the engine is built for one shape.
//
// Both write UTF-8 text into `report`. With report == nullptr, capacity must be zero and
// `required` receives the byte count including the terminator. A report longer than capacity is
// truncated and still NUL terminated.
// ---------------------------------------------------------------------------
typedef void (CALLBACK* CaptureOcrProgressCallback)(const char* provider);

CAPTURE_API HRESULT __cdecl CaptureProbeOcr(char* report, uint32_t capacity, uint32_t* required);
CAPTURE_API HRESULT __cdecl CaptureWarmUpOcr(const wchar_t* model_directory, uint32_t width,
	uint32_t height, CaptureOcrProgressCallback progress, char* report, uint32_t capacity,
	uint32_t* required);
