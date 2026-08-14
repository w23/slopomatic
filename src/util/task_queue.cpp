#include "util/task_queue.hpp"

namespace slop {

std::deque<std::function<void()>> TaskQueue::take() {
    std::deque<std::function<void()>> batch;
    std::lock_guard lock(mutex_);
    batch.swap(queue_);
    return batch;
}

void TaskQueue::drain() {
    // Tasks run without the lock held: a task is allowed to post more work.
    for (auto& task : take()) task();
}

bool TaskQueue::wait_and_drain() {
    std::deque<std::function<void()>> batch;
    {
        std::unique_lock lock(mutex_);
        cv_.wait(lock, [this] { return closed_ || !queue_.empty(); });
        batch.swap(queue_);
        if (closed_ && batch.empty()) return false;
    }
    for (auto& task : batch) task();
    return true;
}

void TaskQueue::shutdown() {
    {
        std::lock_guard lock(mutex_);
        closed_ = true;
    }
    cv_.notify_all();
}

bool TaskQueue::closed() const {
    std::lock_guard lock(mutex_);
    return closed_;
}

}  // namespace slop
