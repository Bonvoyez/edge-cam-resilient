// Receives events from edge devices, stores each one once, then acknowledges it.
#include "crash_point.hpp"
#include "message.hpp"
#include "store.hpp"

#include <mosquitto.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <string>
#include <thread>
#include <vector>

namespace {

std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop = true; }

void on_connect(mosquitto* m, void*, int rc) {
    if (rc == 0) mosquitto_subscribe(m, nullptr, "edge/+/events", 1);
}

void on_message(mosquitto* m, void* context, const mosquitto_message* message) {
    auto& store = *static_cast<EventStore*>(context);
    const std::string topic = message->topic;
    const auto slash = topic.rfind('/');
    const auto events = from_batch(std::string(static_cast<const char*>(message->payload),
                                               static_cast<std::size_t>(message->payloadlen)));
    if (!events || slash == std::string::npos) {
        std::fprintf(stderr, "[receiver] ignored a malformed message on %s\n", topic.c_str());
        return;
    }
    try {
        const std::vector<bool> added = store.insert_new(*events);
        for (std::size_t i = 0; i < events->size(); ++i) {
            std::printf("[receiver] event id=%s type=%s new=%d\n", (*events)[i].event_id.c_str(),
                        (*events)[i].type.c_str(), added[i] ? 1 : 0);
        }
        crash_point("receiver_before_ack");
        // Acknowledge duplicates too: the sender may have missed the first acknowledgement.
        // All events are committed, so naming the last one covers the whole batch.
        const std::string ack_topic = topic.substr(0, slash) + "/ack";
        const std::string& last = events->back().event_id;
        mosquitto_publish(m, nullptr, ack_topic.c_str(), static_cast<int>(last.size()),
                          last.data(), 1, false);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[receiver] %s\n", e.what());  // no ack, so it will be resent
    }
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    const char* host = std::getenv("MQTT_HOST");
    const char* db_path = std::getenv("DB_PATH");
    try {
        EventStore store(db_path && *db_path ? db_path : "/data/received.db");
        mosquitto_lib_init();
        mosquitto* client = mosquitto_new("receiver", true, &store);
        if (!client) return 1;
        mosquitto_int_option(client, MOSQ_OPT_TCP_NODELAY, 1);
        mosquitto_connect_callback_set(client, on_connect);
        mosquitto_message_callback_set(client, on_message);
        mosquitto_reconnect_delay_set(client, 1, 5, false);
        mosquitto_connect_async(client, host && *host ? host : "broker", 1883, 10);
        if (mosquitto_loop_start(client) != MOSQ_ERR_SUCCESS) return 1;
        while (!g_stop) std::this_thread::sleep_for(std::chrono::milliseconds(200));
        mosquitto_disconnect(client);
        mosquitto_loop_stop(client, true);
        mosquitto_destroy(client);
        mosquitto_lib_cleanup();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[receiver] %s\n", e.what());
        return 1;
    }
    return 0;
}
