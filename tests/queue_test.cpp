#include "queue.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

// A check that stays on in Release builds.
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); \
            std::exit(1);                                              \
        }                                                              \
    } while (0)

int main() {
    DropOldestQueue<int> q(2);
    CHECK(!q.push(1));
    CHECK(!q.push(2));
    CHECK(q.push(3));  // drops 1
    CHECK(q.pop() == 2);
    CHECK(q.pop() == 3);

    // close() wakes a waiting consumer.
    std::thread consumer([&] { CHECK(!q.pop().has_value()); });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    q.close();
    consumer.join();

    CHECK(q.push(4));  // nothing is accepted after close
    CHECK(!q.pop().has_value());
    // Each source has its own limit, and they are served in turn.
    DropOldestQueue<int> fair(2, 3);
    CHECK(!fair.push(1, 0));
    CHECK(!fair.push(2, 0));
    CHECK(fair.push(3, 0));  // only source 0 is full
    CHECK(!fair.push(10, 1));
    CHECK(fair.pop() == 2);
    CHECK(fair.pop() == 10);
    CHECK(!fair.push(20, 2));
    CHECK(fair.pop() == 20);  // source 2 comes before source 0 again
    CHECK(fair.pop() == 3);
    std::puts("queue_test ok");
}
