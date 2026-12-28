// What a device reports about itself, and how the receiver turns reports into a state.
#pragma once

#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

struct HealthReport {
    long long frame_age_ms = 0;  // since the last processed frame (since start if none yet)
    long long frames = 0;        // processed since start
    long long unsent = -1;       // events waiting for delivery; -1 if unknown
    long long rss_kb = -1;       // -1 if unknown
    long long temp_mc = -1;      // thousandths of a degree C; -1 if there is no sensor
    long long version = 0;       // committed config version
    long long failed = 0;        // last version rolled back; 0 if none
};

// Payload a device leaves with the broker, published if its connection is lost.
inline constexpr const char* kOfflinePayload = "offline";

std::string to_health(const HealthReport& report);
std::optional<HealthReport> from_health(const std::string& payload);

enum class DeviceState {
    ok,
    stalled,  // reporting, but no frame processed for a while
    down,     // no report for a while, or the broker lost the connection
};
const char* state_name(DeviceState state);

struct Device {
    DeviceState state = DeviceState::ok;
    HealthReport report;  // latest one received
    double seen_s = 0;    // when it was received
};

using StateChange = std::pair<std::string, DeviceState>;

// Times are seconds on any monotonic clock. Not thread safe.
class FleetTracker {
public:
    FleetTracker(double down_after_s, long long stalled_after_ms)
        : down_after_s_(down_after_s), stalled_after_ms_(stalled_after_ms) {}

    // Each returns the change of state, if there was one. A new device counts as a change.
    std::optional<StateChange> report(const std::string& id, const HealthReport& r, double now_s);
    std::optional<StateChange> offline(const std::string& id);

    // Marks devices that have been silent too long.
    std::vector<StateChange> tick(double now_s);

    const std::map<std::string, Device>& devices() const { return devices_; }

private:
    const double down_after_s_;
    const long long stalled_after_ms_;
    std::map<std::string, Device> devices_;
};
