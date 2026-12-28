#include "store.hpp"

#include "crash_point.hpp"

#include <stdexcept>

namespace {
constexpr int kKeepSent = 10000;
}

EventStore::EventStore(const std::string& path, int max_unsent) : max_unsent_(max_unsent) {
    sqlite3* db = nullptr;
    const int rc = sqlite3_open(path.c_str(), &db);
    db_.reset(db);  // sqlite3_open hands back a handle even on failure.
    if (rc != SQLITE_OK) fail("cannot open database");
    sqlite3_busy_timeout(db_.get(), 5000);

    // Events are rare, so every commit is synced to disk.
    exec("PRAGMA journal_mode=WAL");
    exec("PRAGMA synchronous=FULL");
    exec("CREATE TABLE IF NOT EXISTS events ("
         " seq INTEGER PRIMARY KEY AUTOINCREMENT,"
         " event_id TEXT NOT NULL UNIQUE,"
         " type TEXT NOT NULL,"
         " ts_ms INTEGER NOT NULL,"
         " persons INTEGER NOT NULL,"
         " score REAL NOT NULL,"
         " sent_at_ms INTEGER)");
    exec("CREATE TABLE IF NOT EXISTS dropped (count INTEGER NOT NULL)");
    exec("INSERT INTO dropped SELECT 0 WHERE NOT EXISTS (SELECT 1 FROM dropped)");
}

int EventStore::insert(const StoredEvent& event) {
    // One transaction, so the count of dropped events always matches what was deleted.
    exec("BEGIN IMMEDIATE");
    try {
        add(event, "INSERT");
        int dropped = 0;
        if (max_unsent_ > 0) {
            exec("DELETE FROM events WHERE sent_at_ms IS NULL AND seq NOT IN"
                 " (SELECT seq FROM events WHERE sent_at_ms IS NULL ORDER BY seq DESC LIMIT " +
                 std::to_string(max_unsent_) + ")");
            dropped = sqlite3_changes(db_.get());
            if (dropped > 0) {
                exec("UPDATE dropped SET count = count + " + std::to_string(dropped));
            }
        }
        crash_point("before_commit");
        exec("COMMIT");
        crash_point("after_commit");
        return dropped;
    } catch (...) {
        sqlite3_exec(db_.get(), "ROLLBACK", nullptr, nullptr, nullptr);
        throw;
    }
}

std::vector<bool> EventStore::insert_new(const std::vector<StoredEvent>& events) {
    std::vector<bool> added;
    exec("BEGIN IMMEDIATE");
    try {
        for (const StoredEvent& event : events) {
            added.push_back(add(event, "INSERT OR IGNORE") == 1);
        }
        exec("COMMIT");
    } catch (...) {
        sqlite3_exec(db_.get(), "ROLLBACK", nullptr, nullptr, nullptr);
        throw;
    }
    return added;
}

int EventStore::add(const StoredEvent& event, const char* verb) {
    const Statement s = prepare(std::string(verb) +
                                " INTO events (event_id, type, ts_ms, persons, score)"
                                " VALUES (?, ?, ?, ?, ?)");
    sqlite3_bind_text(s.get(), 1, event.event_id.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(s.get(), 2, event.type.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(s.get(), 3, event.ts_ms);
    sqlite3_bind_int(s.get(), 4, event.persons);
    sqlite3_bind_double(s.get(), 5, event.score);
    step_done(s.get(), "cannot store event");
    return sqlite3_changes(db_.get());
}

std::vector<StoredEvent> EventStore::unsent(int limit) {
    const Statement s = prepare(
        "SELECT event_id, type, ts_ms, persons, score FROM events"
        " WHERE sent_at_ms IS NULL ORDER BY seq LIMIT ?");
    sqlite3_bind_int(s.get(), 1, limit);
    std::vector<StoredEvent> events;
    int rc;
    while ((rc = sqlite3_step(s.get())) == SQLITE_ROW) {
        auto text = [&](int column) {
            return std::string(reinterpret_cast<const char*>(sqlite3_column_text(s.get(), column)));
        };
        events.push_back({text(0), text(1), sqlite3_column_int64(s.get(), 2),
                          sqlite3_column_int(s.get(), 3), sqlite3_column_double(s.get(), 4)});
    }
    if (rc != SQLITE_DONE) fail("cannot read events");
    return events;
}

void EventStore::mark_sent(const std::vector<StoredEvent>& events, long long sent_at_ms) {
    exec("BEGIN IMMEDIATE");
    try {
        const Statement s = prepare("UPDATE events SET sent_at_ms = ? WHERE event_id = ?");
        for (const StoredEvent& event : events) {
            sqlite3_reset(s.get());
            sqlite3_bind_int64(s.get(), 1, sent_at_ms);
            sqlite3_bind_text(s.get(), 2, event.event_id.c_str(), -1, SQLITE_TRANSIENT);
            step_done(s.get(), "cannot mark event sent");
        }
        exec("DELETE FROM events WHERE sent_at_ms IS NOT NULL AND seq <="
             " (SELECT max(seq) FROM events) - " + std::to_string(kKeepSent));
        exec("COMMIT");
    } catch (...) {
        sqlite3_exec(db_.get(), "ROLLBACK", nullptr, nullptr, nullptr);
        throw;
    }
}

long long EventStore::unsent_count() {
    const Statement s = prepare("SELECT count(*) FROM events WHERE sent_at_ms IS NULL");
    if (sqlite3_step(s.get()) != SQLITE_ROW) fail("cannot count events");
    return sqlite3_column_int64(s.get(), 0);
}

long long EventStore::dropped_total() {
    const Statement s = prepare("SELECT count FROM dropped");
    if (sqlite3_step(s.get()) != SQLITE_ROW) fail("cannot read dropped count");
    return sqlite3_column_int64(s.get(), 0);
}

EventStore::Statement EventStore::prepare(const std::string& sql) {
    sqlite3_stmt* s = nullptr;
    if (sqlite3_prepare_v2(db_.get(), sql.c_str(), -1, &s, nullptr) != SQLITE_OK) {
        fail("cannot prepare statement");
    }
    return Statement(s);
}

void EventStore::step_done(sqlite3_stmt* s, const char* what) {
    if (sqlite3_step(s) != SQLITE_DONE) fail(what);
}

void EventStore::exec(const std::string& sql) {
    if (sqlite3_exec(db_.get(), sql.c_str(), nullptr, nullptr, nullptr) != SQLITE_OK) fail(sql);
}

void EventStore::fail(const std::string& what) const {
    throw std::runtime_error(what + ": " + sqlite3_errmsg(db_.get()));
}
