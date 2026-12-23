// Test hook: ends the process at a named point, to check what survives a crash there.
// Does nothing unless CRASH_AT names the point. CRASH_AFTER=n lets it pass n-1 times first.
#pragma once

#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

inline void crash_point(const char* name) {
    static const char* const target = std::getenv("CRASH_AT");
    if (!target || std::strcmp(target, name) != 0) return;
    static const char* const after = std::getenv("CRASH_AFTER");
    static const int limit = after ? std::atoi(after) : 1;
    static std::atomic<int> hits{0};
    if (++hits < limit) return;
    std::fprintf(stderr, "[crash] %s\n", name);
    // No destructors, no flushing, no SQLite cleanup. (SIGKILL raised by a container's
    // first process against itself is ignored by the kernel, so it cannot be used here.)
    _exit(137);
}
