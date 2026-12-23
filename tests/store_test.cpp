#include "store.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>

// A check that stays on in Release builds.
#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) {                                                   \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); \
            std::exit(1);                                                \
        }                                                                \
    } while (0)

namespace {

int count(const std::string& path) {
    sqlite3* db = nullptr;
    CHECK(sqlite3_open(path.c_str(), &db) == SQLITE_OK);
    sqlite3_stmt* s = nullptr;
    CHECK(sqlite3_prepare_v2(db, "SELECT count(*) FROM events WHERE sent_at_ms IS NULL", -1, &s,
                             nullptr) == SQLITE_OK);
    CHECK(sqlite3_step(s) == SQLITE_ROW);
    const int n = sqlite3_column_int(s, 0);
    sqlite3_finalize(s);
    sqlite3_close(db);
    return n;
}

StoredEvent event(int n) { return {"test-" + std::to_string(n), "enter", 1000 + n, 1, 0.5}; }

}  // namespace

int main() {
    char dir[] = "/tmp/store_test_XXXXXX";
    CHECK(mkdtemp(dir) != nullptr);
    const std::string path = std::string(dir) + "/events.db";

    // A process killed right after insert() returns must not lose what it inserted.
    const pid_t child = fork();
    CHECK(child >= 0);
    if (child == 0) {
        EventStore store(path);
        for (int i = 0; i < 20; ++i) store.insert(event(i));
        raise(SIGKILL);
    }
    int status = 0;
    CHECK(waitpid(child, &status, 0) == child);
    CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
    CHECK(count(path) == 20);

    EventStore store(path);
    store.insert(event(20));
    bool rejected = false;
    try {
        store.insert(event(0));
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    CHECK(rejected);
    CHECK(count(path) == 21);

    const auto added = store.insert_new({event(0), event(21)});
    CHECK(added.size() == 2 && !added[0] && added[1]);
    CHECK(store.unsent(2).size() == 2);
    CHECK(store.unsent(1).front().event_id == "test-0");  // oldest first
    store.mark_sent(store.unsent(2), 5000);
    CHECK(store.unsent(1).front().event_id == "test-2");
    CHECK(count(path) == 20);

    // Over the limit, the oldest undelivered events go first and are counted.
    EventStore limited(path, 5);
    CHECK(limited.insert(event(22)) == 16);
    CHECK(count(path) == 5);
    CHECK(limited.unsent(1).front().event_id == "test-18");
    CHECK(limited.dropped_total() == 16);

    for (const char* suffix : {"", "-wal", "-shm"}) std::remove((path + suffix).c_str());
    rmdir(dir);
    std::puts("store_test ok");
}
