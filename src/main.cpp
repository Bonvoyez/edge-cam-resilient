// Receives frames over RTSP, decodes them, detects people and prints status every second.
// Reconnects when the connection drops or stops responding.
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
constexpr int kInferThreads = 2;  // Matches the container CPU limit.
constexpr int kDefaultQueueSize = 2;

std::atomic<bool> g_stop{false};
std::atomic<bool> g_failed{false};  // Inference failed. Exit non-zero so we get restarted.
void on_signal(int) { g_stop = true; }

// Deadline used to interrupt blocking FFmpeg calls.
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
    long long session = 0;  // A new connection also resets the stream time base.
    double pts_s = -1;      // Time within the stream; negative if unknown.
};

// Shared by the receive and inference threads.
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

    // Called for every packet. Nothing is printed while disconnected or stalled.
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
    double infer_ms_ = 0;  // sum over the window
    double lag_ms_ = 0;    // maximum over the window
    int persons_ = 0;      // highest count in a single frame in the window
    float best_ = 0;       // best score in the window
    Clock::time_point window_start_ = Clock::now();
};

// Detects and records one frame. Call from a single thread only.
class Processor {
public:
    Processor(Detector& detector, Stats& stats, std::chrono::milliseconds delay)
        : detector_(detector), stats_(stats), delay_(delay) {}

    void operator()(const Item& item) {
        const auto start = Clock::now();
        const auto boxes = detector_.detect(*item.frame);
        std::this_thread::sleep_for(delay_);  // Above 0 only to simulate a slow device.
        const auto end = Clock::now();
        stats_.processed(std::chrono::duration<double, std::milli>(end - start).count(),
                         lag_ms(item, end), static_cast<int>(boxes.size()),
                         boxes.empty() ? 0.0f : boxes.front().score);
    }

private:
    // How far behind the stream timeline we are. The fastest moment of this connection is zero.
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

// Connects once and reads frames until the connection drops.
// sink receives each decoded frame.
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
    if (opened < 0) return;  // On failure FFmpeg frees raw.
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
    // Start a new window so connection time does not skew the first FPS value.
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
                av_frame_move_ref(item.frame.get(), frame.get());  // Pixels are not copied.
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
    std::setvbuf(stdout, nullptr, _IOLBF, 0);  // So lines show up in docker logs right away.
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
