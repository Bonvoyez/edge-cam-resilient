#include "health.hpp"

#include <cstdio>

std::string to_health(const HealthReport& r) {
    return "h1 " + std::to_string(r.frame_age_ms) + " " + std::to_string(r.frames) + " " +
           std::to_string(r.unsent) + " " + std::to_string(r.rss_kb) + " " +
           std::to_string(r.temp_mc) + " " + std::to_string(r.version) + " " +
           std::to_string(r.failed);
}

std::optional<HealthReport> from_health(const std::string& payload) {
    HealthReport r;
    int used = 0;
    if (std::sscanf(payload.c_str(), "h1 %lld %lld %lld %lld %lld %lld %lld%n", &r.frame_age_ms, &r.frames,
                    &r.unsent, &r.rss_kb, &r.temp_mc, &r.version, &r.failed, &used) != 7 ||
        static_cast<std::size_t>(used) != payload.size()) {
        return std::nullopt;
    }
    return r;
}

const char* state_name(DeviceState state) {
    switch (state) {
        case DeviceState::ok: return "ok";
        case DeviceState::stalled: return "stalled";
        case DeviceState::down: return "down";
    }
    return "unknown";
}

std::optional<StateChange> FleetTracker::report(const std::string& id, const HealthReport& r,
                                                double now_s) {
    const DeviceState state =
        r.frame_age_ms > stalled_after_ms_ ? DeviceState::stalled : DeviceState::ok;
    const auto [it, added] = devices_.try_emplace(id);
    const bool changed = added || it->second.state != state;
    it->second = Device{state, r, now_s};
    if (!changed) return std::nullopt;
    return StateChange{id, state};
}

std::optional<StateChange> FleetTracker::offline(const std::string& id) {
    const auto it = devices_.find(id);
    if (it == devices_.end() || it->second.state == DeviceState::down) return std::nullopt;
    it->second.state = DeviceState::down;
    return StateChange{id, DeviceState::down};
}

std::vector<StateChange> FleetTracker::tick(double now_s) {
    std::vector<StateChange> changes;
    for (auto& [id, device] : devices_) {
        if (device.state != DeviceState::down && now_s - device.seen_s > down_after_s_) {
            device.state = DeviceState::down;
            changes.emplace_back(id, device.state);
        }
    }
    return changes;
}
