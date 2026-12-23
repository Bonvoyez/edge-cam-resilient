#include "publisher.hpp"

#include "crash_point.hpp"
#include "message.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <exception>
#include <stdexcept>

namespace {
constexpr auto kIdleWait = std::chrono::milliseconds(500);
constexpr auto kAckTimeout = std::chrono::seconds(5);
constexpr int kKeepAliveSeconds = 10;
}  // namespace

Publisher::Publisher(const std::string& db_path, const std::string& host, int port,
                     const std::string& device_id, int batch_size)
    : store_(db_path),
      batch_size_(std::clamp(batch_size, 1, 500)),
      events_topic_("edge/" + device_id + "/events"),
      ack_topic_("edge/" + device_id + "/ack") {
    mosquitto_lib_init();
    client_.reset(mosquitto_new(("edge-" + device_id).c_str(), true, this));
    if (!client_) throw std::runtime_error("cannot create MQTT client");
    // Messages are tiny and each waits for a reply; Nagle's algorithm would stall every one.
    mosquitto_int_option(client_.get(), MOSQ_OPT_TCP_NODELAY, 1);
    mosquitto_connect_callback_set(client_.get(), on_connect);
    mosquitto_subscribe_callback_set(client_.get(), on_subscribe);
    mosquitto_disconnect_callback_set(client_.get(), on_disconnect);
    mosquitto_message_callback_set(client_.get(), on_message);
    mosquitto_reconnect_delay_set(client_.get(), 1, 5, false);
    // A failure here (broker not up yet) is retried by the network thread.
    mosquitto_connect_async(client_.get(), host.c_str(), port, kKeepAliveSeconds);
    if (mosquitto_loop_start(client_.get()) != MOSQ_ERR_SUCCESS) {
        throw std::runtime_error("cannot start MQTT network thread");
    }
    thread_ = std::thread([this] { run(); });
}

Publisher::~Publisher() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    changed_.notify_all();
    thread_.join();
    mosquitto_disconnect(client_.get());
    mosquitto_loop_stop(client_.get(), true);
    client_.reset();
    mosquitto_lib_cleanup();
}

void Publisher::run() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (!stop_) {
        if (!ready_) {
            changed_.wait_for(lock, kIdleWait);
            continue;
        }
        try {
            lock.unlock();
            const auto pending = store_.unsent(batch_size_);
            lock.lock();
            if (pending.empty()) {
                changed_.wait_for(lock, kIdleWait, [this] { return stop_; });
                continue;
            }

            waiting_for_ = pending.back().event_id;
            acked_ = false;
            const std::string payload = to_batch(pending);
            lock.unlock();
            mosquitto_publish(client_.get(), nullptr, events_topic_.c_str(),
                              static_cast<int>(payload.size()), payload.data(), 1, false);
            crash_point("after_publish");
            lock.lock();
            // Without an acknowledgement the events are sent again on the next round.
            changed_.wait_for(lock, kAckTimeout, [this] { return acked_ || !ready_ || stop_; });
            if (acked_) {
                lock.unlock();
                const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch());
                crash_point("before_mark_sent");
                store_.mark_sent(pending, now.count());
                std::printf("[edge] delivered count=%zu last=%s\n", pending.size(),
                            pending.back().event_id.c_str());
                lock.lock();
            }
        } catch (const std::exception& e) {
            if (!lock.owns_lock()) lock.lock();
            std::fprintf(stderr, "[edge] delivery failed: %s\n", e.what());
            changed_.wait_for(lock, kAckTimeout, [this] { return stop_; });
        }
    }
}

void Publisher::on_connect(mosquitto* m, void* self, int rc) {
    auto* p = static_cast<Publisher*>(self);
    if (rc == 0) mosquitto_subscribe(m, nullptr, p->ack_topic_.c_str(), 1);
}

void Publisher::on_subscribe(mosquitto*, void* self, int, int, const int*) {
    auto* p = static_cast<Publisher*>(self);
    std::lock_guard<std::mutex> lock(p->mutex_);
    p->ready_ = true;
    std::printf("[edge] uplink connected\n");
    p->changed_.notify_all();
}

void Publisher::on_disconnect(mosquitto*, void* self, int) {
    auto* p = static_cast<Publisher*>(self);
    std::lock_guard<std::mutex> lock(p->mutex_);
    if (p->ready_) std::printf("[edge] uplink lost\n");
    p->ready_ = false;
    p->changed_.notify_all();
}

void Publisher::on_message(mosquitto*, void* self, const mosquitto_message* message) {
    auto* p = static_cast<Publisher*>(self);
    const std::string id(static_cast<const char*>(message->payload),
                         static_cast<std::size_t>(message->payloadlen));
    std::lock_guard<std::mutex> lock(p->mutex_);
    if (id == p->waiting_for_) {
        p->acked_ = true;
        p->changed_.notify_all();
    }
}
