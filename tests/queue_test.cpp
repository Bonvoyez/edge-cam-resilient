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
    std::puts("queue_test ok");
}
