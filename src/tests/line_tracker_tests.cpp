#include "line_tracker.h"
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
ocr::Detection Box(float x, float y, float w, float h, float confidence = 0.9f) {
	return {{{{x,y},{x+w,y},{x+w,y+h},{x,y+h}}}, confidence};
}
void Require(bool condition, const char* message) {
	if (!condition) throw std::runtime_error(message);
}
}

int main() {
	try {
		auto lines = ocr::GroupLineFragments({Box(40, 10, 20, 10, 0.8f), Box(5, 10, 30, 10),
											   Box(5, 30, 30, 10), Box(80, 10, 20, 10)});
		Require(lines.size() == 3, "Fragment grouping merged or split the wrong regions");
		Require(lines[0].box[0].x == 5 && lines[0].box[1].x == 60, "Merged box bounds are wrong");
		Require(lines[0].confidence == 0.8f, "Merged confidence should retain the weakest detection");
		Require(lines[2].box[0].y == 30, "Vertical reading order is wrong");
		Require(ocr::GroupLineFragments({}).empty(), "Empty detections should remain empty");
		std::cout << "Line grouping tests passed\n";
		return 0;
	} catch (const std::exception& e) {
		std::cerr << e.what() << '\n';
		return 1;
	}
}
