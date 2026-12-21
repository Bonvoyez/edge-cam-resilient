// Fixed-size queue. When full it drops the oldest item so latency does not build up.
#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <mutex>
#include <optional>
#include <utility>

template <typename T>
class DropOldestQueue {
public:
    explicit DropOldestQueue(std::size_t capacity) : capacity_(capacity > 0 ? capacity : 1) {}

    // Returns true if an old item was dropped, or the queue is closed and the item was rejected.
    bool push(T item) {
        bool dropped = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (closed_) return true;
            if (items_.size() == capacity_) {
                items_.pop_front();
                dropped = true;
            }
            items_.push_back(std::move(item));
        }
        ready_.notify_one();
        return dropped;
    }

    // Blocks until an item arrives. After close, remaining items are discarded and nullopt is returned.
    std::optional<T> pop() {
        std::unique_lock<std::mutex> lock(mutex_);
        ready_.wait(lock, [this] { return closed_ || !items_.empty(); });
        if (closed_) return std::nullopt;
        T item = std::move(items_.front());
        items_.pop_front();
        return item;
    }

    void close() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            closed_ = true;
        }
        ready_.notify_all();
    }

private:
    const std::size_t capacity_;
    std::deque<T> items_;
    std::mutex mutex_;
    std::condition_variable ready_;
    bool closed_ = false;
};
