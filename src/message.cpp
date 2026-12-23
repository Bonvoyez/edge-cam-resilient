#include "message.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>

bool valid_device_id(const std::string& id) {
    return !id.empty() && id.size() <= 40 && std::all_of(id.begin(), id.end(), [](unsigned char c) {
        return std::isalnum(c) || c == '-' || c == '_';
    });
}

std::string to_json(const StoredEvent& event) {
    char buf[320];
    std::snprintf(buf, sizeof buf,
                  "{\"event_id\":\"%s\",\"type\":\"%s\",\"ts_ms\":%lld,\"persons\":%d,"
                  "\"score\":%.4f}",
                  event.event_id.c_str(), event.type.c_str(), event.ts_ms, event.persons,
                  event.score);
    return buf;
}

std::optional<StoredEvent> from_json(const std::string& json) {
    char id[128];
    char type[16];
    StoredEvent event;
    int end = 0;
    const int fields = std::sscanf(json.c_str(),
                                   "{\"event_id\":\"%127[A-Za-z0-9_-]\",\"type\":\"%15[a-z]\","
                                   "\"ts_ms\":%lld,\"persons\":%d,\"score\":%lf}%n",
                                   id, type, &event.ts_ms, &event.persons, &event.score, &end);
    if (fields != 5 || end != static_cast<int>(json.size())) return std::nullopt;
    event.event_id = id;
    event.type = type;
    return event;
}

std::string to_batch(const std::vector<StoredEvent>& events) {
    std::string batch;
    for (const StoredEvent& event : events) {
        if (!batch.empty()) batch += '\n';
        batch += to_json(event);
    }
    return batch;
}

std::optional<std::vector<StoredEvent>> from_batch(const std::string& batch) {
    std::vector<StoredEvent> events;
    std::size_t start = 0;
    while (true) {
        const std::size_t end = batch.find('\n', start);
        const auto event = from_json(batch.substr(start, end - start));
        if (!event) return std::nullopt;
        events.push_back(*event);
        if (end == std::string::npos) return events;
        start = end + 1;
    }
}
