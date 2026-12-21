// RTSP에서 프레임을 받아 디코딩하고 사람을 탐지한 뒤 초당 상태를 출력한다.
// 연결이 끊기거나 응답이 없으면 다시 접속한다.
#include "detector.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <thread>

namespace {

using Clock = std::chrono::steady_clock;

constexpr auto kIoTimeout = std::chrono::seconds(5);
constexpr auto kReconnectDelay = std::chrono::seconds(1);
constexpr int kInferThreads = 2;  // 컨테이너 CPU 제한과 맞춘다.

std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop = true; }

// FFmpeg의 블로킹 호출을 끊기 위한 마감 시각.
struct Deadline {
    Clock::time_point at;
    void reset() { at = Clock::now() + kIoTimeout; }
};

int interrupt_cb(void* opaque) {
    const auto* d = static_cast<const Deadline*>(opaque);
    return g_stop || Clock::now() > d->at;
}

struct FormatCloser {
    void operator()(AVFormatContext* p) const { avformat_close_input(&p); }
};
struct CodecFree {
    void operator()(AVCodecContext* p) const { avcodec_free_context(&p); }
};
struct PacketFree {
    void operator()(AVPacket* p) const { av_packet_free(&p); }
};
struct FrameFree {
    void operator()(AVFrame* p) const { av_frame_free(&p); }
};

struct Stats {
    long long total = 0;
    long long reconnects = 0;
    int window = 0;
    double infer_ms = 0;  // 구간 합계
    int persons = 0;      // 구간 중 한 프레임의 최대 인원
    float best = 0;       // 구간 중 최고 점수
    Clock::time_point window_start = Clock::now();

    // 패킷을 읽을 때마다 호출한다. 끊기거나 멈춘 동안에는 출력하지 않는다.
    void report() {
        const std::chrono::duration<double> elapsed = Clock::now() - window_start;
        if (elapsed.count() < 1.0) return;
        std::printf("[edge] fps=%.1f frames=%lld reconnects=%lld infer_ms=%.1f persons=%d score=%.2f\n",
                    window / elapsed.count(), total, reconnects,
                    window ? infer_ms / window : 0.0, persons, best);
        restart_window();
    }

    void restart_window() {
        window = 0;
        infer_ms = 0;
        persons = 0;
        best = 0;
        window_start = Clock::now();
    }
};

// 한 번 접속해서 끊길 때까지 프레임을 읽는다.
void run_session(const char* url, Detector& detector, Stats& stats) {
    Deadline deadline;
    deadline.reset();

    AVFormatContext* raw = avformat_alloc_context();
    if (!raw) return;
    raw->interrupt_callback = {interrupt_cb, &deadline};

    AVDictionary* opts = nullptr;
    av_dict_set(&opts, "rtsp_transport", "tcp", 0);
    const int opened = avformat_open_input(&raw, url, nullptr, &opts);
    av_dict_free(&opts);
    if (opened < 0) return;  // 실패하면 FFmpeg가 raw를 해제한다.
    std::unique_ptr<AVFormatContext, FormatCloser> fmt(raw);

    if (avformat_find_stream_info(fmt.get(), nullptr) < 0) return;
    const AVCodec* codec = nullptr;
    const int video = av_find_best_stream(fmt.get(), AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    if (video < 0 || !codec) return;

    std::unique_ptr<AVCodecContext, CodecFree> dec(avcodec_alloc_context3(codec));
    std::unique_ptr<AVPacket, PacketFree> pkt(av_packet_alloc());
    std::unique_ptr<AVFrame, FrameFree> frame(av_frame_alloc());
    if (!dec || !pkt || !frame) return;
    if (avcodec_parameters_to_context(dec.get(), fmt->streams[video]->codecpar) < 0) return;
    if (avcodec_open2(dec.get(), codec, nullptr) < 0) return;

    std::printf("[edge] connected %dx%d\n", dec->width, dec->height);
    // 접속에 걸린 시간이 첫 FPS 값에 섞이지 않도록 구간을 새로 시작한다.
    stats.restart_window();

    while (!g_stop) {
        deadline.reset();
        if (av_read_frame(fmt.get(), pkt.get()) < 0) return;

        if (pkt->stream_index == video && avcodec_send_packet(dec.get(), pkt.get()) == 0) {
            while (avcodec_receive_frame(dec.get(), frame.get()) == 0) {
                const auto start = Clock::now();
                const auto boxes = detector.detect(*frame);
                stats.infer_ms +=
                    std::chrono::duration<double, std::milli>(Clock::now() - start).count();
                stats.persons = std::max(stats.persons, static_cast<int>(boxes.size()));
                if (!boxes.empty()) stats.best = std::max(stats.best, boxes.front().score);
                ++stats.total;
                ++stats.window;
                av_frame_unref(frame.get());
            }
        }
        av_packet_unref(pkt.get());
        stats.report();
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);  // docker logs에 바로 보이도록
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    const char* url = argc > 1 ? argv[1] : std::getenv("RTSP_URL");
    if (!url) {
        std::fprintf(stderr, "usage: edge <rtsp-url>  (or set RTSP_URL)\n");
        return 1;
    }

    const char* model = std::getenv("MODEL_PATH");
    if (!model) model = "/opt/models/yolox_nano.onnx";

    std::unique_ptr<Detector> detector;
    try {
        detector = std::make_unique<Detector>(model, kInferThreads);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[edge] cannot load model: %s\n", e.what());
        return 1;
    }

    avformat_network_init();
    Stats stats;
    while (!g_stop) {
        run_session(url, *detector, stats);
        if (g_stop) break;
        ++stats.reconnects;
        std::fprintf(stderr, "[edge] disconnected, retrying\n");
        std::this_thread::sleep_for(kReconnectDelay);
    }
    avformat_network_deinit();
    return 0;
}
