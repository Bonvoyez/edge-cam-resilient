// Turns per-frame detections into "a person appeared" and "they left" events.
#pragma once

#include <cstdint>
#include <deque>
#include <optional>
#include <vector>

enum class EventType { enter, exit };

struct Event {
    EventType type;
    int persons;  // highest count in one frame: in the window (enter) or during the visit (exit)
    float score;  // best score over the same frames
};

struct EventConfig {
    int window = 5;               // frames looked at for entering
    int hits = 3;                 // frames with a person needed within the window
    std::int64_t exit_ms = 2000;  // time without any person before leaving
};

class EventDetector {
public:
    explicit EventDetector(EventConfig config = {}) : config_(config) {}

    // Call once per processed frame. now_ms must come from a monotonic clock.
    // Returns at most two events: an overdue exit can precede a new enter.
    std::vector<Event> update(std::int64_t now_ms, int persons, float score);

private:
    struct Seen {
        int persons;
        float score;
    };

    std::optional<Event> expire(std::int64_t now_ms);

    const EventConfig config_;
    std::deque<Seen> recent_;
    bool present_ = false;
    std::int64_t last_frame_ms_ = 0;
    std::int64_t last_seen_ms_ = 0;
    int peak_persons_ = 0;
    float best_score_ = 0;
};
