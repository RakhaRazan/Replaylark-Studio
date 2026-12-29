#include "core/ThreadPool.hpp"

#include <windows.h>

#include <algorithm>

namespace replaylark {

ThreadPool::ThreadPool(uint32_t physical_cores, bool background_priority) {
    if (physical_cores == 0) {
        physical_cores = std::max(1u, std::thread::hardware_concurrency());
    }
    const uint32_t count = std::max(1u, physical_cores > 1 ? physical_cores - 1 : 1u);

    workers_.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        workers_.emplace_back([this, background_priority](std::stop_token st) {
            workerLoop(std::move(st), background_priority);
        });
    }
}

ThreadPool::~ThreadPool() {
    shutdown();
}

void ThreadPool::enqueue(std::function<void()> task) {
    if (!task) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) {
            return;
        }
        tasks_.push(std::move(task));
    }
    cv_.notify_one();
}

void ThreadPool::shutdown() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) {
            return;
        }
        stopping_ = true;
    }
    for (auto& w : workers_) {
        w.request_stop();
    }
    cv_.notify_all();
    workers_.clear();
}

void ThreadPool::workerLoop(std::stop_token stop_token, bool background_priority) {
    if (background_priority) {
        ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    }

    while (true) {
        std::function<void()> task;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, stop_token, [this]() {
                return stopping_ || !tasks_.empty();
            });
            if (tasks_.empty() && (stopping_ || stop_token.stop_requested())) {
                return;
            }
            if (tasks_.empty()) {
                continue;
            }
            task = std::move(tasks_.front());
            tasks_.pop();
        }
        task();
    }
}

} // namespace replaylark
