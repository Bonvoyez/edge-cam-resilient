// Durable event log in SQLite. An event is written here before anything else happens to it.
// Each thread uses its own EventStore on the same file.
#pragma once

#include <sqlite3.h>

#include <memory>
#include <string>
#include <vector>

struct StoredEvent {
    std::string event_id;
    std::string type;  // "enter" or "exit"
    long long ts_ms = 0;
    int persons = 0;
    double score = 0;
};

class EventStore {
public:
    // Opens or creates the database. max_unsent limits the undelivered backlog (0 = no limit).
    // All methods throw std::runtime_error on failure.
    explicit EventStore(const std::string& path, int max_unsent = 0);

    // Returns only after the event is committed to disk. A repeated event_id is an error.
    // When the backlog is over the limit, the oldest undelivered events are dropped and
    // counted; the number dropped by this call is returned.
    int insert(const StoredEvent& event);

    // Stores the events in one transaction, skipping ids that are already there.
    // The result says, per event, whether it was new.
    std::vector<bool> insert_new(const std::vector<StoredEvent>& events);

    // Oldest undelivered events first.
    std::vector<StoredEvent> unsent(int limit);

    // Also deletes old delivered events so the database does not grow without bound.
    void mark_sent(const std::vector<StoredEvent>& events, long long sent_at_ms);

    long long dropped_total();
    long long unsent_count();

private:
    struct CloseDb {
        void operator()(sqlite3* db) const { sqlite3_close(db); }
    };
    struct Finalize {
        void operator()(sqlite3_stmt* s) const { sqlite3_finalize(s); }
    };
    using Statement = std::unique_ptr<sqlite3_stmt, Finalize>;

    Statement prepare(const std::string& sql);
    int add(const StoredEvent& event, const char* verb);  // returns rows inserted
    void step_done(sqlite3_stmt* s, const char* what);
    void exec(const std::string& sql);
    [[noreturn]] void fail(const std::string& what) const;

    const int max_unsent_;
    std::unique_ptr<sqlite3, CloseDb> db_;
};
