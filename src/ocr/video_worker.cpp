#include "ocr_core.h"
#include "line_tracker.h"
#include <fcntl.h>
#include <io.h>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace {
std::string Json(const std::string& value) {
	std::ostringstream out;
	out << '"';
	for (unsigned char c : value) {
		switch (c) {
		case '"': out << "\\\""; break;
		case '\\': out << "\\\\"; break;
		case '\n': out << "\\n"; break;
		case '\r': out << "\\r"; break;
		case '\t': out << "\\t"; break;
		default:
			if (c < 32) out << "\\u00" << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(c) << std::dec;
			else out << static_cast<char>(c);
		}
	}
	return out.str() + '"';
}
void ReadExact(char* data, std::streamsize size) {
	if (!std::cin.read(data, size)) throw std::runtime_error("Incomplete frame input");
}
}

int wmain(int argc, wchar_t** argv) {
	try {
		if (argc != 5) throw std::invalid_argument("Usage: video_worker <models> <width> <height> <baseline|tracked>");
		int width = std::stoi(argv[2]), height = std::stoi(argv[3]);
		if (width <= 0 || height <= 0 || width > 8192 || height > 8192) throw std::invalid_argument("Invalid frame dimensions");
		const std::wstring mode(argv[4]);
		if (mode != L"baseline" && mode != L"tracked") throw std::invalid_argument("Invalid mode");
		_setmode(_fileno(stdin), _O_BINARY);
		_setmode(_fileno(stdout), _O_BINARY);
		ocr::Engine engine(argv[1]);
		ocr::LineTracker tracker;
		cv::Mat image(height, width, CV_8UC3);
		std::cout << "{\"ready\":true}" << std::endl;
		while (std::cin.peek() != std::char_traits<char>::eof()) {
			uint64_t frame_number;
			double timestamp;
			ReadExact(reinterpret_cast<char*>(&frame_number), sizeof(frame_number));
			ReadExact(reinterpret_cast<char*>(&timestamp), sizeof(timestamp));
			ReadExact(reinterpret_cast<char*>(image.data), static_cast<std::streamsize>(image.total() * image.elemSize()));
			auto start = std::chrono::steady_clock::now();
			ocr::TrackingFrame frame;
			if (mode == L"tracked") frame = tracker.Process(engine, image, timestamp);
			else {
				for (const auto& detection : ocr::GroupLineFragments(engine.Detect(image))) {
					auto text = engine.RecognizeRegion(image, detection);
					frame.lines.push_back({0, detection, text, true, false, true, {{text.text, text.confidence, 1}}, false});
					++frame.recognition_count;
				}
			}
			const double elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
			std::ostringstream out;
			out << std::setprecision(9) << "{\"frame\":" << frame_number << ",\"time_seconds\":" << timestamp
				<< ",\"elapsed_ms\":" << elapsed << ",\"recognition_count\":" << frame.recognition_count
				<< ",\"scroll_y\":";
			if (frame.scroll_y) out << *frame.scroll_y; else out << "null";
			out << ",\"possible_missed_lines\":" << (frame.possible_missed_lines ? "true" : "false") << ",\"lost_ids\":[";
			for (size_t i = 0; i < frame.lost_ids.size(); ++i) { if (i) out << ','; out << frame.lost_ids[i]; }
			out << "],\"lines\":[";
			for (size_t i = 0; i < frame.lines.size(); ++i) {
				if (i) out << ',';
				const auto& line = frame.lines[i];
				out << "{\"track_id\":";
				if (mode == L"baseline") out << "null"; else out << line.id;
				out << ",\"new\":" << (line.is_new ? "true" : "false") << ",\"ambiguous\":" << (line.ambiguous ? "true" : "false")
					<< ",\"recognized\":" << (line.recognized ? "true" : "false") << ",\"box\":[";
				for (size_t p = 0; p < 4; ++p) {
					if (p) out << ',';
					out << '[' << line.detection.box[p].x << ',' << line.detection.box[p].y << ']';
				}
				out << "],\"detection_confidence\":" << line.detection.confidence << ",\"text\":" << Json(line.recognition.text)
					<< ",\"recognition_confidence\":" << line.recognition.confidence
					<< ",\"candidates_truncated\":" << (line.candidates_truncated ? "true" : "false") << ",\"candidates\":[";
				for (size_t c = 0; c < line.candidates.size(); ++c) {
					if (c) out << ',';
					const auto& candidate = line.candidates[c];
					out << "{\"text\":" << Json(candidate.text) << ",\"best_confidence\":" << candidate.best_confidence
						<< ",\"observations\":" << candidate.observations << '}';
				}
				out << "]}";
			}
			out << "]}";
			std::cout << out.str() << std::endl;
			if (!std::cout) throw std::runtime_error("Cannot write output");
		}
		if (!std::cin.eof()) throw std::runtime_error("Cannot read frame input");
		return 0;
	} catch (const std::exception& e) {
		std::cerr << "Video OCR failed: " << e.what() << '\n';
		return 1;
	}
}
