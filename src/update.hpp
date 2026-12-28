// Remote config and model updates that undo themselves. A new version first runs on trial;
// it replaces the current one only after it has processed frames fast enough.
#pragma once

#include <mutex>
#include <optional>
#include <string>

struct Config {
    long long version = 0;    // 0: what the image shipped with
    double threshold = 0.4;   // person score needed for a detection
    std::string model;        // empty: the built-in model
};

struct Update {
    long long version = 0;
    double threshold = 0;
    std::string model;  // file contents; empty keeps the current model
};

// Message: "u1 <version> <threshold> <model bytes>\n" followed by the model.
// Empty if malformed, truncated or out of range.
std::optional<Update> parse_update(const std::string& message);

// Kept on disk so that a crash or restart during a trial is noticed. Thread safe.
// Throws std::runtime_error if the disk cannot be written.
class UpdateState {
public:
    explicit UpdateState(const std::string& dir);

    // Call once when the program starts. Returns what to run. A trial that already had a
    // start and was neither committed nor paused is rolled back.
    Config start();

    // Saves a newer version as the next trial. False if this version was seen before.
    bool stage(const Update& update);

    void commit();     // the trial becomes the current version
    void roll_back();  // the trial is dropped
    void pause();      // stopped on request: the trial may start once more

    bool in_trial() const;
    Config current() const;  // the committed version
    long long failed_version() const;  // last one rolled back; 0 if none

private:
    void load();
    void save();
    void drop_model(const std::string& path, const std::string& keep);

    const std::string dir_;
    mutable std::mutex mutex_;
    Config good_;
    Config trial_;
    bool has_trial_ = false;
    bool trial_started_ = false;
    long long seen_ = 0;
    long long failed_ = 0;
};
