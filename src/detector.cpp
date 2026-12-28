#include "detector.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <stdexcept>

namespace {

// YOLOX 0.1.1rc0 ONNX: input 1x3x416x416 (BGR, 0-255), output 1x3549x85 (before grid decoding).
constexpr int kSize = 416;
constexpr int kValues = 85;  // cx, cy, w, h, objectness, 80 classes
constexpr int kAnchors = 52 * 52 + 26 * 26 + 13 * 13;
constexpr int kPersonClass = 0;
constexpr float kPadValue = 114.0f;
constexpr float kNmsIou = 0.45f;

Ort::SessionOptions make_options(int threads) {
    Ort::SessionOptions opts;
    opts.SetIntraOpNumThreads(threads);
    opts.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
    return opts;
}

// An edge device should not send usage data anywhere, so telemetry is turned off
// before any session is created.
Ort::Env make_env() {
    Ort::Env env(ORT_LOGGING_LEVEL_WARNING, "edge");
    env.DisableTelemetryEvents();
    return env;
}

float iou(const Box& a, const Box& b) {
    const float w = std::max(0.0f, std::min(a.x2, b.x2) - std::max(a.x1, b.x1));
    const float h = std::max(0.0f, std::min(a.y2, b.y2) - std::max(a.y1, b.y1));
    const float inter = w * h;
    const float uni = (a.x2 - a.x1) * (a.y2 - a.y1) + (b.x2 - b.x1) * (b.y2 - b.y1) - inter;
    return uni > 0 ? inter / uni : 0;
}

std::vector<Box> nms(std::vector<Box> boxes) {
    std::sort(boxes.begin(), boxes.end(),
              [](const Box& a, const Box& b) { return a.score > b.score; });
    std::vector<Box> kept;
    for (const Box& box : boxes) {
        const bool overlaps = std::any_of(kept.begin(), kept.end(),
                                          [&](const Box& k) { return iou(k, box) > kNmsIou; });
        if (!overlaps) kept.push_back(box);
    }
    return kept;
}

}  // namespace

Detector::Detector(const std::string& model_path, int threads, float score_threshold)
    : score_threshold_(score_threshold),
      env_(make_env()),
      session_(env_, model_path.c_str(), make_options(threads)),
      input_(3 * kSize * kSize) {
    const auto shape = session_.GetOutputTypeInfo(0).GetTensorTypeAndShapeInfo().GetShape();
    if (shape.size() != 3 || shape[1] != kAnchors || shape[2] != kValues) {
        throw std::runtime_error("unexpected model output shape");
    }
}

Detector::~Detector() { sws_freeContext(sws_); }

// Keep the aspect ratio, align to the top left and pad the rest with 114.
void Detector::preprocess(const AVFrame& frame, float& scale) {
    scale = std::min(static_cast<float>(kSize) / frame.width,
                     static_cast<float>(kSize) / frame.height);
    const int w = std::max(1, static_cast<int>(frame.width * scale));
    const int h = std::max(1, static_cast<int>(frame.height * scale));

    sws_ = sws_getCachedContext(sws_, frame.width, frame.height,
                                static_cast<AVPixelFormat>(frame.format), w, h,
                                AV_PIX_FMT_BGR24, SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!sws_) throw std::runtime_error("unsupported pixel format");

    // swscale may write past the end of a row, so leave some room.
    const int stride = kSize * 3 + 64;
    bgr_.resize(static_cast<size_t>(stride) * h);
    unsigned char* dst[4] = {bgr_.data(), nullptr, nullptr, nullptr};
    const int dst_stride[4] = {stride, 0, 0, 0};
    sws_scale(sws_, frame.data, frame.linesize, 0, frame.height, dst, dst_stride);

    std::fill(input_.begin(), input_.end(), kPadValue);
    for (int c = 0; c < 3; ++c) {
        float* plane = input_.data() + c * kSize * kSize;
        for (int y = 0; y < h; ++y) {
            const unsigned char* row = bgr_.data() + static_cast<size_t>(y) * stride;
            for (int x = 0; x < w; ++x) plane[y * kSize + x] = row[x * 3 + c];
        }
    }
}

std::vector<Box> Detector::detect(const AVFrame& frame) {
    float scale = 1.0f;
    preprocess(frame, scale);

    const std::array<int64_t, 4> shape{1, 3, kSize, kSize};
    const auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    Ort::Value tensor = Ort::Value::CreateTensor<float>(memory, input_.data(), input_.size(),
                                                        shape.data(), shape.size());
    const char* in_names[] = {"images"};
    const char* out_names[] = {"output"};
    const auto started = std::chrono::steady_clock::now();
    auto outputs = session_.Run(Ort::RunOptions{nullptr}, in_names, &tensor, 1, out_names, 1);
    last_inference_ms_ = std::chrono::duration<double, std::milli>(
                             std::chrono::steady_clock::now() - started)
                             .count();
    const float* p = outputs[0].GetTensorData<float>();

    std::vector<Box> boxes;
    for (int stride : {8, 16, 32}) {
        const int grid = kSize / stride;
        for (int gy = 0; gy < grid; ++gy) {
            for (int gx = 0; gx < grid; ++gx, p += kValues) {
                const float score = p[4] * p[5 + kPersonClass];
                if (score < score_threshold_) continue;
                const float cx = (p[0] + gx) * stride / scale;
                const float cy = (p[1] + gy) * stride / scale;
                const float w = std::exp(p[2]) * stride / scale;
                const float h = std::exp(p[3]) * stride / scale;
                boxes.push_back({cx - w / 2, cy - h / 2, cx + w / 2, cy + h / 2, score});
            }
        }
    }
    return nms(std::move(boxes));
}
