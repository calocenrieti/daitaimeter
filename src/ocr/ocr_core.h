#pragma once

#include <opencv2/core.hpp>
#include <winml/onnxruntime_cxx_api.h>
#include <array>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace ocr {

struct Result {
	std::array<cv::Point2f, 4> box;
	float detection_confidence;
	std::string text;
	float recognition_confidence;
};

struct DecodedText {
	std::string text;
	float confidence;
};

struct Detection {
	std::array<cv::Point2f, 4> box;
	float confidence;
};

struct RecognitionInput {
	std::vector<float> data;
	std::array<int64_t, 4> shape;
};
RecognitionInput PrepareRecognitionInput(const cv::Mat& bgr_image, const Detection& detection);

DecodedText DecodeCtc(const float* probabilities, size_t steps, size_t classes,
					  const std::vector<std::string>& dictionary);

class Recognizer {
public:
	explicit Recognizer(const std::filesystem::path& model_directory);
	Recognizer(const std::filesystem::path& model_path, const std::filesystem::path& dictionary_path,
		const Ort::SessionOptions& options);
	DecodedText RecognizeRegion(const cv::Mat& bgr_image, const Detection& detection);
	// The caller owns the input buffer and must synchronize GPU writes before this call.
	DecodedText RecognizeTensor(Ort::Value& input);
	DecodedText DecodeProbabilities(const std::vector<float>& probabilities) const;
	std::map<std::string, size_t> ProviderAssignments() const;

private:
	void LoadDictionary(const std::filesystem::path& dictionary_path);
	Ort::Env env_;
	Ort::SessionOptions options_;
	Ort::Session session_{nullptr};
	std::vector<std::string> dictionary_;
};

class Engine {
public:
	explicit Engine(const std::filesystem::path& model_directory);
	std::vector<Detection> Detect(const cv::Mat& bgr_image);
	DecodedText RecognizeRegion(const cv::Mat& bgr_image, const Detection& detection);
	std::vector<Result> Recognize(const cv::Mat& bgr_image);

private:
	Ort::Env env_;
	Ort::SessionOptions options_;
	Ort::Session detector_{nullptr};
	Recognizer recognizer_;
};

}
