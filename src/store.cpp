#include "store.hpp"

#include <stdexcept>

EventStore::EventStore(const std::string& path) {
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

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_.get(),
                           "INSERT INTO events (event_id, type, ts_ms, persons, score)"
                           " VALUES (?, ?, ?, ?, ?)",
                           -1, &stmt, nullptr) != SQLITE_OK) {
        fail("cannot prepare insert");
    }
    insert_.reset(stmt);
}

void EventStore::insert(const StoredEvent& event) {
    sqlite3_stmt* s = insert_.get();
    sqlite3_reset(s);
    sqlite3_bind_text(s, 1, event.event_id.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(s, 2, event.type.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(s, 3, event.ts_ms);
    sqlite3_bind_int(s, 4, event.persons);
    sqlite3_bind_double(s, 5, event.score);
    const int rc = sqlite3_step(s);
    sqlite3_reset(s);
    if (rc != SQLITE_DONE) fail("cannot store event");
}

void EventStore::exec(const char* sql) {
    if (sqlite3_exec(db_.get(), sql, nullptr, nullptr, nullptr) != SQLITE_OK) fail(sql);
}

void EventStore::fail(const char* what) const {
    throw std::runtime_error(std::string(what) + ": " + sqlite3_errmsg(db_.get()));
}
