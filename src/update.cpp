#include "update.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace {

// Either the old content or the new one is on disk, also after a power cut.
void write_durably(const std::string& path, const std::string& content, const std::string& dir) {
    const std::string temporary = path + ".tmp";
    const int fd = open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) throw std::runtime_error("cannot write " + temporary);
    std::size_t done = 0;
    while (done < content.size()) {
        const ssize_t n = write(fd, content.data() + done, content.size() - done);
        if (n <= 0) break;
        done += static_cast<std::size_t>(n);
    }
    const bool ok = done == content.size() && fsync(fd) == 0;
    close(fd);
    if (!ok || std::rename(temporary.c_str(), path.c_str()) != 0) {
        throw std::runtime_error("cannot write " + path);
    }
    const int parent = open(dir.c_str(), O_RDONLY);
    if (parent >= 0) {
        fsync(parent);
        close(parent);
    }
}

std::string field(const std::string& path) { return path.empty() ? "-" : path; }
std::string from_field(const std::string& value) { return value == "-" ? "" : value; }

}  // namespace

std::optional<Update> parse_update(const std::string& message) {
    const auto end = message.find('\n');
    if (end == std::string::npos) return std::nullopt;
    std::istringstream header(message.substr(0, end));
    std::string tag, rest;
    Update u;
    long long bytes = -1;
    if (!(header >> tag >> u.version >> u.threshold >> bytes) || header >> rest) return std::nullopt;
    if (tag != "u1" || u.version <= 0 || !(u.threshold > 0 && u.threshold < 1) || bytes < 0 ||
        static_cast<std::size_t>(bytes) != message.size() - end - 1) {
        return std::nullopt;
    }
    u.model = message.substr(end + 1);
    return u;
}

UpdateState::UpdateState(const std::string& dir) : dir_(dir) {
    mkdir(dir_.c_str(), 0755);  // May exist already; save() reports a real problem.
    load();
}

Config UpdateState::start() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!has_trial_) return good_;
    if (trial_started_) {
        failed_ = trial_.version;
        has_trial_ = false;
        drop_model(trial_.model, good_.model);
        save();
        return good_;
    }
    trial_started_ = true;
    save();
    return trial_;
}

bool UpdateState::stage(const Update& update) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (update.version <= seen_) return false;
    Config next{update.version, update.threshold, good_.model};
    if (!update.model.empty()) {
        next.model = dir_ + "/v" + std::to_string(update.version) + ".onnx";
        write_durably(next.model, update.model, dir_);
    }
    if (has_trial_) drop_model(trial_.model, good_.model);
    seen_ = update.version;
    trial_ = next;
    has_trial_ = true;
    trial_started_ = false;
    save();
    return true;
}

void UpdateState::commit() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!has_trial_) return;
    const std::string old = good_.model;
    good_ = trial_;
    has_trial_ = false;
    save();
    drop_model(old, good_.model);
}

void UpdateState::roll_back() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!has_trial_) return;
    failed_ = trial_.version;
    has_trial_ = false;
    save();
    drop_model(trial_.model, good_.model);
}

void UpdateState::pause() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!has_trial_) return;
    trial_started_ = false;
    save();
}

bool UpdateState::in_trial() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return has_trial_ && trial_started_;
}

Config UpdateState::current() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return good_;
}

long long UpdateState::failed_version() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return failed_;
}

void UpdateState::load() {
    std::ifstream in(dir_ + "/state");
    if (!in) return;  // Nothing was ever updated.
    std::string tag, good_model, trial_model;
    if (!(in >> tag >> seen_ >> failed_ >> good_.version >> good_.threshold >> good_model >>
          has_trial_ >> trial_started_ >> trial_.version >> trial_.threshold >> trial_model) ||
        tag != "s1") {
        throw std::runtime_error("damaged update state in " + dir_);
    }
    good_.model = from_field(good_model);
    trial_.model = from_field(trial_model);
}

void UpdateState::save() {
    std::ostringstream out;
    out << "s1 " << seen_ << ' ' << failed_ << ' ' << good_.version << ' ' << good_.threshold << ' '
        << field(good_.model) << ' ' << has_trial_ << ' ' << trial_started_ << ' '
        << trial_.version << ' ' << trial_.threshold << ' ' << field(trial_.model) << '\n';
    write_durably(dir_ + "/state", out.str(), dir_);
}

void UpdateState::drop_model(const std::string& path, const std::string& keep) {
    if (!path.empty() && path != keep) std::remove(path.c_str());
}
