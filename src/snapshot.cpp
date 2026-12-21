#include "snapshot.hpp"

#include <algorithm>
#include <cstdio>
#include <utility>

SnapshotWriter::SnapshotWriter(std::string dir, int every, int limit)
    : dir_(std::move(dir)), every_(std::max(1, every)), limit_(limit) {}

SnapshotWriter::~SnapshotWriter() { sws_freeContext(sws_); }

void SnapshotWriter::maybe_save(const AVFrame& frame, long long seq,
                                const std::vector<Box>& boxes) {
    if (saved_ >= limit_ || seq % every_ != 0) return;

    const int w = frame.width;
    const int h = frame.height;
    sws_ = sws_getCachedContext(sws_, w, h, static_cast<AVPixelFormat>(frame.format), w, h,
                                AV_PIX_FMT_RGB24, SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!sws_) return;
    // swscale may write past the end of a row, so leave some room.
    const int stride = w * 3 + 64;
    rgb_.resize(static_cast<size_t>(stride) * h);
    unsigned char* dst[4] = {rgb_.data(), nullptr, nullptr, nullptr};
    const int dst_stride[4] = {stride, 0, 0, 0};
    sws_scale(sws_, frame.data, frame.linesize, 0, h, dst, dst_stride);

    auto paint = [&](int x, int y) {
        if (x < 0 || y < 0 || x >= w || y >= h) return;
        unsigned char* p = rgb_.data() + static_cast<size_t>(y) * stride + x * 3;
        p[0] = 255;
        p[1] = 0;
        p[2] = 0;
    };
    for (const Box& b : boxes) {
        const int x1 = std::clamp(static_cast<int>(b.x1), 0, w - 1);
        const int x2 = std::clamp(static_cast<int>(b.x2), 0, w - 1);
        const int y1 = std::clamp(static_cast<int>(b.y1), 0, h - 1);
        const int y2 = std::clamp(static_cast<int>(b.y2), 0, h - 1);
        for (int t = 0; t < 2; ++t) {
            for (int x = x1; x <= x2; ++x) {
                paint(x, y1 + t);
                paint(x, y2 - t);
            }
            for (int y = y1; y <= y2; ++y) {
                paint(x1 + t, y);
                paint(x2 - t, y);
            }
        }
    }

    char name[64];
    std::snprintf(name, sizeof name, "/frame-%06lld-p%zu.ppm", seq, boxes.size());
    std::FILE* f = std::fopen((dir_ + name).c_str(), "wb");
    if (!f) {
        std::fprintf(stderr, "[edge] cannot write snapshot into %s\n", dir_.c_str());
        saved_ = limit_;
        return;
    }
    std::fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int y = 0; y < h; ++y) {
        std::fwrite(rgb_.data() + static_cast<size_t>(y) * stride, 3, w, f);
    }
    std::fclose(f);
    ++saved_;
}
