// 크기가 고정된 큐. 가득 차면 가장 오래된 항목을 버려 지연이 쌓이지 않게 한다.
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

    // 오래된 항목을 버렸거나 이미 닫혀서 받지 못했으면 true.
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

    // 항목이 올 때까지 기다린다. 닫히면 남은 항목은 버리고 nullopt를 돌려준다.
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
