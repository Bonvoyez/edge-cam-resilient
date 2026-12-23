// Test tool: times person detection with one model and reports peak memory.
//   bench <model.onnx> [iterations]
// Uses a synthetic 768x432 frame: inference time does not depend on what is in the picture.
#include "detector.hpp"

extern "C" {
#include <libavutil/frame.h>
}

#include <sys/resource.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <vector>

namespace {

constexpr int kThreads = 2;  // same as the edge program
constexpr int kWarmup = 20;

struct FrameFree {
    void operator()(AVFrame* p) const { av_frame_free(&p); }
};

// Nearest-rank percentile.
double percentile(std::vector<double> values, double p) {
    std::sort(values.begin(), values.end());
    const auto rank = static_cast<std::size_t>(std::ceil(p / 100 * values.size()));
    return values[rank > 0 ? rank - 1 : 0];
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: bench <model.onnx> [iterations]\n");
        return 1;
    }
    const int iterations = argc > 2 ? std::max(1, std::atoi(argv[2])) : 500;

    std::unique_ptr<AVFrame, FrameFree> frame(av_frame_alloc());
    frame->format = AV_PIX_FMT_YUV420P;
    frame->width = 768;
    frame->height = 432;
    if (av_frame_get_buffer(frame.get(), 0) < 0) return 1;
    for (int plane = 0; plane < 3; ++plane) {
        const int height = plane == 0 ? frame->height : frame->height / 2;
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < frame->linesize[plane]; ++x) {
                frame->data[plane][y * frame->linesize[plane] + x] =
                    static_cast<unsigned char>((x * 3 + y * 5 + plane * 40) % 256);
            }
        }
    }

    try {
        Detector detector(argv[1], kThreads);
        std::vector<double> total, inference;
        for (int i = 0; i < kWarmup + iterations; ++i) {
            const auto start = std::chrono::steady_clock::now();
            detector.detect(*frame);
            const std::chrono::duration<double, std::milli> took =
                std::chrono::steady_clock::now() - start;
            if (i < kWarmup) continue;
            total.push_back(took.count());
            inference.push_back(detector.last_inference_ms());
        }
        rusage usage{};
        getrusage(RUSAGE_SELF, &usage);
        std::printf("{\"iterations\":%d,\"inference_p50_ms\":%.2f,\"inference_p95_ms\":%.2f,"
                    "\"detect_p50_ms\":%.2f,\"detect_p95_ms\":%.2f,\"peak_rss_mb\":%.1f}\n",
                    iterations, percentile(inference, 50), percentile(inference, 95),
                    percentile(total, 50), percentile(total, 95), usage.ru_maxrss / 1024.0);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
    return 0;
}
