#pragma once

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <queue>
#include <stop_token>
#include <thread>
#include <type_traits>
#include <vector>

namespace replaylark {

class ThreadPool {
public:
    explicit ThreadPool(
        uint32_t physical_cores = 0,
        bool background_priority = false
    );
    ~ThreadPool();

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    size_t workerCount() const noexcept { return workers_.size(); }
    void enqueue(std::function<void()> task);

    template <typename Fn>
    auto submit(Fn&& fn) -> std::future<std::invoke_result_t<Fn>> {
        using ReturnType = std::invoke_result_t<Fn>;
        auto task = std::make_shared<std::packaged_task<ReturnType()>>(std::forward<Fn>(fn));
        std::future<ReturnType> fut = task->get_future();
        enqueue([task = std::move(task)]() { (*task)(); });
        return fut;
    }

    void shutdown();

private:
    void workerLoop(std::stop_token stop_token, bool background_priority);

    std::mutex mutex_;
    std::condition_variable_any cv_;
    std::queue<std::function<void()>> tasks_;
    bool stopping_ = false;
    std::vector<std::jthread> workers_;
};

} // namespace replaylark
