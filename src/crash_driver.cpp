// Test tool: feeds made-up events through the real store and publisher, without video,
// so that crash points can be hit many times quickly.
//   crash_driver <count>   store <count> events, then wait until all are delivered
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
    const std::string db_path = db_env && *db_env ? db_env : "/data/events.db";
    const auto now_ms = [] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::system_clock::now().time_since_epoch())
            .count();
    };

    try {
        EventStore store(db_path);
        Publisher publisher(db_path, host_env && *host_env ? host_env : "broker", 1883, "crash");
        const std::string prefix = "crash-" + std::to_string(now_ms()) + "-";
        for (int i = 1; i <= count; ++i) {
            const StoredEvent event{prefix + std::to_string(i), "enter", now_ms(), 1, 0.5};
            std::printf("decided id=%s\n", event.event_id.c_str());
            store.insert(event);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
        while (!store.unsent(1).empty()) {
            if (std::chrono::steady_clock::now() > deadline) {
                std::fprintf(stderr, "delivery did not finish\n");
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
