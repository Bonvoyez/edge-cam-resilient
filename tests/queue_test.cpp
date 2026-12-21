#include "queue.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

// Release 빌드에서도 꺼지지 않는 검사.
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
    CHECK(q.push(3));  // 1을 버린다
    CHECK(q.pop() == 2);
    CHECK(q.pop() == 3);

    // 기다리는 소비자는 close()로 깨어난다.
    std::thread consumer([&] { CHECK(!q.pop().has_value()); });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    q.close();
    consumer.join();

    CHECK(q.push(4));  // 닫힌 뒤에는 받지 않는다
    CHECK(!q.pop().has_value());
    std::puts("queue_test ok");
}
