// Receives frames over RTSP, decodes them, detects people and prints status every second.
// Reconnects when the connection drops or stops responding.
#include "detector.hpp"
#include "event.hpp"
#include "health_reporter.hpp"
#include "message.hpp"
#include "publisher.hpp"
#include "queue.hpp"
#include "snapshot.hpp"
#include "store.hpp"
#include "update.hpp"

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
std::atomic<bool> g_failed{false};  // Inference or storage failed. Exit non-zero so we get restarted.
std::atomic<bool> g_asked_to_stop{false};
void on_signal(int) {
    g_asked_to_stop = true;
    g_stop = true;
}

// Judges a new version once it has processed enough frames. The first ones are slower
// while ONNX Runtime allocates, so they are not counted.
class Trial {
public:
    Trial(UpdateState& updates, int frames, int max_infer_ms)
        : updates_(updates), frames_(std::max(1, frames)), max_infer_ms_(max_infer_ms) {}

    void frame(double infer_ms) {
        if (!updates_.in_trial() || ++count_ <= kSkipped) return;
        total_ms_ += infer_ms;
        if (count_ < kSkipped + frames_) return;
        const double mean = total_ms_ / frames_;
        if (mean <= max_infer_ms_) {
            updates_.commit();
            std::printf("[edge] update committed: version=%lld mean_infer_ms=%.1f\n",
                        updates_.current().version, mean);
        } else {
            updates_.roll_back();
            std::printf("[edge] update rolled back: version=%lld too slow, mean_infer_ms=%.1f\n",
                        updates_.failed_version(), mean);
            g_stop = true;  // Restart with the previous version.
        }
    }

private:
    static constexpr int kSkipped = 5;
    UpdateState& updates_;
    const int frames_;
    const int max_infer_ms_;
    int count_ = 0;
    double total_ms_ = 0;
};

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
    long long seq = 0;      // Counts received frames, so gaps reveal drops.
    Clock::time_point received;
};

double seconds(Clock::time_point t) {
    return std::chrono::duration<double>(t.time_since_epoch()).count();
}

// Shared by the receive and inference threads.
class Stats {
public:
    void processed(double infer_ms, double latency_ms, int persons, float score) {
        std::lock_guard<std::mutex> lock(mutex_);
        ++total_;
        ++window_;
        infer_ms_ += infer_ms;
        latency_ms_ = std::max(latency_ms_, latency_ms);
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
                    "latency_ms=%.0f persons=%d score=%.2f\n",
                    window_ / elapsed.count(), total_, dropped_, reconnects_,
                    window_ ? infer_ms_ / window_ : 0.0, latency_ms_, persons_, best_);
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
        latency_ms_ = 0;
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
    double latency_ms_ = 0;  // maximum over the window
    int persons_ = 0;      // highest count in a single frame in the window
    float best_ = 0;       // best score in the window
    Clock::time_point window_start_ = Clock::now();
};

// Detects and records one frame. Call from a single thread only.
// During the warm-up nothing is written to the CSV and no artificial delay is added,
// so the latency baseline is taken while the pipeline is not yet overloaded.
class Processor {
public:
    Processor(Detector& detector, Stats& stats, std::chrono::milliseconds delay,
              std::chrono::seconds warmup, std::FILE* csv, SnapshotWriter* snapshots,
              std::string device_id, EventStore& store, Progress& progress,
              Trial& trial)
        : detector_(detector), stats_(stats), delay_(delay), warmup_(warmup), csv_(csv),
          snapshots_(snapshots), id_prefix_(std::move(device_id) + "-" +
                                             std::to_string(wall_ms()) + "-"),
          store_(store), progress_(progress), trial_(trial) {}

    void operator()(const Item& item) {
        const auto start = Clock::now();
        if (first_ == Clock::time_point{}) first_ = start;
        const bool warm = start - first_ >= warmup_;

        const auto boxes = detector_.detect(*item.frame);
        if (warm) std::this_thread::sleep_for(delay_);  // Above 0 only to simulate a slow device.
        const int persons = static_cast<int>(boxes.size());
        const float score = boxes.empty() ? 0.0f : boxes.front().score;
        const auto received_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     item.received.time_since_epoch())
                                     .count();
        for (const Event& event : events_.update(received_ms, persons, score)) record_event(event);
        const auto end = Clock::now();

        const double infer_ms = std::chrono::duration<double, std::milli>(end - start).count();
        const double proc_ms =
            std::chrono::duration<double, std::milli>(end - item.received).count();
        const double latency = latency_ms(item, end, proc_ms);
        stats_.processed(infer_ms, latency, persons, score);
        progress_.frame_done();
        trial_.frame(detector_.last_inference_ms());
        if (snapshots_) snapshots_->maybe_save(*item.frame, item.seq, boxes);
        if (csv_ && warm) {
            std::fprintf(csv_, "%lld,%lld,%.6f,%.3f,%.3f,%.3f\n", item.session, item.seq,
                         seconds(end), latency, proc_ms, infer_ms);
        }
    }

private:
    static long long wall_ms() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::system_clock::now().time_since_epoch())
            .count();
    }

    // Stores the event first; the log line therefore means "committed to disk".
    void record_event(const Event& event) {
        const StoredEvent stored{id_prefix_ + std::to_string(++event_count_),
                                 event.type == EventType::enter ? "enter" : "exit", wall_ms(),
                                 event.persons, event.score};
        const int dropped = store_.insert(stored);
        if (dropped > 0) {
            std::printf("[edge] backlog full: dropped=%d dropped_total=%lld\n", dropped,
                        store_.dropped_total());
        }
        std::printf("[edge] event id=%s type=%s ts_ms=%lld persons=%d score=%.2f\n",
                    stored.event_id.c_str(), stored.type.c_str(), stored.ts_ms, stored.persons,
                    stored.score);
    }

    // Time from when the frame was due to arrive until detection finished.
    // "Due" is its stream timestamp plus the smallest receive delay seen on this connection,
    // so time spent waiting unread in socket buffers is included.
    double latency_ms(const Item& item, Clock::time_point done, double proc_ms) {
        if (item.pts_s < 0) return proc_ms;
        if (item.session != session_) {
            session_ = item.session;
            base_ = std::numeric_limits<double>::max();
        }
        base_ = std::min(base_, seconds(item.received) - item.pts_s);
        return (seconds(done) - item.pts_s - base_) * 1000;
    }

    Detector& detector_;
    Stats& stats_;
    const std::chrono::milliseconds delay_;
    const std::chrono::seconds warmup_;
    std::FILE* const csv_;
    SnapshotWriter* const snapshots_;
    const std::string id_prefix_;  // <device_id>-<start time>-
    long long event_count_ = 0;
    EventDetector events_;
    EventStore& store_;
    Progress& progress_;
    Trial& trial_;
    Clock::time_point first_{};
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
        const auto received = Clock::now();

        if (pkt->stream_index == video && avcodec_send_packet(dec.get(), pkt.get()) == 0) {
            while (avcodec_receive_frame(dec.get(), frame.get()) == 0) {
                Item item;
                item.session = session;
                item.received = received;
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

    const char* db_env = std::getenv("DB_PATH");
    const std::string db_path = db_env && *db_env ? db_env : "/data/events.db";
    std::unique_ptr<UpdateState> updates;
    std::unique_ptr<Detector> detector;
    try {
        const auto slash = db_path.rfind('/');
        updates = std::make_unique<UpdateState>(
            (slash == std::string::npos ? std::string(".") : db_path.substr(0, slash)) + "/update");
        auto load = [&](const Config& c) {
            return std::make_unique<Detector>(c.model.empty() ? model : c.model.c_str(),
                                              kInferThreads, static_cast<float>(c.threshold));
        };
        const long long failed_before = updates->failed_version();
        const Config config = updates->start();
        if (updates->failed_version() != failed_before) {
            std::printf("[edge] update rolled back: version=%lld did not finish its trial\n",
                        updates->failed_version());
        }
        try {
            detector = load(config);
        } catch (const std::exception& e) {
            if (!updates->in_trial()) throw;
            updates->roll_back();
            std::printf("[edge] update rolled back: version=%lld cannot load: %s\n",
                        updates->failed_version(), e.what());
            detector = load(updates->current());
        }
        std::printf("[edge] version=%lld%s\n", updates->in_trial() ? config.version
                    : updates->current().version, updates->in_trial() ? " on trial" : "");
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
    const int warmup_s = std::max(0, env_int("WARMUP_S", 0));
    std::printf("[edge] pipeline=%s queue=%d infer_delay_ms=%d warmup_s=%d\n", pipeline.c_str(),
                multi ? std::max(1, queue_size) : 0, delay_ms, warmup_s);

    std::unique_ptr<std::FILE, int (*)(std::FILE*)> csv(nullptr, &std::fclose);
    if (const char* path = std::getenv("LATENCY_CSV"); path && *path) {
        csv.reset(std::fopen(path, "w"));
        if (!csv) {
            std::fprintf(stderr, "[edge] cannot write %s\n", path);
            return 1;
        }
        std::fputs("session,seq,done_s,latency_ms,proc_ms,infer_ms\n", csv.get());
    }

    avformat_network_init();
    Stats stats;
    std::unique_ptr<SnapshotWriter> snapshots;
    if (const char* dir = std::getenv("SNAPSHOT_DIR"); dir && *dir) {
        snapshots = std::make_unique<SnapshotWriter>(dir, env_int("SNAPSHOT_EVERY", 60),
                                                     env_int("SNAPSHOT_LIMIT", 20));
    }
    const char* device_env = std::getenv("DEVICE_ID");
    const std::string device = device_env && *device_env ? device_env : "edge-1";
    if (!valid_device_id(device)) {
        std::fprintf(stderr, "[edge] DEVICE_ID may only contain letters, digits, - and _\n");
        return 1;
    }

    std::unique_ptr<EventStore> store;
    std::unique_ptr<Publisher> publisher;  // empty MQTT_HOST: events are stored only
    Progress progress;
    std::unique_ptr<HealthReporter> health;  // declared after publisher: destroyed first
    auto on_update = [&](const std::string& message) {
        const auto update = parse_update(message);
        if (!update) {
            std::fprintf(stderr, "[edge] ignored a malformed update\n");
            return;
        }
        try {
            if (!updates->stage(*update)) return;  // Seen before, e.g. a retained message.
        } catch (const std::exception& e) {
            std::fprintf(stderr, "[edge] cannot save the update: %s\n", e.what());
            return;
        }
        std::printf("[edge] update received: version=%lld, restarting\n", update->version);
        g_stop = true;  // Docker starts us again with the new version on trial.
    };
    try {
        store = std::make_unique<EventStore>(db_path, env_int("MAX_UNSENT", 10000));
        if (const char* host = std::getenv("MQTT_HOST"); host && *host) {
            publisher = std::make_unique<Publisher>(db_path, host, env_int("MQTT_PORT", 1883),
                                                    device, env_int("BATCH_SIZE", 50));
            health = std::make_unique<HealthReporter>(db_path, host, env_int("MQTT_PORT", 1883),
                                                      device, env_int("HEALTH_INTERVAL_S", 5),
                                                      progress, *updates, on_update);
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[edge] %s\n", e.what());
        return 1;
    }

    Trial trial(*updates, env_int("UPDATE_TRIAL_FRAMES", 100),
                env_int("UPDATE_MAX_INFER_MS", 200));
    Processor process(*detector, stats, std::chrono::milliseconds(delay_ms),
                      std::chrono::seconds(warmup_s), csv.get(), snapshots.get(),
                      device, *store, progress, trial);
    DropOldestQueue<Item> queue(static_cast<std::size_t>(std::max(1, queue_size)));

    auto run_item = [&](const Item& item) {
        try {
            process(item);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "[edge] processing failed: %s\n", e.what());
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
    long long seq = 0;
    while (!g_stop) {
        run_session(url, session, stats, [&](Item item) {
            item.seq = ++seq;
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
    health.reset();  // No more updates arrive after this.
    if (g_asked_to_stop) updates->pause();
    avformat_network_deinit();
    return g_failed ? 1 : 0;
}
