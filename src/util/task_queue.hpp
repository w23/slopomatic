#pragma once

#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <type_traits>
#include <utility>

namespace slop {

// Marshals work onto one specific thread. The render thread owns the draining
// end; the agent thread posts and blocks on the returned future.
//
// Posting after shutdown() does not enqueue, and the returned future becomes
// broken (get() throws std::future_error) rather than hanging forever.
class TaskQueue {
public:
    TaskQueue() = default;
    TaskQueue(const TaskQueue&) = delete;
    TaskQueue& operator=(const TaskQueue&) = delete;

    template <class Fn>
    auto post(Fn&& fn) -> std::future<std::invoke_result_t<Fn>> {
        using Ret = std::invoke_result_t<Fn>;
        auto task = std::make_shared<std::packaged_task<Ret()>>(std::forward<Fn>(fn));
        auto future = task->get_future();
        {
            std::lock_guard lock(mutex_);
            if (closed_) return future;  // task dies here -> broken promise
            queue_.emplace_back([task] { (*task)(); });
        }
        cv_.notify_one();
        return future;
    }

    // Runs everything queued at the moment of the call. Never blocks.
    void drain();

    // Blocks until work arrives or shutdown, runs it, and returns false once
    // the queue is closed and empty. Intended as `while (q.wait_and_drain()) {}`.
    bool wait_and_drain();

    void shutdown();
    bool closed() const;

private:
    std::deque<std::function<void()>> take();

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> queue_;
    bool closed_ = false;
};

}  // namespace slop
