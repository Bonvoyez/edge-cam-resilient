#include "health.hpp"

#include <cstdio>
#include <cstdlib>

#define CHECK(x)                                                        \
    do {                                                                \
        if (!(x)) {                                                     \
            std::fprintf(stderr, "failed: %s line %d\n", #x, __LINE__); \
            std::exit(1);                                               \
        }                                                               \
    } while (0)

int main() {
    const HealthReport r{120, 500, 3, 84000, -1, 4, 5};
    const auto back = from_health(to_health(r));
    CHECK(back && back->frame_age_ms == 120 && back->frames == 500 && back->unsent == 3);
    CHECK(back->rss_kb == 84000 && back->temp_mc == -1);
    CHECK(back->version == 4 && back->failed == 5);
    CHECK(!from_health("offline"));
    CHECK(!from_health("h1 1 2 3"));
    CHECK(!from_health(to_health(r) + " extra"));

    FleetTracker fleet(15, 10000);
    CHECK(!fleet.offline("edge-1"));  // unknown devices are not invented
    auto change = fleet.report("edge-1", r, 0);
    CHECK(change && change->second == DeviceState::ok);
    CHECK(!fleet.report("edge-1", r, 5));
    CHECK(fleet.tick(20).empty());  // exactly at the limit
    auto changes = fleet.tick(20.1);
    CHECK(changes.size() == 1 && changes[0].second == DeviceState::down);
    CHECK(fleet.tick(30).empty());  // reported once
    change = fleet.report("edge-1", r, 31);
    CHECK(change && change->second == DeviceState::ok);

    HealthReport stuck = r;
    stuck.frame_age_ms = 10001;
    change = fleet.report("edge-1", stuck, 36);
    CHECK(change && change->second == DeviceState::stalled);
    change = fleet.offline("edge-1");
    CHECK(change && change->second == DeviceState::down);
    CHECK(!fleet.offline("edge-1"));
    return 0;
}
