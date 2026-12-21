// RTSP에서 프레임을 받아 디코딩하고 사람을 탐지한 뒤 초당 상태를 출력한다.
// 연결이 끊기거나 응답이 없으면 다시 접속한다.
#include "detector.hpp"
#include "queue.hpp"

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
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

namespace {

using Clock = std::chrono::steady_clock;

constexpr auto kIoTimeout = std::chrono::seconds(5);
constexpr auto kReconnectDelay = std::chrono::seconds(1);
constexpr int kInferThreads = 2;  // 컨테이너 CPU 제한과 맞춘다.
constexpr int kDefaultQueueSize = 2;

std::atomic<bool> g_stop{false};
std::atomic<bool> g_failed{false};  // 추론 실패. 0이 아닌 코드로 끝내 재시작하게 한다.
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

using FramePtr = std::unique_ptr<AVFrame, FrameFree>;

struct Item {
    FramePtr frame;
    long long session = 0;  // 접속이 바뀌면 영상 시각의 기준도 바뀐다.
    double pts_s = -1;      // 영상 안의 시각. 없으면 음수.
};

// 수신 스레드와 추론 스레드가 함께 쓴다.
class Stats {
public:
    void processed(double infer_ms, double lag_ms, int persons, float score) {
        std::lock_guard<std::mutex> lock(mutex_);
        ++total_;
        ++window_;
        infer_ms_ += infer_ms;
        lag_ms_ = std::max(lag_ms_, lag_ms);
        persons_ = std::max(persons_, persons);
        best_ = std::max(best_, score);
    }

    void dropped() {
        std::lock_guard<std::mutex> lock(mutex_);
        ++dropped_;
    }

    void reconnected() {
        std::lock_guard<std::mutex> lock(mutex_);
        ++reconnects_;
    }

    // 패킷을 읽을 때마다 호출한다. 끊기거나 멈춘 동안에는 출력하지 않는다.
    void report() {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::chrono::duration<double> elapsed = Clock::now() - window_start_;
        if (elapsed.count() < 1.0) return;
        std::printf("[edge] fps=%.1f frames=%lld dropped=%lld reconnects=%lld infer_ms=%.1f "
                    "lag_ms=%.0f persons=%d score=%.2f\n",
                    window_ / elapsed.count(), total_, dropped_, reconnects_,
                    window_ ? infer_ms_ / window_ : 0.0, lag_ms_, persons_, best_);
        restart_locked();
    }

    void restart_window() {
        std::lock_guard<std::mutex> lock(mutex_);
        restart_locked();
    }

private:
    void restart_locked() {
        window_ = 0;
        infer_ms_ = 0;
        lag_ms_ = 0;
        persons_ = 0;
        best_ = 0;
        window_start_ = Clock::now();
    }

    std::mutex mutex_;
    long long total_ = 0;
    long long dropped_ = 0;
    long long reconnects_ = 0;
    int window_ = 0;
    double infer_ms_ = 0;  // 구간 합계
    double lag_ms_ = 0;    // 구간 최댓값
    int persons_ = 0;      // 구간 중 한 프레임의 최대 인원
    float best_ = 0;       // 구간 중 최고 점수
    Clock::time_point window_start_ = Clock::now();
};

// 프레임 하나를 탐지하고 기록한다. 한 스레드에서만 호출한다.
class Processor {
public:
    Processor(Detector& detector, Stats& stats, std::chrono::milliseconds delay)
        : detector_(detector), stats_(stats), delay_(delay) {}

    void operator()(const Item& item) {
        const auto start = Clock::now();
        const auto boxes = detector_.detect(*item.frame);
        std::this_thread::sleep_for(delay_);  // 느린 장비를 흉내 낼 때만 0보다 크다.
        const auto end = Clock::now();
        stats_.processed(std::chrono::duration<double, std::milli>(end - start).count(),
                         lag_ms(item, end), static_cast<int>(boxes.size()),
                         boxes.empty() ? 0.0f : boxes.front().score);
    }

private:
    // 영상 시각에 비해 얼마나 뒤처졌는지. 접속 중 가장 빨랐던 때를 0으로 본다.
    double lag_ms(const Item& item, Clock::time_point now) {
        if (item.pts_s < 0) return 0;
        const double offset =
            std::chrono::duration<double>(now.time_since_epoch()).count() - item.pts_s;
        if (item.session != session_) {
            session_ = item.session;
            base_ = std::numeric_limits<double>::max();
        }
        base_ = std::min(base_, offset);
        return (offset - base_) * 1000;
    }

    Detector& detector_;
    Stats& stats_;
    const std::chrono::milliseconds delay_;
    long long session_ = -1;
    double base_ = 0;
};

// 한 번 접속해서 끊길 때까지 프레임을 읽는다.
// sink는 디코딩한 프레임을 받는다.
template <typename Sink>
void run_session(const char* url, long long session, Stats& stats, Sink&& sink) {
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
    FramePtr frame(av_frame_alloc());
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
                Item item;
                item.session = session;
                const auto ts = frame->best_effort_timestamp;
                if (ts != AV_NOPTS_VALUE) {
                    item.pts_s = ts * av_q2d(fmt->streams[video]->time_base);
                }
                item.frame.reset(av_frame_alloc());
                if (!item.frame) return;
                av_frame_move_ref(item.frame.get(), frame.get());  // 픽셀은 복사하지 않는다.
                sink(std::move(item));
            }
        }
        av_packet_unref(pkt.get());
        stats.report();
    }
}

int env_int(const char* name, int fallback) {
    const char* value = std::getenv(name);
    return value && *value ? std::atoi(value) : fallback;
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

    const char* mode = std::getenv("PIPELINE");
    const std::string pipeline = mode && *mode ? mode : "multi";
    if (pipeline != "single" && pipeline != "multi") {
        std::fprintf(stderr, "[edge] PIPELINE must be single or multi\n");
        return 1;
    }
    const bool multi = pipeline == "multi";
    const int queue_size = env_int("QUEUE_SIZE", kDefaultQueueSize);
    const int delay_ms = std::max(0, env_int("INFER_DELAY_MS", 0));
    std::printf("[edge] pipeline=%s queue=%d infer_delay_ms=%d\n", pipeline.c_str(),
                multi ? std::max(1, queue_size) : 0, delay_ms);

    avformat_network_init();
    Stats stats;
    Processor process(*detector, stats, std::chrono::milliseconds(delay_ms));
    DropOldestQueue<Item> queue(static_cast<std::size_t>(std::max(1, queue_size)));

    auto run_item = [&](const Item& item) {
        try {
            process(item);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "[edge] detection failed: %s\n", e.what());
            g_failed = true;
            g_stop = true;
        }
    };

    std::thread worker;
    if (multi) {
        worker = std::thread([&] {
            while (auto item = queue.pop()) run_item(*item);
        });
    }

    long long session = 0;
    while (!g_stop) {
        run_session(url, session, stats, [&](Item item) {
            if (!multi) {
                run_item(item);
            } else if (queue.push(std::move(item))) {
                stats.dropped();
            }
        });
        if (g_stop) break;
        ++session;
        stats.reconnected();
        std::fprintf(stderr, "[edge] disconnected, retrying\n");
        std::this_thread::sleep_for(kReconnectDelay);
    }

    queue.close();
    if (worker.joinable()) worker.join();
    avformat_network_deinit();
    return g_failed ? 1 : 0;
}
