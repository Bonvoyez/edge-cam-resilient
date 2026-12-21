#include "event.hpp"

#include <cstdio>
#include <cstdlib>

// A check that stays on in Release builds.
#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) {                                                   \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); \
            std::exit(1);                                                \
        }                                                                \
    } while (0)

namespace {

// Feeds one frame every 100 ms.
struct Feed {
    EventDetector detector;
    std::int64_t now = 1000;

    std::vector<Event> frame(int persons, float score = 0.5f) {
        now += 100;
        return detector.update(now, persons, persons ? score : 0.0f);
    }

    // Returns how many events came out of n identical frames.
    int frames(int n, int persons) {
        int count = 0;
        for (int i = 0; i < n; ++i) count += static_cast<int>(frame(persons).size());
        return count;
    }
};

void enters_on_third_hit_of_five() {
    Feed f;
    CHECK(f.frame(1, 0.6f).empty());
    CHECK(f.frame(0).empty());
    CHECK(f.frame(2, 0.9f).empty());
    CHECK(f.frame(0).empty());
    const auto events = f.frame(1, 0.7f);
    CHECK(events.size() == 1);
    CHECK(events[0].type == EventType::enter);
    CHECK(events[0].persons == 2);
    CHECK(events[0].score == 0.9f);
}

void ignores_flicker() {
    Feed f;
    for (int i = 0; i < 20; ++i) CHECK(f.frame(i % 5 < 2 ? 1 : 0).empty());
}

void short_misses_do_not_exit() {
    Feed f;
    CHECK(f.frames(5, 1) == 1);
    CHECK(f.frames(18, 0) == 0);  // the next sighting is 1.9 s after the last one
    CHECK(f.frames(5, 1) == 0);
}

void exits_once_after_two_seconds() {
    Feed f;
    f.frames(3, 1);
    f.frame(3, 0.95f);
    CHECK(f.frames(19, 0) == 0);
    const auto events = f.frame(0);
    CHECK(events.size() == 1);
    CHECK(events[0].type == EventType::exit);
    CHECK(events[0].persons == 3);
    CHECK(events[0].score == 0.95f);
    CHECK(f.frames(50, 0) == 0);
    CHECK(f.frames(3, 1) == 1);  // a new visit
}

void long_gap_ends_the_visit_first() {
    Feed f;
    f.frames(3, 1);
    f.now += 60000;  // no frames, as during a camera outage
    const auto events = f.frame(1);
    CHECK(events.size() == 1);
    CHECK(events[0].type == EventType::exit);
    CHECK(f.frame(1).empty());
    CHECK(f.frame(1).size() == 1);  // enters again after three new hits
}

void old_hits_are_forgotten_after_a_gap() {
    Feed f;
    f.frames(2, 1);
    f.now += 5000;
    CHECK(f.frames(2, 1) == 0);
    CHECK(f.frames(1, 1) == 1);
}

}  // namespace

int main() {
    enters_on_third_hit_of_five();
    ignores_flicker();
    short_misses_do_not_exit();
    exits_once_after_two_seconds();
    long_gap_ends_the_visit_first();
    old_hits_are_forgotten_after_a_gap();
    std::puts("event_test ok");
}
