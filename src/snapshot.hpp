// Debug aid: saves frames with the detected boxes drawn on them as PPM images.
#pragma once

#include "detector.hpp"

#include <string>
#include <vector>

class SnapshotWriter {
public:
    // Saves every `every`-th frame into `dir`, at most `limit` images.
    SnapshotWriter(std::string dir, int every, int limit);
    ~SnapshotWriter();
    SnapshotWriter(const SnapshotWriter&) = delete;
    SnapshotWriter& operator=(const SnapshotWriter&) = delete;

    void maybe_save(const AVFrame& frame, long long seq, const std::vector<Box>& boxes);

private:
    const std::string dir_;
    const int every_;
    const int limit_;
    int saved_ = 0;
    SwsContext* sws_ = nullptr;
    std::vector<unsigned char> rgb_;
};
