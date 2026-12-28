#include "health_reporter.hpp"

#include "health.hpp"

#include <algorithm>
#include <cstring>
#include <exception>
#include <fstream>
#include <stdexcept>

namespace {
constexpr int kKeepAliveSeconds = 10;

long long rss_kb() {
    std::ifstream status("/proc/self/status");
    std::string key;
    while (status >> key) {
        long long value = 0;
        if (key == "VmRSS:" && status >> value) return value;
        status.ignore(256, '\n');
    }
    return -1;
}

long long temperature_mc() {
    std::ifstream sensor("/sys/class/thermal/thermal_zone0/temp");
    long long value = 0;
    return sensor >> value ? value : -1;
}
}  // namespace

HealthReporter::HealthReporter(const std::string& db_path, const std::string& host, int port,
                               const std::string& device_id, int interval_s,
                               const Progress& progress, const UpdateState& updates,
                               std::function<void(const std::string&)> on_update)
    : store_(db_path),
      topic_("edge/" + device_id + "/health"),
      interval_(std::max(1, interval_s)),
      progress_(progress),
      updates_(updates),
      update_topic_("edge/" + device_id + "/update"),
      on_update_(std::move(on_update)) {
    client_.reset(mosquitto_new(("edge-" + device_id + "-health").c_str(), true, this));
    if (!client_) throw std::runtime_error("cannot create MQTT health client");
    mosquitto_will_set(client_.get(), topic_.c_str(),
                       static_cast<int>(std::strlen(kOfflinePayload)), kOfflinePayload, 1, false);
    mosquitto_connect_callback_set(client_.get(), on_connect);
    mosquitto_message_callback_set(client_.get(), on_message);
    mosquitto_reconnect_delay_set(client_.get(), 1, 5, false);
    mosquitto_connect_async(client_.get(), host.c_str(), port, kKeepAliveSeconds);
    if (mosquitto_loop_start(client_.get()) != MOSQ_ERR_SUCCESS) {
        throw std::runtime_error("cannot start MQTT health thread");
    }
    thread_ = std::thread([this] { run(); });
}

HealthReporter::~HealthReporter() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    changed_.notify_all();
    thread_.join();
    mosquitto_disconnect(client_.get());
    mosquitto_loop_stop(client_.get(), true);
}

void HealthReporter::on_connect(mosquitto* m, void* self, int rc) {
    auto* reporter = static_cast<HealthReporter*>(self);
    if (rc == 0) mosquitto_subscribe(m, nullptr, reporter->update_topic_.c_str(), 1);
}

void HealthReporter::on_message(mosquitto*, void* self, const mosquitto_message* message) {
    static_cast<HealthReporter*>(self)->on_update_(
        std::string(static_cast<const char*>(message->payload),
                    static_cast<std::size_t>(message->payloadlen)));
}

void HealthReporter::run() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (!stop_) {
        lock.unlock();
        HealthReport r;
        const long long last = progress_.last_frame_ms;
        r.frame_age_ms = Progress::now_ms() - (last ? last : started_ms_);
        r.frames = progress_.frames;
        try {
            r.unsent = store_.unsent_count();
        } catch (const std::exception&) {
            r.unsent = -1;  // Report the rest anyway.
        }
        r.rss_kb = rss_kb();
        r.temp_mc = temperature_mc();
        r.version = updates_.current().version;
        r.failed = updates_.failed_version();
        const std::string payload = to_health(r);
        // QoS 0: an old report has no value, so none is queued while the broker is away.
        mosquitto_publish(client_.get(), nullptr, topic_.c_str(),
                          static_cast<int>(payload.size()), payload.data(), 0, false);
        lock.lock();
        changed_.wait_for(lock, interval_, [this] { return stop_; });
    }
}
