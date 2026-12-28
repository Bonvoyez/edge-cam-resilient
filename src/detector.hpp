// Finds only people, using YOLOX-Nano (COCO).
#pragma once

extern "C" {
#include <libavutil/frame.h>
#include <libswscale/swscale.h>
}
#include <onnxruntime_cxx_api.h>

#include <string>
#include <vector>

struct Box {
    float x1, y1, x2, y2;  // original frame coordinates
    float score;
};

class Detector {
public:
    Detector(const std::string& model_path, int threads, float score_threshold = 0.4f);
    ~Detector();
    Detector(const Detector&) = delete;
    Detector& operator=(const Detector&) = delete;

    std::vector<Box> detect(const AVFrame& frame);
    // Time spent inside ONNX Runtime by the last detect() call.
    double last_inference_ms() const { return last_inference_ms_; }

private:
    void preprocess(const AVFrame& frame, float& scale);

    const float score_threshold_;
    Ort::Env env_;
    Ort::Session session_{nullptr};
    SwsContext* sws_ = nullptr;
    std::vector<unsigned char> bgr_;
    std::vector<float> input_;
    double last_inference_ms_ = 0;
};
