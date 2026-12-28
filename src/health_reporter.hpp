// Publishes this device's health and receives its updates on its own MQTT connection and
// thread, so that a stuck video or inference thread does not block either.
#pragma once

#include "store.hpp"
#include "update.hpp"

#include <mosquitto.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

// Updated by the inference thread, read by the reporter.
struct Progress {
    static constexpr int kMaxCameras = 16;
    std::atomic<long long> frames{0};
    std::array<std::atomic<long long>, kMaxCameras> last_frame_ms{};  // steady clock
    int cameras = 1;  // set before the threads start

    static long long now_ms() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }
    void frame_done(int camera) {
        last_frame_ms[camera] = now_ms();
        ++frames;
    }
    // Of the camera that has waited longest, so one dead camera is not hidden by the others.
    long long frame_age_ms(long long started_ms) const {
        long long oldest = now_ms();
        for (int i = 0; i < cameras; ++i) {
            const long long last = last_frame_ms[i];
            oldest = std::min(oldest, last ? last : started_ms);
        }
        return now_ms() - oldest;
    }
};

class HealthReporter {
public:
    // The MQTT library must already be initialised (the Publisher does that).
    // on_update gets each message on this device's update topic, on the MQTT thread.
    HealthReporter(const std::string& db_path, const std::string& host, int port,
                   const std::string& device_id, int interval_s, const Progress& progress,
                   const UpdateState& updates,
                   std::function<void(const std::string&)> on_update);
    ~HealthReporter();
    HealthReporter(const HealthReporter&) = delete;
    HealthReporter& operator=(const HealthReporter&) = delete;

private:
    struct Destroy {
        void operator()(mosquitto* m) const { mosquitto_destroy(m); }
    };

    void run();
    static void on_connect(mosquitto* m, void* self, int rc);
    static void on_message(mosquitto* m, void* self, const mosquitto_message* message);

    EventStore store_;
    const std::string topic_;
    const std::chrono::seconds interval_;
    const Progress& progress_;
    const UpdateState& updates_;
    const std::string update_topic_;
    const std::function<void(const std::string&)> on_update_;
    const long long started_ms_ = Progress::now_ms();
    std::unique_ptr<mosquitto, Destroy> client_;

    std::mutex mutex_;
    std::condition_variable changed_;
    bool stop_ = false;
    std::thread thread_;
};
