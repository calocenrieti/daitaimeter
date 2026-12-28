#include "ocr_core.h"

#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <stdexcept>

namespace ocr {
namespace {

std::array<cv::Point2f, 4> OrderedBox(const cv::RotatedRect& rect) {
	cv::Point2f points[4];
	rect.points(points);
	std::sort(points, points + 4, [](auto a, auto b) { return a.x < b.x; });
	if (points[0].y > points[1].y) std::swap(points[0], points[1]);
	if (points[2].y > points[3].y) std::swap(points[2], points[3]);
	return {points[0], points[2], points[3], points[1]};
}

std::vector<float> ToChw(const cv::Mat& image, const std::array<float, 3>& mean,
						 const std::array<float, 3>& scale) {
	const size_t plane = static_cast<size_t>(image.rows) * image.cols;
	std::vector<float> tensor(plane * 3);
	for (int y = 0; y < image.rows; ++y) {
		const auto* row = image.ptr<cv::Vec3b>(y);
		for (int x = 0; x < image.cols; ++x) {
			for (int c = 0; c < 3; ++c) {
				tensor[c * plane + static_cast<size_t>(y) * image.cols + x] =
					(row[x][c] / 255.0f - mean[c]) * scale[c];
			}
		}
	}
	return tensor;
}

Ort::Value Run(Ort::Session& session, std::vector<float>& data, const std::array<int64_t, 4>& shape) {
	Ort::AllocatorWithDefaultOptions allocator;
	auto input_name = session.GetInputNameAllocated(0, allocator);
	auto output_name = session.GetOutputNameAllocated(0, allocator);
	const char* inputs[] = {input_name.get()};
	const char* outputs[] = {output_name.get()};
	auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
	auto tensor = Ort::Value::CreateTensor<float>(memory, data.data(), data.size(), shape.data(), shape.size());
	auto result = session.Run(Ort::RunOptions{nullptr}, inputs, &tensor, 1, outputs, 1);
	return std::move(result.at(0));
}

float BoxScore(const cv::Mat& map, const std::array<cv::Point2f, 4>& box) {
	std::vector<cv::Point> points;
	for (const auto& p : box) points.emplace_back(static_cast<int>(p.x), static_cast<int>(p.y));
	cv::Rect bounds = cv::boundingRect(points) & cv::Rect(0, 0, map.cols, map.rows);
	if (bounds.empty()) return 0.0f;
	for (auto& p : points) p -= bounds.tl();
	cv::Mat mask(bounds.size(), CV_8UC1, cv::Scalar(0));
	cv::fillPoly(mask, std::vector<std::vector<cv::Point>>{points}, cv::Scalar(1));
	return static_cast<float>(cv::mean(map(bounds), mask)[0]);
}

std::vector<Detection> RunDetector(Ort::Session& session, const cv::Mat& image) {
	const double ratio = std::min(4000.0 / std::max(image.rows, image.cols),
								  std::max(1.0, 736.0 / std::min(image.rows, image.cols)));
	const int height = std::max(32, static_cast<int>(std::round(image.rows * ratio / 32.0)) * 32);
	const int width = std::max(32, static_cast<int>(std::round(image.cols * ratio / 32.0)) * 32);
	cv::Mat resized;
	cv::resize(image, resized, cv::Size(width, height));
	auto input = ToChw(resized, {0.485f, 0.456f, 0.406f}, {1.0f / 0.229f, 1.0f / 0.224f, 1.0f / 0.225f});
	auto output = Run(session, input, {1, 3, height, width});
	auto shape = output.GetTensorTypeAndShapeInfo().GetShape();
	if (shape.size() != 4 || shape[0] != 1 || shape[1] != 1 || shape[2] != height || shape[3] != width)
		throw std::runtime_error("Unexpected detector output shape");
	cv::Mat map(height, width, CV_32F, output.GetTensorMutableData<float>());
	if (!cv::checkRange(map)) throw std::runtime_error("Detector output contains non-finite values");
	cv::Mat bitmap;
	cv::compare(map, 0.2, bitmap, cv::CMP_GT);
	std::vector<std::vector<cv::Point>> contours;
	cv::findContours(bitmap, contours, cv::RETR_LIST, cv::CHAIN_APPROX_SIMPLE);
	if (contours.size() > 3000) throw std::runtime_error("Detector exceeded 3000 candidate contours");
	std::vector<Detection> result;
	for (size_t i = 0; i < contours.size(); ++i) {
		auto rect = cv::minAreaRect(contours[i]);
		if (std::min(rect.size.width, rect.size.height) < 3.0f) continue;
		const float score = BoxScore(map, OrderedBox(rect));
		if (score < 0.45f) continue;
		const float perimeter = 2.0f * (rect.size.width + rect.size.height);
		if (perimeter <= 0.0f) continue;
		const float distance = rect.size.area() * 1.4f / perimeter;
		// DB's round offset of a rectangle has this same minimum-area enclosing rectangle.
		rect.size.width += 2.0f * distance;
		rect.size.height += 2.0f * distance;
		if (std::min(rect.size.width, rect.size.height) < 5.0f) continue;
		auto box = OrderedBox(rect);
		for (auto& p : box) {
			p.x = std::clamp(p.x * image.cols / width, 0.0f, static_cast<float>(image.cols - 1));
			p.y = std::clamp(p.y * image.rows / height, 0.0f, static_cast<float>(image.rows - 1));
		}
		result.push_back({box, score});
	}
	std::sort(result.begin(), result.end(), [](const Detection& a, const Detection& b) {
		if (a.box[0].y != b.box[0].y) return a.box[0].y < b.box[0].y;
		return a.box[0].x < b.box[0].x;
	});
	return result;
}

cv::Mat Crop(const cv::Mat& image, const std::array<cv::Point2f, 4>& box) {
	int width = static_cast<int>(std::max(cv::norm(box[0] - box[1]), cv::norm(box[2] - box[3])));
	int height = static_cast<int>(std::max(cv::norm(box[0] - box[3]), cv::norm(box[1] - box[2])));
	if (width < 2 || height < 2) throw std::runtime_error("Detected box is too small to crop");
	const std::array<cv::Point2f, 4> target = {{{0, 0}, {static_cast<float>(width - 1), 0},
		{static_cast<float>(width - 1), static_cast<float>(height - 1)}, {0, static_cast<float>(height - 1)}}};
	cv::Mat crop;
	cv::warpPerspective(image, crop, cv::getPerspectiveTransform(box.data(), target.data()),
						cv::Size(width, height), cv::INTER_LINEAR, cv::BORDER_REPLICATE);
	if (height >= width * 1.5) cv::rotate(crop, crop, cv::ROTATE_90_COUNTERCLOCKWISE);
	return crop;
}

RecognitionInput PrepareCrop(const cv::Mat& crop) {
	const int resized_width = static_cast<int>(std::ceil(48.0 * crop.cols / crop.rows));
	const int width = std::max(320, resized_width);
	if (width > 3200) throw std::runtime_error("Recognition crop exceeds supported width of 3200 pixels");
	cv::Mat resized;
	cv::resize(crop, resized, cv::Size(resized_width, 48));
	auto normalized = ToChw(resized, {0.5f, 0.5f, 0.5f}, {2.0f, 2.0f, 2.0f});
	std::vector<float> input(static_cast<size_t>(3) * 48 * width, 0.0f);
	for (int c = 0; c < 3; ++c)
		for (int y = 0; y < 48; ++y)
			std::copy_n(normalized.data() + (c * 48 + y) * resized_width, resized_width,
						input.data() + (c * 48 + y) * width);
	return {std::move(input), {1, 3, 48, width}};
}

DecodedText RecognizeCrop(Ort::Session& session, const cv::Mat& crop, const std::vector<std::string>& dictionary) {
	auto input = PrepareCrop(crop);
	auto output = Run(session, input.data, input.shape);
	auto info = output.GetTensorTypeAndShapeInfo();
	auto shape = info.GetShape();
	if (shape.size() != 3 || shape[0] != 1 || shape[1] <= 0 || shape[2] != static_cast<int64_t>(dictionary.size()))
		throw std::runtime_error("Recognizer output shape does not match the dictionary");
	return DecodeCtc(output.GetTensorData<float>(), static_cast<size_t>(shape[1]), static_cast<size_t>(shape[2]), dictionary);
}

}

RecognitionInput PrepareRecognitionInput(const cv::Mat& image, const Detection& detection) {
	if (image.empty() || image.type() != CV_8UC3) throw std::invalid_argument("Expected a non-empty 8-bit BGR image");
	return PrepareCrop(Crop(image, detection.box));
}

DecodedText DecodeCtc(const float* probabilities, size_t steps, size_t classes,
					  const std::vector<std::string>& dictionary) {
	if (!probabilities || classes == 0 || classes != dictionary.size())
		throw std::invalid_argument("Invalid CTC input or dictionary");
	std::string text;
	double confidence = 0.0;
	size_t count = 0, previous = std::numeric_limits<size_t>::max();
	for (size_t t = 0; t < steps; ++t) {
		const float* row = probabilities + t * classes;
		const size_t index = static_cast<size_t>(std::max_element(row, row + classes) - row);
		if (!std::isfinite(row[index])) throw std::runtime_error("Non-finite CTC confidence");
		if (index != 0 && index != previous) {
			text += dictionary[index];
			confidence += row[index];
			++count;
		}
		previous = index;
	}
	return {text, count ? static_cast<float>(confidence / count) : 0.0f};
}

Recognizer::Recognizer(const std::filesystem::path& model_directory)
	: env_(ORT_LOGGING_LEVEL_WARNING, "ff14-ocr-rec") {
	options_.SetIntraOpNumThreads(4);
	options_.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
	session_ = Ort::Session(env_, (model_directory / L"PP-OCRv6_small_rec.onnx").c_str(), options_);
	LoadDictionary(model_directory / L"ppocrv6_dict.txt");
}

Recognizer::Recognizer(const std::filesystem::path& model_path, const std::filesystem::path& dictionary_path,
	const Ort::SessionOptions& options)
	: env_(ORT_LOGGING_LEVEL_WARNING, "ff14-ocr-rec"), session_(env_, model_path.c_str(), options) {
	LoadDictionary(dictionary_path);
}

void Recognizer::LoadDictionary(const std::filesystem::path& dictionary_path) {
	std::ifstream file(dictionary_path, std::ios::binary);
	if (!file) throw std::runtime_error("Cannot open OCR dictionary");
	dictionary_.push_back("");
	std::string line;
	while (std::getline(file, line)) {
		if (!line.empty() && line.back() == '\r') line.pop_back();
		if (line.empty()) throw std::runtime_error("OCR dictionary contains an empty entry");
		dictionary_.push_back(line);
	}
	if (file.bad()) throw std::runtime_error("Failed to read OCR dictionary");
	dictionary_.push_back(" ");
	if (dictionary_.size() != 18710) throw std::runtime_error("Unexpected OCR dictionary size");
}

DecodedText Recognizer::RecognizeRegion(const cv::Mat& image, const Detection& detection) {
	if (image.empty() || image.type() != CV_8UC3) throw std::invalid_argument("Expected a non-empty 8-bit BGR image");
	return RecognizeCrop(session_, Crop(image, detection.box), dictionary_);
}

DecodedText Recognizer::RecognizeTensor(Ort::Value& input) {
	if (!input.IsTensor()) throw std::invalid_argument("Expected an OCR tensor");
	const auto info = input.GetTensorTypeAndShapeInfo();
	const auto shape = info.GetShape();
	if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT || shape.size() != 4 ||
		shape[0] != 1 || shape[1] != 3 || shape[2] != 48 || shape[3] < 320 || shape[3] > 3200)
		throw std::invalid_argument("Expected OCR float tensor [1,3,48,width] with width 320-3200");
	Ort::AllocatorWithDefaultOptions allocator;
	auto input_name = session_.GetInputNameAllocated(0, allocator);
	auto output_name = session_.GetOutputNameAllocated(0, allocator);
	Ort::IoBinding binding(session_);
	binding.BindInput(input_name.get(), input);
	auto cpu = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
	binding.BindOutput(output_name.get(), cpu);
	session_.Run(Ort::RunOptions{nullptr}, binding);
	binding.SynchronizeOutputs();
	auto outputs = binding.GetOutputValues();
	if (outputs.size() != 1) throw std::runtime_error("Unexpected recognizer output count");
	const auto output_info = outputs[0].GetTensorTypeAndShapeInfo();
	const auto output_shape = output_info.GetShape();
	if (output_info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT || output_shape.size() != 3 ||
		output_shape[0] != 1 || output_shape[1] <= 0 || output_shape[2] != static_cast<int64_t>(dictionary_.size()))
		throw std::runtime_error("Recognizer output shape does not match the dictionary");
	return DecodeCtc(outputs[0].GetTensorData<float>(), static_cast<size_t>(output_shape[1]), static_cast<size_t>(output_shape[2]), dictionary_);
}

DecodedText Recognizer::DecodeProbabilities(const std::vector<float>& probabilities) const {
	if (probabilities.empty() || probabilities.size() % dictionary_.size() != 0)
		throw std::invalid_argument("Recognizer output shape does not match the dictionary");
	return DecodeCtc(probabilities.data(), probabilities.size() / dictionary_.size(), dictionary_.size(), dictionary_);
}

std::map<std::string, size_t> Recognizer::ProviderAssignments() const {
	std::map<std::string, size_t> assignments;
	for (const auto& subgraph : session_.GetEpGraphAssignmentInfo())
		assignments[subgraph.GetEpName()] += subgraph.GetNodes().size();
	return assignments;
}

Engine::Engine(const std::filesystem::path& model_directory)
	: env_(ORT_LOGGING_LEVEL_WARNING, "ff14-ocr"), recognizer_(model_directory) {
	options_.SetIntraOpNumThreads(4);
	options_.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
	detector_ = Ort::Session(env_, (model_directory / L"PP-OCRv6_small_det.onnx").c_str(), options_);
}

std::vector<Detection> Engine::Detect(const cv::Mat& image) {
	if (image.empty() || image.type() != CV_8UC3) throw std::invalid_argument("Expected a non-empty 8-bit BGR image");
	return RunDetector(detector_, image);
}

DecodedText Engine::RecognizeRegion(const cv::Mat& image, const Detection& detection) {
	return recognizer_.RecognizeRegion(image, detection);
}

std::vector<Result> Engine::Recognize(const cv::Mat& image) {
	auto detections = Detect(image);
	std::vector<Result> results;
	results.reserve(detections.size());
	for (const auto& detection : detections) {
		auto decoded = RecognizeRegion(image, detection);
		results.push_back({detection.box, detection.confidence, std::move(decoded.text), decoded.confidence});
	}
	return results;
}

}
