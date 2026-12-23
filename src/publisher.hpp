// Sends stored events to the receiver over MQTT, oldest first, in batches. One batch is in
// flight at a time, so order is kept and one reply covers many events on a slow link.
// Events count as delivered only when the receiver acknowledges that it has stored them,
// so a broker or receiver that is down cannot make an event disappear.
#pragma once

#include "store.hpp"

#include <mosquitto.h>

#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

class Publisher {
public:
    // Starts the sending thread. The broker does not need to be reachable yet.
    Publisher(const std::string& db_path, const std::string& host, int port,
              const std::string& device_id, int batch_size);
    ~Publisher();
    Publisher(const Publisher&) = delete;
    Publisher& operator=(const Publisher&) = delete;

private:
    struct Destroy {
        void operator()(mosquitto* m) const { mosquitto_destroy(m); }
    };

    void run();
    static void on_connect(mosquitto* m, void* self, int rc);
    static void on_subscribe(mosquitto* m, void* self, int mid, int count, const int* qos);
    static void on_disconnect(mosquitto* m, void* self, int rc);
    static void on_message(mosquitto* m, void* self, const mosquitto_message* message);

    EventStore store_;
    const int batch_size_;
    const std::string events_topic_;
    const std::string ack_topic_;
    std::unique_ptr<mosquitto, Destroy> client_;

    std::mutex mutex_;
    std::condition_variable changed_;
    bool ready_ = false;  // connected and subscribed to acknowledgements
    bool stop_ = false;
    std::string waiting_for_;  // last event id of the batch awaiting acknowledgement
    bool acked_ = false;
    std::thread thread_;
};
