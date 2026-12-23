#include "message.hpp"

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

int main() {
    const StoredEvent sent{"edge-1-1700000000000-7", "exit", 1700000000123, 2, 0.875};
    const std::string json = to_json(sent);
    const auto got = from_json(json);
    CHECK(got.has_value());
    CHECK(got->event_id == sent.event_id);
    CHECK(got->type == sent.type);
    CHECK(got->ts_ms == sent.ts_ms);
    CHECK(got->persons == sent.persons);
    CHECK(got->score == sent.score);

    CHECK(!from_json("").has_value());
    CHECK(!from_json(json.substr(0, json.size() - 1)).has_value());
    CHECK(!from_json(json + "x").has_value());

    const StoredEvent second{"edge-1-1700000000000-8", "enter", 1700000000456, 1, 0.5};
    const auto batch = from_batch(to_batch({sent, second}));
    CHECK(batch.has_value() && batch->size() == 2);
    CHECK((*batch)[0].event_id == sent.event_id);
    CHECK((*batch)[1].event_id == second.event_id);
    CHECK(from_batch(json)->size() == 1);
    CHECK(!from_batch("").has_value());
    CHECK(!from_batch(json + "\n").has_value());
    CHECK(!from_batch(json + "\nbroken").has_value());

    CHECK(valid_device_id("edge-1_A"));
    CHECK(!valid_device_id(""));
    CHECK(!valid_device_id("a/b"));
    CHECK(!valid_device_id("a\"b"));
    std::puts("message_test ok");
}
