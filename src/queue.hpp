// Fixed-size queue per source (camera). When a source's queue is full its oldest item is
// dropped, so latency does not build up and a busy source cannot push out another's frames.
// Items are taken from the sources in turn, so each gets an equal share when overloaded.
#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

template <typename T>
class DropOldestQueue {
public:
    explicit DropOldestQueue(std::size_t capacity, std::size_t sources = 1)
        : capacity_(capacity > 0 ? capacity : 1), items_(sources > 0 ? sources : 1) {}

    // Returns true if an old item was dropped, or the queue is closed and the item was rejected.
    bool push(T item, std::size_t source = 0) {
        bool dropped = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (closed_) return true;
            auto& items = items_.at(source);
            if (items.size() == capacity_) {
                items.pop_front();
                dropped = true;
            } else {
                ++size_;
            }
            items.push_back(std::move(item));
        }
        ready_.notify_one();
        return dropped;
    }

    // Blocks until an item arrives. After close, remaining items are discarded and nullopt is returned.
    std::optional<T> pop() {
        std::unique_lock<std::mutex> lock(mutex_);
        ready_.wait(lock, [this] { return closed_ || size_ > 0; });
        if (closed_) return std::nullopt;
        while (items_[next_].empty()) next_ = (next_ + 1) % items_.size();
        T item = std::move(items_[next_].front());
        items_[next_].pop_front();
        next_ = (next_ + 1) % items_.size();
        --size_;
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
    std::vector<std::deque<T>> items_;  // one per source
    std::size_t size_ = 0;              // over all sources
    std::size_t next_ = 0;              // source to look at first
    std::mutex mutex_;
    std::condition_variable ready_;
    bool closed_ = false;
};
