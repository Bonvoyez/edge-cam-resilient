// Durable event log in SQLite. An event is written here before anything else happens to it.
#pragma once

#include <sqlite3.h>

#include <memory>
#include <string>

struct StoredEvent {
    std::string event_id;
    std::string type;  // "enter" or "exit"
    long long ts_ms = 0;
    int persons = 0;
    double score = 0;
};

class EventStore {
public:
    // Opens or creates the database. Throws std::runtime_error on failure.
    explicit EventStore(const std::string& path);

    // Returns only after the event is committed to disk. Throws on failure,
    // including a repeated event_id.
    void insert(const StoredEvent& event);

private:
    struct CloseDb {
        void operator()(sqlite3* db) const { sqlite3_close(db); }
    };
    struct Finalize {
        void operator()(sqlite3_stmt* s) const { sqlite3_finalize(s); }
    };

    void exec(const char* sql);
    [[noreturn]] void fail(const char* what) const;

    std::unique_ptr<sqlite3, CloseDb> db_;
    std::unique_ptr<sqlite3_stmt, Finalize> insert_;  // declared after db_, so destroyed first
};
