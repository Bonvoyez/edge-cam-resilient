// Test tool: feeds made-up events through the real store and publisher, without video,
// so that crash points can be hit many times quickly.
//   crash_driver <count>   store <count> events, then wait until all are delivered
// DRIVER_INTERVAL_MS sets the pause between events (default 5), BATCH_SIZE the batch (50).
#include "crash_point.hpp"
#include "publisher.hpp"
#include "store.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <string>
#include <thread>

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    const int count = argc > 1 ? std::atoi(argv[1]) : 0;
    const char* db_env = std::getenv("DB_PATH");
    const char* host_env = std::getenv("MQTT_HOST");
    const char* interval_env = std::getenv("DRIVER_INTERVAL_MS");
    const std::chrono::milliseconds interval(interval_env ? std::atoi(interval_env) : 5);
    const std::string db_path = db_env && *db_env ? db_env : "/data/events.db";
    const auto now_ms = [] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::system_clock::now().time_since_epoch())
            .count();
    };

    try {
        EventStore store(db_path);
        const char* batch_env = std::getenv("BATCH_SIZE");
        Publisher publisher(db_path, host_env && *host_env ? host_env : "broker", 1883, "crash",
                            batch_env && *batch_env ? std::atoi(batch_env) : 50);
        const std::string prefix = "crash-" + std::to_string(now_ms()) + "-";
        for (int i = 1; i <= count; ++i) {
            const StoredEvent event{prefix + std::to_string(i), "enter", now_ms(), 1, 0.5};
            std::printf("decided id=%s\n", event.event_id.c_str());
            store.insert(event);
            std::this_thread::sleep_for(interval);
        }
        // Give up only when nothing has been delivered for a long time.
        std::string oldest;
        auto last_progress = std::chrono::steady_clock::now();
        for (auto pending = store.unsent(1); !pending.empty(); pending = store.unsent(1)) {
            if (pending.front().event_id != oldest) {
                oldest = pending.front().event_id;
                last_progress = std::chrono::steady_clock::now();
            } else if (std::chrono::steady_clock::now() - last_progress >
                       std::chrono::seconds(120)) {
                std::fprintf(stderr, "delivery stalled\n");
                return 2;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
    return 0;
}
