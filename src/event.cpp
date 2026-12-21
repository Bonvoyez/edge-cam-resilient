#include "event.hpp"

#include <algorithm>

// Handles time passing before the current frame is taken into account.
std::optional<Event> EventDetector::expire(std::int64_t now_ms) {
    if (present_) {
        if (now_ms - last_seen_ms_ < config_.exit_ms) return std::nullopt;
        present_ = false;
        recent_.clear();
        return Event{EventType::exit, peak_persons_, best_score_};
    }
    // Detections from before a long gap (a reconnect) must not count towards entering.
    if (now_ms - last_frame_ms_ >= config_.exit_ms) recent_.clear();
    return std::nullopt;
}

std::vector<Event> EventDetector::update(std::int64_t now_ms, int persons, float score) {
    std::vector<Event> events;
    if (const auto left = expire(now_ms)) events.push_back(*left);
    last_frame_ms_ = now_ms;
    if (persons > 0) last_seen_ms_ = now_ms;

    if (present_) {
        peak_persons_ = std::max(peak_persons_, persons);
        best_score_ = std::max(best_score_, score);
        return events;
    }

    recent_.push_back({persons, score});
    if (static_cast<int>(recent_.size()) > config_.window) recent_.pop_front();

    int hits = 0;
    int peak = 0;
    float best = 0;
    for (const Seen& seen : recent_) {
        if (seen.persons == 0) continue;
        ++hits;
        peak = std::max(peak, seen.persons);
        best = std::max(best, seen.score);
    }
    if (hits >= config_.hits) {
        present_ = true;
        peak_persons_ = peak;
        best_score_ = best;
        events.push_back({EventType::enter, peak, best});
    }
    return events;
}
