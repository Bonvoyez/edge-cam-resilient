// Receives events from edge devices, stores each one once, then acknowledges it.
// Also watches the devices' health reports and logs when one stalls or goes silent.
#include "crash_point.hpp"
#include "health.hpp"
#include "message.hpp"
#include "store.hpp"

#include <mosquitto.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop = true; }

constexpr double kDownAfterSeconds = 15;  // three missed reports at the default interval
constexpr long long kStalledAfterMs = 10000;

struct Receiver {
    EventStore& store;
    std::mutex fleet_mutex;
    FleetTracker fleet{kDownAfterSeconds, kStalledAfterMs};
};

double now_s() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void log_change(const StateChange& change) {
    std::printf("[fleet] device=%s state=%s\n", change.first.c_str(), state_name(change.second));
}

// Current state of every device, for scripts/fleet.py. Replaced as a whole so that a
// reader never sees half a file. Device ids come from topics, so only safe ones are stored.
void write_fleet(const FleetTracker& fleet, const std::string& path) {
    const std::string temporary = path + ".tmp";
    {
        std::ofstream out(temporary);
        out << "{";
        const char* separator = "";
        for (const auto& [id, d] : fleet.devices()) {
            out << separator << "\n  \"" << id << "\": {\"state\": \"" << state_name(d.state)
                << "\", \"seconds_since_report\": " << now_s() - d.seen_s
                << ", \"frame_age_ms\": " << d.report.frame_age_ms
                << ", \"frames\": " << d.report.frames << ", \"unsent\": " << d.report.unsent
                << ", \"rss_kb\": " << d.report.rss_kb << ", \"temp_mc\": " << d.report.temp_mc
                << ", \"version\": " << d.report.version << ", \"rolled_back\": " << d.report.failed
                << "}";
            separator = ",";
        }
        out << "\n}\n";
    }
    std::rename(temporary.c_str(), path.c_str());
}

void on_connect(mosquitto* m, void*, int rc) {
    if (rc != 0) return;
    mosquitto_subscribe(m, nullptr, "edge/+/events", 1);
    mosquitto_subscribe(m, nullptr, "edge/+/health", 1);
}

void on_health(Receiver& receiver, const std::string& id, const std::string& payload) {
    if (!valid_device_id(id)) return;
    std::lock_guard<std::mutex> lock(receiver.fleet_mutex);
    std::optional<StateChange> change;
    if (payload == kOfflinePayload) {
        change = receiver.fleet.offline(id);
    } else if (const auto report = from_health(payload)) {
        const auto known = receiver.fleet.devices().find(id);
        const bool first = known == receiver.fleet.devices().end();
        const long long version = first ? 0 : known->second.report.version;
        const long long failed = first ? 0 : known->second.report.failed;
        if (report->version != version || report->failed != failed) {
            std::printf("[update] device=%s version=%lld rolled_back=%lld\n", id.c_str(),
                        report->version, report->failed);
        }
        change = receiver.fleet.report(id, *report, now_s());
    } else {
        std::fprintf(stderr, "[receiver] ignored a malformed health report from %s\n", id.c_str());
    }
    if (change) log_change(*change);
}

void on_message(mosquitto* m, void* context, const mosquitto_message* message) {
    auto& receiver = *static_cast<Receiver*>(context);
    EventStore& store = receiver.store;
    const std::string topic = message->topic;
    const auto slash = topic.rfind('/');
    const std::string payload(static_cast<const char*>(message->payload),
                              static_cast<std::size_t>(message->payloadlen));
    if (slash != std::string::npos && topic.compare(slash, std::string::npos, "/health") == 0) {
        const auto first = topic.find('/');
        if (first < slash) on_health(receiver, topic.substr(first + 1, slash - first - 1), payload);
        return;
    }
    const auto events = from_batch(payload);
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
        const char* fleet_path = std::getenv("FLEET_PATH");
        const std::string fleet_file =
            fleet_path && *fleet_path ? fleet_path : "/data/fleet.json";
        Receiver receiver{store, {}};
        mosquitto_lib_init();
        mosquitto* client = mosquitto_new("receiver", true, &receiver);
        if (!client) return 1;
        mosquitto_int_option(client, MOSQ_OPT_TCP_NODELAY, 1);
        mosquitto_connect_callback_set(client, on_connect);
        mosquitto_message_callback_set(client, on_message);
        mosquitto_reconnect_delay_set(client, 1, 5, false);
        mosquitto_connect_async(client, host && *host ? host : "broker", 1883, 10);
        if (mosquitto_loop_start(client) != MOSQ_ERR_SUCCESS) return 1;
        for (int i = 0; !g_stop; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            if (i % 5 != 0) continue;  // once a second
            std::lock_guard<std::mutex> lock(receiver.fleet_mutex);
            for (const StateChange& change : receiver.fleet.tick(now_s())) log_change(change);
            write_fleet(receiver.fleet, fleet_file);
        }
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
